/*
 * phone-remote.c  -  a pocket remote for the music on your Linux laptop
 *
 * Runs on the phone (Termux, inside tmux if you like), talks to the laptop over SSH and drives
 * `musicctl` (the music_control module) there. One JSON object comes back per call, which is what
 * the UI is built from.
 *
 *   Build:   gcc -O2 -Wall -o phone-remote phone-remote.c
 *   Run:     ./phone-remote            first run asks for the connection details and saves them
 *            ./phone-remote demo       try the interface without a laptop (fake player)
 *            ./phone-remote setup      install your SSH key on the laptop, then drop the password
 *            ./phone-remote reconfig   re-enter the connection details
 *
 *   Needs on the laptop: musicctl in PATH (or set musicctl=/full/path in the config).
 *   Needs on the phone:  ssh (openssh); sshpass only if you keep a password in the config.
 *
 *   Opens on a menu (clock + laptop info). From there:
 *     Music   the remote: tap anything, or  space play/pause · n next · b prev · <- -> seek · up/down volume
 *             m mute · s shuffle · r repeat · x stop · o choose player · f refresh · ? help · Esc menu · q quit
 *     Screen  share the laptop's screen with the phone (screenctl + wayvnc over the tailnet): Mirror it or
 *             Extend it with a virtual second screen; the VNC viewer (AVNC) opens by itself.
 *     Shell   a full terminal on the laptop (ssh -t): vim, htop, yay, ping ... all work. `exit` returns here.
 *   Menu keys: up/down choose · enter open · m music · s shell · q quit
 *
 *   SSH side: host=auto scans the Wi-Fi /24 for the laptop; a fixed port and a tailnet IP/MagicDNS
 *   name work too (see the notes in the reply that came with this file).
 */
#define _GNU_SOURCE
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

#define MAX_ARGS 48

typedef struct
{
    char hosts[256]; /* one or more, comma separated: "192.168.1.20,100.64.0.5" (LAN, tailscale...) */
    int port;
    char user[64];
    char password[128];  /* empty => key auth */
    char key[256];       /* optional identity file */
    char subnet[32];     /* optional, e.g. "192.168.1" - only if auto-detect can't read your network */
    char last_host[128]; /* cached: last IP that worked (auto-updated) */
    char musicctl[128];  /* path of musicctl on the laptop (default: "musicctl" from PATH) */
    char screenctl[128]; /* path of screenctl on the laptop (default: "screenctl" from PATH) */
} Config;

static Config cfg;
static char active_host[128] = "";
static char ctl_path[512];
static char status_msg[256] = "starting...";
static struct termios orig_tio;
static int raw_on = 0;
static volatile sig_atomic_t dirty = 1;
static int strict_hostkey = 0; /* 1 => only accept an already-pinned host key (used while scanning) */

/* ---------------------------- config ----------------------------- */

static void config_path(char *out, size_t n)
{
    const char *h = getenv("HOME");
    snprintf(out, n, "%s/.config/phone-remote.conf", h ? h : ".");
}

static void trim(char *s)
{
    size_t l = strlen(s);
    while (l && (s[l - 1] == '\n' || s[l - 1] == '\r' || s[l - 1] == ' '))
        s[--l] = 0;
}

static int load_config(void)
{
    char p[512], line[512];
    config_path(p, sizeof p);
    FILE *f = fopen(p, "r");
    if (!f)
        return 0;
    memset(&cfg, 0, sizeof cfg);
    cfg.port = 22;
    while (fgets(line, sizeof line, f))
    {
        trim(line);
        char *eq = strchr(line, '=');
        if (line[0] == '#' || !eq)
            continue;
        *eq = 0;
        const char *k = line, *v = eq + 1;
        if (!strcmp(k, "host"))
            snprintf(cfg.hosts, sizeof cfg.hosts, "%s", v);
        else if (!strcmp(k, "port"))
            cfg.port = atoi(v) > 0 ? atoi(v) : 22;
        else if (!strcmp(k, "user"))
            snprintf(cfg.user, sizeof cfg.user, "%s", v);
        else if (!strcmp(k, "password"))
            snprintf(cfg.password, sizeof cfg.password, "%s", v);
        else if (!strcmp(k, "key"))
            snprintf(cfg.key, sizeof cfg.key, "%s", v);
        else if (!strcmp(k, "subnet"))
            snprintf(cfg.subnet, sizeof cfg.subnet, "%s", v);
        else if (!strcmp(k, "last_host"))
            snprintf(cfg.last_host, sizeof cfg.last_host, "%s", v);
        else if (!strcmp(k, "musicctl"))
            snprintf(cfg.musicctl, sizeof cfg.musicctl, "%s", v);
        else if (!strcmp(k, "screenctl"))
            snprintf(cfg.screenctl, sizeof cfg.screenctl, "%s", v);
    }
    fclose(f);
    return cfg.hosts[0] && cfg.user[0];
}

static int save_config(void)
{
    char p[512], dir[512];
    const char *h = getenv("HOME");
    snprintf(dir, sizeof dir, "%s/.config", h ? h : ".");
    mkdir(dir, 0700);
    config_path(p, sizeof p);
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0600); /* password lives here: owner-only */
    if (fd < 0)
        return -1;
    FILE *f = fdopen(fd, "w");
    fprintf(f, "# phone-remote config\nhost=%s\nport=%d\nuser=%s\npassword=%s\nkey=%s\nsubnet=%s\nlast_host=%s\nmusicctl=%s\nscreenctl=%s\n",
            cfg.hosts, cfg.port, cfg.user, cfg.password, cfg.key, cfg.subnet, cfg.last_host, cfg.musicctl,
            cfg.screenctl);
    fclose(f);
    chmod(p, 0600);
    return 0;
}

static void ask(const char *label, char *out, size_t n, const char *def)
{
    char buf[256];
    if (def && *def)
        printf("%s [%s]: ", label, def);
    else
        printf("%s: ", label);
    fflush(stdout);
    if (!fgets(buf, sizeof buf, stdin))
        buf[0] = 0;
    trim(buf);
    snprintf(out, n, "%s", buf[0] ? buf : (def ? def : ""));
}

static void ask_password(char *out, size_t n)
{
    struct termios t, o;
    printf("password (leave empty to use an SSH key): ");
    fflush(stdout);
    tcgetattr(0, &o);
    t = o;
    t.c_lflag &= ~ECHO;
    tcsetattr(0, TCSANOW, &t);
    char buf[256];
    if (!fgets(buf, sizeof buf, stdin))
        buf[0] = 0;
    tcsetattr(0, TCSANOW, &o);
    printf("\n");
    trim(buf);
    snprintf(out, n, "%s", buf);
}

static void interactive_config(void)
{
    char port[16], def_port[16];
    Config old = cfg;
    snprintf(def_port, sizeof def_port, "%d", old.port ? old.port : 22);
    printf("== phone-remote setup ==\n");
    printf("Tip: give several IPs separated by commas (LAN first, then Tailscale/other);\n"
           "     they are tried in order.\n\n");
    printf("Type 'auto' as the host to find the laptop on the local network automatically\n"
           "(e.g. \"auto\" or \"192.168.1.20,auto\").\n\n");
    ask("laptop IP / hostname / auto", cfg.hosts, sizeof cfg.hosts, old.hosts[0] ? old.hosts : "auto");
    ask("ssh port (fixed, same on the laptop's sshd)", port, sizeof port, def_port);
    cfg.port = atoi(port) > 0 ? atoi(port) : 22;
    ask("laptop username", cfg.user, sizeof cfg.user, old.user);
    ask_password(cfg.password, sizeof cfg.password);
    ask("identity file (optional, e.g. ~/.ssh/id_ed25519)", cfg.key, sizeof cfg.key, old.key);
    ask("subnet to scan for host=auto, e.g. 192.168.1 (empty = detect)", cfg.subnet, sizeof cfg.subnet, old.subnet);
    ask("musicctl on the laptop (name or full path)", cfg.musicctl, sizeof cfg.musicctl, old.musicctl[0] ? old.musicctl : "musicctl");
    if (save_config() == 0)
        printf("\nSaved (chmod 600).\n");
    else
        perror("save_config");
}

/* ------------------------------ ssh ------------------------------ */

static int have_cmd(const char *name)
{
    char c[256];
    snprintf(c, sizeof c, "command -v %s >/dev/null 2>&1", name);
    return system(c) == 0;
}

static void init_ctl_path(void)
{
    const char *h = getenv("HOME");
    char d[512];
    snprintf(d, sizeof d, "%s/.ssh", h ? h : ".");
    mkdir(d, 0700);
    /* %C is expanded by ssh into a short hash, keeps the socket path short enough */
    snprintf(ctl_path, sizeof ctl_path, "%s/pr-%%C", d);
}

static int ssh_force_tty = 0; /* 1 => ssh -t (used for the full terminal) */

typedef struct
{
    char *argv[MAX_ARGS];
    char port[16], target[256], opt_ctl[640], opt_to[48];
} SshArgs;

static void build_ssh_argv(SshArgs *a, const char *host, const char *remote_cmd, int connect_timeout)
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
static int run_ssh(const char *host, const char *remote_cmd, char *out, size_t outn, int connect_timeout)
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
static int spawn_ssh(const char *host, const char *remote_cmd, pid_t *pidp, int *fdp)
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

static void draw(void);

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
static int ensure_connected(void)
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

/* =====================================================================
 *  Feature layer: musicctl client, state, renderer, input
 * ===================================================================== */

/* ---- tweakables ---- */
#define SEEK_STEP 10        /* seconds moved by the  -10s / +10s  buttons                        */
#define SEEK_ABSOLUTE 1     /* 1: seek with `musicctl position N` (sidesteps the known `seek`   */
                            /*    offset bug). 0: use `musicctl seek +N`.                        */
#define VOL_STEP 5          /* percent per tap on - / + and per wheel notch                      */
#define POLL_MS 1000        /* how often the laptop is asked what is playing                     */
#define JOB_TIMEOUT_MS 6000 /* a command that takes longer than this is treated as a lost link   */

/* ---- palette (xterm-256) ---- */
#define C_ACCENT 141
#define C_ACCENT2 183
#define C_OK 114
#define C_WARN 221
#define C_ERR 203
#define C_DIM 244
#define C_FAINT 240
#define C_FG 252
#define C_BRIGHT 255
#define C_BTN 236
#define C_BTN_HI 238
#define C_OFF_BG 235

enum
{
    A_NONE,
    A_TOGGLE,
    A_NEXT,
    A_PREV,
    A_STOP,
    A_SEEK_REL,
    A_SEEK_TO,
    A_VOL_DELTA,
    A_VOL_SET,
    A_SHUFFLE,
    A_LOOP,
    A_PICKER,
    A_PICK,
    A_CLOSE,
    A_HELP,
    A_QUIT,
    A_MUTE,
    A_VOL_BAR,
    A_SEEK_BAR,
    A_REFRESH,
    A_MENU_MUSIC,
    A_MENU_SHELL,
    A_BACK,
    A_MENU_SCREEN,
    A_SCR_MIRROR,
    A_SCR_EXTEND,
    A_SCR_STOP,
    A_SCR_OPEN,
    A_SCR_SIZE,
    A_SCR_POS,
    A_SCR_FPS,
    A_SCR_CURSOR,
    A_SCR_OUT
};

typedef struct
{
    char name[72];
    char status[16];
} PInfo;

static struct
{
    int have_now;
    char status[16], player[72], artist[160], title[200], album[160];
    double pos, length; /* position at pos_t; length 0 = unknown */
    long long pos_t;
    int volume; /* percent, -1 unknown */
    PInfo pl[16];
    int npl, pl_known;
    char selected[72];
    int shuffle, loop; /* -1 unknown (musicctl can only set these, not read them) */
    int mute_prev;
} S = {.volume = -1, .shuffle = -1, .loop = -1, .mute_prev = 50};

static volatile sig_atomic_t winch = 0;
static int quit_flag = 0, demo = 0, conn = 2; /* conn: 0 offline, 1 online, 2 connecting */
static int musicctl_missing = 0;
static int pk_open = 0, pk_sel = 0, help_open = 0;
enum
{
    SC_MENU = 0,
    SC_MUSIC = 1,
    SC_SCREEN = 2
};
static int screen = SC_MENU; /* which screen is showing */
static int menu_sel = 0;     /* 0 music, 1 screen, 2 shell */
static char pinned[72] = "";
static long long marq_t0 = 0, next_poll = 0, next_reconnect = 0;
static int backoff = 1000, poll_count = 0;
static int flash_act = 0, flash_arg = 0;
static long long flash_until = 0;

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* ---------------------------- toast ---------------------------- */

static char toast[200];
static int toast_lvl = 0; /* 0 ok, 1 warn, 2 error */
static long long toast_until = 0;

static void show_toast(int lvl, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(toast, sizeof toast, fmt, ap);
    va_end(ap);
    toast_lvl = lvl;
    toast_until = now_ms() + (lvl == 2 ? 4500 : 2600);
}

/* ---------------------------- JSON ----------------------------- */
/* musicctl prints one flat JSON object per call, so a tiny reader is enough. */

static const char *jfind(const char *j, const char *key)
{
    char pat[48];
    snprintf(pat, sizeof pat, "\"%s\":", key);
    const char *p = strstr(j, pat);
    if (!p)
        return NULL;
    p += strlen(pat);
    while (*p == ' ')
        p++;
    return p;
}

static int hex4(const char *p, uint32_t *v)
{
    uint32_t r = 0;
    for (int i = 0; i < 4; i++)
    {
        if (!isxdigit((unsigned char)p[i]))
            return 0;
        r = r * 16 + (isdigit((unsigned char)p[i]) ? (uint32_t)(p[i] - '0') : (uint32_t)(tolower((unsigned char)p[i]) - 'a' + 10));
    }
    *v = r;
    return 1;
}

static void put_cp(char *out, size_t *o, size_t n, uint32_t cp)
{
    char b[4];
    int l;
    if (cp < 0x80)
    {
        b[0] = (char)cp;
        l = 1;
    }
    else if (cp < 0x800)
    {
        b[0] = (char)(0xC0 | (cp >> 6));
        b[1] = (char)(0x80 | (cp & 63));
        l = 2;
    }
    else if (cp < 0x10000)
    {
        b[0] = (char)(0xE0 | (cp >> 12));
        b[1] = (char)(0x80 | ((cp >> 6) & 63));
        b[2] = (char)(0x80 | (cp & 63));
        l = 3;
    }
    else
    {
        b[0] = (char)(0xF0 | (cp >> 18));
        b[1] = (char)(0x80 | ((cp >> 12) & 63));
        b[2] = (char)(0x80 | ((cp >> 6) & 63));
        b[3] = (char)(0x80 | (cp & 63));
        l = 4;
    }
    if (*o + (size_t)l < n)
    {
        memcpy(out + *o, b, (size_t)l);
        *o += (size_t)l;
    }
}

