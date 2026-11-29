#include <ncurses.h>
#include <pthread.h>
#include <unistd.h>
#include "dashboard.h"
#include "stats.h"
#include <signal.h>

static int g_port;
static int g_use_llm;

static const char *sig_name(int signo)
{
    switch (signo) {
    case 0:       return "no-signal";
    case SIGINT:  return "SIGINT";
    case SIGABRT: return "SIGABRT";
    case SIGFPE:  return "SIGFPE";
    case SIGKILL: return "SIGKILL";
    case SIGSEGV: return "SIGSEGV";
    case SIGBUS:  return "SIGBUS";
    case SIGPIPE: return "SIGPIPE";
    case SIGTERM: return "SIGTERM";
    default:      return "SIG?";
    }
}

static void draw(const server_stats *s)
{
    erase();
    mvprintw(0, 0, "CrashDoc server  port=%d  llm=%s",
             g_port, g_use_llm ? "on" : "off");
    mvprintw(2, 0, "total   : %ld", s->total);
    mvprintw(3, 0, "active  : %ld", s->active);
    mvprintw(4, 0, "errors  : %ld", s->errors);
    
    int row = 6;
    mvprintw(row++, 0, "crashes by signal");
    for (int i = 0; i < STATS_MAX_SIG; i++) {
        if (s->sig_count[i] == 0)
            continue;
        mvprintw(row++, 2, "%-9s (%2d) : %ld", sig_name(i), i, s->sig_count[i]);
    }
    if (row == 7)
        mvprintw(row, 2, "(none yet)");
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