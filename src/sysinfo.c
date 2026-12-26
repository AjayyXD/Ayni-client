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
#include "json.h"
#include "music.h"
#include "screen.h"
#include "sysinfo.h"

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

void build_menu_cmd(char *o, size_t n)
{
    char m[160], full[3000], q[12000];
    mbase(m, sizeof m);
    snprintf(full, sizeof full, "%s%s now 2>/dev/null\n%s status 2>/dev/null\n", MENU_SCRIPT, m, sctl_path());
    shq(q, sizeof q, full);
    snprintf(o, n, "sh -c %s", q);
}

void handle_menu_output(const char *out)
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