static int jstr(const char *j, const char *key, char *out, size_t n)
{
    if (n)
        out[0] = 0;
    const char *p = jfind(j, key);
    if (!p || *p != '"' || !n)
        return 0;
    p++;
    size_t o = 0;
    while (*p && *p != '"')
    {
        if (*p == '\\')
        {
            p++;
            if (!*p)
                break;
            char e = *p++;
            if (e == 'u')
            {
                uint32_t v;
                if (!hex4(p, &v))
                    continue;
                p += 4;
                if (v >= 0xD800 && v < 0xDC00 && p[0] == '\\' && p[1] == 'u')
                {
                    uint32_t lo;
                    if (hex4(p + 2, &lo) && lo >= 0xDC00 && lo < 0xE000)
                    {
                        v = 0x10000 + ((v - 0xD800) << 10) + (lo - 0xDC00);
                        p += 6;
                    }
                }
                if (v < 32)
                    v = ' ';
                put_cp(out, &o, n, v);
            }
            else if (e == 'n' || e == 'r' || e == 't' || e == 'b' || e == 'f')
            {
                put_cp(out, &o, n, ' ');
            }
            else
            {
                put_cp(out, &o, n, (unsigned char)e);
            }
        }
        else
        {
            if (o + 1 < n)
                out[o++] = *p;
            p++;
        }
    }
    out[o] = 0;
    return 1;
}

static int jnum(const char *j, const char *key, double *out)
{
    const char *p = jfind(j, key);
    if (!p)
        return 0;
    char *e;
    double v = strtod(p, &e);
    if (e == p)
        return 0;
    *out = v;
    return 1;
}

static int jok(const char *j)
{
    const char *p = jfind(j, "ok");
    return p && !strncmp(p, "true", 4);
}

static int valid_player(const char *s)
{
    size_t l = strlen(s);
    if (l < 1 || l > 64 || !isalnum((unsigned char)s[0]))
        return 0;
    for (size_t i = 0; i < l; i++)
    {
        unsigned char c = (unsigned char)s[i];
        if (!(isalnum(c) || c == '.' || c == '_' || c == '-'))
            return 0;
    }
    return 1;
}

/* musicctl path ends up in a remote command line: allow only harmless characters */
static void sanitize_cfg(void)
{
    for (const char *p = cfg.musicctl; *p; p++)
    {
        unsigned char c = (unsigned char)*p;
        if (!(isalnum(c) || c == '/' || c == '.' || c == '_' || c == '-' || c == '~'))
        {
            cfg.musicctl[0] = 0;
            break;
        }
    }
    for (const char *p = cfg.screenctl; *p; p++)
    {
        unsigned char c = (unsigned char)*p;
        if (!(isalnum(c) || c == '/' || c == '.' || c == '_' || c == '-' || c == '~'))
        {
            cfg.screenctl[0] = 0;
            break;
        }
    }
}

static void parse_players(const char *line)
{
    S.npl = 0;
    jstr(line, "selected", S.selected, sizeof S.selected);
    const char *p = strstr(line, "\"players\":[");
    if (!p)
        return;
    p += 11;
    while (*p && S.npl < 16)
    {
        while (*p && *p != '{' && *p != ']')
            p++;
        if (*p != '{')
            break;
        const char *e = p;
        int in = 0;
        for (; *e; e++)
        {
            if (in)
            {
                if (*e == '\\' && e[1])
                    e++;
                else if (*e == '"')
                    in = 0;
            }
            else if (*e == '"')
                in = 1;
            else if (*e == '}')
                break;
        }
        if (!*e)
            break;
        char obj[320];
        size_t L = (size_t)(e - p + 1);
        if (L < sizeof obj)
        {
            memcpy(obj, p, L);
            obj[L] = 0;
            PInfo *pi = &S.pl[S.npl];
            jstr(obj, "name", pi->name, sizeof pi->name);
            jstr(obj, "status", pi->status, sizeof pi->status);
            if (valid_player(pi->name))
                S.npl++;
        }
        p = e + 1;
    }
    S.pl_known = 1;
}

/* ------------------------ state helpers ------------------------ */

static double cur_pos(void)
{
    if (!S.have_now)
        return 0;
    double p = S.pos;
    if (!strcmp(S.status, "Playing"))
        p += (double)(now_ms() - S.pos_t) / 1000.0;
    if (S.length > 0 && p > S.length)
        p = S.length;
    return p < 0 ? 0 : p;
}

static void fmt_time(char *o, size_t n, double s)
{
    int t = (int)s;
    if (t < 0)
        t = 0;
    if (t >= 3600)
        snprintf(o, n, "%d:%02d:%02d", t / 3600, (t / 60) % 60, t % 60);
    else
        snprintf(o, n, "%d:%02d", t / 60, t % 60);
}

static const char *mpath(void) { return cfg.musicctl[0] ? cfg.musicctl : "musicctl"; }

static void mbase(char *out, size_t n)
{
    if (pinned[0])
        snprintf(out, n, "%s -p %s", mpath(), pinned);
    else
        snprintf(out, n, "%s", mpath());
}

static void apply_now(const char *line)
{
    if (!jok(line))
    {
        char code[24], msg[120];
        jstr(line, "error", code, sizeof code);
        jstr(line, "message", msg, sizeof msg);
        if (!strcmp(code, "NO_PLAYER"))
        {
            S.have_now = 0;
            S.status[0] = S.player[0] = S.title[0] = S.artist[0] = S.album[0] = 0;
            S.length = 0;
        }
        else if (msg[0])
        {
            show_toast(2, "%s", msg);
        }
        return;
    }
    char title[200];
    jstr(line, "title", title, sizeof title);
    if (strcmp(title, S.title))
        marq_t0 = now_ms();
    snprintf(S.title, sizeof S.title, "%s", title);
    jstr(line, "status", S.status, sizeof S.status);
    jstr(line, "player", S.player, sizeof S.player);
    jstr(line, "artist", S.artist, sizeof S.artist);
    jstr(line, "album", S.album, sizeof S.album);
    double v;
    S.pos = jnum(line, "position", &v) ? v : 0;
    S.pos_t = now_ms();
    S.length = jnum(line, "length", &v) ? v : 0; /* optional field: enables the progress bar */
    S.have_now = 1;
}

static void apply_volume(const char *line)
{
    double v;
    if (jok(line) && jnum(line, "volume", &v))
        S.volume = (int)(v + 0.5);
    else if (!S.have_now)
        S.volume = -1;
}

static void handle_poll_output(const char *out, int rc)
{
    if (rc == 127 || (!strchr(out, '{') && strstr(out, "not found")))
    {
        musicctl_missing = 1;
        S.have_now = 0;
        return;
    }
    musicctl_missing = 0;
    int idx = 0;
    const char *p = out;
    while (*p)
    {
        const char *nl = strchr(p, '\n');
        size_t L = nl ? (size_t)(nl - p) : strlen(p);
        if (L > 0 && *p == '{' && L < 4096)
        {
            char line[4096], cmd[16];
            memcpy(line, p, L);
            line[L] = 0;
            jstr(line, "cmd", cmd, sizeof cmd);
            int kind = !strcmp(cmd, "now") ? 0 : !strcmp(cmd, "volume") ? 1
                                             : !strcmp(cmd, "players")  ? 2
                                                                        : idx;
            if (kind == 0)
                apply_now(line);
            else if (kind == 1)
                apply_volume(line);
            else if (kind == 2 && jok(line))
                parse_players(line);
            idx++;
        }
        p = nl ? nl + 1 : p + L;
    }
}

static void handle_action_output(const char *out, int rc)
{
    if (rc == 127)
    {
        musicctl_missing = 1;
        show_toast(2, "musicctl not found on the laptop (set musicctl= in the config)");
        return;
    }
    const char *p = strchr(out, '{');
    if (!p)
        return;
    char line[1024];
    size_t L = strcspn(p, "\n");
    if (L >= sizeof line)
        L = sizeof line - 1;
    memcpy(line, p, L);
    line[L] = 0;
    if (jok(line))
        return;
    char code[24], msg[160];
    jstr(line, "error", code, sizeof code);
    jstr(line, "message", msg, sizeof msg);
    if (!strcmp(code, "NO_PLAYER"))
        show_toast(1, "no player to control - start one on the laptop");
    else if (!strcmp(code, "TIMEOUT"))
        show_toast(2, "the laptop's player timed out");
    else
        show_toast(2, "%s", msg[0] ? msg : "command failed");
}

/* ------------------------- screen sharing (screenctl) ------------------------- */

typedef struct
{
    char name[64];
    int w, h, focused, headless;
} SOut;
static struct
{
    int have, running, missing, port, fps, nouts;
    char mode[12], output[64], bind[48], url[100], size[24], pos[12], tailnet[48], problem[200];
    SOut outs[8];
} SCR;
static long long next_scr = 0;
static char scr_pending[700] = "";
static int scr_autoopen = 0;

/* what the next start will use (changed by tapping the option chips) */
static const char *const SIZES[] = {"1920x1080", "1600x900", "1280x720", "2400x1080", "1080x1920"};
static const char *const POSITIONS[] = {"right", "left", "above", "below"};
#define NSIZES 5
#define NPOS 4
static int opt_size = 0, opt_pos = 0, opt_fps = 30, opt_cursor = 1, opt_out = 0;

static const char *sctl_path(void) { return cfg.screenctl[0] ? cfg.screenctl : "screenctl"; }

static int jtrue(const char *j, const char *key)
{
    const char *p = jfind(j, key);
    return p && !strncmp(p, "true", 4);
}

static void apply_screen(const char *line)
{
    if (!jok(line))
        return;
    double v;
    SCR.have = 1;
    SCR.missing = 0;
    SCR.running = jtrue(line, "running");
    jstr(line, "mode", SCR.mode, sizeof SCR.mode);
    jstr(line, "output", SCR.output, sizeof SCR.output);
    jstr(line, "bind", SCR.bind, sizeof SCR.bind);
    jstr(line, "url", SCR.url, sizeof SCR.url);
    jstr(line, "size", SCR.size, sizeof SCR.size);
    jstr(line, "pos", SCR.pos, sizeof SCR.pos);
    jstr(line, "tailnet", SCR.tailnet, sizeof SCR.tailnet);
    jstr(line, "problem", SCR.problem, sizeof SCR.problem);
    SCR.port = jnum(line, "port", &v) ? (int)v : 0;
    SCR.fps = jnum(line, "fps", &v) ? (int)v : 0;
    SCR.nouts = 0;
    const char *p = strstr(line, "\"outputs\":[");
    if (!p)
        return;
    p += 11;
    while (*p && SCR.nouts < 8)
    {
        while (*p && *p != '{' && *p != ']')
            p++;
        if (*p != '{')
            break;
        const char *e = p;
        int in = 0;
        for (; *e; e++)
        {
            if (in)
            {
                if (*e == '\\' && e[1])
                    e++;
                else if (*e == '"')
                    in = 0;
            }
            else if (*e == '"')
                in = 1;
            else if (*e == '}')
                break;
        }
        if (!*e)
            break;
        char obj[300];
        size_t L = (size_t)(e - p + 1);
        if (L < sizeof obj)
        {
            memcpy(obj, p, L);
            obj[L] = 0;
            SOut *o = &SCR.outs[SCR.nouts];
            jstr(obj, "name", o->name, sizeof o->name);
            o->w = jnum(obj, "width", &v) ? (int)v : 0;
            o->h = jnum(obj, "height", &v) ? (int)v : 0;
            o->focused = jtrue(obj, "focused");
            o->headless = jtrue(obj, "headless");
            if (valid_player(o->name))
                SCR.nouts++;
        }
        p = e + 1;
    }
}

/* ---- opening the VNC viewer (AVNC registers vnc:// links) ---- */
static pid_t viewer_pid = 0;

static int url_ok(const char *u)
{
    if (strncmp(u, "vnc://", 6))
        return 0;
    for (const char *p = u + 6; *p; p++)
    {
        unsigned char c = (unsigned char)*p;
        if (!(isalnum(c) || c == '.' || c == ':' || c == '-' || c == '_'))
            return 0;
    }
    return u[6] != 0;
}

static void open_viewer(void)
{
    if (demo)
    {
        show_toast(0, "demo: this would open the VNC viewer");
        return;
    }
    if (!SCR.running || !url_ok(SCR.url))
    {
        show_toast(1, "nothing is being shared");
        return;
    }
    if (viewer_pid > 0)
        return;
    pid_t pid = fork();
    if (pid < 0)
    {
        show_toast(2, "could not start the viewer");
        return;
    }
    if (pid == 0)
    {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0)
        {
            dup2(dn, 0);
            dup2(dn, 1);
            dup2(dn, 2);
        }
        execlp("termux-open", "termux-open", SCR.url, (char *)NULL);
        execlp("am", "am", "start", "-a", "android.intent.action.VIEW", "-d", SCR.url, (char *)NULL);
        _exit(127);
    }
    viewer_pid = pid;
    show_toast(0, "opening the viewer…");
}

static void viewer_service(void)
{
    if (viewer_pid <= 0)
        return;
    int st;
    if (waitpid(viewer_pid, &st, WNOHANG) == 0)
        return;
    viewer_pid = 0;
    if (!(WIFEXITED(st) && WEXITSTATUS(st) == 0))
        show_toast(1, "couldn't open a viewer - connect AVNC to %s", SCR.url);
}

/* result of `screenctl start|stop|status` (kind 3 = something we asked for, 4 = background status poll) */
static void handle_screen_output(const char *out, int rc, int kind)
{
    const char *p = strchr(out, '{');
    if (!p)
    {
        if (rc == 127 || strstr(out, "not found"))
        {
            SCR.missing = 1;
            SCR.have = 0;
            if (kind == 3)
                show_toast(2, "screenctl not found on the laptop (set screenctl= in the config)");
        }
        else if (kind == 3)
            show_toast(2, "the screen command failed");
        return;
    }
    char line[8192];
    size_t L = strcspn(p, "\n");
    if (L >= sizeof line)
        L = sizeof line - 1;
    memcpy(line, p, L);
    line[L] = 0;
    if (!jok(line))
    {
        char msg[220];
        jstr(line, "message", msg, sizeof msg);
        if (kind == 3)
            show_toast(2, "%s", msg[0] ? msg : "the screen command failed");
        scr_autoopen = 0;
        return;
    }
    apply_screen(line);
    if (kind == 3)
    {
        if (SCR.running)
        {
            show_toast(0, "sharing (%s) at %s", SCR.mode, SCR.url);
            if (scr_autoopen)
                open_viewer();
        }
        else
            show_toast(0, "stopped sharing");
        scr_autoopen = 0;
    }
}

/* demo mode: pretend */
static void demo_screen(const char *args, int autoopen)
{
    if (!strncmp(args, "stop", 4))
    {
        SCR.running = 0;
        show_toast(0, "stopped sharing");
        return;
    }
    int ext = strstr(args, "extend") != NULL;
    SCR.running = 1;
    SCR.have = 1;
    SCR.missing = 0;
    snprintf(SCR.mode, sizeof SCR.mode, "%s", ext ? "extend" : "mirror");
    snprintf(SCR.output, sizeof SCR.output, "%s", ext ? "HEADLESS-2" : "eDP-1");
    snprintf(SCR.size, sizeof SCR.size, "%s", ext ? SIZES[opt_size] : "2560x1600");
    snprintf(SCR.bind, sizeof SCR.bind, "100.64.0.7");
    SCR.port = 5900;
    snprintf(SCR.url, sizeof SCR.url, "vnc://100.64.0.7:5900");
    show_toast(0, "sharing (%s) at %s", SCR.mode, SCR.url);
    if (autoopen)
        open_viewer();
}

