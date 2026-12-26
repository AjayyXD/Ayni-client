#ifndef PR_CANVAS_H
#define PR_CANVAS_H

#include <stddef.h>
#include <sys/types.h>

#include <stdint.h>

#define MAXW 240
#define MAXH 100
enum
{
    AT_BOLD = 1,
    AT_DIM = 2,
    AT_ITAL = 4,
    AT_UL = 8,
    AT_REV = 16
};

typedef struct
{
    uint32_t ch;
    int16_t fg, bg;
    uint8_t attr, w, p0, p1;
} Cell;

extern Cell cv[MAXH][MAXW];
extern int cvw, cvh;

int text_width(const char *s);
void cv_clear(void);
void cv_put(int r, int c, uint32_t ch, int fg, int bg, int at);
void cv_fill(int r, int c, int h, int w, int bg);
int cv_text(int r, int c, const char *s, int fg, int bg, int at, int maxw);
void cv_center(int r, int c, int w, const char *s, int fg, int bg, int at);
void cv_marquee(int r, int c, int w, const char *s, int fg, int bg, int at, long long el);
void write_all(const char *p, size_t n);
void present(int full);

#endif
