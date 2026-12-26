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

Cell cv[MAXH][MAXW];
static Cell pv[MAXH][MAXW];
int cvw = 0, cvh = 0;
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

int text_width(const char *s)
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

void cv_clear(void)
{
    Cell blank = {' ', -1, -1, 0, 1, 0, 0};
    for (int r = 0; r < cvh; r++)
        for (int c = 0; c < cvw; c++)
            cv[r][c] = blank;
}

void cv_put(int r, int c, uint32_t ch, int fg, int bg, int at)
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

void cv_fill(int r, int c, int h, int w, int bg)
{
    for (int i = 0; i < h; i++)
        for (int j = 0; j < w; j++)
            cv_put(r + i, c + j, ' ', -1, bg, 0);
}

int cv_text(int r, int c, const char *s, int fg, int bg, int at, int maxw)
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

void cv_center(int r, int c, int w, const char *s, int fg, int bg, int at)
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
void cv_marquee(int r, int c, int w, const char *s, int fg, int bg, int at, long long el)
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

void write_all(const char *p, size_t n)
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
void present(int full)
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
