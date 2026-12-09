/* auth.c - accounts, PBKDF2 password hashing and login throttling */
#include "auth.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sha256.h"

#define SALT_LEN 16
#define HASH_PREFIX "pbkdf2-sha256$"

static uint32_t g_iterations = SQ_PBKDF2_ITER;
static char g_dummy_hash[SQ_HASH_LEN + 1];

/* ------------------------------------------------------------------ */
/* throttling: small fixed table, oldest entry recycled               */

#define THROTTLE_SLOTS 128

typedef struct {
    char key[SQ_MAX_EMAIL + 1];
    int failures;
    int64_t first_failure;
    int64_t locked_until;
} ThrottleEntry;

static ThrottleEntry g_throttle[THROTTLE_SLOTS];

static ThrottleEntry *throttle_find(const char *key, int create, int64_t now)
{
    int i, oldest = 0;
    for (i = 0; i < THROTTLE_SLOTS; i++) {
        if (g_throttle[i].key[0] && strcmp(g_throttle[i].key, key) == 0)
            return &g_throttle[i];
    }
    if (!create) return NULL;
    for (i = 0; i < THROTTLE_SLOTS; i++) {
        ThrottleEntry *e = &g_throttle[i];
        if (e->key[0] == '\0' ||
            (e->locked_until <= now && now - e->first_failure > SQ_LOCK_SECONDS)) {
            oldest = i;
            break;
        }
        if (e->first_failure < g_throttle[oldest].first_failure) oldest = i;
    }
    memset(&g_throttle[oldest], 0, sizeof(ThrottleEntry));
    snprintf(g_throttle[oldest].key, sizeof(g_throttle[oldest].key), "%s", key);
    g_throttle[oldest].first_failure = now;
    return &g_throttle[oldest];
}

static int throttle_locked(const char *key, int64_t now)
{
    ThrottleEntry *e = throttle_find(key, 0, now);
    return e != NULL && e->locked_until > now;
}

static void throttle_fail(const char *key, int64_t now)
{
    ThrottleEntry *e = throttle_find(key, 1, now);
    if (now - e->first_failure > SQ_LOCK_SECONDS) {   /* window expired */
        e->failures = 0;
        e->first_failure = now;
    }
    if (++e->failures >= SQ_MAX_FAILURES) {
        e->locked_until = now + SQ_LOCK_SECONDS;
        e->failures = 0;
        e->first_failure = now;
    }
}

static void throttle_clear(const char *key)
{
    ThrottleEntry *e = throttle_find(key, 0, 0);
    if (e) memset(e, 0, sizeof(*e));
}

/* ------------------------------------------------------------------ */
/* password hashing                                                   */

static int hash_with(const char *password, const unsigned char *salt,
                     uint32_t iterations, char out[SQ_HASH_LEN + 1])
{
    unsigned char dk[SHA256_DIGEST];
    char salt_hex[2 * SALT_LEN + 1], dk_hex[2 * SHA256_DIGEST + 1];
    int n;

    pbkdf2_sha256(password, strlen(password), salt, SALT_LEN, iterations,
                  dk, sizeof(dk));
    to_hex(salt, SALT_LEN, salt_hex);
    to_hex(dk, sizeof(dk), dk_hex);
    secure_zero(dk, sizeof(dk));
    n = snprintf(out, SQ_HASH_LEN + 1, HASH_PREFIX "%lu$%s$%s",
                 (unsigned long)iterations, salt_hex, dk_hex);
    return (n > 0 && n <= SQ_HASH_LEN) ? 0 : -1;
}

int auth_hash_password(const char *password, char out[SQ_HASH_LEN + 1])
{
    unsigned char salt[SALT_LEN];
    if (password == NULL || random_bytes(salt, sizeof(salt)) != 0) return -1;
    return hash_with(password, salt, g_iterations, out);
}

int auth_check_password(const char *stored, const char *password)
{
    char copy[SQ_HASH_LEN + 1], again[SQ_HASH_LEN + 1];
    unsigned char salt[SALT_LEN];
    char *iter_s, *salt_s, *end;
    unsigned long iter;
    size_t salt_len = 0, len;
    int ok;

    if (stored == NULL || password == NULL) return 0;
    len = strlen(stored);
    if (len > SQ_HASH_LEN || strncmp(stored, HASH_PREFIX, strlen(HASH_PREFIX)) != 0)
        return 0;
    memcpy(copy, stored, len + 1);
    iter_s = copy + strlen(HASH_PREFIX);
    salt_s = strchr(iter_s, '$');
    if (salt_s == NULL) return 0;
    *salt_s++ = '\0';
    end = strchr(salt_s, '$');
    if (end == NULL) return 0;
    *end = '\0';
    iter = strtoul(iter_s, NULL, 10);
    if (iter == 0 || iter > 10000000UL) return 0;
    if (from_hex(salt_s, salt, sizeof(salt), &salt_len) != 0 || salt_len != SALT_LEN)
        return 0;
    if (hash_with(password, salt, (uint32_t)iter, again) != 0) return 0;
    ok = strlen(again) == len && ct_equal(again, stored, len);
    secure_zero(again, sizeof(again));
    return ok;
}

