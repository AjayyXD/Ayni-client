#ifndef PR_STATE_H
#define PR_STATE_H

#include <signal.h>
#include "config.h"

#define SEEK_STEP 10        /* seconds moved by the  -10s / +10s  buttons                        */
#define SEEK_ABSOLUTE 1     /* 1: seek with `musicctl position N` (sidesteps the known `seek`   */
                            /*    offset bug). 0: use `musicctl seek +N`.                        */
#define VOL_STEP 5          /* percent per tap on - / + and per wheel notch                      */
#define POLL_MS 1000        /* how often the laptop is asked what is playing                     */
#define JOB_TIMEOUT_MS 6000 /* a command that takes longer than this is treated as a lost link   */

/* ---- palette (xterm-256) ---- */
#define C_ACCENT 141
#define C_ACCENT2 183
#define C_OK 114
#define C_WARN 221
#define C_ERR 203
#define C_DIM 244
#define C_FAINT 240
#define C_FG 252
#define C_BRIGHT 255
#define C_BTN 236
#define C_BTN_HI 238
#define C_OFF_BG 235

enum
{
    A_NONE,
    A_TOGGLE,
    A_NEXT,
    A_PREV,
    A_STOP,
    A_SEEK_REL,
    A_SEEK_TO,
    A_VOL_DELTA,
    A_VOL_SET,
    A_SHUFFLE,
    A_LOOP,
    A_PICKER,
    A_PICK,
    A_CLOSE,
    A_HELP,
    A_QUIT,
    A_MUTE,
    A_VOL_BAR,
    A_SEEK_BAR,
    A_REFRESH,
    A_MENU_MUSIC,
    A_MENU_SHELL,
    A_BACK,
    A_MENU_SCREEN,
    A_SCR_MIRROR,
    A_SCR_EXTEND,
    A_SCR_STOP,
    A_SCR_OPEN,
    A_SCR_SIZE,
    A_SCR_POS,
    A_SCR_FPS,
    A_SCR_CURSOR,
    A_SCR_OUT
};

enum
{
    SC_MENU = 0,
    SC_MUSIC = 1,
    SC_SCREEN = 2
};

#define NSIZES 5
#define NPOS 4
#define MENU_POLL_MS 5000

typedef struct
{
    char name[72];
    char status[16];
} PInfo;

typedef struct
{
    int have_now;
    char status[16], player[72], artist[160], title[200], album[160];
    double pos, length; /* position at pos_t; length 0 = unknown */
    long long pos_t;
    int volume; /* percent, -1 unknown */
    PInfo pl[16];
    int npl, pl_known;
    char selected[72];
    int shuffle, loop; /* -1 unknown (musicctl can only set these, not read them) */
    int mute_prev;
} Music;

typedef struct
{
    char name[64];
    int w, h, focused, headless;
} SOut;

typedef struct
{
    int have, running, missing, port, fps, nouts;
    char mode[12], output[64], bind[48], url[100], size[24], pos[12], tailnet[48], problem[200];
    SOut outs[8];
} ScreenState;

typedef struct
{
    int have;
    char host[64], os[96], kernel[64], cpu[96], load[40], bat_st[24];
    double up;
    long mem_t, mem_a, disk_u, disk_t; /* KiB */
    int bat;                           /* percent, -1 = no battery */
} PcInfo;

extern Config cfg;
extern char active_host[128];
extern char status_msg[256];
extern int ssh_force_tty;
extern int strict_hostkey;
extern volatile sig_atomic_t winch;
extern volatile sig_atomic_t dirty;
extern int quit_flag;
extern int demo;
extern int conn;
extern int musicctl_missing;
extern int pk_open;
extern int pk_sel;
extern int help_open;
extern int screen;
extern int menu_sel;
extern char pinned[72];
extern long long marq_t0;
extern long long next_poll;
extern long long next_reconnect;
extern long long next_scr;
extern long long next_menu;
extern int backoff;
extern int poll_count;
extern int flash_act;
extern int flash_arg;
extern long long flash_until;
extern char toast[200];
extern int toast_lvl;
extern long long toast_until;
extern char scr_pending[700];
extern int scr_autoopen;
extern int opt_size;
extern int opt_pos;
extern int opt_fps;
extern int opt_cursor;
extern int opt_out;
extern Music S;
extern ScreenState SCR;
extern PcInfo PCI;
extern const char *const SIZES[NSIZES];
extern const char *const POSITIONS[NPOS];

#endif
