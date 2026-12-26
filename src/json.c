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
#include "json.h"

/* musicctl prints one flat JSON object per call, so a tiny reader is enough. */

static const char *jfind(const char *j, const char *key)
{
    char pat[48];
    snprintf(pat, sizeof pat, "\"%s\":", key);
    const char *p = strstr(j, pat);
    if (!p)
        return NULL;
    p += strlen(pat);
    while (*p == ' ')
        p++;
    return p;
}

static int hex4(const char *p, uint32_t *v)
{
    uint32_t r = 0;
    for (int i = 0; i < 4; i++)
    {
        if (!isxdigit((unsigned char)p[i]))
            return 0;
        r = r * 16 + (isdigit((unsigned char)p[i]) ? (uint32_t)(p[i] - '0') : (uint32_t)(tolower((unsigned char)p[i]) - 'a' + 10));
    }
    *v = r;
    return 1;
}

static void put_cp(char *out, size_t *o, size_t n, uint32_t cp)
{
    char b[4];
    int l;
    if (cp < 0x80)
    {
        b[0] = (char)cp;
        l = 1;
    }
    else if (cp < 0x800)
    {
        b[0] = (char)(0xC0 | (cp >> 6));
        b[1] = (char)(0x80 | (cp & 63));
        l = 2;
    }
    else if (cp < 0x10000)
    {
        b[0] = (char)(0xE0 | (cp >> 12));
        b[1] = (char)(0x80 | ((cp >> 6) & 63));
        b[2] = (char)(0x80 | (cp & 63));
        l = 3;
    }
    else
    {
        b[0] = (char)(0xF0 | (cp >> 18));
        b[1] = (char)(0x80 | ((cp >> 12) & 63));
        b[2] = (char)(0x80 | ((cp >> 6) & 63));
        b[3] = (char)(0x80 | (cp & 63));
        l = 4;
    }
    if (*o + (size_t)l < n)
    {
        memcpy(out + *o, b, (size_t)l);
        *o += (size_t)l;
    }
}

int jstr(const char *j, const char *key, char *out, size_t n)
{
    if (n)
        out[0] = 0;
    const char *p = jfind(j, key);
    if (!p || *p != '"' || !n)
        return 0;
    p++;
    size_t o = 0;
    while (*p && *p != '"')
    {
        if (*p == '\\')
        {
            p++;
            if (!*p)
                break;
            char e = *p++;
            if (e == 'u')
            {
                uint32_t v;
                if (!hex4(p, &v))
                    continue;
                p += 4;
                if (v >= 0xD800 && v < 0xDC00 && p[0] == '\\' && p[1] == 'u')
                {
                    uint32_t lo;
                    if (hex4(p + 2, &lo) && lo >= 0xDC00 && lo < 0xE000)
                    {
                        v = 0x10000 + ((v - 0xD800) << 10) + (lo - 0xDC00);
                        p += 6;
                    }
                }
                if (v < 32)
                    v = ' ';
                put_cp(out, &o, n, v);
            }
            else if (e == 'n' || e == 'r' || e == 't' || e == 'b' || e == 'f')
            {
                put_cp(out, &o, n, ' ');
            }
            else
            {
                put_cp(out, &o, n, (unsigned char)e);
            }
        }
        else
        {
            if (o + 1 < n)
                out[o++] = *p;
            p++;
        }
    }
    out[o] = 0;
    return 1;
}

int jnum(const char *j, const char *key, double *out)
{
    const char *p = jfind(j, key);
    if (!p)
        return 0;
    char *e;
    double v = strtod(p, &e);
    if (e == p)
        return 0;
    *out = v;
    return 1;
}

int jok(const char *j)
{
    const char *p = jfind(j, "ok");
    return p && !strncmp(p, "true", 4);
}

int valid_player(const char *s)
{
    size_t l = strlen(s);
    if (l < 1 || l > 64 || !isalnum((unsigned char)s[0]))
        return 0;
    for (size_t i = 0; i < l; i++)
    {
        unsigned char c = (unsigned char)s[i];
        if (!(isalnum(c) || c == '.' || c == '_' || c == '-'))
            return 0;
    }
    return 1;
}

int jtrue(const char *j, const char *key)
{
    const char *p = jfind(j, key);
    return p && !strncmp(p, "true", 4);
}
