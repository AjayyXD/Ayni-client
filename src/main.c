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
#include "config.h"
#include "ssh.h"
#include "terminal.h"

static void usage(void)
{
    printf("phone-remote - remote control for the music on your laptop\n\n"
           "  phone-remote            start (asks for connection details on the first run)\n"
           "  phone-remote demo       try the interface with a fake player, no laptop needed\n"
           "  phone-remote setup      install your SSH key on the laptop and drop the password\n"
           "  phone-remote reconfig   re-enter the connection details\n\n"
           "config: ~/.config/phone-remote.conf\n");
}

int main(int argc, char **argv)
{
    init_ctl_path();
    if (argc > 1 && (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help") || !strcmp(argv[1], "help")))
    {
        usage();
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "demo"))
    {
        demo = 1;
        cfg.port = 22;
        snprintf(cfg.user, sizeof cfg.user, "demo");
        return run_ui();
    }

    int have = load_config();
    sanitize_cfg();
    if (argc > 1 && !strcmp(argv[1], "reconfig"))
    {
        interactive_config();
        return 0;
    }
    if (!have)
    {
        cfg.port = 22;
        interactive_config();
        if (!load_config())
            return 1;
        sanitize_cfg();
    }

    if (cfg.password[0] && !have_cmd("sshpass"))
    {
        fprintf(stderr, "A password is configured but sshpass is not installed.\n"
                        "  Termux:  pkg install sshpass\n"
                        "  or run:  ./phone-remote reconfig  and use an SSH key instead.\n");
        return 1;
    }
    if (argc > 1 && !strcmp(argv[1], "setup"))
        return setup_key() == 0 ? 0 : 1;

    return run_ui();
}
