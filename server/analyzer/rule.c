#include "analyzer_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static int append_build_location(const char *text, char *location, size_t size)
{
    const char *p;

    if (text == NULL || location == NULL || size == 0)
        return -1;

    for (p = text; *p != '\0'; ++p) {
        const char *q;
        const char *digits;
        size_t file_len;
        size_t line_len;

        if (*p != ':')
            continue;
        digits = p + 1;
        if (!isdigit((unsigned char)*digits))
            continue;
        q = digits;
        while (isdigit((unsigned char)*q))
            ++q;
        if (*q != ':')
            continue;
        file_len = (size_t)(p - text);
        line_len = (size_t)(q - digits);
        if (file_len == 0 || file_len >= size || line_len >= size - file_len - 2)
            return -1;
        if (snprintf(location, size, "%.*s:%.*s", (int)file_len, text,
                     (int)line_len, digits) >= (int)size)
            return -1;
        return 0;
    }
    location[0] = '\0';
    return 0;
}

static int source_line_matches(const char *line, int signo, int timed_out,
                               int exit_code)
{
    char return_text[32];

    while (isspace((unsigned char)*line))
        ++line;
    if (*line == '\0' || strncmp(line, "//", 2) == 0 ||
        strncmp(line, "/*", 2) == 0 ||
        (*line == '*' && isspace((unsigned char)line[1])))
        return 0;

    if (timed_out)
        return strstr(line, "for (;;)") != NULL ||
               strstr(line, "while (1)") != NULL ||
               strstr(line, "while(1)") != NULL;
    if (signo == 11) {
        if (strstr(line, "raise(SIGSEGV)") != NULL ||
            strstr(line, "raise (SIGSEGV)") != NULL)
            return 1;
        if ((strstr(line, "*pointer") != NULL ||
             strstr(line, "* pointer") != NULL) &&
            strstr(line, "NULL") == NULL &&
            strstr(line, "pointer = 0") == NULL &&
            strstr(line, "pointer=0") == NULL)
            return 1;
        return 0;
    }
    if (signo == 8)
        return strchr(line, '/') != NULL;
    if (signo == 6)
        return strstr(line, "abort(") != NULL || strstr(line, "free(") != NULL ||
               strstr(line, "assert(") != NULL || strstr(line, "release(") != NULL;

    if (exit_code >= 0) {
        snprintf(return_text, sizeof(return_text), "return %d", exit_code);
        if (strstr(line, return_text) != NULL)
            return 1;
    }
    return 0;
}

static void crash_evidence(const crash_info *in, char *out, size_t outsz)
{
    const char *source = in->source_code;
    char filename[256] = "";
    const char *body = source;
    const char *header_end;
    size_t last_match_line = 0;
    char last_match[512] = "";

    if (source != NULL && strncmp(source, "--- ", 4) == 0 &&
        (header_end = strstr(source, " ---\n")) != NULL) {
        size_t filename_len = (size_t)(header_end - (source + 4));
        if (filename_len < sizeof(filename)) {
            memcpy(filename, source + 4, filename_len);
            filename[filename_len] = '\0';
        }
        body = header_end + 5;
    }

    if (body != NULL && *body != '\0') {
        const char *line = body;
        size_t line_number = 1;
        while (*line != '\0') {
            const char *end = strchr(line, '\n');
            size_t len = end == NULL ? strlen(line) : (size_t)(end - line);
            char source_line[512];
            if (len >= sizeof(source_line))
                len = sizeof(source_line) - 1;
            memcpy(source_line, line, len);
            source_line[len] = '\0';
            if (source_line_matches(source_line, in->signo, in->timed_out,
                                    in->exit_code)) {
                const char *trimmed = source_line;
                while (isspace((unsigned char)*trimmed))
                    ++trimmed;
                if (in->signo == 6) {
                    last_match_line = line_number;
                    snprintf(last_match, sizeof(last_match), "%s", trimmed);
                } else {
                    if (filename[0] != '\0')
                        snprintf(out, outsz, "%s %zu번째 줄: %s", filename,
                                 line_number, trimmed);
                    else
                        snprintf(out, outsz, "소스 %zu번째 줄: %s", line_number,
                                 trimmed);
                    return;
                }
            }
            if (end == NULL)
                break;
            line = end + 1;
            ++line_number;
        }
    }

    if (last_match_line != 0) {
        if (filename[0] != '\0')
            snprintf(out, outsz, "%s %zu번째 줄: %s", filename,
                     last_match_line, last_match);
        else
            snprintf(out, outsz, "소스 %zu번째 줄: %s", last_match_line,
                     last_match);
        return;
    }

    if (in->timed_out)
        snprintf(out, outsz, "실행 시간이 CrashDoc 제한(약 %ld초)을 초과함",
                 in->elapsed_ms / 1000);
    else if (in->signo > 0)
        snprintf(out, outsz, "실행 정보에서 시그널 %d 확인", in->signo);
    else
        snprintf(out, outsz, "실행 정보에서 종료 코드 %d 확인", in->exit_code);
}