/* ---------------------- laptop info for the menu ---------------------- */

#define MENU_POLL_MS 5000

static struct
{
    int have;
    char host[64], os[96], kernel[64], cpu[96], load[40], bat_st[24];
    double up;
    long mem_t, mem_a, disk_u, disk_t; /* KiB */
    int bat;                           /* percent, -1 = no battery */
} PCI = {.bat = -1};
static long long next_menu = 0;

static void shq(char *out, size_t n, const char *in)
{
    size_t o = 0;
#define PUTQ(ch)             \
    do                       \
    {                        \
        if (o + 1 < n)       \
            out[o++] = (ch); \
    } while (0)
    PUTQ('\'');
    for (; *in; in++)
    {
        if (*in == '\'')
        {
            PUTQ('\'');
            PUTQ('\\');
            PUTQ('\'');
            PUTQ('\'');
        }
        else
            PUTQ(*in);
    }
    PUTQ('\'');
#undef PUTQ
    out[o] = 0;
}

/* one round trip: facts about the laptop, then what is playing */
static const char MENU_SCRIPT[] =
    "printf 'host=%s\\n' \"$(hostname 2>/dev/null || cat /etc/hostname 2>/dev/null)\"\n"
    "if [ -r /etc/os-release ]; then . /etc/os-release; printf 'os=%s\\n' \"$PRETTY_NAME\"; fi\n"
    "printf 'kernel=%s\\n' \"$(uname -r)\"\n"
    "printf 'cpu=%s\\n' \"$(grep -m1 'model name' /proc/cpuinfo 2>/dev/null | sed 's/^[^:]*: *//')\"\n"
    "printf 'up=%s\\n' \"$(cut -d' ' -f1 /proc/uptime 2>/dev/null)\"\n"
    "printf 'load=%s\\n' \"$(cut -d' ' -f1-3 /proc/loadavg 2>/dev/null)\"\n"
    "awk '/^MemTotal/{t=$2} /^MemAvailable/{a=$2} END{printf \"mem=%d %d\\n\", t, a}' /proc/meminfo 2>/dev/null\n"
    "df -Pk / 2>/dev/null | awk 'NR==2{printf \"disk=%d %d\\n\", $3, $2}'\n"
    "for b in /sys/class/power_supply/BAT*; do if [ -r \"$b/capacity\" ]; then "
    "printf 'bat=%s %s\\n' \"$(cat \"$b/capacity\")\" \"$(cat \"$b/status\" 2>/dev/null)\"; break; fi; done\n";

static void build_menu_cmd(char *o, size_t n)
{
    char m[160], full[3000], q[12000];
    mbase(m, sizeof m);
    snprintf(full, sizeof full, "%s%s now 2>/dev/null\n%s status 2>/dev/null\n", MENU_SCRIPT, m, sctl_path());
    shq(q, sizeof q, full);
    snprintf(o, n, "sh -c %s", q);
}

static void handle_menu_output(const char *out)
{
    int saw_json = 0, saw_screen = 0;
    PCI.bat = -1;
    const char *p = out;
    while (*p)
    {
        const char *nl = strchr(p, '\n');
        size_t L = nl ? (size_t)(nl - p) : strlen(p);
        if (L > 0 && L < 4096)
        {
            char line[4096];
            memcpy(line, p, L);
            line[L] = 0;
            if (line[0] == '{')
            {
                char cmd[16];
                jstr(line, "cmd", cmd, sizeof cmd);
                if (!strcmp(cmd, "status"))
                {
                    saw_screen = 1;
                    apply_screen(line);
                }
                else
                {
                    saw_json = 1;
                    apply_now(line);
                }
            }
            else
            {
                char *eq = strchr(line, '=');
                if (eq)
                {
                    *eq = 0;
                    const char *k = line, *v = eq + 1;
                    long a, b;
                    if (!strcmp(k, "host"))
                        snprintf(PCI.host, sizeof PCI.host, "%s", v);
                    else if (!strcmp(k, "os"))
                        snprintf(PCI.os, sizeof PCI.os, "%s", v);
                    else if (!strcmp(k, "kernel"))
                        snprintf(PCI.kernel, sizeof PCI.kernel, "%s", v);
                    else if (!strcmp(k, "cpu"))
                        snprintf(PCI.cpu, sizeof PCI.cpu, "%s", v);
                    else if (!strcmp(k, "load"))
                        snprintf(PCI.load, sizeof PCI.load, "%s", v);
                    else if (!strcmp(k, "up"))
                        PCI.up = atof(v);
                    else if (!strcmp(k, "mem") && sscanf(v, "%ld %ld", &a, &b) == 2)
                    {
                        PCI.mem_t = a;
                        PCI.mem_a = b;
                    }
                    else if (!strcmp(k, "disk") && sscanf(v, "%ld %ld", &a, &b) == 2)
                    {
                        PCI.disk_u = a;
                        PCI.disk_t = b;
                    }
                    else if (!strcmp(k, "bat"))
                    {
                        PCI.bat = atoi(v);
                        const char *sp = strchr(v, ' ');
                        snprintf(PCI.bat_st, sizeof PCI.bat_st, "%s", sp ? sp + 1 : "");
                    }
                }
            }
        }
        p = nl ? nl + 1 : p + L;
    }
    if (PCI.host[0] || PCI.kernel[0])
        PCI.have = 1;
    musicctl_missing = !saw_json;
    if (!saw_json)
        S.have_now = 0;
    SCR.missing = !saw_screen;
    if (!saw_screen)
        SCR.have = 0;
}

/* --------------------------- demo mode -------------------------- */

static const struct
{
    const char *title, *artist, *album;
    int len;
} DEMO_TRACKS[] = {
    {"Midnight City", "M83", "Hurry Up, We're Dreaming", 243},
    {"Instant Crush (feat. Julian Casablancas) — extended mix", "Daft Punk", "Random Access Memories", 337},
    {"Dreams", "Fleetwood Mac", "Rumours", 257},
};
static int demo_idx = 0;

static void demo_load(int i)
{
    int n = (int)(sizeof DEMO_TRACKS / sizeof DEMO_TRACKS[0]);
    demo_idx = ((i % n) + n) % n;
    snprintf(S.title, sizeof S.title, "%s", DEMO_TRACKS[demo_idx].title);
    snprintf(S.artist, sizeof S.artist, "%s", DEMO_TRACKS[demo_idx].artist);
    snprintf(S.album, sizeof S.album, "%s", DEMO_TRACKS[demo_idx].album);
    S.length = DEMO_TRACKS[demo_idx].len;
    S.pos = 0;
    S.pos_t = now_ms();
    marq_t0 = now_ms();
}

static void demo_init(void)
{
    conn = 1;
    snprintf(active_host, sizeof active_host, "laptop.tailnet");
    S.have_now = 1;
    snprintf(S.status, sizeof S.status, "Playing");
    snprintf(S.player, sizeof S.player, "spotify");
    demo_load(0);
    S.pos = 42;
    S.volume = 60;
    S.npl = 2;
    snprintf(S.pl[0].name, sizeof S.pl[0].name, "spotify");
    snprintf(S.pl[0].status, sizeof S.pl[0].status, "Playing");
    snprintf(S.pl[1].name, sizeof S.pl[1].name, "firefox.instance4242");
    snprintf(S.pl[1].status, sizeof S.pl[1].status, "Paused");
    snprintf(S.selected, sizeof S.selected, "spotify");
    S.pl_known = 1;
    snprintf(PCI.host, sizeof PCI.host, "ayni");
    snprintf(PCI.os, sizeof PCI.os, "Arch Linux");
    snprintf(PCI.kernel, sizeof PCI.kernel, "6.12.1-arch1-1");
    snprintf(PCI.cpu, sizeof PCI.cpu, "AMD Ryzen 7 7840U w/ Radeon 780M Graphics");
    snprintf(PCI.load, sizeof PCI.load, "0.42 0.51 0.47");
    snprintf(PCI.bat_st, sizeof PCI.bat_st, "Charging");
    PCI.up = 11580;
    PCI.mem_t = 16384000;
    PCI.mem_a = 6200000;
    PCI.disk_u = 102760448;
    PCI.disk_t = 245366784;
    PCI.bat = 82;
    PCI.have = 1;
    SCR.have = 1;
    snprintf(SCR.tailnet, sizeof SCR.tailnet, "100.64.0.7");
    SCR.nouts = 2;
    snprintf(SCR.outs[0].name, sizeof SCR.outs[0].name, "eDP-1");
    SCR.outs[0].w = 2560;
    SCR.outs[0].h = 1600;
    SCR.outs[0].focused = 1;
    snprintf(SCR.outs[1].name, sizeof SCR.outs[1].name, "HDMI-A-1");
    SCR.outs[1].w = 1920;
    SCR.outs[1].h = 1080;
    show_toast(0, "demo mode - nothing is sent anywhere");
}

static void demo_tick(void)
{
    if (S.have_now && !strcmp(S.status, "Playing") && S.length > 0 && cur_pos() >= S.length - 0.05)
        demo_load(demo_idx + 1);
}

static void demo_after(int act, int arg)
{
    (void)arg;
    if (act == A_NEXT)
        demo_load(demo_idx + 1);
    else if (act == A_PREV)
    {
        if (cur_pos() > 3)
            demo_load(demo_idx);
        else
            demo_load(demo_idx - 1);
    }
}

/* ------------------------- request queue ------------------------ */

typedef struct
{
    int act, arg, tries;
} Req;
static Req queue[8];
static int qn = 0;

static void q_push(Req r, int front)
{
    if (!front && qn > 0)
    {
        Req *t = &queue[qn - 1];
        if (r.act == A_VOL_DELTA && t->act == A_VOL_DELTA)
        {
            t->arg += r.arg;
            if (t->arg > 50)
                t->arg = 50;
            if (t->arg < -50)
                t->arg = -50;
            if (t->arg == 0)
                qn--;
            return;
        }
        if ((r.act == A_VOL_SET && (t->act == A_VOL_SET || t->act == A_VOL_DELTA)) ||
            (r.act == A_SEEK_TO && t->act == A_SEEK_TO))
        {
            *t = r;
            return;
        }
    }
    if (qn >= 8)
    {
        show_toast(1, "laptop is busy - try again");
        return;
    }
    if (front)
        memmove(&queue[1], &queue[0], sizeof(Req) * (size_t)qn);
    queue[front ? 0 : qn] = r;
    qn++;
}

static void submit(int act, int arg)
{
    if (!demo && conn != 1)
    {
        show_toast(1, "not connected to the laptop");
        return;
    }
    if ((act == A_SEEK_REL || act == A_SEEK_TO) && !S.have_now)
    {
        show_toast(1, "nothing to seek");
        return;
    }
    double p = cur_pos();
    switch (act)
    {
    case A_TOGGLE:
        if (S.have_now)
        {
            S.pos = p;
            S.pos_t = now_ms();
            snprintf(S.status, sizeof S.status, "%s", !strcmp(S.status, "Playing") ? "Paused" : "Playing");
        }
        break;
    case A_STOP:
        if (S.have_now)
        {
            snprintf(S.status, sizeof S.status, "Stopped");
            S.pos = 0;
            S.pos_t = now_ms();
        }
        break;
    case A_SEEK_REL:
    {
        double np = p + arg;
        if (np < 0)
            np = 0;
        if (S.length > 0 && np > S.length)
            np = S.length;
        S.pos = np;
        S.pos_t = now_ms();
        if (SEEK_ABSOLUTE)
        {
            act = A_SEEK_TO;
            arg = (int)(np + 0.5);
        }
        break;
    }
    case A_SEEK_TO:
        S.pos = arg;
        S.pos_t = now_ms();
        break;
    case A_VOL_DELTA:
        if (S.volume >= 0)
        {
            int v = S.volume + arg;
            S.volume = v < 0 ? 0 : v > 100 ? 100
                                           : v;
        }
        break;
    case A_VOL_SET:
        S.volume = arg < 0 ? 0 : arg > 100 ? 100
                                           : arg;
        arg = S.volume;
        break;
    case A_SHUFFLE:
        S.shuffle = arg;
        break;
    case A_LOOP:
        S.loop = arg;
        break;
    default:
        break;
    }
    if (demo)
    {
        demo_after(act, arg);
        return;
    }
    Req r = {act, arg, 0};
    q_push(r, 0);
}

static int req_cmd(const Req *q, char *out, size_t n)
{
    char m[160];
    mbase(m, sizeof m);
    switch (q->act)
    {
    case A_TOGGLE:
        return snprintf(out, n, "%s toggle", m);
    case A_NEXT:
        return snprintf(out, n, "%s next", m);
    case A_PREV:
        return snprintf(out, n, "%s prev", m);
    case A_STOP:
        return snprintf(out, n, "%s stop", m);
    case A_SEEK_TO:
        return snprintf(out, n, "%s position %d", m, q->arg);
    case A_SEEK_REL:
        return snprintf(out, n, "%s seek %+d", m, q->arg);
    case A_VOL_DELTA:
        return snprintf(out, n, "%s volume %+d", m, q->arg);
    case A_VOL_SET:
        return snprintf(out, n, "%s volume %d", m, q->arg);
    case A_SHUFFLE:
        return snprintf(out, n, "%s shuffle %s", m, q->arg ? "on" : "off");
    case A_LOOP:
        return snprintf(out, n, "%s loop %s", m, q->arg == 0 ? "none" : q->arg == 1 ? "track"
                                                                                    : "playlist");
    default:
        return -1;
    }
}

/* ------------------------- async ssh jobs ----------------------- */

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
static Job job;

static void conn_lost(const char *why)
{
    conn = 0;
    active_host[0] = 0;
    snprintf(status_msg, sizeof status_msg, "%s", why);
    next_reconnect = now_ms() + backoff;
    backoff = backoff * 2 > 8000 ? 8000 : backoff * 2;
}

static int start_job(const char *cmd, int is_poll, const Req *rq)
{
    pid_t pid;
    int fd;
    if (spawn_ssh(active_host, cmd, &pid, &fd) < 0)
        return -1;
    memset(&job, 0, sizeof job);
    job.active = 1;
    job.is_poll = is_poll;
    job.pid = pid;
    job.fd = fd;
    job.start = now_ms();
    if (rq)
        job.req = *rq;
    return 0;
}

static void job_read(void)
{
    char tmp[1024];
    ssize_t r;
    while ((r = read(job.fd, tmp, sizeof tmp)) > 0)
    {
        if (job.len + (size_t)r < sizeof job.buf)
        {
            memcpy(job.buf + job.len, tmp, (size_t)r);
            job.len += (size_t)r;
        }
    }
}

