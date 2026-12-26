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
#include "music.h"
#include "ui.h"
#include "ui_music.h"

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

void draw_music(int W, int H, long long t)
{
    if (W < 30 || H < 15)
    {
        cv_center(H / 2, 0, W, "terminal too small", C_WARN, -1, AT_BOLD);
        cv_center(H / 2 + 1, 0, W, "needs at least 30x15", C_DIM, -1, 0);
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

    
    {
        int side = (cw - 2) / 4, center = cw - 2 - 2 * side;
        int c1 = m, c2 = m + side + 1, c3 = c2 + center + 1;
        int fgs = active ? C_FG : C_DIM, bgs = active ? C_BTN : C_OFF_BG;
        btn(r_main, c1, bh, side, A_PREV, 0, fgs, bgs, "◄◄", "prev");
        btn(r_main, c2, bh, center, A_TOGGLE, 0, active ? 16 : C_DIM, active ? C_ACCENT : C_OFF_BG,
            playing ? "❚❚" : "►", playing ? "pause" : "play");
        btn(r_main, c3, bh, side, A_NEXT, 0, fgs, bgs, "►►", "next");
    }

    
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
}
