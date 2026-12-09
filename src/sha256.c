/* sha256.c - SHA-256 (FIPS 180-4), HMAC (RFC 2104), PBKDF2 (RFC 8018) */
#ifdef _WIN32
#define _CRT_RAND_S            /* rand_s(): must come before any CRT header */
#endif
#include "sha256.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
    0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void compress(uint32_t s[8], const unsigned char *p)
{
    uint32_t w[64], a, b, c, d, e, f, g, h, t1, t2;
    int i;

    for (i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 |
               (uint32_t)p[4 * i + 2] << 8 | (uint32_t)p[4 * i + 3];
    for (i = 16; i < 64; i++) {
        uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    a = s[0]; b = s[1]; c = s[2]; d = s[3];
    e = s[4]; f = s[5]; g = s[6]; h = s[7];
    for (i = 0; i < 64; i++) {
        t1 = h + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
        t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    s[0] += a; s[1] += b; s[2] += c; s[3] += d;
    s[4] += e; s[5] += f; s[6] += g; s[7] += h;
}

void sha256_init(Sha256 *c)
{
    static const uint32_t iv[8] = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
    };
    memcpy(c->state, iv, sizeof(iv));
    c->length = 0;
    c->used = 0;
}

void sha256_update(Sha256 *c, const void *data, size_t len)
{
    const unsigned char *p = data;
    size_t take;

    c->length += len;
    while (len > 0) {
        if (c->used == 0 && len >= SHA256_BLOCK) {     /* whole block: no copy */
            compress(c->state, p);
            p += SHA256_BLOCK;
            len -= SHA256_BLOCK;
            continue;
        }
        take = SHA256_BLOCK - c->used;
        if (take > len) take = len;
        memcpy(c->buf + c->used, p, take);
        c->used += take;
        p += take;
        len -= take;
        if (c->used == SHA256_BLOCK) {
            compress(c->state, c->buf);
            c->used = 0;
        }
    }
}

void sha256_final(Sha256 *c, unsigned char out[SHA256_DIGEST])
{
    uint64_t bits = c->length * 8;
    int i;

    c->buf[c->used++] = 0x80;
    if (c->used > 56) {
        memset(c->buf + c->used, 0, SHA256_BLOCK - c->used);
        compress(c->state, c->buf);
        c->used = 0;
    }
    memset(c->buf + c->used, 0, 56 - c->used);
    for (i = 0; i < 8; i++) c->buf[56 + i] = (unsigned char)(bits >> (56 - 8 * i));
    compress(c->state, c->buf);
    for (i = 0; i < 8; i++) {
        out[4 * i]     = (unsigned char)(c->state[i] >> 24);
        out[4 * i + 1] = (unsigned char)(c->state[i] >> 16);
        out[4 * i + 2] = (unsigned char)(c->state[i] >> 8);
        out[4 * i + 3] = (unsigned char)(c->state[i]);
    }
    secure_zero(c, sizeof(*c));
}

void sha256(const void *data, size_t len, unsigned char out[SHA256_DIGEST])
{
    Sha256 c;
    sha256_init(&c);
    sha256_update(&c, data, len);
    sha256_final(&c, out);
}

/* HMAC with precomputed inner/outer states, so PBKDF2 does not rehash the
 * key on every iteration. */
typedef struct { Sha256 inner, outer; } HmacKey;

static void hmac_setup(HmacKey *h, const void *key, size_t key_len)
{
    unsigned char k[SHA256_BLOCK], pad[SHA256_BLOCK];
    int i;

    memset(k, 0, sizeof(k));
    if (key_len > SHA256_BLOCK) sha256(key, key_len, k);
    else memcpy(k, key, key_len);
    for (i = 0; i < SHA256_BLOCK; i++) pad[i] = k[i] ^ 0x36;
    sha256_init(&h->inner);
    sha256_update(&h->inner, pad, SHA256_BLOCK);
    for (i = 0; i < SHA256_BLOCK; i++) pad[i] = k[i] ^ 0x5c;
    sha256_init(&h->outer);
    sha256_update(&h->outer, pad, SHA256_BLOCK);
    secure_zero(k, sizeof(k));
    secure_zero(pad, sizeof(pad));
}

static void hmac_run(const HmacKey *h, const void *msg, size_t len,
                     unsigned char out[SHA256_DIGEST])
{
    Sha256 c = h->inner;
    unsigned char ih[SHA256_DIGEST];
    sha256_update(&c, msg, len);
    sha256_final(&c, ih);
    c = h->outer;
    sha256_update(&c, ih, sizeof(ih));
    sha256_final(&c, out);
}

void hmac_sha256(const void *key, size_t key_len, const void *msg, size_t msg_len,
                 unsigned char out[SHA256_DIGEST])
{
    HmacKey h;
    hmac_setup(&h, key, key_len);
    hmac_run(&h, msg, msg_len, out);
    secure_zero(&h, sizeof(h));
}

void pbkdf2_sha256(const void *password, size_t pw_len,
                   const void *salt, size_t salt_len,
                   uint32_t iterations, unsigned char *out, size_t out_len)
{
    HmacKey h;
    Sha256 c;
    unsigned char u[SHA256_DIGEST], t[SHA256_DIGEST], ctr[4];
    uint32_t block = 1, it;
    size_t take, i;

    hmac_setup(&h, password, pw_len);
    while (out_len > 0) {
        ctr[0] = (unsigned char)(block >> 24); ctr[1] = (unsigned char)(block >> 16);
        ctr[2] = (unsigned char)(block >> 8);  ctr[3] = (unsigned char)block;
        /* U1 = HMAC(P, S || INT(i)) */
        c = h.inner;
        sha256_update(&c, salt, salt_len);
        sha256_update(&c, ctr, 4);
        sha256_final(&c, u);
        c = h.outer;
        sha256_update(&c, u, sizeof(u));
        sha256_final(&c, u);
        memcpy(t, u, sizeof(t));
        for (it = 1; it < iterations; it++) {      /* Uj = HMAC(P, Uj-1) */
            hmac_run(&h, u, sizeof(u), u);
            for (i = 0; i < SHA256_DIGEST; i++) t[i] ^= u[i];
        }
        take = out_len < SHA256_DIGEST ? out_len : SHA256_DIGEST;
        memcpy(out, t, take);
        out += take;
        out_len -= take;
        block++;
    }
    secure_zero(&h, sizeof(h));
    secure_zero(u, sizeof(u));
    secure_zero(t, sizeof(t));
}

void to_hex(const unsigned char *bin, size_t len, char *hex)
{
    static const char digits[] = "0123456789abcdef";
    size_t i;
    for (i = 0; i < len; i++) {
        hex[2 * i] = digits[bin[i] >> 4];
        hex[2 * i + 1] = digits[bin[i] & 15];
    }
    hex[2 * len] = '\0';
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int from_hex(const char *hex, unsigned char *bin, size_t cap, size_t *len_out)
{
    size_t n = strlen(hex), i;
    int hi, lo;
    if (n % 2 != 0 || n / 2 > cap) return -1;
    for (i = 0; i < n / 2; i++) {
        hi = hexval(hex[2 * i]);
        lo = hexval(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) return -1;
        bin[i] = (unsigned char)(hi << 4 | lo);
    }
    if (len_out) *len_out = n / 2;
    return 0;
}

int ct_equal(const void *a, const void *b, size_t len)
{
    const volatile unsigned char *x = a, *y = b;
    unsigned char diff = 0;
    size_t i;
    for (i = 0; i < len; i++) diff |= x[i] ^ y[i];
    return diff == 0;
}

void secure_zero(void *p, size_t len)
{
    volatile unsigned char *v = p;
    while (len--) *v++ = 0;
}

int random_bytes(void *buf, size_t len)
{
#ifdef _WIN32
    unsigned char *p = buf;
    unsigned int r;
    size_t i;
    for (i = 0; i < len; i++) {
        if (rand_s(&r) != 0) return -1;
        p[i] = (unsigned char)r;
    }
    return 0;
#else
    FILE *f = fopen("/dev/urandom", "rb");
    size_t got;
    if (f == NULL) return -1;
    got = fread(buf, 1, len, f);
    fclose(f);
    return got == len ? 0 : -1;
#endif
}
