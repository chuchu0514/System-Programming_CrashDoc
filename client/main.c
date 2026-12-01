#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "build.h"
#include "protocol.h"
#include "run.h"

static int usage(void)
{
    fputs("사용법:\n"
          "  crashdoc run [--timeout 초] [--server 호스트:포트] <프로그램> [인자...]\n"
          "    실행 제한 기본 10초, 0이면 제한 없음\n"
          "  crashdoc build [--server 호스트:포트] gcc [인자...]\n"
          "  crashdoc history [--server 호스트:포트] [-n 개수]\n"
          "  crashdoc show [--server 호스트:포트] <번호>\n", stderr);
    return 1;
}

/* 범위를 벗어난 값은 -1로 구분한다. */
static int nonnegative_number(const char *text)
{
    if (!*text || text[strspn(text, "0123456789")])
        return -1;
    errno = 0;
    long value = strtol(text, NULL, 10);
    return errno == 0 && value <= INT_MAX ? (int)value : -1;
}

int main(int argc, char *argv[])
{
    if (argc < 2)
        return usage();

    const char *command = argv[1];
    int is_run = strcmp(command, "run") == 0;
    int first = 2;
    int timeout_sec = 10;
    const char *endpoint = getenv("CRASHDOC_SERVER");
    if (!endpoint || !*endpoint)
        endpoint = "127.0.0.1:9000";

    /* 실행 파일 앞에서만 run 옵션을 읽고 이후 인자는 그대로 넘긴다. */
    while (first < argc) {
        if (strcmp(argv[first], "--server") == 0) {
            if (first + 1 >= argc)
                return usage();
            endpoint = argv[first + 1];
        } else if (is_run && strcmp(argv[first], "--timeout") == 0) {
            if (first + 1 >= argc)
                return usage();
            timeout_sec = nonnegative_number(argv[first + 1]);
            if (timeout_sec < 0)
                return usage();
        } else {
            if (is_run && strcmp(argv[first], "--") == 0)
                ++first;
            break;
        }
        first += 2;
        if (!is_run)
            break;
    }

    struct server_address address;
    if (parse_server_address(endpoint, &address) < 0) {
        fprintf(stderr, "서버 주소는 호스트:포트 형식이어야 합니다.\n");
        return 1;
    }

    int count = argc - first;
    char **args = argv + first;
    if (is_run)
        return count > 0 ? run_program(args, &address, timeout_sec) : usage();
    if (strcmp(command, "build") == 0)
        return count > 0 && strcmp(args[0], "gcc") == 0
               ? build_program(args, &address) : usage();

    char body[32];
    uint8_t type;
    int length;
    if (strcmp(command, "history") == 0) {
        int limit = 10;
        if (count != 0) {
            if (count != 2 || strcmp(args[0], "-n") != 0)
                return usage();
            limit = nonnegative_number(args[1]);
            if (limit <= 0)
                return usage();
        }
        type = MSG_HISTORY;
        length = snprintf(body, sizeof(body), "n=%d", limit);
    } else if (strcmp(command, "show") == 0) {
        int id = count == 1 ? nonnegative_number(args[0]) : 0;
        if (id <= 0)
            return usage();
        type = MSG_SHOW;
        length = snprintf(body, sizeof(body), "id=%d", id);
    } else {
        return usage();
    }
    return request_server(&address, type, body, (uint32_t)length) == 0 ? 0 : 1;
}
