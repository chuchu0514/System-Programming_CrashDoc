#include <pthread.h>
#include "stats.h"
#include <stdio.h>

static server_stats g_stats;                             
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

void stats_begin(void)
{
    pthread_mutex_lock(&g_lock);
    g_stats.active++;
    pthread_mutex_unlock(&g_lock);
}

void stats_end(int ok)
{
    pthread_mutex_lock(&g_lock);
    g_stats.active--;
    g_stats.total++;
    if (!ok)
        g_stats.errors++;
    pthread_mutex_unlock(&g_lock);
}

void stats_request(int type)
{
    pthread_mutex_lock(&g_lock);
    if (type >= 1 && type <= STATS_REQ_TYPES)
        g_stats.req_count[type - 1]++;
    pthread_mutex_unlock(&g_lock);
}

void stats_crash(int signo, const char *cmd, const char *ip)
{
    recent_crash *r;

    pthread_mutex_lock(&g_lock);
    if (signo >= 0 && signo < STATS_MAX_SIG)
        g_stats.sig_count[signo]++;

    r = &g_stats.recent[g_stats.recent_next];
    r->when = time(NULL);
    r->signo = signo;
    snprintf(r->ip, sizeof(r->ip), "%s", ip);
    snprintf(r->cmd, sizeof(r->cmd), "%s", cmd);

    g_stats.recent_next = (g_stats.recent_next + 1) % STATS_RECENT;
    if (g_stats.recent_count < STATS_RECENT)
        g_stats.recent_count++;
    pthread_mutex_unlock(&g_lock);
}

void stats_snapshot(server_stats *out)
{
    pthread_mutex_lock(&g_lock);
    *out = g_stats;                           
    pthread_mutex_unlock(&g_lock);
}