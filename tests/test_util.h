/* test_util.h - minimal assertion helpers for terminal tests */
#ifndef SQ_TEST_UTIL_H
#define SQ_TEST_UTIL_H

#include <stdio.h>

#ifdef _WIN32
/* POSIX calls used by the tests, mapped to the Windows CRT */
#include <process.h>
#include <stdlib.h>
#include <string.h>
static inline int sq_test_setenv(const char *name, const char *value)
{
    size_t len = strlen(name) + strlen(value) + 2;
    char *kv = malloc(len);                 /* kept by _putenv */
    if (kv == NULL) return -1;
    snprintf(kv, len, "%s=%s", name, value);
    return _putenv(kv);
}
#define setenv(name, value, overwrite) sq_test_setenv((name), (value))
#define unsetenv(name) sq_test_setenv((name), "")   /* "NAME=" removes it */
#endif

static int g_checks = 0, g_failures = 0;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { g_failures++; \
        fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

#define RUN(fn) do { int before = g_failures; fn(); \
    printf("%-48s %s\n", #fn, g_failures == before ? "PASS" : "FAIL"); } while (0)

#define REPORT() (printf("%d checks, %d failures\n", g_checks, g_failures), \
                  g_failures ? 1 : 0)

#endif
