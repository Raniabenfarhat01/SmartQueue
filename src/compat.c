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

#ifdef _WIN32
#define SQ_RETRY_MS 3000   /* how long Windows may keep a file busy */

/* Windows refuses to replace, delete or open a file for a short moment while
 * another window reads it, while it is being deleted, or while an antivirus
 * scans it. These errors are worth waiting for; Linux never reports them. */
static int win_busy(DWORD e)
{
    return e == ERROR_ACCESS_DENIED || e == ERROR_SHARING_VIOLATION ||
           e == ERROR_LOCK_VIOLATION;
}
#endif

int sq_rename_replace(const char *from, const char *to)
{
#ifdef _WIN32
    int waited = 0;
    for (;;) {
        if (MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return 0;
        if (!win_busy(GetLastError()) || waited >= SQ_RETRY_MS) return -1;
        Sleep(waited < 50 ? 1 : 10);
        waited += waited < 50 ? 1 : 10;
    }
#else
    return rename(from, to);
#endif
}

int sq_create_exclusive(const char *path)
{
    int fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0600);
    if (fd < 0) {
        if (errno == EEXIST) return 1;
#ifdef _WIN32
        /* the previous lock file is still being deleted: busy, not an error */
        if (errno == EACCES) return 1;
#endif
        return -1;
    }
    close(fd);
    return 0;
}

FILE *sq_fopen_read(const char *path)
{
#ifdef _WIN32
    int waited = 0;
    for (;;) {
        FILE *fp = fopen(path, "r");
        if (fp != NULL || errno != EACCES || waited >= SQ_RETRY_MS) return fp;
        Sleep(waited < 50 ? 1 : 10);
        waited += waited < 50 ? 1 : 10;
        errno = EACCES;
    }
#else
    return fopen(path, "r");
#endif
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