static void job_service(void)
{
    if (!job.active)
        return;
    job_read();
    int st = 0;
    pid_t w = waitpid(job.pid, &st, WNOHANG);
    int killed = 0;
    if (w == 0)
    {
        if (now_ms() - job.start <= (job.is_poll == 3 ? 25000 : JOB_TIMEOUT_MS))
            return;
        kill(job.pid, SIGKILL);
        waitpid(job.pid, &st, 0);
        killed = 1;
    }
    job_read();
    close(job.fd);
    job.active = 0;
    job.buf[job.len] = 0;
    int rc = (!killed && WIFEXITED(st)) ? WEXITSTATUS(st) : -1;

    if (rc == 255 || rc < 0)
    {
        conn_lost("link to the laptop lost - reconnecting");
        if (!job.is_poll && job.req.tries < 1)
        {
            Req r = job.req;
            r.tries++;
            q_push(r, 1);
        }
        return;
    }
    conn = 1;
    backoff = 1000;
    if (job.is_poll == 2)
        handle_menu_output(job.buf);
    else if (job.is_poll == 3 || job.is_poll == 4)
        handle_screen_output(job.buf, rc, job.is_poll);
    else if (job.is_poll)
        handle_poll_output(job.buf, rc);
    else
    {
        handle_action_output(job.buf, rc);
        next_poll = now_ms() + 100; /* show the result of the action quickly */
    }
}

static void build_poll_cmd(char *o, size_t n, int with_players)
{
    char m[160];
    mbase(m, sizeof m);
    int k = snprintf(o, n, "%s now; %s volume", m, m);
    if (with_players && k > 0 && (size_t)k < n)
        snprintf(o + k, n - (size_t)k, "; %s players", mpath());
}

static void draw(void);

static void reconnect(void)
{
    conn = 2;
    snprintf(status_msg, sizeof status_msg, "connecting...");
    draw();
    if (ensure_connected())
    {
        conn = 1;
        backoff = 1000;
        next_poll = 0;
        show_toast(0, "connected to %s", active_host);
    }
    else
    {
        conn = 0;
        next_reconnect = now_ms() + backoff;
        if (strncmp(status_msg, "ssh", 3) && strncmp(status_msg, "auto-detect", 11))
            snprintf(status_msg, sizeof status_msg, "can't reach the laptop - retrying in %ds", backoff / 1000);
        backoff = backoff * 2 > 8000 ? 8000 : backoff * 2;
    }
}

static void schedule(void)
{
    long long t = now_ms();
    if (demo)
    {
        demo_tick();
        return;
    }
    if (conn != 1)
    {
        if (t >= next_reconnect)
            reconnect();
        return;
    }
    if (qn > 0)
    {
        Req r = queue[0];
        memmove(&queue[0], &queue[1], sizeof(Req) * (size_t)(qn - 1));
        qn--;
        char cmd[320];
        if (req_cmd(&r, cmd, sizeof cmd) < 0)
            return;
        if (start_job(cmd, 0, &r) < 0)
            conn_lost("could not start ssh");
        return;
    }
    if (scr_pending[0])
    {
        if (start_job(scr_pending, 3, NULL) < 0)
            conn_lost("could not start ssh");
        scr_pending[0] = 0;
        return;
    }
    if (screen == SC_SCREEN)
    {
        if (t >= next_scr)
        {
            char cmd[200];
            snprintf(cmd, sizeof cmd, "%s status", sctl_path());
            if (start_job(cmd, 4, NULL) < 0)
                conn_lost("could not start ssh");
            next_scr = t + 2000;
        }
        return;
    }
    if (screen == SC_MENU)
    {
        if (t >= next_menu)
        {
            static char cmd[12600];
            build_menu_cmd(cmd, sizeof cmd);
            if (start_job(cmd, 2, NULL) < 0)
                conn_lost("could not start ssh");
            next_menu = t + MENU_POLL_MS;
        }
        return;
    }
    if (t >= next_poll)
    {
        char cmd[400];
        int with_players = pk_open || (poll_count++ % 3 == 0);
        build_poll_cmd(cmd, sizeof cmd, with_players);
        if (start_job(cmd, 1, NULL) < 0)
            conn_lost("could not start ssh");
        next_poll = t + POLL_MS;
    }
}

/* ======================= canvas renderer ======================== */

#define MAXW 240
#define MAXH 100
enum
{
    AT_BOLD = 1,
    AT_DIM = 2,
    AT_ITAL = 4,
    AT_UL = 8,
    AT_REV = 16
};

typedef struct
{
    uint32_t ch;
    int16_t fg, bg;
    uint8_t attr, w, p0, p1;
} Cell;
static Cell cv[MAXH][MAXW], pv[MAXH][MAXW];
static int cvw = 0, cvh = 0;
static char ob[MAXW * MAXH * 40];

static int u8dec(const char *s, uint32_t *cp)
{
    unsigned char c = (unsigned char)s[0];
    if (c < 0x80)
    {
        *cp = c;
        return 1;
    }
    int n = c >= 0xF0 ? 4 : c >= 0xE0 ? 3
                        : c >= 0xC0   ? 2
                                      : 0;
    if (!n)
    {
        *cp = 0xFFFD;
        return 1;
    }
    uint32_t v = c & (0x3Fu >> (n - 1));
    for (int i = 1; i < n; i++)
    {
        if (((unsigned char)s[i] & 0xC0) != 0x80)
        {
            *cp = 0xFFFD;
            return i;
        }
        v = (v << 6) | ((unsigned char)s[i] & 0x3F);
    }
    *cp = v;
    return n;
}

static int cwidth(uint32_t c)
{
    if (c < 0x300)
        return 1;
    if ((c >= 0x300 && c <= 0x36F) || (c >= 0x200B && c <= 0x200F) || (c >= 0xFE00 && c <= 0xFE0F) ||
        (c >= 0x20D0 && c <= 0x20FF))
        return 0;
    if ((c >= 0x1100 && c <= 0x115F) || (c >= 0x2E80 && c <= 0xA4CF) || (c >= 0xAC00 && c <= 0xD7A3) ||
        (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFE30 && c <= 0xFE6F) || (c >= 0xFF00 && c <= 0xFF60) ||
        (c >= 0xFFE0 && c <= 0xFFE6) || (c >= 0x1F300 && c <= 0x1F64F) || (c >= 0x1F900 && c <= 0x1F9FF) ||
        (c >= 0x20000 && c <= 0x3FFFD))
        return 2;
    return 1;
}