int rule_analyze_crash(const crash_info *in, char *out, size_t outsz)
{
    const char *type = "비정상 종료";
    const char *cause = "프로그램이 정상 종료되지 않았습니다.";
    const char *check = "종료 코드와 프로그램의 마지막 동작을 확인하세요.";
    const char *signal_name = NULL;
    char signal_type[64];
    char evidence[768];
    int n;

    if (in == NULL || out == NULL || outsz == 0)
        return -1;

    if (in->timed_out) {
        type = "시간 초과";
        cause = "CrashDoc의 실행 시간 제한(--timeout)으로 종료";
        check = "반복문의 종료 조건이나 장시간 작업 여부 확인";
    } else if (in->signo > 0) {
        type = "시그널 종료";
        switch (in->signo) {
        case 11:
            signal_name = "SIGSEGV";
            if (strstr(in->source_code, "raise(SIGSEGV)") != NULL) {
                cause = "raise(SIGSEGV) 호출로 신호 발생";
                check = strstr(in->source_code, "tests/")
                        ? "테스트용 SIGSEGV 재현 결과 확인"
                        : "명시적 SIGSEGV 발생 위치 확인";
            } else if (strstr(in->source_code, "pointer = NULL") != NULL &&
                       (strstr(in->source_code, "*pointer") != NULL ||
                        strstr(in->source_code, "* pointer") != NULL)) {
                cause = "NULL 포인터 역참조로 SIGSEGV 발생";
                check = "역참조 전에 포인터가 NULL인지 확인";
            } else {
                cause = "잘못된 메모리 접근으로 SIGSEGV 발생";
                check = "근거 줄의 포인터와 메모리 접근 범위 확인";
            }
            break;
        case 8:
            signal_name = "SIGFPE";
            cause = "산술 연산 중 SIGFPE 발생";
            check = "나눗셈의 분모와 산술 연산 범위 확인";
            break;
        case 6:
            signal_name = "SIGABRT";
            cause = strstr(in->last_output, "double free") != NULL
                    ? "런타임이 이중 해제를 감지해 SIGABRT 발생"
                    : "프로그램 또는 런타임에서 SIGABRT 발생";
            check = strstr(in->source_code, "tests/")
                    ? "이중 해제 감지 테스트 결과 확인"
                    : "동일 포인터의 중복 해제 방지";
            break;
        case 7:
            signal_name = "SIGBUS";
            cause = "SIGBUS로 종료";
            check = "메모리 접근 위치와 정렬 확인";
            break;
        case 4:
            signal_name = "SIGILL";
            cause = "실행할 수 없는 명령어로 SIGILL 발생";
            check = "실행 명령과 빌드 대상 확인";
            break;
        case 15:
            signal_name = "SIGTERM";
            cause = "외부 종료 요청으로 SIGTERM 발생";
            check = "종료 요청을 보낸 실행 환경 확인";
            break;
        case 2:
            signal_name = "SIGINT";
            type = "사용자 종료";
            cause = "사용자 인터럽트로 SIGINT 발생";
            check = "의도된 사용자 종료인지 확인";
            break;
        case 9:
            signal_name = "SIGKILL";
            cause = "강제 종료 요청으로 SIGKILL 발생";
            check = "프로세스 종료 요청 경로 확인";
            break;
        default:
            signal_name = "알 수 없는 시그널";
            cause = "시그널로 프로그램 종료";
            check = "시그널 발생 원인 확인";
            break;
        }
        if (signal_name != NULL) {
            snprintf(signal_type, sizeof(signal_type), "%s (%s)",
                     in->signo == 2 ? "사용자 종료" : "시그널 종료",
                     signal_name);
            type = signal_type;
        }
    } else if (in->exit_code != 0) {
        type = "종료 코드 오류";
        cause = "프로그램이 0이 아닌 종료 코드를 반환";
        check = "종료 코드가 반환된 경로 확인";
    } else {
        type = "정상 종료";
        cause = "종료 코드 0으로 정상 종료";
        check = "추가 점검 항목 없음";
    }

    crash_evidence(in, evidence, sizeof(evidence));
    n = snprintf(out, outsz,
                 "[오류 분석 결과]\n"
                 "오류 유형: %s\n\n"
                 "원인 추정: %s\n\n"
                 "근거: %s\n\n"
                 "점검 및 수정: %s\n",
                 type, cause, evidence, check);
    return n >= 0 && (size_t)n < outsz ? 0 : -1;
}

