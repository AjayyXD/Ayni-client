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
#include "ui_music.h"
#include "ui_screen.h"
#include "util.h"

Hit hits[200];
int nhits = 0;
int vbar_c0 = 0, vbar_w = 1, pbar_c0 = 0, pbar_w = 1;

void add_hit(int r, int c, int h, int w, int act, int arg)
{
    if (nhits < 200)
    {
        Hit x = {r, c, r + h, c + w, act, arg};
        hits[nhits++] = x;
    }
}

int is_flash(int act, int arg) { return act == flash_act && arg == flash_arg && now_ms() < flash_until; }

/* a tappable block: optional two-line (icon + caption) layout */
void btn(int r, int c, int h, int w, int act, int arg, int fg, int bg, const char *top, const char *bot)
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

int tri(int x, int p)
{
    x %= 2 * p;
    if (x < 0)
        x += 2 * p;
    return x < p ? x : 2 * p - x;
}

void dim_all(void)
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

void box(int r0, int c0, int h, int w, const char *title)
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

void draw_conn(int W, int m, int maxw, long long t)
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

void draw_bar(int r, int c, int w, double fr, int bg, int col)
{
    if (fr < 0)
        fr = 0;
    if (fr > 1)
        fr = 1;
    int filled = (int)(fr * w + 0.5);
    for (int i = 0; i < w; i++)
        cv_put(r, c + i, i < filled ? 0x2501 : 0x2500, i < filled ? col : C_FAINT, bg, 0);
}

void draw(void)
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
    draw_music(W, H, t);
    present(full);
}
