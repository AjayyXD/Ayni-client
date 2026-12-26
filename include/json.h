#ifndef PR_JSON_H
#define PR_JSON_H

#include <stddef.h>
#include <sys/types.h>



int jstr(const char *j, const char *key, char *out, size_t n);
int jnum(const char *j, const char *key, double *out);
int jok(const char *j);
int valid_player(const char *s);
int jtrue(const char *j, const char *key);

#endif
