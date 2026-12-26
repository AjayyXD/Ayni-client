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
#include "input.h"
#include "jobs.h"
#include "json.h"
#include "screen.h"
#include "terminal.h"
#include "ui.h"
#include "util.h"

enum
{
    K_UP = 1001,
    K_DOWN,
    K_RIGHT,
    K_LEFT,
    K_ESC = 27,
    K_ENTER = 13
};

static void open_picker(void)
{
    pk_open = 1;
    pk_sel = 0;
    for (int i = 0; i < S.npl; i++)
        if (!strcmp(S.pl[i].name, pinned))
            pk_sel = i + 1;
    next_poll = 0; /* refresh the player list right away */
}

static void do_act(int act, int arg, int x)
{
    switch (act)
    {
    case A_NONE:
        return;
    case A_PICKER:
        open_picker();
        return;
    case A_HELP:
        help_open = 1;
        return;
    case A_CLOSE:
        pk_open = help_open = 0;
        return;
    case A_QUIT:
        quit_flag = 1;
        return;
    case A_REFRESH:
        next_poll = 0;
        show_toast(0, "refreshing…");
        return;
    case A_MENU_MUSIC:
        screen = SC_MUSIC;
        next_poll = 0;
        marq_t0 = now_ms();
        return;
    case A_MENU_SHELL:
        open_terminal();
        return;
    case A_BACK:
        screen = SC_MENU;
        pk_open = help_open = 0;
        next_menu = 0;
        return;
    case A_MENU_SCREEN:
        screen = SC_SCREEN;
        next_scr = 0;
        return;
    case A_SCR_MIRROR:
    case A_SCR_EXTEND:
    case A_SCR_STOP:
    case A_SCR_OPEN:
    case A_SCR_SIZE:
    case A_SCR_POS:
    case A_SCR_FPS:
    case A_SCR_CURSOR:
    case A_SCR_OUT:
        flash_act = act;
        flash_arg = 0;
        flash_until = now_ms() + 150;
        screen_action(act);
        return;
    case A_PICK:
        if (arg == 0)
        {
            pinned[0] = 0;
            show_toast(0, "auto: following whichever player is playing");
        }
        else if (arg - 1 < S.npl && valid_player(S.pl[arg - 1].name))
        {
            snprintf(pinned, sizeof pinned, "%s", S.pl[arg - 1].name);
            show_toast(0, "pinned to %s", pinned);
        }
        pk_open = 0;
        next_poll = 0;
        return;
    case A_MUTE:
        if (S.volume > 0)
        {
            S.mute_prev = S.volume;
            submit(A_VOL_SET, 0);
        }
        else
            submit(A_VOL_SET, S.mute_prev > 0 ? S.mute_prev : 50);
        return;
    case A_VOL_BAR:
    {
        int col = x - 1 - vbar_c0;
        if (col < 0)
            col = 0;
        if (col > vbar_w - 1)
            col = vbar_w - 1;
        int v = vbar_w > 1 ? (col * 100 + (vbar_w - 1) / 2) / (vbar_w - 1) : 0;
        v = ((v + 2) / 5) * 5;
        submit(A_VOL_SET, v);
        return;
    }
    case A_SEEK_BAR:
    {
        if (S.length <= 0)
            return;
        int col = x - 1 - pbar_c0;
        if (col < 0)
            col = 0;
        if (col > pbar_w - 1)
            col = pbar_w - 1;
        double fr = pbar_w > 1 ? (double)col / (pbar_w - 1) : 0;
        submit(A_SEEK_TO, (int)(fr * S.length));
        return;
    }
    case A_LOOP:
        arg = S.loop == 2 ? 1 : S.loop == 1 ? 0
                                            : 2; /* none -> all -> one -> none */
        break;
    default:
        break;
    }
    flash_act = act;
    flash_arg = arg;
    flash_until = now_ms() + 150;
    submit(act, arg);
}

