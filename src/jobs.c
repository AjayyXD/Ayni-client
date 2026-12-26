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
#include "jobs.h"
#include "music.h"
#include "net.h"
#include "screen.h"
#include "ssh.h"
#include "sysinfo.h"
#include "ui.h"
#include "util.h"

static Req queue[8];
static int qn = 0;
Job job;

static void q_push(Req r, int front)
{
    if (!front && qn > 0)
    {
        Req *t = &queue[qn - 1];
        if (r.act == A_VOL_DELTA && t->act == A_VOL_DELTA)
        {
            t->arg += r.arg;
            if (t->arg > 50)
                t->arg = 50;
            if (t->arg < -50)
                t->arg = -50;
            if (t->arg == 0)
                qn--;
            return;
        }
        if ((r.act == A_VOL_SET && (t->act == A_VOL_SET || t->act == A_VOL_DELTA)) ||
            (r.act == A_SEEK_TO && t->act == A_SEEK_TO))
        {
            *t = r;
            return;
        }
    }
    if (qn >= 8)
    {
        show_toast(1, "laptop is busy - try again");
        return;
    }
    if (front)
        memmove(&queue[1], &queue[0], sizeof(Req) * (size_t)qn);
    queue[front ? 0 : qn] = r;
    qn++;
}

void submit(int act, int arg)
{
    if (!demo && conn != 1)
    {
        show_toast(1, "not connected to the laptop");
        return;
    }
    if ((act == A_SEEK_REL || act == A_SEEK_TO) && !S.have_now)
    {
        show_toast(1, "nothing to seek");
        return;
    }
    double p = cur_pos();
    switch (act)
    {
    case A_TOGGLE:
        if (S.have_now)
        {
            S.pos = p;
            S.pos_t = now_ms();
            snprintf(S.status, sizeof S.status, "%s", !strcmp(S.status, "Playing") ? "Paused" : "Playing");
        }
        break;
    case A_STOP:
        if (S.have_now)
        {
            snprintf(S.status, sizeof S.status, "Stopped");
            S.pos = 0;
            S.pos_t = now_ms();
        }
        break;
    case A_SEEK_REL:
    {
        double np = p + arg;
        if (np < 0)
            np = 0;
        if (S.length > 0 && np > S.length)
            np = S.length;
        S.pos = np;
        S.pos_t = now_ms();
        if (SEEK_ABSOLUTE)
        {
            act = A_SEEK_TO;
            arg = (int)(np + 0.5);
        }
        break;
    }
    case A_SEEK_TO:
        S.pos = arg;
        S.pos_t = now_ms();
        break;
    case A_VOL_DELTA:
        if (S.volume >= 0)
        {
            int v = S.volume + arg;
            S.volume = v < 0 ? 0 : v > 100 ? 100
                                           : v;
        }
        break;
    case A_VOL_SET:
        S.volume = arg < 0 ? 0 : arg > 100 ? 100
                                           : arg;
        arg = S.volume;
        break;
    case A_SHUFFLE:
        S.shuffle = arg;
        break;
    case A_LOOP:
        S.loop = arg;
        break;
    default:
        break;
    }
    if (demo)
    {
        demo_after(act, arg);
        return;
    }
    Req r = {act, arg, 0};
    q_push(r, 0);
}

static int req_cmd(const Req *q, char *out, size_t n)
{
    char m[160];
    mbase(m, sizeof m);
    switch (q->act)
    {
    case A_TOGGLE:
        return snprintf(out, n, "%s toggle", m);
    case A_NEXT:
        return snprintf(out, n, "%s next", m);
    case A_PREV:
        return snprintf(out, n, "%s prev", m);
    case A_STOP:
        return snprintf(out, n, "%s stop", m);
    case A_SEEK_TO:
        return snprintf(out, n, "%s position %d", m, q->arg);
    case A_SEEK_REL:
        return snprintf(out, n, "%s seek %+d", m, q->arg);
    case A_VOL_DELTA:
        return snprintf(out, n, "%s volume %+d", m, q->arg);
    case A_VOL_SET:
        return snprintf(out, n, "%s volume %d", m, q->arg);
    case A_SHUFFLE:
        return snprintf(out, n, "%s shuffle %s", m, q->arg ? "on" : "off");
    case A_LOOP:
        return snprintf(out, n, "%s loop %s", m, q->arg == 0 ? "none" : q->arg == 1 ? "track"
                                                                                    : "playlist");
    default:
        return -1;
    }
}

void conn_lost(const char *why)
{
    conn = 0;
    active_host[0] = 0;
    snprintf(status_msg, sizeof status_msg, "%s", why);
    next_reconnect = now_ms() + backoff;
    backoff = backoff * 2 > 8000 ? 8000 : backoff * 2;
}

