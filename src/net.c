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
#include "net.h"
#include "ssh.h"
#include "ui.h"

static void remember_host(void)
{
    if (strcmp(cfg.last_host, active_host))
    {
        snprintf(cfg.last_host, sizeof cfg.last_host, "%s", active_host);
        save_config();
    }
}

/* Which /24 networks is the phone on? (or the one set in the config) */
static int collect_bases(char bases[][32], char own[][32], int max)
{
    int nb = 0;
    if (cfg.subnet[0])
    {
        snprintf(bases[0], 32, "%s", cfg.subnet);
        own[0][0] = 0;
        return 1;
    }
    struct ifaddrs *ifa, *p;
    if (getifaddrs(&ifa) != 0)
        return 0;
    for (p = ifa; p && nb < max; p = p->ifa_next)
    {
        if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET)
            continue;
        if ((p->ifa_flags & IFF_LOOPBACK) || !(p->ifa_flags & IFF_UP))
            continue;
        char ip[32];
        inet_ntop(AF_INET, &((struct sockaddr_in *)p->ifa_addr)->sin_addr, ip, sizeof ip);
        if (!strncmp(ip, "100.", 4) || !strncmp(ip, "169.254.", 8))
            continue; /* tailscale / link-local */
        char *last = strrchr(ip, '.');
        if (!last)
            continue;
        snprintf(own[nb], 32, "%s", ip);
        *last = 0;
        snprintf(bases[nb], 32, "%s", ip);
        nb++;
    }
    freeifaddrs(ifa);
    return nb;
}

/* Parallel non-blocking TCP connect to base.1 .. base.254 on cfg.port. Returns number of open hosts. */
static int scan_open(const char *base, const char *skip, char found[][32], int max)
{
    int fds[255], n = 0, nf = 0;
    char ips[255][32];
    struct pollfd pfds[255];

    for (int i = 1; i <= 254; i++)
    {
        char ip[32];
        snprintf(ip, sizeof ip, "%s.%d", base, i);
        if (skip && !strcmp(ip, skip))
            continue;
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0)
            break;
        fcntl(fd, F_SETFL, O_NONBLOCK);
        struct sockaddr_in a;
        memset(&a, 0, sizeof a);
        a.sin_family = AF_INET;
        a.sin_port = htons(cfg.port);
        if (inet_pton(AF_INET, ip, &a.sin_addr) != 1)
        {
            close(fd);
            continue;
        }
        if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0 && errno != EINPROGRESS)
        {
            close(fd);
            continue;
        }
        fds[n] = fd;
        snprintf(ips[n], 32, "%s", ip);
        pfds[n].fd = fd;
        pfds[n].events = POLLOUT;
        pfds[n].revents = 0;
        n++;
    }

    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int pending = n;
    while (pending > 0)
    {
        clock_gettime(CLOCK_MONOTONIC, &t);
        long el = (t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000;
        if (el >= 1500)
            break;
        int r = poll(pfds, (nfds_t)n, (int)(1500 - el));
        if (r <= 0)
            break;
        for (int i = 0; i < n; i++)
        {
            if (pfds[i].fd < 0 || !pfds[i].revents)
                continue;
            int err = 0;
            socklen_t l = sizeof err;
            getsockopt(fds[i], SOL_SOCKET, SO_ERROR, &err, &l);
            if (!err && nf < max)
                snprintf(found[nf++], 32, "%s", ips[i]);
            pfds[i].fd = -1; /* poll() ignores negative fds */
            pending--;
        }
    }
    for (int i = 0; i < n; i++)
        close(fds[i]);
    return nf;
}

/* Find the laptop: scan for the open ssh port, then confirm with a real login that only succeeds
 * if the machine presents the laptop's pinned host key (so your password is never sent to strangers). */
static int scan_network(void)
{
    char bases[4][32], own[4][32], out[200];
    int nb = collect_bases(bases, own, 4);
    if (nb == 0)
    {
        snprintf(status_msg, sizeof status_msg, "auto-detect: can't read network info - set subnet=192.168.x in the config");
        return 0;
    }
    for (int b = 0; b < nb; b++)
    {
        snprintf(status_msg, sizeof status_msg, "scanning %s.0/24 for port %d ...", bases[b], cfg.port);
        draw();
        char found[32][32];
        int nf = scan_open(bases[b], own[b][0] ? own[b] : NULL, found, 32);
        strict_hostkey = 1;
        for (int i = 0; i < nf; i++)
        {
            snprintf(status_msg, sizeof status_msg, "checking %s ...", found[i]);
            draw();
            if (run_ssh(found[i], "true", out, sizeof out, 3) == 0)
            {
                strict_hostkey = 0;
                snprintf(active_host, sizeof active_host, "%s", found[i]);
                remember_host();
                return 1;
            }
        }
        strict_hostkey = 0;
    }
    snprintf(status_msg, sizeof status_msg,
             "auto-detect: laptop not found (sshd on port %d? key pinned by a first login/setup?)", cfg.port);
    return 0;
}

/* Try each configured host until one answers. Starts the persistent master connection. */
int ensure_connected(void)
{
    char hosts[256], *save = NULL, out[200];
    int want_scan = 0;
    snprintf(hosts, sizeof hosts, "%s", cfg.hosts);

    /* try the last working host first */
    if (active_host[0] && run_ssh(active_host, "true", out, sizeof out, 3) == 0)
        return 1;

    /* then the IP that worked last time (handy when the laptop's DHCP address rarely changes) */
    if (cfg.last_host[0] && strcmp(cfg.last_host, active_host) &&
        run_ssh(cfg.last_host, "true", out, sizeof out, 3) == 0)
    {
        snprintf(active_host, sizeof active_host, "%s", cfg.last_host);
        return 1;
    }

    for (char *h = strtok_r(hosts, ", ", &save); h; h = strtok_r(NULL, ", ", &save))
    {
        if (!strcmp(h, "auto"))
        {
            want_scan = 1;
            continue;
        }
        snprintf(status_msg, sizeof status_msg, "connecting to %s ...", h);
        dirty = 1;
        int rc = run_ssh(h, "true", out, sizeof out, 4);
        if (rc == 0)
        {
            snprintf(active_host, sizeof active_host, "%s", h);
            remember_host();
            return 1;
        }
        if (rc == 127)
        {
            snprintf(status_msg, sizeof status_msg, "ssh%s not found - install openssh%s",
                     cfg.password[0] ? "/sshpass" : "", cfg.password[0] ? " and sshpass" : "");
            return 0;
        }
    }
    if (want_scan && scan_network())
        return 1;
    return 0;
}
