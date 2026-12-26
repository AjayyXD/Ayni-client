#ifndef PR_SSH_H
#define PR_SSH_H

#include <stddef.h>
#include <sys/types.h>

#include <sys/types.h>
#define MAX_ARGS 48

typedef struct
{
    char *argv[MAX_ARGS];
    char port[16], target[256], opt_ctl[640], opt_to[48];
} SshArgs;

int have_cmd(const char *name);
void init_ctl_path(void);
void build_ssh_argv(SshArgs *a, const char *host, const char *remote_cmd, int connect_timeout);
int run_ssh(const char *host, const char *remote_cmd, char *out, size_t outn, int connect_timeout);
int spawn_ssh(const char *host, const char *remote_cmd, pid_t *pidp, int *fdp);
int setup_key(void);

#endif
