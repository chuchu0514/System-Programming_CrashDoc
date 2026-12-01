#ifndef CRASHDOC_RUN_H
#define CRASHDOC_RUN_H

#include "server.h"

int run_program(char *const argv[], const struct server_address *server,
                int timeout_sec);

#endif
