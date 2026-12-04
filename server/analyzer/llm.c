#define _POSIX_C_SOURCE 200809L

#include "analyzer_internal.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PROMPT_CAP 18000
#define REQUEST_CAP 100000
#define RESPONSE_CAP 65536

static int json_escape(const char *src, char *dst, size_t dstsz)
{
    size_t used = 0;
    const unsigned char *p = (const unsigned char *)src;

    if (src == NULL || dst == NULL || dstsz == 0)
        return -1;
    while (*p != '\0') {
        char escaped[7];
        size_t count;
        if (*p == '"' || *p == '\\') {
            escaped[0] = '\\';
            escaped[1] = (char)*p;
            count = 2;
        } else if (*p == '\b' || *p == '\f' || *p == '\n' ||
                   *p == '\r' || *p == '\t') {
            escaped[0] = '\\';
            escaped[1] = *p == '\b' ? 'b' : *p == '\f' ? 'f' :
                         *p == '\n' ? 'n' : *p == '\r' ? 'r' : 't';
            count = 2;
        } else if (*p < 0x20) {
            int n = snprintf(escaped, sizeof(escaped), "\\u%04x", *p);
            if (n != 6)
                return -1;
            count = 6;
        } else {
            escaped[0] = (char)*p;
            count = 1;
        }
        if (count >= dstsz - used)
            return -1;
        memcpy(dst + used, escaped, count);
        used += count;
        ++p;
    }
    dst[used] = '\0';
    return 0;
}

static int append_codepoint(char *out, size_t outsz, size_t *used, unsigned int cp)
{
    unsigned char bytes[4];
    size_t count;

    if (cp == 0)
        return -1;
    if (cp <= 0x7f) {
        bytes[0] = (unsigned char)cp;
        count = 1;
    } else if (cp <= 0x7ff) {
        bytes[0] = (unsigned char)(0xc0 | (cp >> 6));
        bytes[1] = (unsigned char)(0x80 | (cp & 0x3f));
        count = 2;
    } else if (cp <= 0xffff) {
        bytes[0] = (unsigned char)(0xe0 | (cp >> 12));
        bytes[1] = (unsigned char)(0x80 | ((cp >> 6) & 0x3f));
        bytes[2] = (unsigned char)(0x80 | (cp & 0x3f));
        count = 3;
    } else if (cp <= 0x10ffff) {
        bytes[0] = (unsigned char)(0xf0 | (cp >> 18));
        bytes[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3f));
        bytes[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3f));
        bytes[3] = (unsigned char)(0x80 | (cp & 0x3f));
        count = 4;
    } else {
        return -1;
    }
    if (count >= outsz - *used)
        return -1;
    memcpy(out + *used, bytes, count);
    *used += count;
    return 0;
}

static int read_hex4(const char *p, unsigned int *value)
{
    unsigned int result = 0;
    int i;

    for (i = 0; i < 4; ++i) {
        unsigned char c = (unsigned char)p[i];
        unsigned int digit;
        if (c >= '0' && c <= '9')
            digit = (unsigned int)(c - '0');
        else if (c >= 'a' && c <= 'f')
            digit = (unsigned int)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            digit = (unsigned int)(c - 'A' + 10);
        else
            return -1;
        result = (result << 4) | digit;
    }
    *value = result;
    return 0;
}

static void skip_json_space(const char **p)
{
    while (isspace((unsigned char)**p))
        ++*p;
}

static int parse_json_string(const char **p)
{
    if (**p != '"')
        return -1;
    ++*p;
    while (**p != '\0' && **p != '"') {
        unsigned int cp;
        if ((unsigned char)**p < 0x20)
            return -1;
        if (**p != '\\') {
            ++*p;
            continue;
        }
        ++*p;
        if (**p == '\0')
            return -1;
        if (strchr("\"\\/bfnrt", **p) != NULL) {
            ++*p;
            continue;
        }
        if (**p != 'u' || strlen(*p + 1) < 4 || read_hex4(*p + 1, &cp) != 0)
            return -1;
        *p += 5;
        if (cp >= 0xd800 && cp <= 0xdbff) {
            unsigned int low;
            if (strlen(*p) < 6 || (*p)[0] != '\\' || (*p)[1] != 'u' ||
                strlen(*p + 2) < 4 ||
                read_hex4(*p + 2, &low) != 0 || low < 0xdc00 || low > 0xdfff)
                return -1;
            *p += 6;
        } else if (cp >= 0xdc00 && cp <= 0xdfff) {
            return -1;
        }
    }
    if (**p != '"')
        return -1;
    ++*p;
    return 0;
}

