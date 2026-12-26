#ifndef PR_CONFIG_H
#define PR_CONFIG_H

#include <stddef.h>
#include <sys/types.h>

typedef struct
{
    char hosts[256]; /* one or more, comma separated: "192.168.1.20,100.64.0.5" (LAN, tailscale...) */
    int port;
    char user[64];
    char password[128];  /* empty => key auth */
    char key[256];       /* optional identity file */
    char subnet[32];     /* optional, e.g. "192.168.1" - only if auto-detect can't read your network */
    char last_host[128]; /* cached: last IP that worked (auto-updated) */
    char musicctl[128];  /* path of musicctl on the laptop (default: "musicctl" from PATH) */
    char screenctl[128]; /* path of screenctl on the laptop (default: "screenctl" from PATH) */
} Config;

int load_config(void);
int save_config(void);
void ask(const char *label, char *out, size_t n, const char *def);
void interactive_config(void);
void sanitize_cfg(void);

#endif
