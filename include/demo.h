#ifndef PR_DEMO_H
#define PR_DEMO_H

#include <stddef.h>
#include <sys/types.h>



void demo_screen(const char *args, int autoopen);
void demo_init(void);
void demo_tick(void);
void demo_after(int act, int arg);

#endif
