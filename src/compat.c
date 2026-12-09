/* compat.c - Linux / Windows differences in one place */
#include "compat.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

int sq_setenv(const char *name, const char *value)
{
#ifdef _WIN32
    /* _putenv keeps the string: it must stay allocated */
    size_t len = strlen(name) + strlen(value) + 2;
    char *kv = malloc(len);
    if (kv == NULL) return -1;
    snprintf(kv, len, "%s=%s", name, value);
    return _putenv(kv) == 0 ? 0 : -1;
#else
    return setenv(name, value, 1);
#endif
}

void sq_localtime(time_t t, struct tm *out)
{
#ifdef _WIN32
    struct tm *p = localtime(&t);       /* per-thread buffer in the Windows CRT */
    if (p) *out = *p;
    else memset(out, 0, sizeof(*out));
#else
    localtime_r(&t, out);
#endif
}

void sq_sleep_ms(int ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) { }
#endif
}

int sq_rename_replace(const char *from, const char *to)
{
#ifdef _WIN32
    return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)
           ? 0 : -1;
#else
    return rename(from, to);
#endif
}

int sq_create_exclusive(const char *path)
{
    int fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0600);
    if (fd < 0) return errno == EEXIST ? 1 : -1;
    close(fd);
    return 0;
}

long sq_file_age(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    return (long)(time(NULL) - st.st_mtime);
}

int sq_dir_writable(const char *dir)
{
#ifdef _WIN32
    return _access(dir, 2) == 0;
#else
    return access(dir, W_OK) == 0;
#endif
}

int sq_is_dir(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && (st.st_mode & S_IFMT) == S_IFDIR;
}
