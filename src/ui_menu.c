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
#include "canvas.h"
#include "ui.h"
#include "ui_menu.h"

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

void draw_menu(int W, int H, long long t)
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