static int enc_utf8(char *o, uint32_t cp)
{
    if (cp < 0x80)
    {
        o[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800)
    {
        o[0] = (char)(0xC0 | (cp >> 6));
        o[1] = (char)(0x80 | (cp & 63));
        return 2;
    }
    if (cp < 0x10000)
    {
        o[0] = (char)(0xE0 | (cp >> 12));
        o[1] = (char)(0x80 | ((cp >> 6) & 63));
        o[2] = (char)(0x80 | (cp & 63));
        return 3;
    }
    o[0] = (char)(0xF0 | (cp >> 18));
    o[1] = (char)(0x80 | ((cp >> 12) & 63));
    o[2] = (char)(0x80 | ((cp >> 6) & 63));
    o[3] = (char)(0x80 | (cp & 63));
    return 4;
}

static int text_width(const char *s)
{
    int w = 0;
    while (*s)
    {
        uint32_t cp;
        s += u8dec(s, &cp);
        w += cp < 32 ? 1 : cwidth(cp);
    }
    return w;
}

static void cv_clear(void)
{
    Cell blank = {' ', -1, -1, 0, 1, 0, 0};
    for (int r = 0; r < cvh; r++)
        for (int c = 0; c < cvw; c++)
            cv[r][c] = blank;
}

static void cv_put(int r, int c, uint32_t ch, int fg, int bg, int at)
{
    if (r < 0 || r >= cvh || c < 0 || c >= cvw)
        return;
    int w = cwidth(ch);
    if (w == 0)
        return;
    if (c + w > cvw)
    {
        ch = ' ';
        w = 1;
    }
    Cell x = {ch, (int16_t)fg, (int16_t)bg, (uint8_t)at, (uint8_t)w, 0, 0};
    cv[r][c] = x;
    if (w == 2)
    {
        Cell y = {0, (int16_t)fg, (int16_t)bg, (uint8_t)at, 0, 0, 0};
        cv[r][c + 1] = y;
    }
}

static void cv_fill(int r, int c, int h, int w, int bg)
{
    for (int i = 0; i < h; i++)
        for (int j = 0; j < w; j++)
            cv_put(r + i, c + j, ' ', -1, bg, 0);
}

static int cv_text(int r, int c, const char *s, int fg, int bg, int at, int maxw)
{
    if (maxw <= 0 || !s)
        return 0;
    int total = text_width(s);
    int limit = total > maxw ? maxw - 1 : maxw;
    int used = 0;
    while (*s)
    {
        uint32_t cp;
        s += u8dec(s, &cp);
        if (cp < 32)
            cp = ' ';
        int w = cwidth(cp);
        if (used + w > limit)
            break;
        cv_put(r, c + used, cp, fg, bg, at);
        used += w;
    }
    if (total > maxw)
    {
        cv_put(r, c + used, 0x2026, fg, bg, at);
        used++;
    }
    return used;
}

static void cv_center(int r, int c, int w, const char *s, int fg, int bg, int at)
{
    int tw = text_width(s);
    if (tw > w)
    {
        cv_text(r, c, s, fg, bg, at, w);
        return;
    }
    cv_text(r, c + (w - tw) / 2, s, fg, bg, at, tw);
}

/* scrolls long text sideways (title marquee); `el` = ms since the text appeared */
static void cv_marquee(int r, int c, int w, const char *s, int fg, int bg, int at, long long el)
{
    int tw = text_width(s);
    if (tw <= w)
    {
        cv_text(r, c, s, fg, bg, at, w);
        return;
    }
    static const char *sep = "   \xE2\x80\xA2   ";
    int cycle = tw + 7;
    int off = 0;
    if (el > 1800)
        off = (int)(((el - 1800) / 170) % cycle);
    int x = -off;
    for (int pass = 0; pass < 3 && x < w; pass++)
    {
        const char *parts[2] = {s, sep};
        for (int k = 0; k < 2 && x < w; k++)
        {
            const char *q = parts[k];
            while (*q && x < w)
            {
                uint32_t cp;
                q += u8dec(q, &cp);
                if (cp < 32)
                    cp = ' ';
                int cwid = cwidth(cp);
                if (x >= 0 && x + cwid <= w)
                    cv_put(r, c + x, cp, fg, bg, at);
                x += cwid;
            }
        }
    }
}

static int sgr(char *o, int fg, int bg, int at)
{
    int n = sprintf(o, "\033[0");
    if (at & AT_BOLD)
        n += sprintf(o + n, ";1");
    if (at & AT_DIM)
        n += sprintf(o + n, ";2");
    if (at & AT_ITAL)
        n += sprintf(o + n, ";3");
    if (at & AT_UL)
        n += sprintf(o + n, ";4");
    if (at & AT_REV)
        n += sprintf(o + n, ";7");
    if (fg >= 0)
        n += sprintf(o + n, ";38;5;%d", fg);
    if (bg >= 0)
        n += sprintf(o + n, ";48;5;%d", bg);
    o[n++] = 'm';
    return n;
}

static void write_all(const char *p, size_t n)
{
    while (n > 0)
    {
        ssize_t w = write(1, p, n);
        if (w < 0)
        {
            if (errno == EINTR || errno == EAGAIN)
                continue;
            return;
        }
        p += w;
        n -= (size_t)w;
    }
}

/* sends only the rows that changed since the last frame */
static void present(int full)
{
    size_t n = 0;
    if (full)
        n += (size_t)sprintf(ob + n, "\033[0m\033[2J");
    for (int r = 0; r < cvh; r++)
    {
        if (!full && memcmp(cv[r], pv[r], sizeof(Cell) * (size_t)cvw) == 0)
            continue;
        n += (size_t)sprintf(ob + n, "\033[%d;1H", r + 1);
        int cf = -2, cb = -2, ca = -1;
        for (int c = 0; c < cvw; c++)
        {
            Cell *x = &cv[r][c];
            if (x->w == 0)
                continue;
            if (x->fg != cf || x->bg != cb || x->attr != ca)
            {
                n += (size_t)sgr(ob + n, x->fg, x->bg, x->attr);
                cf = x->fg;
                cb = x->bg;
                ca = x->attr;
            }
            n += (size_t)enc_utf8(ob + n, x->ch ? x->ch : ' ');
        }
        n += (size_t)sprintf(ob + n, "\033[0m");
    }
    if (n)
        write_all(ob, n);
    for (int r = 0; r < cvh; r++)
        memcpy(pv[r], cv[r], sizeof(Cell) * (size_t)cvw);
}

/* ============================ UI ================================ */

typedef struct
{
    int r0, c0, r1, c1, act, arg;
} Hit;
static Hit hits[200];
static int nhits = 0;
static int vbar_c0 = 0, vbar_w = 1, pbar_c0 = 0, pbar_w = 1;

static void add_hit(int r, int c, int h, int w, int act, int arg)
{
    if (nhits < 200)
    {
        Hit x = {r, c, r + h, c + w, act, arg};
        hits[nhits++] = x;
    }
}

static int is_flash(int act, int arg) { return act == flash_act && arg == flash_arg && now_ms() < flash_until; }

/* a tappable block: optional two-line (icon + caption) layout */
static void btn(int r, int c, int h, int w, int act, int arg, int fg, int bg, const char *top, const char *bot)
{
    int capfg = 246;
    if (is_flash(act, arg))
    {
        bg = 255;
        fg = 16;
        capfg = 16;
    }
    cv_fill(r, c, h, w, bg);
    if (bot && h >= 4)
    {
        int y = r + (h - 2) / 2;
        cv_center(y, c, w, top, fg, bg, AT_BOLD);
        cv_center(y + 1, c, w, bot, capfg, bg, 0);
    }
    else if (bot)
    {
        char b[96];
        snprintf(b, sizeof b, "%s %s", top, bot);
        if (text_width(b) > w - 1)
            snprintf(b, sizeof b, "%s", top); /* too narrow for a caption: icon only */
        cv_center(r + h / 2, c, w, b, fg, bg, AT_BOLD);
    }
    else
    {
        cv_center(r + h / 2, c, w, top, fg, bg, AT_BOLD);
    }
    add_hit(r, c, h, w, act, arg);
}

static int tri(int x, int p)
{
    x %= 2 * p;
    if (x < 0)
        x += 2 * p;
    return x < p ? x : 2 * p - x;
}

static void dim_all(void)
{
    for (int r = 0; r < cvh; r++)
        for (int c = 0; c < cvw; c++)
        {
            Cell *x = &cv[r][c];
            x->fg = C_FAINT;
            x->attr = (uint8_t)(x->attr & ~AT_BOLD);
            x->bg = x->bg >= 0 ? 234 : -1;
        }
}

static void box(int r0, int c0, int h, int w, const char *title)
{
    cv_fill(r0, c0, h, w, 235);
    for (int c = c0 + 1; c < c0 + w - 1; c++)
    {
        cv_put(r0, c, 0x2500, C_ACCENT, 235, 0);
        cv_put(r0 + h - 1, c, 0x2500, C_ACCENT, 235, 0);
    }
    for (int r = r0 + 1; r < r0 + h - 1; r++)
    {
        cv_put(r, c0, 0x2502, C_ACCENT, 235, 0);
        cv_put(r, c0 + w - 1, 0x2502, C_ACCENT, 235, 0);
    }
    cv_put(r0, c0, 0x256D, C_ACCENT, 235, 0);
    cv_put(r0, c0 + w - 1, 0x256E, C_ACCENT, 235, 0);
    cv_put(r0 + h - 1, c0, 0x2570, C_ACCENT, 235, 0);
    cv_put(r0 + h - 1, c0 + w - 1, 0x256F, C_ACCENT, 235, 0);
    if (title)
    {
        char t[80];
        snprintf(t, sizeof t, " %s ", title);
        cv_text(r0, c0 + 2, t, C_BRIGHT, 235, AT_BOLD, w - 4);
    }
}

static void draw_picker(int W, int H)
{
    dim_all();
    add_hit(0, 0, H, W, A_CLOSE, 0);
    int rows_per = 2;
    int maxitems = (H - 6) / rows_per;
    int items = S.npl + 1 > maxitems ? maxitems : S.npl + 1;
    if (items < 1)
        items = 1;
    int bw = W - 4 > 48 ? 48 : W - 4;
    int bh = items * rows_per + 2;
    int r0 = (H - bh) / 2, c0 = (W - bw) / 2;
    box(r0, c0, bh, bw, "players");
    add_hit(r0, c0, bh, bw, A_NONE, 0);
    cv_center(r0 + bh - 1, c0 + 1, bw - 2, " tap to choose  ·  ◆ = pinned ", C_DIM, 235, 0);
    if (pk_sel >= items)
        pk_sel = items - 1;
    for (int i = 0; i < items; i++)
    {
        int rr = r0 + 1 + i * rows_per;
        int bg = (i == pk_sel) ? C_BTN_HI : 235;
        cv_fill(rr, c0 + 1, rows_per, bw - 2, bg);
        const char *name;
        char sub[120];
        int is_pinned;
        if (i == 0)
        {
            name = "Auto";
            snprintf(sub, sizeof sub, "follows whichever player is playing");
            is_pinned = pinned[0] == 0;
        }
        else
        {
            PInfo *pi = &S.pl[i - 1];
            name = pi->name;
            snprintf(sub, sizeof sub, "%s%s", pi->status, !strcmp(pi->name, S.selected) ? "  ·  in use" : "");
            is_pinned = !strcmp(pinned, pi->name);
        }
        cv_text(rr, c0 + 3, is_pinned ? "◆" : " ", C_ACCENT, bg, AT_BOLD, 1);
        cv_text(rr, c0 + 5, name, C_BRIGHT, bg, AT_BOLD, bw - 8);
        cv_text(rr + 1, c0 + 5, sub, C_DIM, bg, 0, bw - 8);
        add_hit(rr, c0 + 1, rows_per, bw - 2, A_PICK, i);
    }
    if (!S.pl_known)
        cv_center(r0 + bh - 2, c0 + 1, bw - 2, "looking for players…", C_DIM, 235, AT_ITAL);
}

static void draw_help(int W, int H)
{
    static const char *L[] = {
        "space / p     play · pause",
        "n    b        next · previous",
        "←  →          seek -10s · +10s",
        "↑  ↓  + -     volume",
        "m             mute / unmute",
        "s    r        shuffle · repeat",
        "x             stop",
        "o             choose player",
        "f             refresh now",
        "Esc           back to the menu",
        "q             quit",
        "",
        "tap any button · tap the volume bar",
        "tap the progress bar to seek",
    };
    int n = (int)(sizeof L / sizeof L[0]);
    dim_all();
    add_hit(0, 0, H, W, A_CLOSE, 0);
    int bw = W - 4 > 44 ? 44 : W - 4, bh = n + 4;
    if (bh > H)
        bh = H;
    int r0 = (H - bh) / 2, c0 = (W - bw) / 2;
    box(r0, c0, bh, bw, "keys");
    for (int i = 0; i < n && 2 + i < bh - 1; i++)
        cv_text(r0 + 2 + i, c0 + 3, L[i], C_FG, 235, 0, bw - 6);
}

/* ============================ menu screen ============================ */

static void restore_tty(void);
static void enter_raw(void);

static const char *DIG[10][5] = {
    {"###", "# #", "# #", "# #", "###"},
    {" # ", "## ", " # ", " # ", "###"},
    {"###", "  #", "###", "#  ", "###"},
    {"###", "  #", "###", "  #", "###"},
    {"# #", "# #", "###", "  #", "  #"},
    {"###", "#  ", "###", "  #", "###"},
    {"###", "#  ", "###", "# #", "###"},
    {"###", "  #", "  #", "  #", "  #"},
    {"###", "# #", "###", "# #", "###"},
    {"###", "# #", "###", "  #", "###"},
};

static void draw_big_clock(int r, int W, int hh, int mm, int colon)
{
    static const int rowcol[5] = {99, 105, 141, 177, 183};
    int digs[4] = {hh / 10, hh % 10, mm / 10, mm % 10};
    int c0 = (W - 17) / 2;
    int xs[4] = {c0, c0 + 4, c0 + 10, c0 + 14};
    for (int d = 0; d < 4; d++)
        for (int row = 0; row < 5; row++)
            for (int k = 0; k < 3; k++)
                if (DIG[digs[d]][row][k] == '#')
                    cv_put(r + row, xs[d] + k, 0x2588, rowcol[row], -1, 0);
    if (colon)
    {
        cv_put(r + 1, c0 + 8, 0x2588, 141, -1, 0);
        cv_put(r + 3, c0 + 8, 0x2588, 177, -1, 0);
    }
}

static void draw_conn(int W, int m, int maxw, long long t)
{
    static const char *spin[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
    char hb[240];
    int dotc;
    if (conn == 1)
    {
        snprintf(hb, sizeof hb, "● %s@%s", cfg.user, active_host);
        dotc = C_OK;
    }
    else if (conn == 2)
    {
        snprintf(hb, sizeof hb, "%s connecting", spin[(t / 80) % 10]);
        dotc = C_WARN;
    }
    else
    {
        snprintf(hb, sizeof hb, "● offline");
        dotc = C_ERR;
    }
    int hw = text_width(hb);
    if (hw > maxw)
        hw = maxw;
    if (hw > 0)
    {
        int hc = W - m - hw;
        cv_text(0, hc, hb, 246, -1, 0, hw);
        if (hc >= 0 && hc < W)
            cv[0][hc].fg = (int16_t)dotc;
    }
}

static void fmt_up(char *o, size_t n, double s)
{
    long t = (long)s, d = t / 86400, h = (t % 86400) / 3600, mi = (t % 3600) / 60;
    if (d)
        snprintf(o, n, "%ldd %ldh %ldm", d, h, mi);
    else if (h)
        snprintf(o, n, "%ldh %ldm", h, mi);
    else
        snprintf(o, n, "%ldm", mi);
}

static void draw_bar(int r, int c, int w, double fr, int bg, int col)
{
    if (fr < 0)
        fr = 0;
    if (fr > 1)
        fr = 1;
    int filled = (int)(fr * w + 0.5);
    for (int i = 0; i < w; i++)
        cv_put(r, c + i, i < filled ? 0x2501 : 0x2500, i < filled ? col : C_FAINT, bg, 0);
}

static void menu_button(int r, int c, int h, int w, int sel, int act, const char *icon, const char *title,
                        const char *sub, int sub_fg, int enabled)
{
    int bg = sel ? C_BTN_HI : C_BTN;
    cv_fill(r, c, h, w, bg);
    for (int i = 0; i < h; i++)
        cv_put(r + i, c, 0x258C, sel ? C_ACCENT : C_FAINT, bg, 0);
    int y = r + (h - 2) / 2;
    cv_text(y, c + 3, icon, enabled ? C_ACCENT : C_DIM, bg, AT_BOLD, 3);
    cv_text(y, c + 7, title, enabled ? C_BRIGHT : C_DIM, bg, AT_BOLD, w - 11);
    cv_text(y + 1, c + 7, sub, sub_fg, bg, 0, w - 9);
    cv_put(y, c + w - 3, 0x203A, sel ? C_ACCENT : C_FAINT, bg, AT_BOLD);
    add_hit(r, c, h, w, act, 0);
}

static void draw_menu(int W, int H, long long t)
{
    if (W < 30 || H < 15)
    {
        cv_center(H / 2, 0, W, "terminal too small", C_WARN, -1, AT_BOLD);
        cv_center(H / 2 + 1, 0, W, "needs at least 30x15", C_DIM, -1, 0);
        return;
    }
    int m = W >= 56 ? 2 : 1, cw = W - 2 * m;
    cv_text(0, m, "♫ phone-remote", C_ACCENT, -1, AT_BOLD, cw);
    draw_conn(W, m, cw - 16, t);
    for (int c = m; c < W - m; c++)
        cv_put(1, c, 0x2500, 238, -1, 0);

    int bh = H >= 40 ? 5 : H >= 33 ? 4
                       : H >= 24   ? 3
                                   : 2;
    int r_b3 = H - 3 - bh, r_b2 = r_b3 - 1 - bh, r_b1 = r_b2 - 1 - bh;
    int top = 2, avail = r_b1 - 1 - top;

    /* card lines that exist, most important first: 0 os, 1 uptime/load, 2 mem, 3 disk, 4 battery, 5 cpu */
    int prio[6], np = 0;
    prio[np++] = 0;
    prio[np++] = 1;
    prio[np++] = 2;
    prio[np++] = 3;
    if (PCI.bat >= 0)
        prio[np++] = 4;
    if (PCI.cpu[0])
        prio[np++] = 5;

    /* pick the richest layout that fits: big clock + full card, then fewer lines, then a small clock */
    int big = 0, nl = 0, found = 0;
    for (int b = 1; b >= 0 && !found; b--)
    {
        int top_n = PCI.have ? np : 1;
        for (int k = top_n; k >= (PCI.have ? 2 : 1) && !found; k--)
        {
            int need = (b ? 7 : 2) + (k + 2) + 1;
            if (need <= avail)
            {
                big = b;
                nl = k;
                found = 1;
            }
        }
    }
    if (!found)
    {
        big = 0;
        nl = 0;
    }
    int used = (big ? 7 : 2) + (nl ? nl + 3 : 0);
    int pad = (avail - used) / 3;
    if (pad > 3)
        pad = 3;
    if (pad < 0)
        pad = 0;
    int r = top + pad;

    /* clock (phone time) */
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);
    char dt[64];
    strftime(dt, sizeof dt, "%A, %d %B", &tmv);
    if (big)
    {
        draw_big_clock(r, W, tmv.tm_hour, tmv.tm_min, tmv.tm_sec % 2 == 0);
        cv_center(r + 5, 0, W, dt, C_DIM, -1, 0);
        r += 7;
    }
    else
    {
        char hm[8];
        strftime(hm, sizeof hm, "%H:%M", &tmv);
        int tw = text_width(hm) + 5 + text_width(dt);
        int x = (W - tw) / 2;
        if (x < m)
            x = m;
        x += cv_text(r, x, hm, C_BRIGHT, -1, AT_BOLD, W - x);
        x += cv_text(r, x, "  ·  ", C_FAINT, -1, 0, W - x);
        cv_text(r, x, dt, C_DIM, -1, 0, W - x - m);
        r += 2;
    }

    /* laptop card */
    if (nl)
    {
        box(r, m, nl + 2, cw, PCI.have && PCI.host[0] ? PCI.host : "laptop");
        int x0 = m + 2, iw = cw - 4, rr = r + 1;
        if (!PCI.have)
        {
            cv_text(rr, x0, conn == 1 ? "reading laptop info…" : "laptop unreachable - retrying…", C_DIM, 235, AT_ITAL, iw);
        }
        else
        {
            int shown[6] = {0, 0, 0, 0, 0, 0};
            for (int i = 0; i < nl; i++)
                shown[prio[i]] = 1;
            static const int order[6] = {0, 1, 5, 2, 3, 4};
            for (int oi = 0; oi < 6; oi++)
            {
                int id = order[oi];
                if (!shown[id])
                    continue;
                char tx[220];
                if (id == 0)
                {
                    snprintf(tx, sizeof tx, "%s%s%s", PCI.os[0] ? PCI.os : "Linux", PCI.kernel[0] ? "  ·  " : "", PCI.kernel);
                    cv_text(rr, x0, tx, C_FG, 235, 0, iw);
                }
                else if (id == 1)
                {
                    char up[32];
                    fmt_up(up, sizeof up, PCI.up);
                    snprintf(tx, sizeof tx, "up %s  ·  load %s", up, PCI.load);
                    cv_text(rr, x0, tx, C_FG, 235, 0, iw);
                }
                else if (id == 5)
                {
                    cv_text(rr, x0, "cpu  ", C_DIM, 235, 0, 5);
                    cv_text(rr, x0 + 5, PCI.cpu, C_FG, 235, 0, iw - 5);
                }
                else
                {
                    const char *lab;
                    double fr;
                    char val[64];
                    int col;
                    if (id == 2)
                    {
                        double tot = PCI.mem_t > 0 ? (double)PCI.mem_t : 1.0, usedk = (double)(PCI.mem_t - PCI.mem_a);
                        lab = "mem  ";
                        fr = usedk / tot;
                        snprintf(val, sizeof val, "%.1f / %.1f GiB", usedk / 1048576.0, PCI.mem_t / 1048576.0);
                        col = fr > 0.85 ? C_ERR : fr > 0.65 ? C_WARN
                                                            : C_ACCENT;
                    }
                    else if (id == 3)
                    {
                        double tot = PCI.disk_t > 0 ? (double)PCI.disk_t : 1.0;
                        lab = "disk ";
                        fr = (double)PCI.disk_u / tot;
                        snprintf(val, sizeof val, "%.0f / %.0f GiB", PCI.disk_u / 1048576.0, PCI.disk_t / 1048576.0);
                        col = fr > 0.90 ? C_ERR : fr > 0.75 ? C_WARN
                                                            : C_ACCENT;
                    }
                    else
                    {
                        char st[24];
                        size_t k;
                        for (k = 0; PCI.bat_st[k] && k < sizeof st - 1; k++)
                            st[k] = (char)tolower((unsigned char)PCI.bat_st[k]);
                        st[k] = 0;
                        lab = "bat  ";
                        fr = PCI.bat / 100.0;
                        snprintf(val, sizeof val, "%d%% %s", PCI.bat, st);
                        col = (PCI.bat <= 20 && strcmp(PCI.bat_st, "Charging")) ? C_ERR : PCI.bat <= 40 ? C_WARN
                                                                                                        : C_OK;
                    }
                    cv_text(rr, x0, lab, C_DIM, 235, 0, 5);
                    int tw2 = text_width(val), bw = iw - 5 - 1 - tw2;
                    if (bw >= 4)
                    {
                        draw_bar(rr, x0 + 5, bw, fr, 235, col);
                        cv_text(rr, x0 + 5 + bw + 1, val, C_FG, 235, 0, tw2);
                    }
                    else
                    {
                        cv_text(rr, x0 + 5, val, C_FG, 235, 0, iw - 5);
                    }
                }
                rr++;
            }
        }
    }

    /* the two big choices */
    char msub[260];
    int mfg = C_DIM;
    if (conn != 1)
        snprintf(msub, sizeof msub, "offline");
    else if (S.have_now)
    {
        const char *ic = !strcmp(S.status, "Playing") ? "►" : !strcmp(S.status, "Paused") ? "❚❚"
                                                                                          : "■";
        snprintf(msub, sizeof msub, "%s %s%s%s", ic, S.title[0] ? S.title : "Unknown title", S.artist[0] ? "  ·  " : "", S.artist);
        mfg = C_ACCENT2;
    }
    else if (musicctl_missing)
        snprintf(msub, sizeof msub, "musicctl not found on the laptop");
    else
        snprintf(msub, sizeof msub, "nothing playing");
    menu_button(r_b1, m, bh, cw, menu_sel == 0, A_MENU_MUSIC, "♫", "Music control", msub, mfg, 1);

    char ssub[200];
    if (conn == 1)
        snprintf(ssub, sizeof ssub, "full terminal on %s", PCI.host[0] ? PCI.host : active_host);
    else
        snprintf(ssub, sizeof ssub, "offline");
    char scsub[200];
    int scfg = C_DIM;
    if (conn != 1)
        snprintf(scsub, sizeof scsub, "offline");
    else if (SCR.missing)
        snprintf(scsub, sizeof scsub, "screenctl not found on the laptop");
    else if (SCR.running)
    {
        snprintf(scsub, sizeof scsub, "sharing  ·  %s  ·  %s", SCR.mode, SCR.size);
        scfg = C_OK;
    }
    else
        snprintf(scsub, sizeof scsub, "mirror or extend the laptop screen to this phone");
    menu_button(r_b2, m, bh, cw, menu_sel == 1, A_MENU_SCREEN, "▣", "Screen", scsub, scfg, conn == 1);
    menu_button(r_b3, m, bh, cw, menu_sel == 2, A_MENU_SHELL, "❯_", "Shell", ssub, C_DIM, conn == 1);

    /* footer */
    if (toast_until > t)
    {
        static const char *ic[] = {"✓ ", "! ", "✗ "};
        static const int col[] = {C_OK, C_WARN, C_ERR};
        char tb[260];
        snprintf(tb, sizeof tb, "%s%s", ic[toast_lvl], toast);
        cv_text(H - 2, m, tb, col[toast_lvl], -1, 0, cw);
    }
    else if (conn != 1)
    {
        cv_text(H - 2, m, status_msg, C_WARN, -1, 0, cw);
    }
    cv_text(H - 1, m, cw >= 60 ? "↑↓ choose  ·  enter open  ·  m music  ·  d screen  ·  s shell  ·  q quit" : "enter open  ·  q quit",
            241, -1, 0, cw);
}

/* Shell = a real terminal on the laptop (ssh -t). `exit` there brings you back to the menu. */
static void open_terminal(void)
{
    if (demo)
    {
        show_toast(1, "the terminal is not available in demo mode");
        return;
    }
    if (conn != 1)
    {
        show_toast(1, "not connected to the laptop");
        return;
    }
    SshArgs a;
    ssh_force_tty = 1;
    build_ssh_argv(&a, active_host, NULL, 4);
    ssh_force_tty = 0;

    restore_tty();
    printf("\n\033[1;35m-- shell on %s@%s -- type exit to return to phone-remote --\033[0m\n", cfg.user, active_host);
    fflush(stdout);
    void (*old)(int) = signal(SIGINT, SIG_IGN);
    pid_t pid = fork();
    int st = 0;
    if (pid == 0)
    {
        signal(SIGINT, SIG_DFL);
        if (cfg.password[0])
            setenv("SSHPASS", cfg.password, 1);
        execvp(a.argv[0], a.argv);
        _exit(127);
    }
    if (pid > 0)
        waitpid(pid, &st, 0);
    signal(SIGINT, old);
    int rc = (pid > 0 && WIFEXITED(st)) ? WEXITSTATUS(st) : -1;
    if (rc == 255 || rc == 127 || rc < 0)
    { /* it never got going: let the error be read */
        printf("\n\033[2m[ssh exited with %d] press Enter to return\033[0m ", rc);
        fflush(stdout);
        char tmp[16];
        if (!fgets(tmp, sizeof tmp, stdin))
            tmp[0] = 0;
    }
    enter_raw();
    winch = 1;
    next_menu = 0;
    if (rc == 255)
        conn_lost("link to the laptop lost - reconnecting");
}

/* ============================ screen page ============================ */

static int scr_is_busy(void) { return scr_pending[0] || (job.active && job.is_poll == 3); }

static void scr_request(const char *args, int autoopen)
{
    if (demo)
    {
        demo_screen(args, autoopen);
        return;
    }
    if (conn != 1)
    {
        show_toast(1, "not connected to the laptop");
        return;
    }
    if (scr_is_busy())
    {
        show_toast(1, "still working…");
        return;
    }
    snprintf(scr_pending, sizeof scr_pending, "%s %s", sctl_path(), args);
    scr_autoopen = autoopen;
}

static int real_outs(int *idx, int max)
{
    int n = 0;
    for (int i = 0; i < SCR.nouts && n < max; i++)
        if (!SCR.outs[i].headless)
            idx[n++] = i;
    return n;
}

static void screen_action(int act)
{
    char a[320];
    switch (act)
    {
    case A_SCR_MIRROR:
    {
        int idx[8], n = real_outs(idx, 8);
        const char *outn = (opt_out > 0 && opt_out <= n) ? SCR.outs[idx[opt_out - 1]].name : "";
        snprintf(a, sizeof a, "start mirror --fps %d %s%s%s", opt_fps, opt_cursor ? "--cursor" : "--no-cursor",
                 outn[0] ? " --output " : "", outn);
        scr_request(a, 1);
        break;
    }
    case A_SCR_EXTEND:
        snprintf(a, sizeof a, "start extend --size %s --pos %s --fps %d %s", SIZES[opt_size], POSITIONS[opt_pos], opt_fps,
                 opt_cursor ? "--cursor" : "--no-cursor");
        scr_request(a, 1);
        break;
    case A_SCR_STOP:
        if (!SCR.running)
            show_toast(1, "nothing is being shared");
        else
            scr_request("stop", 0);
        break;
    case A_SCR_OPEN:
        open_viewer();
        break;
    case A_SCR_SIZE:
        opt_size = (opt_size + 1) % NSIZES;
        break;
    case A_SCR_POS:
        opt_pos = (opt_pos + 1) % NPOS;
        break;
    case A_SCR_FPS:
        opt_fps = opt_fps == 30 ? 60 : opt_fps == 60 ? 15
                                                     : 30;
        break;
    case A_SCR_CURSOR:
        opt_cursor = !opt_cursor;
        break;
    case A_SCR_OUT:
    {
        int idx[8], n = real_outs(idx, 8);
        if (n == 0)
        {
            show_toast(1, "no outputs known yet");
            break;
        }
        opt_out = (opt_out + 1) % (n + 1);
        break;
    }
    default:
        break;
    }
}

static void screen_chip(int r, int c, int h, int w, int act, const char *label, const char *value)
{
    int hot = is_flash(act, 0);
    int bg = hot ? 255 : C_BTN;
    cv_fill(r, c, h, w, bg);
    int y = r + (h - 1) / 2;
    cv_text(y, c + 1, label, hot ? 16 : C_DIM, bg, 0, 5);
    cv_text(y, c + 6, value, hot ? 16 : C_BRIGHT, bg, AT_BOLD, w - 9);
    cv_put(y, c + w - 2, 0x25B8, hot ? 16 : C_ACCENT, bg, 0);
    add_hit(r, c, h, w, act, 0);
}

static void draw_screen_page(int W, int H, long long t)
{
    if (W < 30 || H < 16)
    {
        cv_center(H / 2, 0, W, "terminal too small", C_WARN, -1, AT_BOLD);
        cv_center(H / 2 + 1, 0, W, "needs at least 30x16", C_DIM, -1, 0);
        return;
    }
    static const char *spin[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
    int m = W >= 56 ? 2 : 1, cw = W - 2 * m;
    cv_text(0, m, "‹ menu", C_ACCENT, -1, AT_BOLD, cw);
    add_hit(0, 0, 2, 12, A_BACK, 0);
    draw_conn(W, m, cw - 16, t);
    for (int c = m; c < W - m; c++)
        cv_put(1, c, 0x2500, 238, -1, 0);

    int g = H >= 22 ? 1 : 0;
    int bhs = H >= 34 ? 5 : H >= 28 ? 4
                        : H >= 22   ? 3
                                    : 2;
    int bhb = H >= 28 ? 4 : H >= 22 ? 3
                                    : 2;
    int ch = H >= 30 ? 2 : 1;
    int r_bot = H - 3 - bhb;
    int busy = scr_is_busy();

    /* status + address */
    char stat[220];
    int scol;
    if (conn != 1)
    {
        snprintf(stat, sizeof stat, "○ OFFLINE");
        scol = C_ERR;
    }
    else if (busy)
    {
        snprintf(stat, sizeof stat, "%s working…", spin[(t / 80) % 10]);
        scol = C_WARN;
    }
    else if (SCR.missing)
    {
        snprintf(stat, sizeof stat, "○ screenctl not found on the laptop");
        scol = C_ERR;
    }
    else if (SCR.running)
    {
        snprintf(stat, sizeof stat, "● SHARING  %s%s%s", SCR.mode, SCR.size[0] ? "  ·  " : "", SCR.size);
        scol = C_OK;
    }
    else
    {
        snprintf(stat, sizeof stat, "○ NOT SHARING");
        scol = C_DIM;
    }
    cv_text(2, m, stat, scol, -1, AT_BOLD, cw);

    if (conn == 1 && SCR.running && SCR.url[0])
    {
        int x = m;
        x += cv_text(3, x, SCR.url, C_ACCENT2, -1, AT_BOLD, cw);
        cv_text(3, x, "   tap to open", C_FAINT, -1, 0, m + cw - x);
        add_hit(3, 0, 2, W, A_SCR_OPEN, 0);
    }
    else if (conn == 1 && SCR.problem[0] && !SCR.missing)
    {
        cv_text(3, m, SCR.problem, C_WARN, -1, 0, cw);
    }
    else if (conn == 1 && SCR.tailnet[0])
    {
        char line[160];
        snprintf(line, sizeof line, "ready  ·  shares on %s  (tailnet only)", SCR.tailnet);
        cv_text(3, m, line, C_DIM, -1, 0, cw);
    }
    else if (conn == 1)
    {
        cv_text(3, m, "choose Mirror or Extend to start", C_DIM, -1, 0, cw);
    }
    else
    {
        cv_text(3, m, status_msg, C_DIM, -1, 0, cw);
    }

    /* Mirror / Extend */
    int r = 4 + g;
    int w1 = (cw - 1) / 2, w2 = cw - w1 - 1;
    int can = conn == 1 && !SCR.missing;
    int mir = SCR.running && !strcmp(SCR.mode, "mirror"), ext = SCR.running && !strcmp(SCR.mode, "extend");
    btn(r, m, bhs, w1, A_SCR_MIRROR, 0, can ? (mir ? C_ACCENT : C_FG) : C_DIM, mir ? C_BTN_HI : can ? C_BTN
                                                                                                    : C_OFF_BG,
        "Mirror", "same as the laptop");
    btn(r, m + w1 + 1, bhs, w2, A_SCR_EXTEND, 0, can ? (ext ? C_ACCENT : C_FG) : C_DIM, ext ? C_BTN_HI : can ? C_BTN
                                                                                                             : C_OFF_BG,
        "Extend", "a second screen");
    r += bhs + g;

    /* option chips */
    int chips_used = 1;
    if (H >= 22)
    {
        cv_text(r, m, "options for the next start", C_DIM, -1, AT_ITAL, cw);
        r++;
    }
    {
        static const char *lab[5] = {"size", "pos", "fps", "ptr", "from"};
        static const int acts[5] = {A_SCR_SIZE, A_SCR_POS, A_SCR_FPS, A_SCR_CURSOR, A_SCR_OUT};
        char val[5][40];
        int idx[8], nreal = real_outs(idx, 8);
        snprintf(val[0], sizeof val[0], "%s", SIZES[opt_size]);
        snprintf(val[1], sizeof val[1], "%s", POSITIONS[opt_pos]);
        snprintf(val[2], sizeof val[2], "%d", opt_fps);
        snprintf(val[3], sizeof val[3], "%s", opt_cursor ? "on" : "off");
        snprintf(val[4], sizeof val[4], "%s", (opt_out > 0 && opt_out <= nreal) ? SCR.outs[idx[opt_out - 1]].name : "auto");
        int ncol = cw >= 36 ? 2 : 1, avail = r_bot - g - r, hh = ch, n = 5;
        if (avail < 1)
            avail = 1;
        int need = ((n + ncol - 1) / ncol) * hh;
        if (need > avail && hh > 1)
        {
            hh = 1;
            need = (n + ncol - 1) / ncol;
        }
        while (need > avail && n > 1)
        {
            n--;
            need = ((n + ncol - 1) / ncol) * hh;
        }
        chips_used = need;
        int cwid = ncol == 2 ? (cw - 1) / 2 : cw;
        for (int i = 0; i < n; i++)
        {
            int row = i / ncol, col = i % ncol;
            int cx = m + col * (cwid + 1), wc = (ncol == 2 && col == 1) ? cw - cwid - 1 : cwid;
            screen_chip(r + row * hh, cx, hh, wc, acts[i], lab[i], val[i]);
        }
    }

    /* open viewer / stop */
    int on = conn == 1 && SCR.running;
    r_bot = r + chips_used + g + 1; /* right under the options (not glued to the bottom on tall screens) */
    if (r_bot > H - 3 - bhb)
        r_bot = H - 3 - bhb;
    btn(r_bot, m, bhb, w1, A_SCR_OPEN, 0, on ? 16 : C_DIM, on ? C_ACCENT : C_OFF_BG, "Open viewer", "opens AVNC");
    btn(r_bot, m + w1 + 1, bhb, w2, A_SCR_STOP, 0, on ? C_ERR : C_DIM, on ? C_BTN : C_OFF_BG, "Stop sharing", "end the session");

    /* footer */
    if (toast_until > t)
    {
        static const char *ic[] = {"✓ ", "! ", "✗ "};
        static const int col[] = {C_OK, C_WARN, C_ERR};
        char tb[300];
        snprintf(tb, sizeof tb, "%s%s", ic[toast_lvl], toast);
        cv_text(H - 2, m, tb, col[toast_lvl], -1, 0, cw);
    }
    cv_text(H - 1, m, cw >= 60 ? "m mirror  ·  e extend  ·  o open viewer  ·  x stop  ·  z p f c d options  ·  esc menu" : cw >= 38 ? "m mirror · e extend · o open · x stop · esc menu"
                                                                                                                                    : "esc menu",
            241, -1, 0, cw);
}

static void draw(void)
{
    struct winsize ws = {24, 80, 0, 0};
    ioctl(1, TIOCGWINSZ, &ws);
    int W = ws.ws_col ? ws.ws_col : 80, H = ws.ws_row ? ws.ws_row : 24;
    if (W > MAXW)
        W = MAXW;
    if (H > MAXH)
        H = MAXH;
    int full = (W != cvw || H != cvh || winch);
    winch = 0;
    cvw = W;
    cvh = H;
    cv_clear();
    nhits = 0;
    long long t = now_ms();

    if (screen == SC_MENU)
    {
        draw_menu(W, H, t);
        present(full);
        return;
    }
    if (screen == SC_SCREEN)
    {
        draw_screen_page(W, H, t);
        present(full);
        return;
    }
    if (W < 30 || H < 15)
    {
        cv_center(H / 2, 0, W, "terminal too small", C_WARN, -1, AT_BOLD);
        cv_center(H / 2 + 1, 0, W, "needs at least 30x15", C_DIM, -1, 0);
        present(full);
        return;
    }

    int m = W >= 56 ? 2 : 1;
    int cw = W - 2 * m;
    int g = H >= 44 ? 2 : H >= 26 ? 1
                                  : 0;
    int sh = H >= 32 ? 4 : 3;
    int bhmax = 6 + (H - 20) / 3;
    if (bhmax < 6)
        bhmax = 6;
    if (bhmax > 12)
        bhmax = 12;
    int bh = H - (9 + 4 * g + sh);
    if (bh > bhmax)
        bh = bhmax;
    if (bh < 3)
        bh = 3;
    int leftover = H - (9 + 4 * g + sh + bh);
    int pad = leftover / 4 > 4 ? 4 : leftover / 4;
    if (pad < 0)
        pad = 0;
    int r_st = 2 + pad, r_title = r_st + 1, r_art = r_st + 2;
    int r_prog = r_art + 1 + g, r_vol = r_prog + 1 + g, r_main = r_vol + 1 + g, r_sec = r_main + bh + g;
    int active = conn == 1 && S.have_now;
    int playing = active && !strcmp(S.status, "Playing");

    /* ---- header ---- */
    cv_text(0, m, "‹ menu", C_ACCENT, -1, AT_BOLD, cw);
    add_hit(0, 0, 2, 12, A_BACK, 0);
    {
        static const char *spin[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
        char hb[240];
        int dotc;
        if (conn == 1)
        {
            snprintf(hb, sizeof hb, "● %s@%s", cfg.user, active_host);
            dotc = C_OK;
        }
        else if (conn == 2)
        {
            snprintf(hb, sizeof hb, "%s connecting", spin[(t / 80) % 10]);
            dotc = C_WARN;
        }
        else
        {
            snprintf(hb, sizeof hb, "● offline");
            dotc = C_ERR;
        }
        int hw = text_width(hb), maxh = cw - 16;
        if (hw > maxh)
            hw = maxh;
        if (hw > 0)
        {
            int hc = W - m - hw;
            cv_text(0, hc, hb, 246, -1, 0, hw);
            if (hc >= 0 && hc < W)
                cv[0][hc].fg = (int16_t)dotc;
        }
    }
    for (int c = m; c < W - m; c++)
        cv_put(1, c, 0x2500, 238, -1, 0);

    /* ---- status row + player chip ---- */
    {
        const char *si, *sl;
        int sc;
        if (conn == 2)
        {
            si = "○";
            sl = "CONNECTING";
            sc = C_WARN;
        }
        else if (conn == 0)
        {
            si = "○";
            sl = "OFFLINE";
            sc = C_ERR;
        }
        else if (!S.have_now)
        {
            si = "○";
            sl = "NO PLAYER";
            sc = C_DIM;
        }
        else if (!strcmp(S.status, "Playing"))
        {
            si = "►";
            sl = "PLAYING";
            sc = C_OK;
        }
        else if (!strcmp(S.status, "Paused"))
        {
            si = "❚❚";
            sl = "PAUSED";
            sc = C_WARN;
        }
        else
        {
            si = "■";
            sl = "STOPPED";
            sc = C_DIM;
        }
        char sb[64];
        snprintf(sb, sizeof sb, "%s %s", si, sl);
        int sw = cv_text(r_st, m, sb, sc, -1, AT_BOLD, cw / 2);

        char chip[160];
        const char *pn = pinned[0] ? pinned : (S.have_now && S.player[0] ? S.player : "auto");
        snprintf(chip, sizeof chip, " %s%s ▾ ", pinned[0] ? "◆ " : "", pn);
        int chw = text_width(chip), maxc = cw - sw - 2;
        if (chw > maxc)
            chw = maxc;
        if (chw > 4)
        {
            int chc = W - m - chw;
            cv_fill(r_st, chc, 1, chw, C_BTN);
            cv_text(r_st, chc, chip, pinned[0] ? C_ACCENT2 : C_FG, C_BTN, 0, chw);
            add_hit(r_st - 1, chc - 2, 3, chw + 2, A_PICKER, 0);
        }
    }

    /* ---- title / artist ---- */
    if (active)
    {
        cv_marquee(r_title, m, cw, S.title[0] ? S.title : "Unknown title", C_BRIGHT, -1, AT_BOLD, t - marq_t0);
        int x = m;
        if (S.artist[0])
            x += cv_text(r_art, x, S.artist, C_ACCENT2, -1, 0, cw);
        if (S.album[0])
        {
            if (S.artist[0])
                x += cv_text(r_art, x, "  ·  ", C_DIM, -1, 0, m + cw - x);
            cv_text(r_art, x, S.album, C_DIM, -1, AT_ITAL, m + cw - x);
        }
        if (!S.artist[0] && !S.album[0])
            cv_text(r_art, m, "Unknown artist", C_DIM, -1, 0, cw);
    }
    else
    {
        const char *a, *b;
        if (conn == 2)
        {
            a = "Connecting…";
            b = status_msg;
        }
        else if (conn == 0)
        {
            a = "Laptop unreachable";
            b = status_msg;
        }
        else if (musicctl_missing)
        {
            a = "musicctl not found";
            b = "install it on the laptop, or set musicctl= in the config";
        }
        else
        {
            a = "Nothing playing";
            b = "start a player on the laptop · tap the player chip to pin one";
        }
        cv_text(r_title, m, a, 250, -1, AT_BOLD, cw);
        cv_text(r_art, m, b, C_DIM, -1, 0, cw);
    }

    /* ---- progress / equalizer ---- */
    if (active)
    {
        char tp[16];
        fmt_time(tp, sizeof tp, cur_pos());
        cv_text(r_prog, m, tp, C_FG, -1, 0, 7);
        int bc0 = m + 8, bcend = W - m;
        if (S.length > 0)
        {
            char tl[16];
            fmt_time(tl, sizeof tl, S.length);
            int lw = text_width(tl);
            cv_text(r_prog, W - m - lw, tl, C_DIM, -1, 0, lw);
            bcend = W - m - 8;
        }
        int bw = bcend - bc0;
        if (bw >= 4)
        {
            if (S.length > 0)
            {
                double fr = cur_pos() / S.length;
                if (fr > 1)
                    fr = 1;
                int head = (int)(fr * (bw - 1) + 0.5);
                for (int i = 0; i < bw; i++)
                {
                    if (i < head)
                        cv_put(r_prog, bc0 + i, 0x2501, C_ACCENT, -1, 0);
                    else if (i == head)
                        cv_put(r_prog, bc0 + i, 0x25CF, C_BRIGHT, -1, 0);
                    else
                        cv_put(r_prog, bc0 + i, 0x2500, C_FAINT, -1, 0);
                }
                pbar_c0 = bc0;
                pbar_w = bw;
                add_hit(r_prog, bc0 - 1, g ? 2 : 1, bw + 2, A_SEEK_BAR, 0);
            }
            else
            {
                static const int pal[8] = {97, 98, 134, 140, 176, 177, 213, 219};
                for (int i = 0; i < bw; i++)
                {
                    int idx = 0;
                    if (playing)
                    {
                        int a = tri((int)(t / 110) + i * 3, 7);
                        int b = tri((int)(t / 170) + i * 5 + 11, 5);
                        idx = (a + (b * 7) / 5) / 2;
                        if (idx > 7)
                            idx = 7;
                    }
                    cv_put(r_prog, bc0 + i, 0x2581 + (uint32_t)idx, playing ? pal[idx] : 238, -1, 0);
                }
            }
        }
    }

    /* ---- volume ---- */
    {
        int vh = g ? 3 : 1, vr0 = g ? r_vol - 1 : r_vol;
        int pctw = 5;
        int minus_c = m;
        int barc0 = m + 5 + 1;
        int plus_c = W - m - pctw - 1 - 5;
        int barend = plus_c - 1;
        int bw = barend - barc0;
        int v = S.volume;
        int hot_m = is_flash(A_VOL_DELTA, -VOL_STEP), hot_p = is_flash(A_VOL_DELTA, VOL_STEP);
        cv_fill(r_vol, minus_c, 1, 5, hot_m ? 255 : C_BTN);
        cv_center(r_vol, minus_c, 5, "−", hot_m ? 16 : C_FG, hot_m ? 255 : C_BTN, AT_BOLD);
        cv_fill(r_vol, plus_c, 1, 5, hot_p ? 255 : C_BTN);
        cv_center(r_vol, plus_c, 5, "+", hot_p ? 16 : C_FG, hot_p ? 255 : C_BTN, AT_BOLD);
        add_hit(vr0, minus_c, vh, 5, A_VOL_DELTA, -VOL_STEP);
        add_hit(vr0, plus_c, vh, 5, A_VOL_DELTA, VOL_STEP);
        if (bw >= 4)
        {
            int filled = v < 0 ? 0 : (bw * v + 50) / 100;
            for (int i = 0; i < bw; i++)
                cv_put(r_vol, barc0 + i, i < filled ? 0x2501 : 0x2500, i < filled ? (v == 0 ? C_ERR : C_ACCENT) : C_FAINT, -1, 0);
            vbar_c0 = barc0;
            vbar_w = bw;
            add_hit(vr0, barc0, vh, bw, A_VOL_BAR, 0);
        }
        char pb[16];
        if (v < 0)
            snprintf(pb, sizeof pb, "--");
        else if (v == 0)
            snprintf(pb, sizeof pb, "mute");
        else
            snprintf(pb, sizeof pb, "%d%%", v);
        cv_text(r_vol, W - m - text_width(pb), pb, v == 0 ? C_ERR : C_FG, -1, 0, pctw);
        add_hit(vr0, W - m - pctw, vh, pctw, A_MUTE, 0);
    }

    /* ---- main transport buttons ---- */
    {
        int side = (cw - 2) / 4, center = cw - 2 - 2 * side;
        int c1 = m, c2 = m + side + 1, c3 = c2 + center + 1;
        int fgs = active ? C_FG : C_DIM, bgs = active ? C_BTN : C_OFF_BG;
        btn(r_main, c1, bh, side, A_PREV, 0, fgs, bgs, "◄◄", "prev");
        btn(r_main, c2, bh, center, A_TOGGLE, 0, active ? 16 : C_DIM, active ? C_ACCENT : C_OFF_BG,
            playing ? "❚❚" : "►", playing ? "pause" : "play");
        btn(r_main, c3, bh, side, A_NEXT, 0, fgs, bgs, "►►", "next");
    }

    /* ---- secondary buttons ---- */
    {
        int sw = (cw - 4) / 5;
        int total = sw * 5 + 4, c0 = m + (cw - total) / 2;
        int fg = active ? C_FG : C_DIM, bg = active ? C_BTN : C_OFF_BG;
        const char *lcap = S.loop == 0 ? "off" : S.loop == 1 ? "one"
                                             : S.loop == 2   ? "all"
                                                             : "loop";
        const char *scap = S.shuffle == 1 ? "on" : S.shuffle == 0 ? "off"
                                                                  : "shuf";
        int sfg = S.shuffle == 1 ? C_OK : fg;
        int lfg = (S.loop == 1 || S.loop == 2) ? C_OK : fg;
        btn(r_sec, c0 + 0 * (sw + 1), sh, sw, A_SEEK_REL, -SEEK_STEP, fg, bg, "«", "-10s");
        btn(r_sec, c0 + 1 * (sw + 1), sh, sw, A_SEEK_REL, SEEK_STEP, fg, bg, "»", "+10s");
        btn(r_sec, c0 + 2 * (sw + 1), sh, sw, A_SHUFFLE, S.shuffle == 1 ? 0 : 1, sfg, bg, "⇄", scap);
        btn(r_sec, c0 + 3 * (sw + 1), sh, sw, A_LOOP, 0, lfg, bg, "↻", lcap);
        btn(r_sec, c0 + 4 * (sw + 1), sh, sw, A_STOP, 0, fg, bg, "■", "stop");
    }

    /* ---- footer ---- */
    {
        char tb[260];
        if (toast_until > t)
        {
            static const char *ic[] = {"✓ ", "! ", "✗ "};
            static const int col[] = {C_OK, C_WARN, C_ERR};
            snprintf(tb, sizeof tb, "%s%s", ic[toast_lvl], toast);
            cv_text(H - 2, m, tb, col[toast_lvl], -1, 0, cw);
        }
        else if (conn != 1)
        {
            cv_text(H - 2, m, status_msg, C_WARN, -1, 0, cw);
        }
        const char *hint = cw >= 62   ? "space play/pause · n next · b prev · ←→ seek · ↑↓ vol · o players · ? help"
                           : cw >= 40 ? "space play · n/b track · o players · ? help"
                                      : "? help · q quit";
        cv_text(H - 1, m, hint, 241, -1, 0, cw);
    }

    if (pk_open)
        draw_picker(W, H);
    else if (help_open)
        draw_help(W, H);

    present(full);
}

/* =========================== input ============================== */

enum
{
    K_UP = 1001,
    K_DOWN,
    K_RIGHT,
    K_LEFT,
    K_ESC = 27,
    K_ENTER = 13
};

static void open_picker(void)
{
    pk_open = 1;
    pk_sel = 0;
    for (int i = 0; i < S.npl; i++)
        if (!strcmp(S.pl[i].name, pinned))
            pk_sel = i + 1;
    next_poll = 0; /* refresh the player list right away */
}

static void do_act(int act, int arg, int x)
{
    switch (act)
    {
    case A_NONE:
        return;
    case A_PICKER:
        open_picker();
        return;
    case A_HELP:
        help_open = 1;
        return;
    case A_CLOSE:
        pk_open = help_open = 0;
        return;
    case A_QUIT:
        quit_flag = 1;
        return;
    case A_REFRESH:
        next_poll = 0;
        show_toast(0, "refreshing…");
        return;
    case A_MENU_MUSIC:
        screen = SC_MUSIC;
        next_poll = 0;
        marq_t0 = now_ms();
        return;
    case A_MENU_SHELL:
        open_terminal();
        return;
    case A_BACK:
        screen = SC_MENU;
        pk_open = help_open = 0;
        next_menu = 0;
        return;
    case A_MENU_SCREEN:
        screen = SC_SCREEN;
        next_scr = 0;
        return;
    case A_SCR_MIRROR:
    case A_SCR_EXTEND:
    case A_SCR_STOP:
    case A_SCR_OPEN:
    case A_SCR_SIZE:
    case A_SCR_POS:
    case A_SCR_FPS:
    case A_SCR_CURSOR:
    case A_SCR_OUT:
        flash_act = act;
        flash_arg = 0;
        flash_until = now_ms() + 150;
        screen_action(act);
        return;
    case A_PICK:
        if (arg == 0)
        {
            pinned[0] = 0;
            show_toast(0, "auto: following whichever player is playing");
        }
        else if (arg - 1 < S.npl && valid_player(S.pl[arg - 1].name))
        {
            snprintf(pinned, sizeof pinned, "%s", S.pl[arg - 1].name);
            show_toast(0, "pinned to %s", pinned);
        }
        pk_open = 0;
        next_poll = 0;
        return;
    case A_MUTE:
        if (S.volume > 0)
        {
            S.mute_prev = S.volume;
            submit(A_VOL_SET, 0);
        }
        else
            submit(A_VOL_SET, S.mute_prev > 0 ? S.mute_prev : 50);
        return;
    case A_VOL_BAR:
    {
        int col = x - 1 - vbar_c0;
        if (col < 0)
            col = 0;
        if (col > vbar_w - 1)
            col = vbar_w - 1;
        int v = vbar_w > 1 ? (col * 100 + (vbar_w - 1) / 2) / (vbar_w - 1) : 0;
        v = ((v + 2) / 5) * 5;
        submit(A_VOL_SET, v);
        return;
    }
    case A_SEEK_BAR:
    {
        if (S.length <= 0)
            return;
        int col = x - 1 - pbar_c0;
        if (col < 0)
            col = 0;
        if (col > pbar_w - 1)
            col = pbar_w - 1;
        double fr = pbar_w > 1 ? (double)col / (pbar_w - 1) : 0;
        submit(A_SEEK_TO, (int)(fr * S.length));
        return;
    }
    case A_LOOP:
        arg = S.loop == 2 ? 1 : S.loop == 1 ? 0
                                            : 2; /* none -> all -> one -> none */
        break;
    default:
        break;
    }
    flash_act = act;
    flash_arg = arg;
    flash_until = now_ms() + 150;
    submit(act, arg);
}

static void menu_key(int k)
{
    switch (k)
    {
    case K_UP:
    case 'k':
        if (menu_sel > 0)
            menu_sel--;
        break;
    case K_DOWN:
    case 'j':
        if (menu_sel < 2)
            menu_sel++;
        break;
    case K_ENTER:
    case '\n':
    case ' ':
        do_act(menu_sel == 0 ? A_MENU_MUSIC : menu_sel == 1 ? A_MENU_SCREEN
                                                            : A_MENU_SHELL,
               0, 0);
        break;
    case 'm':
    case 'M':
    case '1':
        menu_sel = 0;
        do_act(A_MENU_MUSIC, 0, 0);
        break;
    case 'd':
    case 'D':
    case '2':
        menu_sel = 1;
        do_act(A_MENU_SCREEN, 0, 0);
        break;
    case 's':
    case 'S':
    case '3':
        menu_sel = 2;
        do_act(A_MENU_SHELL, 0, 0);
        break;
    case 'f':
    case 'F':
        next_menu = 0;
        show_toast(0, "refreshing…");
        break;
    case 'q':
    case 'Q':
        do_act(A_QUIT, 0, 0);
        break;
    default:
        break;
    }
}

static void screen_key(int k)
{
    switch (k)
    {
    case 'm':
    case 'M':
        do_act(A_SCR_MIRROR, 0, 0);
        break;
    case 'e':
    case 'E':
        do_act(A_SCR_EXTEND, 0, 0);
        break;
    case 'o':
    case 'O':
    case K_ENTER:
    case '\n':
    case ' ':
        do_act(A_SCR_OPEN, 0, 0);
        break;
    case 'x':
    case 'X':
        do_act(A_SCR_STOP, 0, 0);
        break;
    case 'z':
    case 'Z':
        do_act(A_SCR_SIZE, 0, 0);
        break;
    case 'p':
    case 'P':
        do_act(A_SCR_POS, 0, 0);
        break;
    case 'f':
    case 'F':
        do_act(A_SCR_FPS, 0, 0);
        break;
    case 'c':
    case 'C':
        do_act(A_SCR_CURSOR, 0, 0);
        break;
    case 'd':
    case 'D':
        do_act(A_SCR_OUT, 0, 0);
        break;
    case 'r':
    case 'R':
        next_scr = 0;
        show_toast(0, "refreshing…");
        break;
    case K_ESC:
    case 'b':
    case 'B':
        do_act(A_BACK, 0, 0);
        break;
    case 'q':
    case 'Q':
        do_act(A_QUIT, 0, 0);
        break;
    default:
        break;
    }
}

static void on_key(int k)
{
    if (screen == SC_MENU)
    {
        menu_key(k);
        return;
    }
    if (screen == SC_SCREEN)
    {
        screen_key(k);
        return;
    }
    if (help_open)
    {
        help_open = 0;
        return;
    }
    if (pk_open)
    {
        int items = S.npl + 1;
        switch (k)
        {
        case K_UP:
        case 'k':
            if (pk_sel > 0)
                pk_sel--;
            return;
        case K_DOWN:
        case 'j':
            if (pk_sel < items - 1)
                pk_sel++;
            return;
        case K_ENTER:
        case '\n':
        case ' ':
            do_act(A_PICK, pk_sel, 0);
            return;
        case K_ESC:
        case 'o':
        case 'q':
            pk_open = 0;
            return;
        default:
            if (k >= '0' && k <= '9' && k - '0' < items)
                do_act(A_PICK, k - '0', 0);
            return;
        }
    }
    switch (k)
    {
    case ' ':
    case 'p':
    case 'P':
        do_act(A_TOGGLE, 0, 0);
        break;
    case 'n':
    case 'N':
        do_act(A_NEXT, 0, 0);
        break;
    case 'b':
    case 'B':
        do_act(A_PREV, 0, 0);
        break;
    case K_RIGHT:
    case ']':
        do_act(A_SEEK_REL, SEEK_STEP, 0);
        break;
    case K_LEFT:
    case '[':
        do_act(A_SEEK_REL, -SEEK_STEP, 0);
        break;
    case K_UP:
    case '+':
    case '=':
        do_act(A_VOL_DELTA, VOL_STEP, 0);
        break;
    case K_DOWN:
    case '-':
    case '_':
        do_act(A_VOL_DELTA, -VOL_STEP, 0);
        break;
    case 'm':
    case 'M':
        do_act(A_MUTE, 0, 0);
        break;
    case 's':
    case 'S':
        do_act(A_SHUFFLE, S.shuffle == 1 ? 0 : 1, 0);
        break;
    case 'r':
    case 'R':
        do_act(A_LOOP, 0, 0);
        break;
    case 'x':
    case 'X':
        do_act(A_STOP, 0, 0);
        break;
    case 'o':
    case 'O':
    case '\t':
        do_act(A_PICKER, 0, 0);
        break;
    case 'f':
    case 'F':
        do_act(A_REFRESH, 0, 0);
        break;
    case '?':
    case 'h':
    case 'H':
        do_act(A_HELP, 0, 0);
        break;
    case K_ESC:
        do_act(A_BACK, 0, 0);
        break;
    case 'q':
    case 'Q':
        do_act(A_QUIT, 0, 0);
        break;
    default:
        break;
    }
}

static void on_mouse(int bt, int x, int y)
{
    if (bt & 64)
    { /* wheel */
        if (screen == SC_MUSIC && !pk_open && !help_open)
            do_act(A_VOL_DELTA, ((bt & 1) ? -1 : 1) * VOL_STEP, x);
        return;
    }
    if ((bt & 3) != 0 || (bt & 32))
        return; /* only a plain left press */
    if (help_open)
    {
        help_open = 0;
        return;
    }
    int r = y - 1, c = x - 1;
    for (int i = nhits - 1; i >= 0; i--)
    {
        Hit *h = &hits[i];
        if (r >= h->r0 && r < h->r1 && c >= h->c0 && c < h->c1)
        {
            do_act(h->act, h->arg, x);
            return;
        }
    }
}

static void handle_input(const unsigned char *b, ssize_t n)
{
    ssize_t i = 0;
    while (i < n)
    {
        unsigned char ch = b[i];
        if (ch != 0x1b)
        {
            on_key(ch);
            i++;
            continue;
        }
        if (i + 1 >= n)
        {
            on_key(K_ESC);
            i++;
            continue;
        }
        if (b[i + 1] == '[' || b[i + 1] == 'O')
        {
            ssize_t j = i + 2;
            if (b[i + 1] == '[' && j < n && b[j] == '<')
            {
                ssize_t e = j + 1;
                while (e < n && b[e] != 'M' && b[e] != 'm' && e - j < 24)
                    e++;
                if (e >= n)
                {
                    i = n;
                    break;
                }
                char tmp[32];
                size_t L = (size_t)(e - (j + 1));
                memcpy(tmp, b + j + 1, L);
                tmp[L] = 0;
                int bt, x, y;
                if (b[e] == 'M' && sscanf(tmp, "%d;%d;%d", &bt, &x, &y) == 3)
                    on_mouse(bt, x, y);
                i = e + 1;
                continue;
            }
            if (b[i + 1] == 'O')
            {
                if (j < n)
                {
                    switch (b[j])
                    {
                    case 'A':
                        on_key(K_UP);
                        break;
                    case 'B':
                        on_key(K_DOWN);
                        break;
                    case 'C':
                        on_key(K_RIGHT);
                        break;
                    case 'D':
                        on_key(K_LEFT);
                        break;
                    default:
                        break;
                    }
                    j++;
                }
                i = j;
                continue;
            }
            while (j < n && !(b[j] >= 0x40 && b[j] <= 0x7E))
                j++;
            if (j < n)
            {
                switch (b[j])
                {
                case 'A':
                    on_key(K_UP);
                    break;
                case 'B':
                    on_key(K_DOWN);
                    break;
                case 'C':
                    on_key(K_RIGHT);
                    break;
                case 'D':
                    on_key(K_LEFT);
                    break;
                default:
                    break;
                }
                j++;
            }
            i = j;
            continue;
        }
        on_key(K_ESC);
        i++;
    }
}

/* ======================= terminal + main loop =================== */

static void restore_tty(void)
{
    if (!raw_on)
        return;
    const char *s = "\033[?1000l\033[?1006l\033[?25h\033[?7h\033[0m\033[?1049l";
    ssize_t r = write(1, s, strlen(s));
    (void)r;
    tcsetattr(0, TCSANOW, &orig_tio);
    raw_on = 0;
}

static void on_winch(int s)
{
    (void)s;
    winch = 1;
}
static void on_term(int s)
{
    (void)s;
    restore_tty();
    _exit(0);
}

static void enter_raw(void)
{
    struct termios t;
    tcgetattr(0, &orig_tio);
    t = orig_tio;
    t.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    tcsetattr(0, TCSANOW, &t);
    raw_on = 1;
    const char *s = "\033[?1049h\033[?25l\033[?7l\033[?1000h\033[?1006h\033[2J";
    write_all(s, strlen(s));
}

static int run_ui(void)
{
    signal(SIGWINCH, on_winch);
    signal(SIGINT, on_term);
    signal(SIGTERM, on_term);
    signal(SIGHUP, on_term);
    signal(SIGPIPE, SIG_IGN);
    if (getenv("TMUX"))
    {
        int r = system("tmux set-option mouse on >/dev/null 2>&1");
        (void)r;
    }
    enter_raw();
    if (demo)
        demo_init();
    else
    {
        conn = 2;
        snprintf(status_msg, sizeof status_msg, "connecting...");
    }
    marq_t0 = now_ms();

    while (!quit_flag)
    {
        job_service();
        viewer_service();
        if (!job.active)
            schedule();
        if (quit_flag)
            break;
        draw();

        struct pollfd pf[2];
        int np = 0;
        pf[np].fd = 0;
        pf[np].events = POLLIN;
        pf[np].revents = 0;
        np++;
        if (job.active)
        {
            pf[np].fd = job.fd;
            pf[np].events = POLLIN;
            pf[np].revents = 0;
            np++;
        }
        long long t = now_ms();
        int animated = (conn == 1 && S.have_now && !strcmp(S.status, "Playing")) || conn == 2 || toast_until > t ||
                       (conn == 1 && S.have_now && text_width(S.title) > 20) || scr_is_busy();
        int timeout = animated ? 80 : 200;
        if (job.active && timeout > 50)
            timeout = 50;
        int r = poll(pf, (nfds_t)np, timeout);
        if (r > 0 && (pf[0].revents & (POLLIN | POLLHUP)))
        {
            unsigned char buf[256];
            ssize_t n = read(0, buf, sizeof buf);
            if (n == 0)
                break;
            if (n > 0)
                handle_input(buf, n);
        }
    }
    if (job.active)
    {
        kill(job.pid, SIGKILL);
        waitpid(job.pid, NULL, 0);
        close(job.fd);
    }
    restore_tty();
    return 0;
}

/* --------------------- one-time key installation ----------------- */

static int setup_key(void)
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

/* ------------------------------ main ----------------------------- */

static void usage(void)
{
    printf("phone-remote - remote control for the music on your laptop\n\n"
           "  phone-remote            start (asks for connection details on the first run)\n"
           "  phone-remote demo       try the interface with a fake player, no laptop needed\n"
           "  phone-remote setup      install your SSH key on the laptop and drop the password\n"
           "  phone-remote reconfig   re-enter the connection details\n\n"
           "config: ~/.config/phone-remote.conf\n");
}

int main(int argc, char **argv)
{
    init_ctl_path();
    if (argc > 1 && (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help") || !strcmp(argv[1], "help")))
    {
        usage();
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "demo"))
    {
        demo = 1;
        cfg.port = 22;
        snprintf(cfg.user, sizeof cfg.user, "demo");
        return run_ui();
    }

    int have = load_config();
    sanitize_cfg();
    if (argc > 1 && !strcmp(argv[1], "reconfig"))
    {
        interactive_config();
        return 0;
    }
    if (!have)
    {
        cfg.port = 22;
        interactive_config();
        if (!load_config())
            return 1;
        sanitize_cfg();
    }

    if (cfg.password[0] && !have_cmd("sshpass"))
    {
        fprintf(stderr, "A password is configured but sshpass is not installed.\n"
                        "  Termux:  pkg install sshpass\n"
                        "  or run:  ./phone-remote reconfig  and use an SSH key instead.\n");
        return 1;
    }
    if (argc > 1 && !strcmp(argv[1], "setup"))
        return setup_key() == 0 ? 0 : 1;

    return run_ui();
}