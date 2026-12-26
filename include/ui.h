#ifndef PR_UI_H
#define PR_UI_H

#include <stddef.h>
#include <sys/types.h>

typedef struct
{
    int r0, c0, r1, c1, act, arg;
} Hit;

extern Hit hits[200];
extern int nhits;
extern int vbar_c0, vbar_w, pbar_c0, pbar_w;

void add_hit(int r, int c, int h, int w, int act, int arg);
int is_flash(int act, int arg);
void btn(int r, int c, int h, int w, int act, int arg, int fg, int bg, const char *top, const char *bot);
int tri(int x, int p);
void dim_all(void);
void box(int r0, int c0, int h, int w, const char *title);
void draw_conn(int W, int m, int maxw, long long t);
void draw_bar(int r, int c, int w, double fr, int bg, int col);
void draw(void);

#endif
