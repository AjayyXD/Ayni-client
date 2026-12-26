#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "state.h"
#include "config.h"
#include "ssh.h"

static char ctl_path[512];

int have_cmd(const char *name)
{
    char c[256];
    snprintf(c, sizeof c, "command -v %s >/dev/null 2>&1", name);
    return system(c) == 0;
}

void init_ctl_path(void)
{
    const char *h = getenv("HOME");
    char d[512];
    snprintf(d, sizeof d, "%s/.ssh", h ? h : ".");
    mkdir(d, 0700);
    /* %C is expanded by ssh into a short hash, keeps the socket path short enough */
    snprintf(ctl_path, sizeof ctl_path, "%s/pr-%%C", d);
}

void build_ssh_argv(SshArgs *a, const char *host, const char *remote_cmd, int connect_timeout)
{
    int n = 0;
    snprintf(a->port, sizeof a->port, "%d", cfg.port);
    snprintf(a->target, sizeof a->target, "%s@%s", cfg.user, host);
    snprintf(a->opt_ctl, sizeof a->opt_ctl, "ControlPath=%s", ctl_path);
    snprintf(a->opt_to, sizeof a->opt_to, "ConnectTimeout=%d", connect_timeout);

    if (cfg.password[0])
    {
        a->argv[n++] = "sshpass";
        a->argv[n++] = "-e";
    }
    a->argv[n++] = "ssh";
    if (ssh_force_tty)
        a->argv[n++] = "-t";
    a->argv[n++] = "-p";
    a->argv[n++] = a->port;
    a->argv[n++] = "-o";
    a->argv[n++] = "ControlMaster=auto"; /* reuse one connection: instant button presses */
    a->argv[n++] = "-o";
    a->argv[n++] = a->opt_ctl;
    a->argv[n++] = "-o";
    a->argv[n++] = "ControlPersist=30m";
    a->argv[n++] = "-o";
    a->argv[n++] = a->opt_to;
    a->argv[n++] = "-o";
    a->argv[n++] = "ServerAliveInterval=15";
    a->argv[n++] = "-o";
    a->argv[n++] = "ServerAliveCountMax=3";
    /* pin the laptop's host key under a fixed alias so it is recognised whatever its IP is */
    a->argv[n++] = "-o";
    a->argv[n++] = "HostKeyAlias=phone-remote-laptop";
    a->argv[n++] = "-o";
    a->argv[n++] = strict_hostkey ? "StrictHostKeyChecking=yes" : "StrictHostKeyChecking=accept-new";
    if (!cfg.password[0])
    {
        a->argv[n++] = "-o";
        a->argv[n++] = "BatchMode=yes";
    }
    if (cfg.key[0])
    {
        a->argv[n++] = "-i";
        a->argv[n++] = cfg.key;
    }
    a->argv[n++] = a->target;
    if (remote_cmd)
        a->argv[n++] = (char *)remote_cmd;
    a->argv[n] = NULL;
}

/* Blocking: runs ssh (through sshpass if a password is set) against `host`, output captured into out.
 * Returns the exit status of ssh (255 = connection problem), -1 on local failure. Used for connecting. */
