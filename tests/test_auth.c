/* test_auth.c - SHA-256 / HMAC / PBKDF2 against published test vectors,
 * password hashing, registration, login and throttling. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "auth.h"
#include "sha256.h"
#include "test_util.h"

static int hex_is(const unsigned char *bin, size_t len, const char *expected)
{
    char hex[2 * 64 + 1];
    to_hex(bin, len, hex);
    return strcmp(hex, expected) == 0;
}

/* FIPS 180-4 examples */
static void test_sha256(void)
{
    unsigned char d[SHA256_DIGEST];
    Sha256 c;
    char million[1001];
    int i;

    sha256("", 0, d);
    CHECK(hex_is(d, 32, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    sha256("abc", 3, d);
    CHECK(hex_is(d, 32, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    sha256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, d);
    CHECK(hex_is(d, 32, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
    /* one million 'a', fed in uneven chunks */
    memset(million, 'a', sizeof(million));
    sha256_init(&c);
    for (i = 0; i < 1000; i++) sha256_update(&c, million, (i % 2) ? 999 : 1001);
    sha256_final(&c, d);
    CHECK(hex_is(d, 32, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
}

/* RFC 4231 test case 2, RFC 7914 section 11 (PBKDF2-HMAC-SHA256) */
static void test_hmac_pbkdf2(void)
{
    unsigned char d[64];
    hmac_sha256("Jefe", 4, "what do ya want for nothing?", 28, d);
    CHECK(hex_is(d, 32, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));
    pbkdf2_sha256("passwd", 6, "salt", 4, 1, d, 64);
    CHECK(hex_is(d, 64, "55ac046e56e3089fec1691c22544b605f94185216dde0465e68b9d57c20dacbc"
                        "49ca9cccf179b645991664b39d77ef317c71b845b1e30bd509112041d3a19783"));
    pbkdf2_sha256("password", 8, "salt", 4, 4096, d, 32);
    CHECK(hex_is(d, 32, "c5e478d59288c841aa530db6845c4c8d962893a001ce4e11a4963873aa98134a"));
}

static void test_password_hash(void)
{
    char h1[SQ_HASH_LEN + 1], h2[SQ_HASH_LEN + 1];
    CHECK(auth_hash_password("correct horse", h1) == 0);
    CHECK(auth_hash_password("correct horse", h2) == 0);
    CHECK(strncmp(h1, "pbkdf2-sha256$", 14) == 0);
    CHECK(strcmp(h1, h2) != 0);                      /* random salt */
    CHECK(auth_check_password(h1, "correct horse"));
    CHECK(!auth_check_password(h1, "correct horsE"));
    CHECK(!auth_check_password(h1, ""));
    CHECK(!auth_check_password("garbage", "correct horse"));
    CHECK(!auth_check_password("pbkdf2-sha256$0$00$00", "x"));
    CHECK(!auth_check_password(NULL, "x"));
}

static void test_register_login(void)
{
    char path[512];
    const char *tmp = getenv("TMPDIR");
    Db *db;
    User u, v;
    int i;

    snprintf(path, sizeof(path), "%s/sq_test_auth_%ld.db", tmp && tmp[0] ? tmp : "/tmp",
             (long)getpid());
    unlink(path);
    db = db_open(path);
    CHECK(db != NULL);
    if (db == NULL) return;

    CHECK(auth_register(db, "Alice@Example.fr", "motdepasse1", "client", NULL, NULL, &u) == SQ_OK);
    CHECK(strcmp(u.email, "alice@example.fr") == 0 && strcmp(u.role, "client") == 0);
    CHECK(auth_register(db, "alice@example.fr", "autrechose", "client", NULL, NULL, &v)
          == SQ_ERR_CONFLICT);                      /* duplicate, any case */
    CHECK(auth_register(db, "bad-email", "motdepasse1", "client", NULL, NULL, &v)
          == SQ_ERR_BAD_REQUEST);
    CHECK(auth_register(db, "b@example.fr", "court", "client", NULL, NULL, &v)
          == SQ_ERR_BAD_REQUEST);                   /* < 8 characters */
    CHECK(auth_register(db, "b@example.fr", "motdepasse1", "admin", NULL, NULL, &v)
          == SQ_ERR_BAD_REQUEST);
    /* activation code for service accounts */
    CHECK(auth_register(db, "s@example.fr", "motdepasse1", "service", "faux", "1234", &v)
          == SQ_ERR_FORBIDDEN);
    CHECK(auth_register(db, "s@example.fr", "motdepasse1", "service", NULL, "1234", &v)
          == SQ_ERR_FORBIDDEN);
    CHECK(auth_register(db, "s@example.fr", "motdepasse1", "service", "1234", "1234", &v)
          == SQ_OK && strcmp(v.role, "service") == 0);
    CHECK(auth_register(db, "t@example.fr", "motdepasse1", "service", NULL, NULL, &v)
          == SQ_OK);                                /* no code configured */

    /* login: case-insensitive e-mail, exact password */
    CHECK(auth_login(db, "ALICE@example.fr", "motdepasse1", 1000, &v) == SQ_OK && v.id == u.id);
    CHECK(auth_login(db, "alice@example.fr", "mauvais!!", 1000, &v) == SQ_ERR_UNAUTHORIZED);
    CHECK(auth_login(db, "nobody@example.fr", "motdepasse1", 1000, &v) == SQ_ERR_UNAUTHORIZED);
    CHECK(auth_login(db, "", "motdepasse1", 1000, &v) == SQ_ERR_BAD_REQUEST);
    CHECK(auth_login(db, NULL, NULL, 1000, &v) == SQ_ERR_BAD_REQUEST);

    /* throttling: 5 failures lock the account for 15 minutes */
    for (i = 0; i < SQ_MAX_FAILURES; i++)
        CHECK(auth_login(db, "s@example.fr", "wrong-pass", 2000, &v) == SQ_ERR_UNAUTHORIZED);
    CHECK(auth_login(db, "s@example.fr", "motdepasse1", 2001, &v) == SQ_ERR_TOO_MANY);
    CHECK(auth_login(db, "s@example.fr", "motdepasse1", 2000 + SQ_LOCK_SECONDS + 1, &v) == SQ_OK);
    /* another account is not affected */
    CHECK(auth_login(db, "t@example.fr", "motdepasse1", 2001, &v) == SQ_OK);

    /* accounts survive a restart */
    db_close(db);
    db = db_open(path);
    CHECK(db != NULL);
    if (db) {
        CHECK(auth_login(db, "alice@example.fr", "motdepasse1", 3000, &v) == SQ_OK);
        db_close(db);
    }
    unlink(path);
}

int main(void)
{
    if (auth_init(1) != 0) { fprintf(stderr, "auth_init failed\n"); return 1; }
    RUN(test_sha256);
    RUN(test_hmac_pbkdf2);
    RUN(test_password_hash);
    RUN(test_register_login);
    auth_shutdown();
    return REPORT();
}
