#ifndef MHTOP_PROC_INSPECT_H
#define MHTOP_PROC_INSPECT_H

#include <libproc.h>
#include <sys/param.h>
#include <sys/types.h>

#define MHTOP_MAX_SOCKETS 12

typedef struct {
    pid_t pid;
    char exec_path[PROC_PIDPATHINFO_MAXSIZE];
    char cwd[MAXPATHLEN];
    char cmdline[512];
    char sockets[MHTOP_MAX_SOCKETS][96];
    int socket_count;
    int total_fds;
} ProcDetail;

void proc_inspect_fetch(pid_t pid, ProcDetail *out);

#endif
