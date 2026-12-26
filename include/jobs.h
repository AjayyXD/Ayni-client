#ifndef PR_JOBS_H
#define PR_JOBS_H

#include <stddef.h>
#include <sys/types.h>

#include <sys/types.h>

typedef struct
{
    int act, arg, tries;
} Req;

typedef struct
{
    int active, is_poll;
    pid_t pid;
    int fd;
    char buf[8192];
    size_t len;
    long long start;
    Req req;
} Job;

extern Job job;

void submit(int act, int arg);
void conn_lost(const char *why);
void job_service(void);
void schedule(void);
int scr_is_busy(void);

#endif
