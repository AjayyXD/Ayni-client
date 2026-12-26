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

/* 1 => only accept an already-pinned host key (used while scanning) */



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

int load_config(void)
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

int save_config(void)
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

void ask(const char *label, char *out, size_t n, const char *def)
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

void interactive_config(void)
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

/* musicctl path ends up in a remote command line: allow only harmless characters */
void sanitize_cfg(void)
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