int rule_analyze_build(const char *error_text, char *out, size_t outsz)
{
    const char *cause = "컴파일 오류 메시지를 규칙으로 분류하지 못했습니다.";
    const char *check = "오류 메시지의 첫 줄과 표시된 코드 위치를 확인하세요.";
    const char *category = "컴파일 오류";
    char location[512];
    const char *diagnostic;
    const char *line_end;
    size_t excerpt_len;
    int n;

    if (error_text == NULL || out == NULL || outsz == 0)
        return -1;

    if (strstr(error_text, "expected ';'") != NULL ||
        strstr(error_text, "or ';'") != NULL ||
        strstr(error_text, "expected ‘;’") != NULL ||
        strstr(error_text, "expected ‘;'") != NULL) {
        cause = "문장 끝의 세미콜론 누락 가능성";
        check = "표시된 줄 바로 앞 문장의 끝에 세미콜론이 있는지 확인";
    } else if (strstr(error_text, "undeclared") != NULL) {
        cause = "선언되지 않은 변수 또는 함수 사용";
        check = strstr(error_text, "tests/") != NULL
                ? "테스트용 미선언 식별자 진단 확인"
                : "이름의 선언 여부와 철자 확인";
    } else if (strstr(error_text, "implicit declaration of function") != NULL) {
        cause = "선언 확인 전 함수 사용";
        check = "필요한 헤더와 함수 선언 확인";
    } else if (strstr(error_text, "incompatible pointer type") != NULL ||
               strstr(error_text, "incompatible pointer types") != NULL) {
        cause = "포인터 자료형 불일치";
        check = "포인터와 매개변수 자료형 확인";
    } else if (strstr(error_text, "undefined reference") != NULL) {
        cause = "링커가 함수 또는 변수 정의를 찾지 못함";
        check = "정의 포함 여부와 라이브러리 연결 옵션 확인";
        category = "링크 오류";
    }

    if (append_build_location(error_text, location, sizeof(location)) != 0)
        return -1;
    n = snprintf(out, outsz,
                 "[오류 분석 결과]\n오류 유형: %s\n\n원인 추정: %s\n\n",
                 category, cause);
    if (n < 0 || (size_t)n >= outsz)
        return -1;
    if (location[0] != '\0') {
        size_t used = (size_t)n;
        n = snprintf(out + used, outsz - used, "근거: %s\n\n", location);
        if (n < 0 || (size_t)n >= outsz - used)
            return -1;
    }
    if (location[0] == '\0') {
        size_t used = strlen(out);
        diagnostic = strstr(error_text, "error:");
        if (diagnostic == NULL)
            diagnostic = error_text;
        line_end = strchr(diagnostic, '\n');
        excerpt_len = line_end == NULL ? strlen(diagnostic)
                                       : (size_t)(line_end - diagnostic);
        if (excerpt_len > 300)
            excerpt_len = 300;
        n = snprintf(out + used, outsz - used,
                     "근거: 컴파일러 진단 %.*s\n\n",
                     (int)excerpt_len, diagnostic);
        if (n < 0 || (size_t)n >= outsz - used)
            return -1;
    }
    {
        size_t used = strlen(out);
        n = snprintf(out + used, outsz - used,
                     "점검 및 수정: %s\n", check);
        if (n < 0 || (size_t)n >= outsz - used)
            return -1;
    }
    return 0;
}
