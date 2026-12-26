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
#include "util.h"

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

double cur_pos(void)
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

void fmt_time(char *o, size_t n, double s)
{
    int t = (int)s;
    if (t < 0)
        t = 0;
    if (t >= 3600)
        snprintf(o, n, "%d:%02d:%02d", t / 3600, (t / 60) % 60, t % 60);
    else
        snprintf(o, n, "%d:%02d", t / 60, t % 60);
}

const char *mpath(void) { return cfg.musicctl[0] ? cfg.musicctl : "musicctl"; }

void mbase(char *out, size_t n)
{
    if (pinned[0])
        snprintf(out, n, "%s -p %s", mpath(), pinned);
    else
        snprintf(out, n, "%s", mpath());
}

void apply_now(const char *line)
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

void handle_poll_output(const char *out, int rc)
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

void handle_action_output(const char *out, int rc)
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
