/* compat.h - the few OS calls that differ between Linux and Windows (MinGW) */
#ifndef SQ_COMPAT_H
#define SQ_COMPAT_H

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

/* Sets an environment variable (overwrite). 0 on success. */
int sq_setenv(const char *name, const char *value);
/* Thread-safe localtime. */
void sq_localtime(time_t t, struct tm *out);
/* Sleeps for `ms` milliseconds. */
void sq_sleep_ms(int ms);
/* Replaces `to` by `from` (atomic on POSIX). 0 on success. */
int sq_rename_replace(const char *from, const char *to);
/* Creates `path` exclusively: 0 created, 1 already exists, -1 error. */
int sq_create_exclusive(const char *path);
/* Age of a file in seconds, or -1 if it does not exist. */
long sq_file_age(const char *path);
/* fopen(path, "r"), waiting while Windows keeps the file busy.
 * On failure errno is ENOENT when the file does not exist. */
FILE *sq_fopen_read(const char *path);
/* 1 if files can be created in `dir`. */
int sq_dir_writable(const char *dir);
/* 1 if `path` is an existing directory. */
int sq_is_dir(const char *path);

#endif