static int parse_json_number(const char **p)
{
    const char *start = *p;

    if (**p == '-')
        ++*p;
    if (**p == '0') {
        ++*p;
        if (isdigit((unsigned char)**p))
            return -1;
    } else {
        if (**p < '1' || **p > '9')
            return -1;
        while (isdigit((unsigned char)**p))
            ++*p;
    }
    if (**p == '.') {
        ++*p;
        if (!isdigit((unsigned char)**p))
            return -1;
        while (isdigit((unsigned char)**p))
            ++*p;
    }
    if (**p == 'e' || **p == 'E') {
        ++*p;
        if (**p == '+' || **p == '-')
            ++*p;
        if (!isdigit((unsigned char)**p))
            return -1;
        while (isdigit((unsigned char)**p))
            ++*p;
    }
    return *p == start ? -1 : 0;
}

static int parse_json_value(const char **p, unsigned int depth)
{
    if (depth > 32)
        return -1;
    skip_json_space(p);
    if (**p == '"')
        return parse_json_string(p);
    if (**p == '{') {
        ++*p;
        skip_json_space(p);
        if (**p == '}') {
            ++*p;
            return 0;
        }
        for (;;) {
            if (parse_json_string(p) != 0)
                return -1;
            skip_json_space(p);
            if (**p != ':')
                return -1;
            ++*p;
            if (parse_json_value(p, depth + 1) != 0)
                return -1;
            skip_json_space(p);
            if (**p == '}') {
                ++*p;
                return 0;
            }
            if (**p != ',')
                return -1;
            ++*p;
            skip_json_space(p);
        }
    }
    if (**p == '[') {
        ++*p;
        skip_json_space(p);
        if (**p == ']') {
            ++*p;
            return 0;
        }
        for (;;) {
            if (parse_json_value(p, depth + 1) != 0)
                return -1;
            skip_json_space(p);
            if (**p == ']') {
                ++*p;
                return 0;
            }
            if (**p != ',')
                return -1;
            ++*p;
            skip_json_space(p);
        }
    }
    if (strncmp(*p, "true", 4) == 0) {
        *p += 4;
        return 0;
    }
    if (strncmp(*p, "false", 5) == 0) {
        *p += 5;
        return 0;
    }
    if (strncmp(*p, "null", 4) == 0) {
        *p += 4;
        return 0;
    }
    return parse_json_number(p);
}

static int validate_json_object(const char *json)
{
    const char *p = json;

    skip_json_space(&p);
    if (*p != '{' || parse_json_value(&p, 0) != 0)
        return -1;
    skip_json_space(&p);
    return *p == '\0' ? 0 : -1;
}

static int extract_response(const char *json, char *out, size_t outsz)
{
    const char *key = json;
    const char *p = NULL;
    size_t used = 0;

    if (json == NULL || out == NULL || outsz == 0)
        return -1;
    if (validate_json_object(json) != 0)
        return -1;
    while ((key = strstr(key, "\"response\"")) != NULL) {
        const char *q = key + sizeof("\"response\"") - 1;
        while (isspace((unsigned char)*q))
            ++q;
        if (*q++ != ':') {
            key += sizeof("\"response\"") - 1;
            continue;
        }
        while (isspace((unsigned char)*q))
            ++q;
        if (*q == '"') {
            p = q + 1;
            break;
        }
        key += sizeof("\"response\"") - 1;
    }
    if (p == NULL)
        return -1;

    while (*p != '\0' && *p != '"') {
        unsigned int cp;
        if ((unsigned char)*p < 0x20)
            return -1;
        if (*p != '\\') {
            if (used + 1 >= outsz)
                return -1;
            out[used++] = *p++;
            continue;
        }
        ++p;
        if (*p == '\0')
            return -1;
        switch (*p++) {
        case '"': cp = '"'; break;
        case '\\': cp = '\\'; break;
        case '/': cp = '/'; break;
        case 'b': cp = '\b'; break;
        case 'f': cp = '\f'; break;
        case 'n': cp = '\n'; break;
        case 'r': cp = '\r'; break;
        case 't': cp = '\t'; break;
        case 'u':
            if (strlen(p) < 4 || read_hex4(p, &cp) != 0)
                return -1;
            p += 4;
            if (cp >= 0xd800 && cp <= 0xdbff) {
                unsigned int low;
                if (p[0] != '\\' || p[1] != 'u' || strlen(p + 2) < 4 ||
                    read_hex4(p + 2, &low) != 0 || low < 0xdc00 || low > 0xdfff)
                    return -1;
                cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
                p += 6;
            } else if (cp >= 0xdc00 && cp <= 0xdfff) {
                return -1;
            }
            break;
        default:
            return -1;
        }
        if (append_codepoint(out, outsz, &used, cp) != 0)
            return -1;
    }
    if (*p != '"')
        return -1;
    out[used] = '\0';
    while (used > 0 && isspace((unsigned char)out[used - 1]))
        out[--used] = '\0';
    p = out;
    while (isspace((unsigned char)*p))
        ++p;
    if (*p == '\0')
        return -1;
    if (p != out)
        memmove(out, p, strlen(p) + 1);
    return 0;
}

