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
#include "demo.h"
#include "input.h"
#include "jobs.h"
#include "screen.h"
#include "ssh.h"
#include "terminal.h"
#include "ui.h"
#include "util.h"

static struct termios orig_tio;
static int raw_on = 0;
static void restore_tty(void);
static void enter_raw(void);

/* Shell = a real terminal on the laptop (ssh -t). `exit` there brings you back to the menu. */
void open_terminal(void)
{
    if (demo)
    {
        show_toast(1, "the terminal is not available in demo mode");
        return;
    }
    if (conn != 1)
    {
        show_toast(1, "not connected to the laptop");
        return;
    }
    SshArgs a;
    ssh_force_tty = 1;
    build_ssh_argv(&a, active_host, NULL, 4);
    ssh_force_tty = 0;

    restore_tty();
    printf("\n\033[1;35m-- shell on %s@%s -- type exit to return to phone-remote --\033[0m\n", cfg.user, active_host);
    fflush(stdout);
    void (*old)(int) = signal(SIGINT, SIG_IGN);
    pid_t pid = fork();
    int st = 0;
    if (pid == 0)
    {
        signal(SIGINT, SIG_DFL);
        if (cfg.password[0])
            setenv("SSHPASS", cfg.password, 1);
        execvp(a.argv[0], a.argv);
        _exit(127);
    }
    if (pid > 0)
        waitpid(pid, &st, 0);
    signal(SIGINT, old);
    int rc = (pid > 0 && WIFEXITED(st)) ? WEXITSTATUS(st) : -1;
    if (rc == 255 || rc == 127 || rc < 0)
    { /* it never got going: let the error be read */
        printf("\n\033[2m[ssh exited with %d] press Enter to return\033[0m ", rc);
        fflush(stdout);
        char tmp[16];
        if (!fgets(tmp, sizeof tmp, stdin))
            tmp[0] = 0;
    }
    enter_raw();
    winch = 1;
    next_menu = 0;
    if (rc == 255)
        conn_lost("link to the laptop lost - reconnecting");
}

static void restore_tty(void)
{
    if (!raw_on)
        return;
    const char *s = "\033[?1000l\033[?1006l\033[?25h\033[?7h\033[0m\033[?1049l";
    ssize_t r = write(1, s, strlen(s));
    (void)r;
    tcsetattr(0, TCSANOW, &orig_tio);
    raw_on = 0;
}

static void on_winch(int s)
{
    (void)s;
    winch = 1;
}

static void on_term(int s)
{
    (void)s;
    restore_tty();
    _exit(0);
}

static void enter_raw(void)
{
    struct termios t;
    tcgetattr(0, &orig_tio);
    t = orig_tio;
    t.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    tcsetattr(0, TCSANOW, &t);
    raw_on = 1;
    const char *s = "\033[?1049h\033[?25l\033[?7l\033[?1000h\033[?1006h\033[2J";
    write_all(s, strlen(s));
}

int run_ui(void)
{
    signal(SIGWINCH, on_winch);
    signal(SIGINT, on_term);
    signal(SIGTERM, on_term);
    signal(SIGHUP, on_term);
    signal(SIGPIPE, SIG_IGN);
    if (getenv("TMUX"))
    {
        int r = system("tmux set-option mouse on >/dev/null 2>&1");
        (void)r;
    }
    enter_raw();
    if (demo)
        demo_init();
    else
    {
        conn = 2;
        snprintf(status_msg, sizeof status_msg, "connecting...");
    }
    marq_t0 = now_ms();

    while (!quit_flag)
    {
        job_service();
        viewer_service();
        if (!job.active)
            schedule();
        if (quit_flag)
            break;
        draw();

        struct pollfd pf[2];
        int np = 0;
        pf[np].fd = 0;
        pf[np].events = POLLIN;
        pf[np].revents = 0;
        np++;
        if (job.active)
        {
            pf[np].fd = job.fd;
            pf[np].events = POLLIN;
            pf[np].revents = 0;
            np++;
        }
        long long t = now_ms();
        int animated = (conn == 1 && S.have_now && !strcmp(S.status, "Playing")) || conn == 2 || toast_until > t ||
                       (conn == 1 && S.have_now && text_width(S.title) > 20) || scr_is_busy();
        int timeout = animated ? 80 : 200;
        if (job.active && timeout > 50)
            timeout = 50;
        int r = poll(pf, (nfds_t)np, timeout);
        if (r > 0 && (pf[0].revents & (POLLIN | POLLHUP)))
        {
            unsigned char buf[256];
            ssize_t n = read(0, buf, sizeof buf);
            if (n == 0)
                break;
            if (n > 0)
                handle_input(buf, n);
        }
    }
    if (job.active)
    {
        kill(job.pid, SIGKILL);
        waitpid(job.pid, NULL, 0);
        close(job.fd);
    }
    restore_tty();
    return 0;
}