static void menu_key(int k)
{
    switch (k)
    {
    case K_UP:
    case 'k':
        if (menu_sel > 0)
            menu_sel--;
        break;
    case K_DOWN:
    case 'j':
        if (menu_sel < 2)
            menu_sel++;
        break;
    case K_ENTER:
    case '\n':
    case ' ':
        do_act(menu_sel == 0 ? A_MENU_MUSIC : menu_sel == 1 ? A_MENU_SCREEN
                                                            : A_MENU_SHELL,
               0, 0);
        break;
    case 'm':
    case 'M':
    case '1':
        menu_sel = 0;
        do_act(A_MENU_MUSIC, 0, 0);
        break;
    case 'd':
    case 'D':
    case '2':
        menu_sel = 1;
        do_act(A_MENU_SCREEN, 0, 0);
        break;
    case 's':
    case 'S':
    case '3':
        menu_sel = 2;
        do_act(A_MENU_SHELL, 0, 0);
        break;
    case 'f':
    case 'F':
        next_menu = 0;
        show_toast(0, "refreshing…");
        break;
    case 'q':
    case 'Q':
        do_act(A_QUIT, 0, 0);
        break;
    default:
        break;
    }
}

static void screen_key(int k)
{
    switch (k)
    {
    case 'm':
    case 'M':
        do_act(A_SCR_MIRROR, 0, 0);
        break;
    case 'e':
    case 'E':
        do_act(A_SCR_EXTEND, 0, 0);
        break;
    case 'o':
    case 'O':
    case K_ENTER:
    case '\n':
    case ' ':
        do_act(A_SCR_OPEN, 0, 0);
        break;
    case 'x':
    case 'X':
        do_act(A_SCR_STOP, 0, 0);
        break;
    case 'z':
    case 'Z':
        do_act(A_SCR_SIZE, 0, 0);
        break;
    case 'p':
    case 'P':
        do_act(A_SCR_POS, 0, 0);
        break;
    case 'f':
    case 'F':
        do_act(A_SCR_FPS, 0, 0);
        break;
    case 'c':
    case 'C':
        do_act(A_SCR_CURSOR, 0, 0);
        break;
    case 'd':
    case 'D':
        do_act(A_SCR_OUT, 0, 0);
        break;
    case 'r':
    case 'R':
        next_scr = 0;
        show_toast(0, "refreshing…");
        break;
    case K_ESC:
    case 'b':
    case 'B':
        do_act(A_BACK, 0, 0);
        break;
    case 'q':
    case 'Q':
        do_act(A_QUIT, 0, 0);
        break;
    default:
        break;
    }
}

static void on_key(int k)
{
    if (screen == SC_MENU)
    {
        menu_key(k);
        return;
    }
    if (screen == SC_SCREEN)
    {
        screen_key(k);
        return;
    }
    if (help_open)
    {
        help_open = 0;
        return;
    }
    if (pk_open)
    {
        int items = S.npl + 1;
        switch (k)
        {
        case K_UP:
        case 'k':
            if (pk_sel > 0)
                pk_sel--;
            return;
        case K_DOWN:
        case 'j':
            if (pk_sel < items - 1)
                pk_sel++;
            return;
        case K_ENTER:
        case '\n':
        case ' ':
            do_act(A_PICK, pk_sel, 0);
            return;
        case K_ESC:
        case 'o':
        case 'q':
            pk_open = 0;
            return;
        default:
            if (k >= '0' && k <= '9' && k - '0' < items)
                do_act(A_PICK, k - '0', 0);
            return;
        }
    }
    switch (k)
    {
    case ' ':
    case 'p':
    case 'P':
        do_act(A_TOGGLE, 0, 0);
        break;
    case 'n':
    case 'N':
        do_act(A_NEXT, 0, 0);
        break;
    case 'b':
    case 'B':
        do_act(A_PREV, 0, 0);
        break;
    case K_RIGHT:
    case ']':
        do_act(A_SEEK_REL, SEEK_STEP, 0);
        break;
    case K_LEFT:
    case '[':
        do_act(A_SEEK_REL, -SEEK_STEP, 0);
        break;
    case K_UP:
    case '+':
    case '=':
        do_act(A_VOL_DELTA, VOL_STEP, 0);
        break;
    case K_DOWN:
    case '-':
    case '_':
        do_act(A_VOL_DELTA, -VOL_STEP, 0);
        break;
    case 'm':
    case 'M':
        do_act(A_MUTE, 0, 0);
        break;
    case 's':
    case 'S':
        do_act(A_SHUFFLE, S.shuffle == 1 ? 0 : 1, 0);
        break;
    case 'r':
    case 'R':
        do_act(A_LOOP, 0, 0);
        break;
    case 'x':
    case 'X':
        do_act(A_STOP, 0, 0);
        break;
    case 'o':
    case 'O':
    case '\t':
        do_act(A_PICKER, 0, 0);
        break;
    case 'f':
    case 'F':
        do_act(A_REFRESH, 0, 0);
        break;
    case '?':
    case 'h':
    case 'H':
        do_act(A_HELP, 0, 0);
        break;
    case K_ESC:
        do_act(A_BACK, 0, 0);
        break;
    case 'q':
    case 'Q':
        do_act(A_QUIT, 0, 0);
        break;
    default:
        break;
    }
}