static int run_curl(const char *request, char *response, size_t responsesz)
{
    int pipefd[2];
    pid_t pid;
    int status = 0;
    int child_done = 0;
    int eof = 0;
    int failed = 0;
    int timed_out = 0;
    size_t used = 0;
    struct timespec start;
    char *const argv[] = {
        (char *)"curl", (char *)"--silent", (char *)"--fail",
        (char *)"--max-time", (char *)"180", (char *)"-H",
        (char *)"Content-Type: application/json", (char *)"--data-binary",
        (char *)request, (char *)"http://localhost:11434/api/generate", NULL
    };

    if (pipe(pipefd) != 0)
        return -1;
    pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }
    if (pid == 0) {
        close(pipefd[0]);
        if (dup2(pipefd[1], STDOUT_FILENO) < 0)
            _exit(127);
        close(pipefd[1]);
        execvp("curl", argv);
        _exit(127);
    }
    close(pipefd[1]);
    if (fcntl(pipefd[0], F_SETFL, fcntl(pipefd[0], F_GETFL) | O_NONBLOCK) < 0) {
        close(pipefd[0]);
        kill(pid, SIGKILL);
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
            ;
        return -1;
    }
    if (clock_gettime(CLOCK_MONOTONIC, &start) != 0) {
        close(pipefd[0]);
        kill(pid, SIGKILL);
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
            ;
        return -1;
    }

    while (!eof || !child_done) {
        struct timespec now;
        long long remaining;
        int wait_ms;
        struct pollfd pfd;
        pid_t waited;

        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
            failed = 1;
            break;
        }
        remaining = 180000LL - ((long long)(now.tv_sec - start.tv_sec) * 1000LL +
                    (long long)(now.tv_nsec - start.tv_nsec) / 1000000LL);
        if (remaining <= 0) {
            failed = 1;
            timed_out = 1;
            break;
        }
        wait_ms = remaining > 100 ? 100 : (int)remaining;
        pfd.fd = pipefd[0];
        pfd.events = POLLIN | POLLHUP;
        pfd.revents = 0;
        if (!eof) {
            int pr = poll(&pfd, 1, wait_ms);
            if (pr < 0 && errno != EINTR) {
                failed = 1;
                break;
            }
            if (pr > 0 && (pfd.revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
                for (;;) {
                    ssize_t got;
                    if (used + 1 >= responsesz) {
                        failed = 1;
                        break;
                    }
                    got = read(pipefd[0], response + used,
                               responsesz - used - 1);
                    if (got > 0) {
                        used += (size_t)got;
                        continue;
                    }
                    if (got == 0) {
                        eof = 1;
                        break;
                    }
                    if (errno == EINTR)
                        continue;
                    if (errno != EAGAIN && errno != EWOULDBLOCK) {
                        failed = 1;
                        break;
                    }
                    break;
                }
            }
        } else {
            (void)poll(NULL, 0, wait_ms);
        }
        if (failed)
            break;
        response[used] = '\0';
        waited = waitpid(pid, &status, WNOHANG);
        if (waited == pid)
            child_done = 1;
        else if (waited < 0 && errno != EINTR) {
            failed = 1;
            break;
        }
    }
    close(pipefd[0]);
    if (failed) {
        kill(pid, SIGKILL);
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
            ;
        return timed_out ? -2 : -1;
    }
    if (!child_done) {
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
            ;
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == 28)
        return -2;
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0 || used == 0)
        return -1;
    response[used] = '\0';
    return 0;
}

