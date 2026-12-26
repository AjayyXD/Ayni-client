#ifndef PR_SCREEN_H
#define PR_SCREEN_H

#include <stddef.h>
#include <sys/types.h>



const char *sctl_path(void);
void apply_screen(const char *line);
void open_viewer(void);
void viewer_service(void);
void handle_screen_output(const char *out, int rc, int kind);
int real_outs(int *idx, int max);
void screen_action(int act);

#endif