static int start_job(const char *cmd, int is_poll, const Req *rq)
{
    pid_t pid;
    int fd;
    if (spawn_ssh(active_host, cmd, &pid, &fd) < 0)
        return -1;
    memset(&job, 0, sizeof job);
    job.active = 1;
    job.is_poll = is_poll;
    job.pid = pid;
    job.fd = fd;
    job.start = now_ms();
    if (rq)
        job.req = *rq;
    return 0;
}

static void job_read(void)
{
    char tmp[1024];
    ssize_t r;
    while ((r = read(job.fd, tmp, sizeof tmp)) > 0)
    {
        if (job.len + (size_t)r < sizeof job.buf)
        {
            memcpy(job.buf + job.len, tmp, (size_t)r);
            job.len += (size_t)r;
        }
    }
}

void job_service(void)
{
    if (!job.active)
        return;
    job_read();
    int st = 0;
    pid_t w = waitpid(job.pid, &st, WNOHANG);
    int killed = 0;
    if (w == 0)
    {
        if (now_ms() - job.start <= (job.is_poll == 3 ? 25000 : JOB_TIMEOUT_MS))
            return;
        kill(job.pid, SIGKILL);
        waitpid(job.pid, &st, 0);
        killed = 1;
    }
    job_read();
    close(job.fd);
    job.active = 0;
    job.buf[job.len] = 0;
    int rc = (!killed && WIFEXITED(st)) ? WEXITSTATUS(st) : -1;

    if (rc == 255 || rc < 0)
    {
        conn_lost("link to the laptop lost - reconnecting");
        if (!job.is_poll && job.req.tries < 1)
        {
            Req r = job.req;
            r.tries++;
            q_push(r, 1);
        }
        return;
    }
    conn = 1;
    backoff = 1000;
    if (job.is_poll == 2)
        handle_menu_output(job.buf);
    else if (job.is_poll == 3 || job.is_poll == 4)
        handle_screen_output(job.buf, rc, job.is_poll);
    else if (job.is_poll)
        handle_poll_output(job.buf, rc);
    else
    {
        handle_action_output(job.buf, rc);
        next_poll = now_ms() + 100; /* show the result of the action quickly */
    }
}

static void build_poll_cmd(char *o, size_t n, int with_players)
{
    char m[160];
    mbase(m, sizeof m);
    int k = snprintf(o, n, "%s now; %s volume", m, m);
    if (with_players && k > 0 && (size_t)k < n)
        snprintf(o + k, n - (size_t)k, "; %s players", mpath());
}

static void reconnect(void)
{
    conn = 2;
    snprintf(status_msg, sizeof status_msg, "connecting...");
    draw();
    if (ensure_connected())
    {
        conn = 1;
        backoff = 1000;
        next_poll = 0;
        show_toast(0, "connected to %s", active_host);
    }
    else
    {
        conn = 0;
        next_reconnect = now_ms() + backoff;
        if (strncmp(status_msg, "ssh", 3) && strncmp(status_msg, "auto-detect", 11))
            snprintf(status_msg, sizeof status_msg, "can't reach the laptop - retrying in %ds", backoff / 1000);
        backoff = backoff * 2 > 8000 ? 8000 : backoff * 2;
    }
}

void schedule(void)
{
    long long t = now_ms();
    if (demo)
    {
        demo_tick();
        return;
    }
    if (conn != 1)
    {
        if (t >= next_reconnect)
            reconnect();
        return;
    }
    if (qn > 0)
    {
        Req r = queue[0];
        memmove(&queue[0], &queue[1], sizeof(Req) * (size_t)(qn - 1));
        qn--;
        char cmd[320];
        if (req_cmd(&r, cmd, sizeof cmd) < 0)
            return;
        if (start_job(cmd, 0, &r) < 0)
            conn_lost("could not start ssh");
        return;
    }
    if (scr_pending[0])
    {
        if (start_job(scr_pending, 3, NULL) < 0)
            conn_lost("could not start ssh");
        scr_pending[0] = 0;
        return;
    }
    if (screen == SC_SCREEN)
    {
        if (t >= next_scr)
        {
            char cmd[200];
            snprintf(cmd, sizeof cmd, "%s status", sctl_path());
            if (start_job(cmd, 4, NULL) < 0)
                conn_lost("could not start ssh");
            next_scr = t + 2000;
        }
        return;
    }
    if (screen == SC_MENU)
    {
        if (t >= next_menu)
        {
            static char cmd[12600];
            build_menu_cmd(cmd, sizeof cmd);
            if (start_job(cmd, 2, NULL) < 0)
                conn_lost("could not start ssh");
            next_menu = t + MENU_POLL_MS;
        }
        return;
    }
    if (t >= next_poll)
    {
        char cmd[400];
        int with_players = pk_open || (poll_count++ % 3 == 0);
        build_poll_cmd(cmd, sizeof cmd, with_players);
        if (start_job(cmd, 1, NULL) < 0)
            conn_lost("could not start ssh");
        next_poll = t + POLL_MS;
    }
}

int scr_is_busy(void) { return scr_pending[0] || (job.active && job.is_poll == 3); }
