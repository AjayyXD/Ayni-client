#ifndef PR_MUSIC_H
#define PR_MUSIC_H

#include <stddef.h>
#include <sys/types.h>



double cur_pos(void);
void fmt_time(char *o, size_t n, double s);
const char *mpath(void);
void mbase(char *out, size_t n);
void apply_now(const char *line);
void handle_poll_output(const char *out, int rc);
void handle_action_output(const char *out, int rc);

#endif
