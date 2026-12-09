/* sha256.h - SHA-256, HMAC-SHA256 and PBKDF2-HMAC-SHA256 in plain C.
 * Replaces libsodium: the desktop version has no external dependency
 * besides raylib. Implementation follows FIPS 180-4 and RFC 2104 / 8018. */
#ifndef SQ_SHA256_H
#define SQ_SHA256_H

#include <stddef.h>
#include <stdint.h>

#define SHA256_DIGEST 32
#define SHA256_BLOCK  64

typedef struct {
    uint32_t state[8];
    uint64_t length;              /* total bytes hashed */
    unsigned char buf[SHA256_BLOCK];
    size_t used;                  /* bytes waiting in buf */
} Sha256;

void sha256_init(Sha256 *c);
void sha256_update(Sha256 *c, const void *data, size_t len);
void sha256_final(Sha256 *c, unsigned char out[SHA256_DIGEST]);
void sha256(const void *data, size_t len, unsigned char out[SHA256_DIGEST]);

void hmac_sha256(const void *key, size_t key_len, const void *msg, size_t msg_len,
                 unsigned char out[SHA256_DIGEST]);

/* Derives out_len bytes from password + salt (RFC 8018, section 5.2). */
void pbkdf2_sha256(const void *password, size_t pw_len,
                   const void *salt, size_t salt_len,
                   uint32_t iterations, unsigned char *out, size_t out_len);

/* Lowercase hex; `hex` must hold 2*len+1 bytes. */
void to_hex(const unsigned char *bin, size_t len, char *hex);
/* Returns 0, or -1 on a bad character / odd length / too long. */
int  from_hex(const char *hex, unsigned char *bin, size_t cap, size_t *len_out);

/* Compares in time independent of where the buffers differ. 1 if equal. */
int  ct_equal(const void *a, const void *b, size_t len);
/* Fills buf with random bytes from the OS (/dev/urandom, or BCrypt/rand_s
 * on Windows). Returns 0, or -1 if no secure source is available. */
int  random_bytes(void *buf, size_t len);
/* Overwrites memory in a way the compiler cannot optimise away. */
void secure_zero(void *p, size_t len);

#endif
