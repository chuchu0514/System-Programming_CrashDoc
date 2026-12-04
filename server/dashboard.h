#ifndef DASHBOARD_H
#define DASHBOARD_H

/* 성공 0, 실패 -1 */
int dashboard_start(int port, int use_llm);

void dashboard_stop(void);
#endif