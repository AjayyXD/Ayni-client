#ifndef PR_UTIL_H
#define PR_UTIL_H

#include <stddef.h>
#include <sys/types.h>



long long now_ms(void);
void show_toast(int lvl, const char *fmt, ...);

#endif
