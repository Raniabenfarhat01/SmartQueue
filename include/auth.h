/* auth.h - accounts, password hashing (PBKDF2-HMAC-SHA256) and login
 * throttling. Pure C: see sha256.h. */
#ifndef SQ_AUTH_H
#define SQ_AUTH_H

#include "common.h"
#include "db.h"

#define SQ_MAX_FAILURES  5                 /* per e-mail */
#define SQ_LOCK_SECONDS  (15 * 60)
#define SQ_PBKDF2_ITER   100000            /* normal cost */
#define SQ_PBKDF2_FAST   1000              /* tests only */

/* fast != 0 uses a minimal hashing cost (tests only). 0, -1 on error. */
int  auth_init(int fast);
void auth_shutdown(void);

int auth_valid_email(const char *email);
int auth_valid_password(const char *password);

/* Builds a self-describing hash string "pbkdf2-sha256$iter$salt$hash"
 * (fits in SQ_HASH_LEN + 1). 0, or -1 if no random source. */
int auth_hash_password(const char *password, char out[SQ_HASH_LEN + 1]);
/* 1 if `password` matches the stored hash string. */
int auth_check_password(const char *stored, const char *password);

/* activation_code must match expected_code for role "service" when
 * expected_code is set (NULL/empty expected_code => no code needed). */
sq_err auth_register(Db *db, const char *email, const char *password,
                     const char *role, const char *activation_code,
                     const char *expected_code, User *out);

/* SQ_ERR_UNAUTHORIZED on a wrong e-mail/password, SQ_ERR_TOO_MANY when
 * the e-mail is locked after too many failures. */
sq_err auth_login(Db *db, const char *email, const char *password,
                  int64_t now, User *out);

#endif