int run_ssh(const char *host, const char *remote_cmd, char *out, size_t outn, int connect_timeout)
{
    SshArgs a;
    build_ssh_argv(&a, host, remote_cmd, connect_timeout);

    int pfd[2] = {-1, -1};
    if (out && pipe(pfd) < 0)
        return -1;
    pid_t pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0)
    {
        if (cfg.password[0])
            setenv("SSHPASS", cfg.password, 1);
        if (out)
        {
            dup2(pfd[1], 1);
            dup2(pfd[1], 2);
            close(pfd[0]);
            close(pfd[1]);
            int dn = open("/dev/null", O_RDONLY);
            if (dn >= 0)
                dup2(dn, 0);
        }
        execvp(a.argv[0], a.argv);
        _exit(127);
    }
    if (out)
    {
        close(pfd[1]);
        size_t got = 0;
        ssize_t r;
        char tmp[256];
        while ((r = read(pfd[0], tmp, sizeof tmp)) > 0)
        {
            if (got + 1 < outn)
            {
                size_t c = (size_t)r < outn - 1 - got ? (size_t)r : outn - 1 - got;
                memcpy(out + got, tmp, c);
                got += c;
            }
        }
        out[got] = 0;
        close(pfd[0]);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* Non-blocking: starts ssh and hands back its pid and a pipe to read the output from.
 * The UI polls the pipe, so the screen never freezes while the laptop thinks. */
int spawn_ssh(const char *host, const char *remote_cmd, pid_t *pidp, int *fdp)
{
    SshArgs a;
    build_ssh_argv(&a, host, remote_cmd, 4);
    int pfd[2];
    if (pipe(pfd) < 0)
        return -1;
    pid_t pid = fork();
    if (pid < 0)
    {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }
    if (pid == 0)
    {
        if (cfg.password[0])
            setenv("SSHPASS", cfg.password, 1);
        dup2(pfd[1], 1);
        dup2(pfd[1], 2);
        close(pfd[0]);
        close(pfd[1]);
        int dn = open("/dev/null", O_RDONLY);
        if (dn >= 0)
            dup2(dn, 0);
        execvp(a.argv[0], a.argv);
        _exit(127);
    }
    close(pfd[1]);
    fcntl(pfd[0], F_SETFL, O_NONBLOCK);
    fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
    *pidp = pid;
    *fdp = pfd[0];
    return 0;
}

int setup_key(void)
{
    char key[512];
    const char *h = getenv("HOME");
    if (cfg.key[0])
        snprintf(key, sizeof key, "%s", cfg.key);
    else
        snprintf(key, sizeof key, "%s/.ssh/id_ed25519", h ? h : ".");
    if (key[0] == '~')
    {
        char t[512];
        snprintf(t, sizeof t, "%s%s", h ? h : "", key + 1);
        snprintf(key, sizeof key, "%s", t);
    }

    char cmd[1024];
    if (access(key, R_OK) != 0)
    {
        printf("Generating key %s ...\n", key);
        snprintf(cmd, sizeof cmd, "ssh-keygen -t ed25519 -N '' -f '%s'", key);
        if (system(cmd) != 0)
            return -1;
    }
    char host[128], hosts[256], *save = NULL;
    snprintf(hosts, sizeof hosts, "%s", cfg.hosts);
    char *first = strtok_r(hosts, ", ", &save);
    snprintf(host, sizeof host, "%s", first ? first : "");
    if (!first || !strcmp(first, "auto"))
        ask("laptop's current IP (one-time, for the key install)", host, sizeof host, "");

    printf("Installing key on %s@%s ...\n", cfg.user, host);
    if (cfg.password[0])
    {
        setenv("SSHPASS", cfg.password, 1);
        snprintf(cmd, sizeof cmd, "sshpass -e ssh-copy-id -p %d -o HostKeyAlias=phone-remote-laptop -o StrictHostKeyChecking=accept-new -i '%s.pub' %s@%s",
                 cfg.port, key, cfg.user, host);
    }
    else
    {
        snprintf(cmd, sizeof cmd, "ssh-copy-id -p %d -o HostKeyAlias=phone-remote-laptop -o StrictHostKeyChecking=accept-new -i '%s.pub' %s@%s",
                 cfg.port, key, cfg.user, host);
    }
    if (system(cmd) != 0)
    {
        fprintf(stderr, "ssh-copy-id failed.\n");
        return -1;
    }

    snprintf(cfg.key, sizeof cfg.key, "%s", key);
    cfg.password[0] = 0; /* from now on: key auth only, no password stored */
    save_config();
    printf("Done. Password removed from config; key auth will be used.\n");
    return 0;
}
