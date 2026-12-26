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
#include "music.h"
#include "screen.h"
#include "util.h"

/* demo mode: pretend */
void demo_screen(const char *args, int autoopen)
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

void demo_init(void)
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

void demo_tick(void)
{
    if (S.have_now && !strcmp(S.status, "Playing") && S.length > 0 && cur_pos() >= S.length - 0.05)
        demo_load(demo_idx + 1);
}

void demo_after(int act, int arg)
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
