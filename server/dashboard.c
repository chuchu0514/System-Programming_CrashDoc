#include <ncurses.h>
#include <pthread.h>
#include <unistd.h>
#include "dashboard.h"
#include "stats.h"
#include <signal.h>
#include <stdatomic.h>
#include <time.h>

static pthread_t  g_tid;
static int        g_started;
static atomic_int g_quit;

static int g_port;
static int g_use_llm;

static const char *sig_name(int signo)
{
    switch (signo) {
    case -1:      return "TIMEOUT";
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
    mvprintw(5, 0, "requests: run %ld  build %ld  history %ld  show %ld",
             s->req_count[0], s->req_count[1], s->req_count[2], s->req_count[3]);

    int row = 7;
    mvprintw(row++, 0, "crashes by signal");
    for (int i = 0; i < STATS_MAX_SIG; i++) {
        if (s->sig_count[i] == 0)
            continue;
        mvprintw(row++, 2, "%-9s (%2d) : %ld", sig_name(i), i, s->sig_count[i]);
    }
    if (row == 8)
        mvprintw(row++, 2, "(none yet)");

    row++;
    mvprintw(row++, 0, "recent crashes");
    for (int k = 0; k < s->recent_count; k++) {
        int idx = (s->recent_next - 1 - k + STATS_RECENT) % STATS_RECENT;
        const recent_crash *r = &s->recent[idx];
        struct tm tm;
        char hms[16];

        localtime_r(&r->when, &tm);
        strftime(hms, sizeof(hms), "%H:%M:%S", &tm);
        mvprintw(row++, 2, "%s  %-15s  %-20.20s  %s",
                 hms, r->ip, r->cmd, sig_name(r->signo));
    }
    if (s->recent_count == 0)
        mvprintw(row, 2, "(none yet)");
    refresh();
}

static void *dashboard_thread(void *arg)
{
    server_stats s;

    (void)arg;
    initscr();
    curs_set(0);
    while (!atomic_load(&g_quit)) {
        stats_snapshot(&s);
        draw(&s);
        sleep(1);
    }
    endwin();
    return NULL;
}

int dashboard_start(int port, int use_llm)
{
    g_port = port;
    g_use_llm = use_llm;
    if (pthread_create(&g_tid, NULL, dashboard_thread, NULL) != 0)
        return -1;
    g_started = 1;
    return 0;
}

void dashboard_stop(void)
{
    if (!g_started)
        return;
    atomic_store(&g_quit, 1);
    pthread_join(g_tid, NULL);
    g_started = 0;
}