/* ------------------------------------------------------------------ */

int auth_init(int fast)
{
    g_iterations = fast ? SQ_PBKDF2_FAST : SQ_PBKDF2_ITER;
    memset(g_throttle, 0, sizeof(g_throttle));
    /* used to spend the same time when the e-mail does not exist */
    return auth_hash_password("dummy-password", g_dummy_hash);
}

void auth_shutdown(void)
{
    secure_zero(g_throttle, sizeof(g_throttle));
}

int auth_valid_email(const char *email)
{
    size_t len, i;
    const char *at, *dot;

    if (email == NULL) return 0;
    len = strlen(email);
    if (len < 3 || len > SQ_MAX_EMAIL) return 0;
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)email[i];
        if (c <= 0x20 || c >= 0x7f || c == '"' || c == '<' || c == '>' ||
            c == '(' || c == ')' || c == ',' || c == ';' || c == '\\')
            return 0;
    }
    at = strchr(email, '@');
    if (at == NULL || at == email || strchr(at + 1, '@') != NULL) return 0;
    dot = strrchr(at, '.');
    return dot != NULL && dot > at + 1 && dot[1] != '\0';
}

int auth_valid_password(const char *password)
{
    size_t len;
    if (password == NULL) return 0;
    len = strlen(password);
    return len >= SQ_MIN_PASSWORD && len <= SQ_MAX_PASSWORD;
}

static void lower_copy(char *dst, size_t cap, const char *src)
{
    size_t i;
    for (i = 0; i + 1 < cap && src[i]; i++)
        dst[i] = (char)tolower((unsigned char)src[i]);
    dst[i] = '\0';
}

sq_err auth_register(Db *db, const char *email, const char *password,
                     const char *role, const char *activation_code,
                     const char *expected_code, User *out)
{
    char hash[SQ_HASH_LEN + 1];
    char norm[SQ_MAX_EMAIL + 1];
    size_t elen;
    sq_err r;

    if (!auth_valid_email(email) || !auth_valid_password(password) || role == NULL)
        return SQ_ERR_BAD_REQUEST;
    if (strcmp(role, "client") != 0 && strcmp(role, "service") != 0)
        return SQ_ERR_BAD_REQUEST;
    if (strcmp(role, "service") == 0 && expected_code != NULL && expected_code[0]) {
        elen = strlen(expected_code);
        if (activation_code == NULL || strlen(activation_code) != elen ||
            !ct_equal(expected_code, activation_code, elen))
            return SQ_ERR_FORBIDDEN;
    }
    lower_copy(norm, sizeof(norm), email);
    if (auth_hash_password(password, hash) != 0) return SQ_ERR_INTERNAL;
    r = db_user_create(db, norm, hash, role, NULL);
    if (r != SQ_OK) return r;
    return db_user_by_email(db, norm, out);
}

sq_err auth_login(Db *db, const char *email, const char *password,
                  int64_t now, User *out)
{
    char norm[SQ_MAX_EMAIL + 1];
    User u;
    sq_err r;
    int ok;

    if (email == NULL || password == NULL || email[0] == '\0' ||
        strlen(email) > SQ_MAX_EMAIL || strlen(password) > SQ_MAX_PASSWORD)
        return SQ_ERR_BAD_REQUEST;
    lower_copy(norm, sizeof(norm), email);
    if (throttle_locked(norm, now)) return SQ_ERR_TOO_MANY;

    r = db_user_by_email(db, norm, &u);
    if (r == SQ_OK) {
        ok = auth_check_password(u.password_hash, password);
    } else if (r == SQ_ERR_NOT_FOUND) {
        /* same cost as a real check; result deliberately ignored */
        (void)auth_check_password(g_dummy_hash, password);
        ok = 0;
    } else {
        return r;
    }
    if (!ok) {
        throttle_fail(norm, now);
        return SQ_ERR_UNAUTHORIZED;
    }
    throttle_clear(norm);
    *out = u;
    return SQ_OK;
}
