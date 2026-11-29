#include <ncurses.h>
#include <pthread.h>
#include <unistd.h>
#include "dashboard.h"
#include "stats.h"

static int g_port;
static int g_use_llm;

static void draw(const server_stats *s)
{
    erase();
    mvprintw(0, 0, "CrashDoc server  port=%d  llm=%s",
             g_port, g_use_llm ? "on" : "off");
    mvprintw(2, 0, "total   : %ld", s->total);
    mvprintw(3, 0, "active  : %ld", s->active);
    mvprintw(4, 0, "errors  : %ld", s->errors);
    refresh();
}

static void *dashboard_thread(void *arg)
{
    server_stats s;

    (void)arg;
    initscr();
    curs_set(0);
    for (;;) {
        stats_snapshot(&s);
        draw(&s);
        sleep(1);
    }
    return NULL;
}

int dashboard_start(int port, int use_llm)
{
    pthread_t tid;

    g_port = port;
    g_use_llm = use_llm;
    if (pthread_create(&tid, NULL, dashboard_thread, NULL) != 0)
        return -1;
    pthread_detach(tid);
    return 0;
}