/* Keep a blank line between analysis fields, even if a field spans lines. */
static int separate_analysis_fields(char *out, size_t outsz)
{
    static const char *const fields[] = {
        "오류 유형:", "원인 추정:", "근거:", "점검 및 수정:"
    };
    char *formatted;
    size_t used = 0;
    const char *line = out;

    if (out == NULL || outsz == 0)
        return -1;
    formatted = malloc(outsz);
    if (formatted == NULL)
        return -1;

    while (*line != '\0') {
        const char *end = strchr(line, '\n');
        size_t len = end == NULL ? strlen(line) : (size_t)(end - line);
        int is_field = 0;

        for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
            size_t field_len = strlen(fields[i]);
            if (len >= field_len && strncmp(line, fields[i], field_len) == 0) {
                is_field = 1;
                break;
            }
        }
        if (is_field && used > strlen("[오류 분석 결과]\n") &&
            formatted[used - 1] == '\n' &&
            (used < 2 || formatted[used - 2] != '\n')) {
            if (used + 1 >= outsz) {
                free(formatted);
                return -1;
            }
            formatted[used++] = '\n';
        }
        if (used + len + (end != NULL ? 1U : 0U) >= outsz) {
            free(formatted);
            return -1;
        }
        memcpy(formatted + used, line, len);
        used += len;
        if (end != NULL)
            formatted[used++] = '\n';
        line = end == NULL ? line + len : end + 1;
    }
    formatted[used] = '\0';
    memcpy(out, formatted, used + 1);
    free(formatted);
    return 0;
}

static int ollama_request(const char *prompt, char *out, size_t outsz)
{
    char *escaped = NULL;
    char *request = NULL;
    char *response = NULL;
    int result = -1;
    int n;

    if (prompt == NULL || out == NULL || outsz == 0)
        return -1;
    escaped = malloc(REQUEST_CAP);
    request = malloc(REQUEST_CAP);
    response = malloc(RESPONSE_CAP);
    if (escaped == NULL || request == NULL || response == NULL)
        goto done;
    if (json_escape(prompt, escaped, REQUEST_CAP) != 0)
        goto done;
    n = snprintf(request, REQUEST_CAP,
                 "{\"model\":\"qwen3.5:9b\",\"prompt\":\"%s\",\"stream\":false,"
                 "\"think\":false,\"options\":{\"num_predict\":512}}",
                 escaped);
    if (n < 0 || (size_t)n >= REQUEST_CAP)
        goto done;
    result = run_curl(request, response, RESPONSE_CAP);
    if (result != 0)
        goto done;
    if (extract_response(response, out, outsz) != 0 ||
        separate_analysis_fields(out, outsz) != 0)
        goto done;
    result = 0;

done:
    free(escaped);
    free(request);
    free(response);
    return result;
}