static void on_mouse(int bt, int x, int y)
{
    if (bt & 64)
    { /* wheel */
        if (screen == SC_MUSIC && !pk_open && !help_open)
            do_act(A_VOL_DELTA, ((bt & 1) ? -1 : 1) * VOL_STEP, x);
        return;
    }
    if ((bt & 3) != 0 || (bt & 32))
        return; /* only a plain left press */
    if (help_open)
    {
        help_open = 0;
        return;
    }
    int r = y - 1, c = x - 1;
    for (int i = nhits - 1; i >= 0; i--)
    {
        Hit *h = &hits[i];
        if (r >= h->r0 && r < h->r1 && c >= h->c0 && c < h->c1)
        {
            do_act(h->act, h->arg, x);
            return;
        }
    }
}

void handle_input(const unsigned char *b, ssize_t n)
{
    ssize_t i = 0;
    while (i < n)
    {
        unsigned char ch = b[i];
        if (ch != 0x1b)
        {
            on_key(ch);
            i++;
            continue;
        }
        if (i + 1 >= n)
        {
            on_key(K_ESC);
            i++;
            continue;
        }
        if (b[i + 1] == '[' || b[i + 1] == 'O')
        {
            ssize_t j = i + 2;
            if (b[i + 1] == '[' && j < n && b[j] == '<')
            {
                ssize_t e = j + 1;
                while (e < n && b[e] != 'M' && b[e] != 'm' && e - j < 24)
                    e++;
                if (e >= n)
                {
                    i = n;
                    break;
                }
                char tmp[32];
                size_t L = (size_t)(e - (j + 1));
                memcpy(tmp, b + j + 1, L);
                tmp[L] = 0;
                int bt, x, y;
                if (b[e] == 'M' && sscanf(tmp, "%d;%d;%d", &bt, &x, &y) == 3)
                    on_mouse(bt, x, y);
                i = e + 1;
                continue;
            }
            if (b[i + 1] == 'O')
            {
                if (j < n)
                {
                    switch (b[j])
                    {
                    case 'A':
                        on_key(K_UP);
                        break;
                    case 'B':
                        on_key(K_DOWN);
                        break;
                    case 'C':
                        on_key(K_RIGHT);
                        break;
                    case 'D':
                        on_key(K_LEFT);
                        break;
                    default:
                        break;
                    }
                    j++;
                }
                i = j;
                continue;
            }
            while (j < n && !(b[j] >= 0x40 && b[j] <= 0x7E))
                j++;
            if (j < n)
            {
                switch (b[j])
                {
                case 'A':
                    on_key(K_UP);
                    break;
                case 'B':
                    on_key(K_DOWN);
                    break;
                case 'C':
                    on_key(K_RIGHT);
                    break;
                case 'D':
                    on_key(K_LEFT);
                    break;
                default:
                    break;
                }
                j++;
            }
            i = j;
            continue;
        }
        on_key(K_ESC);
        i++;
    }
}
