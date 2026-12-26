/* Definitions of the state shared between modules (declared in state.h). */
#include "state.h"

Config cfg;
char active_host[128] = "";
char status_msg[256] = "starting...";
int ssh_force_tty = 0; /* 1 => ssh -t (used for the full terminal) */
int strict_hostkey = 0; /* 1 => only accept an already-pinned host key (used while scanning) */
volatile sig_atomic_t winch = 0;
volatile sig_atomic_t dirty = 1;
int quit_flag = 0;
int demo = 0;
int conn = 2; /* 0 offline, 1 online, 2 connecting */
int musicctl_missing = 0;
int pk_open = 0;
int pk_sel = 0;
int help_open = 0;
int screen = SC_MENU; /* which screen is showing */
int menu_sel = 0; /* 0 music, 1 screen, 2 shell */
char pinned[72] = "";
long long marq_t0 = 0;
long long next_poll = 0;
long long next_reconnect = 0;
long long next_scr = 0;
long long next_menu = 0;
int backoff = 1000;
int poll_count = 0;
int flash_act = 0;
int flash_arg = 0;
long long flash_until = 0;
char toast[200];
int toast_lvl = 0; /* 0 ok, 1 warn, 2 error */
long long toast_until = 0;
char scr_pending[700] = "";
int scr_autoopen = 0;
int opt_size = 0;
int opt_pos = 0;
int opt_fps = 30;
int opt_cursor = 1;
int opt_out = 0;
Music S = {.volume = -1, .shuffle = -1, .loop = -1, .mute_prev = 50};
ScreenState SCR;
PcInfo PCI = {.bat = -1};
const char *const SIZES[NSIZES] = {"1920x1080", "1600x900", "1280x720", "2400x1080", "1080x1920"};
const char *const POSITIONS[NPOS] = {"right", "left", "above", "below"};