static void add_instructions(char *prompt, size_t promptsz, size_t *used)
{
    int n = snprintf(prompt + *used, promptsz - *used,
                     "\n최종 답변 규칙: 실행 결과·GCC 진단·실제 전달된 소스와 규칙 기반 결과를"
                     " 함께 사용해 한 번만 분석하세요. 규칙의 오류 유형이 확인된 실행 정보와"
                     " 일치하면 그대로 유지하고, LLM의 추측으로 유형을 바꾸지 마세요."
                     " 근거에 없는 원인, 실행 도구, 로그, 코드 동작은 만들어내지 마세요."
                     " 실행 시간이나 메모리 사용량만으로 비동기 오류, 메모리 누수, 자원 부족을"
                     " 추정하지 마세요. GCC 정적 분석이나 디버거를 실제로 실행했다는 말도 하지 마세요."
                     " 소스가 있으면 근거 항목에 실제 파일명과 문제 코드의 정확한 줄 번호를 반드시 쓰세요."
                     " 줄 번호가 붙은 소스의 번호를 그대로 사용하고 직접 줄을 다시 세지 마세요."
                     " 컴파일 진단에 파일과 줄 번호가 있으면 해당 위치를 사용하세요."
                     " 정확한 줄 번호를 확인할 수 없을 때만 줄 번호 확인 불가라고 쓰고, 번호를 추측하지 마세요."
                     " 크래시가 난 문장이 실행되지 않았다고 단정하지 마세요."
                     " SIGSEGV의 원인이 NULL 역참조로 확인되면 동기적 메모리 접근 오류라고 설명하세요."
                     " 소스가 raise(SIGSEGV)를 호출하면 명시적으로 요청된 시그널 종료라고 설명하고"
                     " 잘못된 메모리 접근이라고 오인하지 마세요. SIGABRT는 출력된 런타임 진단과"
                     " 소스 근거가 있을 때만 구체적인 원인을 말하세요."
                     " tests/ 경로의 코드는 테스트 fixture입니다. 재현용 오류나 예상 종료 코드를 고치거나 제거하라고 하지 마세요."
                     " 테스트에서는 기대한 시그널·종료 코드·출력이 확인 대상이라고 간결하게 설명하세요."
                     " 시그널 번호를 정확히 대응하세요: 6=SIGABRT, 8=SIGFPE, 11=SIGSEGV."
                     " SIGSEVG 같은 오타를 쓰지 말고, 실제 signo에 해당하는 시그널만 언급하세요."
                     " 시간 초과 결과에 SIGFPE, SIGSEGV 등 다른 시그널이나 미수신 시그널을 덧붙이지 마세요."
                     " signo가 0이고 exit_code가 0이 아니면 규칙 결과의 '종료 코드 오류' 분류를 유지하세요."
                     " return 3처럼 소스가 직접 반환한 값은 강제 종료나 오류라고 단정하지 마세요."
                     " 시그널 없이 종료된 것과 성공 종료를 혼동하지 말고, 종료 코드 의미를 추측하지 마세요."
                     " timed_out이 예이면 운영체제가 제한을 건 것으로 말하지 말고,"
                     " CrashDoc의 실행 시간 제한(--timeout)에 도달해 CrashDoc이 프로그램을 종료했다고 정확히 쓰세요."
                     " 시간 초과만으로 무한 루프를 확정하지 마세요. 소스의 반복문과 주석이 이를 뒷받침하면"
                     " 해당 테스트가 시간 초과 동작을 확인하도록 작성됐다고 설명하세요."
                     " 테스트 코드의 주석이나 구조가 의도적인 오류 재현을 나타내면 테스트 목적이라고 밝혀 주세요."
                     " raise()나 의도된 오류 재현을 제거하라고 권하지 말고, 테스트의 의도된 동작을 보존하세요."
                     " 제품 배포나 실제 서비스에 대한 조언은 사용자가 묻지 않으면 덧붙이지 마세요."
                     " 수정 방법은 확인된 원인에 맞춰 안전하게 제안하세요. 선언되지 않은 변수를 고칠 때"
                     " 임의의 값을 정하지 말고, 의도된 값을 초기화하거나 올바른 식으로 바꾸라고 하세요."
                     " 널 포인터가 이미 NULL이면 포인터 대입 또는 역참조 전 검사를 제안하고,"
                     " 포인터 초기화 제거를 제안하지 마세요. 확인 불가능한 수정 위치는 추측하지 마세요."
                     "\n출력 형식은 아래와 같이 작성하세요. 머리말·결론·다른 항목은 추가하지 마세요."
                     " 각 항목의 이름과 내용은 같은 줄에 쓰고, 항목 사이에는 빈 줄을 한 줄 넣으세요."
                     " 문장형 설명은 피하고 개조식으로 짧게 쓰세요. 항목마다 핵심만 한 줄로 작성하세요."
                     " 원인·근거·조치는 각각 한 가지 핵심만 쓰고, 입력에 없는 줄 번호나 설명은 생략하세요."
                     " 불필요한 배경 설명이나 같은 내용의 반복은 쓰지 마세요."
                     "\n[오류 분석 결과]"
                     "\n오류 유형: <규칙 결과와 일치하는 분류>"
                     "\n\n원인 추정: <예: 0으로 나누기 연산으로 예외 발생>"
                     "\n\n근거: <예: tests/fpe.c 6번째 줄의 0으로 나누기 연산>"
                     "\n\n점검 및 수정: <예: 나눗셈 전 분모가 0인지 확인>"
                     "\n항목 이름과 SIGSEGV, SIGFPE, SIGABRT 같은 기호를 정확히 쓰세요."
                     " 한국어로 간결하게 쓰고 오타, 혼합 문자, 반복 설명을 넣지 마세요.");
    if (n > 0 && (size_t)n < promptsz - *used)
        *used += (size_t)n;
    else
        *used = promptsz;
}

