#ifndef STATS_H
#define STATS_H
#include <time.h>

#define STATS_MAX_SIG 65            

#define STATS_REQ_TYPES 4           /* ANALYZE, BUILD, HISTORY, SHOW */
#define STATS_RECENT  5             

typedef struct {
    time_t when;                    /* 기록한 시각 */
    int    signo;                   /* 시그널 번호 없으면 0 */
    char   ip[16];                  /* 클라이언트 IP */
    char   cmd[64];                 /* 실행한 명령 */
} recent_crash;

typedef struct {
    long total;                     /* 처리 끝난 요청 수 */
    long active;                    /* 지금 처리 중인 요청 수 */
    long errors;                    /* ERROR로 답한 수 */
    long sig_count[STATS_MAX_SIG];  /* 시그널별 크래시 수 */
    long req_count[STATS_REQ_TYPES]; /* 요청 종류별 수 (run, build, history, show) */
    recent_crash recent[STATS_RECENT]; /* 최근 크래시 원형 버퍼 */
    int  recent_next;               /* 다음에 쓸 칸 번호 */
    int  recent_count;              /* 채워진 칸 수 (최대 STATS_RECENT) */
} server_stats;

void stats_begin(void);                    /* 요청 처리 시작 */
void stats_end(int ok);                    /* 요청 처리 끝. 1 성공, 0 실패 */
void stats_request(int type);              /* 요청 종류 하나 기록 (MSG_ANALYZE..MSG_SHOW) */
void stats_crash(int signo, const char *cmd, const char *ip); /* ANALYZE 크래시 하나 기록 */
void stats_snapshot(server_stats *out);    /* 지금 통계를 out에 통째로 복사 (대시보드용) */

#endif