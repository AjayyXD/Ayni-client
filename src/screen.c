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
#include "demo.h"
#include "jobs.h"
#include "json.h"
#include "screen.h"
#include "util.h"

static pid_t viewer_pid = 0;

const char *sctl_path(void) { return cfg.screenctl[0] ? cfg.screenctl : "screenctl"; }

void apply_screen(const char *line)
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

void open_viewer(void)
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

void viewer_service(void)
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
void handle_screen_output(const char *out, int rc, int kind)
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

int real_outs(int *idx, int max)
{
    int n = 0;
    for (int i = 0; i < SCR.nouts && n < max; i++)
        if (!SCR.outs[i].headless)
            idx[n++] = i;
    return n;
}

void screen_action(int act)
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