/* Number source lines so the model can cite an actual location to fix. */
static void number_source_lines(const char *source, char *out, size_t outsz)
{
    const char *p = source;
    size_t used = 0;
    size_t line_no = 1;

    if (source == NULL || out == NULL || outsz == 0)
        return;
    while (*p != '\0' && used + 1 < outsz) {
        const char *end = strchr(p, '\n');
        size_t len = end == NULL ? strlen(p) : (size_t)(end - p);
        int is_file_header = len >= 8 && strncmp(p, "--- ", 4) == 0 &&
                             memcmp(p + len - 4, " ---", 4) == 0;
        int n;

        if (is_file_header) {
            n = snprintf(out + used, outsz - used, "%.*s\n", (int)len, p);
            line_no = 1;
        } else {
            n = snprintf(out + used, outsz - used, "%4zu | %.*s\n",
                         line_no++, (int)len, p);
        }
        if (n < 0 || (size_t)n >= outsz - used)
            break;
        used += (size_t)n;
        if (end == NULL)
            break;
        p = end + 1;
    }
    out[used] = '\0';
}

int llm_analyze_crash(const crash_info *in, const char *rule_result,
                      char *out, size_t outsz)
{
    char prompt[PROMPT_CAP];
    char numbered_source[8192];
    int n;
    size_t used;

    if (in == NULL || rule_result == NULL || out == NULL || outsz == 0)
        return -1;
    number_source_lines(in->source_code, numbered_source, sizeof(numbered_source));
    n = snprintf(prompt, sizeof(prompt),
                 "크래시를 분석해 최종 사용자용 답변을 만드세요.\n"
                 "시그널 번호는 확정 사실입니다. 8은 SIGFPE, 11은 SIGSEGV입니다.\n"
                 "실행 명령: %.255s\n시그널 번호: %d\n종료 코드: %d\n"
                 "시간 초과 여부: %s\n실행 시간: %ld ms\n최대 메모리 사용량: %ld KB\n"
                 "마지막 출력:\n%.1000s\n\n규칙 기반 1차 분석 결과:\n%.3000s\n"
                 "\n실행 파일과 연결된 소스 코드(없으면 비어 있음):\n%.8191s\n",
                 in->cmd, in->signo, in->exit_code,
                 in->timed_out ? "예" : "아니오", in->elapsed_ms,
                 in->maxrss_kb, in->last_output, rule_result, numbered_source);
    if (n < 0 || (size_t)n >= sizeof(prompt))
        return -1;
    used = (size_t)n;
    add_instructions(prompt, sizeof(prompt), &used);
    if (used >= sizeof(prompt))
        return -1;
    return ollama_request(prompt, out, outsz);
}

int llm_analyze_build(const char *error_text, const char *rule_result,
                      const char *source_code, char *out, size_t outsz)
{
    char prompt[PROMPT_CAP];
    char numbered_source[16384];
    int n;
    size_t used;

    if (error_text == NULL || rule_result == NULL || source_code == NULL ||
        out == NULL || outsz == 0)
        return -1;
    number_source_lines(source_code, numbered_source, sizeof(numbered_source));
    n = snprintf(prompt, sizeof(prompt),
                 "GCC 컴파일 또는 링크 오류의 최종 사용자용 분석을 작성하세요.\n"
                 "실제 전달된 오류 메시지:\n%.6000s\n\n"
                 "규칙 기반 1차 분석 결과:\n%.2000s\n\n"
                 "컴파일 명령에 포함된 줄 번호가 붙은 소스 코드(없을 수 있음):\n%.4000s\n"
                 "소스 코드가 있으면 진단 위치와 연결해 실제 원인을 설명하세요.\n",
                 error_text, rule_result, numbered_source);
    if (n < 0 || (size_t)n >= sizeof(prompt))
        return -1;
    used = (size_t)n;
    add_instructions(prompt, sizeof(prompt), &used);
    if (used >= sizeof(prompt))
        return -1;
    return ollama_request(prompt, out, outsz);
}
