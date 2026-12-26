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
#include "jobs.h"
#include "screen.h"
#include "ui.h"
#include "ui_screen.h"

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

void draw_screen_page(int W, int H, long long t)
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
