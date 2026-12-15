#include "ngm_crypto.h"
#include "ngm_protocol.h"
#include "ngm_sha256.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#  include <windows.h>
#  include <bcrypt.h>
#elif defined(__FreeBSD__) || defined(NGM_PS5)
#  include <sys/types.h>
#  include <sys/sysctl.h>
#endif

/* ------------------------------------------------------------ X25519
 * Montgomery ladder over GF(2^255-19), 16 limbs of 16 bits (the approach
 * of TweetNaCl, public domain). Constant time: no branches on secrets. */

typedef int64_t gf[16];

static const gf GF_121665 = {0xDB41, 1};

static void car25519(gf o) {
    int i;
    int64_t c;
    for (i = 0; i < 16; i++) {
        o[i] += (int64_t)1 << 16;
        c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c * 65536;
    }
}

static void sel25519(gf p, gf q, int b) {
    int64_t t, c = ~(int64_t)(b - 1);
    int i;
    for (i = 0; i < 16; i++) {
        t = c & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

static void pack25519(uint8_t *o, const gf n) {
    int i, j, b;
    gf m, t;
    for (i = 0; i < 16; i++) t[i] = n[i];
    car25519(t);
    car25519(t);
    car25519(t);
    for (j = 0; j < 2; j++) {
        m[0] = t[0] - 0xffed;
        for (i = 1; i < 15; i++) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        b = (int)((m[15] >> 16) & 1);
        m[14] &= 0xffff;
        sel25519(t, m, 1 - b);
    }
    for (i = 0; i < 16; i++) {
        o[2 * i] = (uint8_t)(t[i] & 0xff);
        o[2 * i + 1] = (uint8_t)(t[i] >> 8);
    }
}

static void unpack25519(gf o, const uint8_t *n) {
    int i;
    for (i = 0; i < 16; i++) o[i] = n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
    o[15] &= 0x7fff;
}

static void fadd(gf o, const gf a, const gf b) { int i; for (i = 0; i < 16; i++) o[i] = a[i] + b[i]; }
static void fsub(gf o, const gf a, const gf b) { int i; for (i = 0; i < 16; i++) o[i] = a[i] - b[i]; }

static void fmul(gf o, const gf a, const gf b) {
    int64_t t[31];
    int i, j;
    for (i = 0; i < 31; i++) t[i] = 0;
    for (i = 0; i < 16; i++)
        for (j = 0; j < 16; j++) t[i + j] += a[i] * b[j];
    for (i = 0; i < 15; i++) t[i] += 38 * t[i + 16];
    for (i = 0; i < 16; i++) o[i] = t[i];
    car25519(o);
    car25519(o);
}

static void fsq(gf o, const gf a) { fmul(o, a, a); }

static void inv25519(gf o, const gf in) {
    gf c;
    int a;
    for (a = 0; a < 16; a++) c[a] = in[a];
    for (a = 253; a >= 0; a--) {
        fsq(c, c);
        if (a != 2 && a != 4) fmul(c, c, in);
    }
    for (a = 0; a < 16; a++) o[a] = c[a];
}

void ngm_x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]) {
    uint8_t z[32];
    gf x, a, b, c, d, e, f;
    int i;
    int64_t r;
    for (i = 0; i < 31; i++) z[i] = scalar[i];
    z[31] = (uint8_t)((scalar[31] & 127) | 64);
    z[0] &= 248;
    unpack25519(x, point);
    for (i = 0; i < 16; i++) {
        b[i] = x[i];
        d[i] = a[i] = c[i] = 0;
    }
    a[0] = d[0] = 1;
    for (i = 254; i >= 0; --i) {
        r = (z[i >> 3] >> (i & 7)) & 1;
        sel25519(a, b, (int)r);
        sel25519(c, d, (int)r);
        fadd(e, a, c);
        fsub(a, a, c);
        fadd(c, b, d);
        fsub(b, b, d);
        fsq(d, e);
        fsq(f, a);
        fmul(a, c, a);
        fmul(c, b, e);
        fadd(e, a, c);
        fsub(a, a, c);
        fsq(b, a);
        fsub(c, d, f);
        fmul(a, c, GF_121665);
        fadd(a, a, d);
        fmul(c, c, a);
        fmul(a, d, f);
        fmul(d, b, x);
        fsq(b, e);
        sel25519(a, b, (int)r);
        sel25519(c, d, (int)r);
    }
    inv25519(c, c);
    fmul(a, a, c);
    pack25519(out, a);
    memset(z, 0, sizeof(z));
}

void ngm_x25519_base(uint8_t out[32], const uint8_t scalar[32]) {
    static const uint8_t nine[32] = {9};
    ngm_x25519(out, scalar, nine);
}

/* ------------------------------------------------------------ ChaCha20 */

#define ROTL(v, n) (((v) << (n)) | ((v) >> (32 - (n))))
#define QR(a, b, c, d) \
    a += b; d ^= a; d = ROTL(d, 16); \
    c += d; b ^= c; b = ROTL(b, 12); \
    a += b; d ^= a; d = ROTL(d, 8);  \
    c += d; b ^= c; b = ROTL(b, 7)

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

static void chacha_block(uint8_t out[64], const uint8_t key[32], uint32_t counter, const uint8_t nonce[12]) {
    uint32_t s[16], x[16];
    int i;
    s[0] = 0x61707865; s[1] = 0x3320646e; s[2] = 0x79622d32; s[3] = 0x6b206574;
    for (i = 0; i < 8; i++) s[4 + i] = le32(key + 4 * i);
    s[12] = counter;
    for (i = 0; i < 3; i++) s[13 + i] = le32(nonce + 4 * i);
    for (i = 0; i < 16; i++) x[i] = s[i];
    for (i = 0; i < 10; i++) {
        QR(x[0], x[4], x[8], x[12]); QR(x[1], x[5], x[9], x[13]);
        QR(x[2], x[6], x[10], x[14]); QR(x[3], x[7], x[11], x[15]);
        QR(x[0], x[5], x[10], x[15]); QR(x[1], x[6], x[11], x[12]);
        QR(x[2], x[7], x[8], x[13]); QR(x[3], x[4], x[9], x[14]);
    }
    for (i = 0; i < 16; i++) put32(out + 4 * i, x[i] + s[i]);
}

static void chacha_xor(uint8_t *out, const uint8_t *in, size_t len, const uint8_t key[32], uint32_t counter, const uint8_t nonce[12]) {
    uint8_t ks[64];
    size_t i, n;
    while (len) {
        chacha_block(ks, key, counter++, nonce);
        n = len < 64 ? len : 64;
        for (i = 0; i < n; i++) out[i] = in[i] ^ ks[i];
        out += n;
        in += n;
        len -= n;
    }
}

/* ------------------------------------------------------------ Poly1305
 * 26-bit limbs (the approach of poly1305-donna, public domain). */

typedef struct poly {
    uint32_t r[5], h[5], pad[4];
    uint8_t buf[16];
    size_t used;
} poly;

static void poly_init(poly *p, const uint8_t key[32]) {
    p->r[0] = le32(key + 0) & 0x3ffffff;
    p->r[1] = (le32(key + 3) >> 2) & 0x3ffff03;
    p->r[2] = (le32(key + 6) >> 4) & 0x3ffc0ff;
    p->r[3] = (le32(key + 9) >> 6) & 0x3f03fff;
    p->r[4] = (le32(key + 12) >> 8) & 0x00fffff;
    memset(p->h, 0, sizeof(p->h));
    p->pad[0] = le32(key + 16); p->pad[1] = le32(key + 20);
    p->pad[2] = le32(key + 24); p->pad[3] = le32(key + 28);
    p->used = 0;
}

static void poly_block(poly *p, const uint8_t m[16], uint32_t hibit) {
    uint32_t r0 = p->r[0], r1 = p->r[1], r2 = p->r[2], r3 = p->r[3], r4 = p->r[4];
    uint32_t s1 = r1 * 5, s2 = r2 * 5, s3 = r3 * 5, s4 = r4 * 5;
    uint32_t h0 = p->h[0], h1 = p->h[1], h2 = p->h[2], h3 = p->h[3], h4 = p->h[4], c;
    uint64_t d0, d1, d2, d3, d4;
    h0 += le32(m + 0) & 0x3ffffff;
    h1 += (le32(m + 3) >> 2) & 0x3ffffff;
    h2 += (le32(m + 6) >> 4) & 0x3ffffff;
    h3 += (le32(m + 9) >> 6) & 0x3ffffff;
    h4 += (le32(m + 12) >> 8) | hibit;
    d0 = (uint64_t)h0 * r0 + (uint64_t)h1 * s4 + (uint64_t)h2 * s3 + (uint64_t)h3 * s2 + (uint64_t)h4 * s1;
    d1 = (uint64_t)h0 * r1 + (uint64_t)h1 * r0 + (uint64_t)h2 * s4 + (uint64_t)h3 * s3 + (uint64_t)h4 * s2;
    d2 = (uint64_t)h0 * r2 + (uint64_t)h1 * r1 + (uint64_t)h2 * r0 + (uint64_t)h3 * s4 + (uint64_t)h4 * s3;
    d3 = (uint64_t)h0 * r3 + (uint64_t)h1 * r2 + (uint64_t)h2 * r1 + (uint64_t)h3 * r0 + (uint64_t)h4 * s4;
    d4 = (uint64_t)h0 * r4 + (uint64_t)h1 * r3 + (uint64_t)h2 * r2 + (uint64_t)h3 * r1 + (uint64_t)h4 * r0;
    c = (uint32_t)(d0 >> 26); h0 = (uint32_t)d0 & 0x3ffffff;
    d1 += c; c = (uint32_t)(d1 >> 26); h1 = (uint32_t)d1 & 0x3ffffff;
    d2 += c; c = (uint32_t)(d2 >> 26); h2 = (uint32_t)d2 & 0x3ffffff;
    d3 += c; c = (uint32_t)(d3 >> 26); h3 = (uint32_t)d3 & 0x3ffffff;
    d4 += c; c = (uint32_t)(d4 >> 26); h4 = (uint32_t)d4 & 0x3ffffff;
    h0 += c * 5; c = h0 >> 26; h0 &= 0x3ffffff;
    h1 += c;
    p->h[0] = h0; p->h[1] = h1; p->h[2] = h2; p->h[3] = h3; p->h[4] = h4;
}

static void poly_update(poly *p, const uint8_t *m, size_t len) {
    while (len) {
        size_t n = 16 - p->used < len ? 16 - p->used : len;
        memcpy(p->buf + p->used, m, n);
        p->used += n;
        m += n;
        len -= n;
        if (p->used == 16) {
            poly_block(p, p->buf, 1u << 24);
            p->used = 0;
        }
    }
}

/* AEAD pads every part to 16 bytes. */
static void poly_pad16(poly *p) {
    static const uint8_t zero[16] = {0};
    if (p->used) poly_update(p, zero, 16 - p->used);
}

static void poly_finish(poly *p, uint8_t tag[16]) {
    uint32_t h0, h1, h2, h3, h4, c, g0, g1, g2, g3, g4, mask;
    uint64_t f;
    if (p->used) {
        size_t i;
        p->buf[p->used] = 1;
        for (i = p->used + 1; i < 16; i++) p->buf[i] = 0;
        poly_block(p, p->buf, 0);
    }
    h0 = p->h[0]; h1 = p->h[1]; h2 = p->h[2]; h3 = p->h[3]; h4 = p->h[4];
    c = h1 >> 26; h1 &= 0x3ffffff; h2 += c;
    c = h2 >> 26; h2 &= 0x3ffffff; h3 += c;
    c = h3 >> 26; h3 &= 0x3ffffff; h4 += c;
    c = h4 >> 26; h4 &= 0x3ffffff; h0 += c * 5;
    c = h0 >> 26; h0 &= 0x3ffffff; h1 += c;
    g0 = h0 + 5; c = g0 >> 26; g0 &= 0x3ffffff;
    g1 = h1 + c; c = g1 >> 26; g1 &= 0x3ffffff;
    g2 = h2 + c; c = g2 >> 26; g2 &= 0x3ffffff;
    g3 = h3 + c; c = g3 >> 26; g3 &= 0x3ffffff;
    g4 = h4 + c - (1u << 26);
    mask = (g4 >> 31) - 1;
    g0 &= mask; g1 &= mask; g2 &= mask; g3 &= mask; g4 &= mask;
    mask = ~mask;
    h0 = (h0 & mask) | g0; h1 = (h1 & mask) | g1; h2 = (h2 & mask) | g2; h3 = (h3 & mask) | g3; h4 = (h4 & mask) | g4;
    h0 = h0 | (h1 << 26);
    h1 = (h1 >> 6) | (h2 << 20);
    h2 = (h2 >> 12) | (h3 << 14);
    h3 = (h3 >> 18) | (h4 << 8);
    f = (uint64_t)h0 + p->pad[0]; h0 = (uint32_t)f;
    f = (uint64_t)h1 + p->pad[1] + (f >> 32); h1 = (uint32_t)f;
    f = (uint64_t)h2 + p->pad[2] + (f >> 32); h2 = (uint32_t)f;
    f = (uint64_t)h3 + p->pad[3] + (f >> 32); h3 = (uint32_t)f;
    put32(tag, h0); put32(tag + 4, h1); put32(tag + 8, h2); put32(tag + 12, h3);
    memset(p, 0, sizeof(*p));
}

static void aead_tag(uint8_t tag[16], const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t aad_len,
                     const uint8_t *ct, size_t len) {
    uint8_t block[64], lens[16];
    poly p;
    chacha_block(block, key, 0, nonce); /* the one-time Poly1305 key */
    poly_init(&p, block);
    poly_update(&p, aad, aad_len);
    poly_pad16(&p);
    poly_update(&p, ct, len);
    poly_pad16(&p);
    put32(lens, (uint32_t)aad_len); put32(lens + 4, (uint32_t)((uint64_t)aad_len >> 32));
    put32(lens + 8, (uint32_t)len); put32(lens + 12, (uint32_t)((uint64_t)len >> 32));
    poly_update(&p, lens, 16);
    poly_finish(&p, tag);
    memset(block, 0, sizeof(block));
}

void ngm_aead_seal(uint8_t *out, const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t aad_len,
                   const uint8_t *in, size_t len) {
    chacha_xor(out, in, len, key, 1, nonce);
    aead_tag(out + len, key, nonce, aad, aad_len, out, len);
}

int ngm_aead_open(uint8_t *out, const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t aad_len,
                  const uint8_t *in, size_t len) {
    uint8_t tag[16], diff = 0;
    int i;
    if (len < 16) return -1;
    len -= 16;
    aead_tag(tag, key, nonce, aad, aad_len, in, len);
    for (i = 0; i < 16; i++) diff |= (uint8_t)(tag[i] ^ in[len + i]);
    if (diff) return -1;
    chacha_xor(out, in, len, key, 1, nonce);
    return 0;
}

static void put_u32le(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

static void session_nonce(uint8_t nonce[12], uint32_t dir, uint64_t counter) {
    put_u32le(nonce, dir);
    put_u32le(nonce + 4, (uint32_t)counter);
    put_u32le(nonce + 8, (uint32_t)(counter >> 32));
}

int ngm_session_keys(const uint8_t my_secret[32], const uint8_t share[32], const uint8_t server_key[32], uint32_t token,
                     const uint8_t confirm[16], uint8_t c2s[32], uint8_t s2c[32]) {
    static const uint8_t zero[32] = {0};
    uint8_t ikm[32 * 5 + 4], prk[32], tag[32], diff = 0;
    int i;
    ngm_x25519(ikm, my_secret, share);
    ngm_x25519(ikm + 32, my_secret, server_key);
    if (!memcmp(ikm, zero, 32) || !memcmp(ikm + 32, zero, 32)) return -1; /* low-order key */
    ngm_x25519_base(ikm + 64, my_secret);
    memcpy(ikm + 96, share, 32);
    memcpy(ikm + 128, server_key, 32);
    put_u32le(ikm + 160, token);
    ngm_hmac_sha256("NGM5", 4, ikm, sizeof(ikm), prk);
    ngm_hmac_sha256(prk, 32, "confirm", 7, tag);
    for (i = 0; i < 16; i++) diff |= (uint8_t)(tag[i] ^ confirm[i]);
    if (!diff) {
        ngm_hmac_sha256(prk, 32, "c2s", 3, c2s);
        ngm_hmac_sha256(prk, 32, "s2c", 3, s2c);
    }
    memset(ikm, 0, sizeof(ikm));
    memset(prk, 0, sizeof(prk));
    return diff ? -1 : 0;
}

void ngm_session_seal(uint8_t *out, const uint8_t key[32], uint32_t dir, uint32_t token, uint64_t counter,
                      const uint8_t *packet, size_t len) {
    uint8_t nonce[12];
    out[0] = 'N'; out[1] = 'G'; out[2] = NGM_PROTOCOL_VERSION; out[3] = NGM_PKT_SEALED;
    put_u32le(out + 4, token);
    put_u32le(out + 8, (uint32_t)counter);
    put_u32le(out + 12, (uint32_t)(counter >> 32));
    session_nonce(nonce, dir, counter);
    ngm_aead_seal(out + 16, key, nonce, out, 16, packet, len);
}

int ngm_session_open(uint8_t *out, const uint8_t key[32], uint32_t dir, const uint8_t *buf, size_t n, uint64_t *counter) {
    uint8_t nonce[12];
    uint64_t ctr = 0;
    int i;
    if (n < 32 || buf[0] != 'N' || buf[1] != 'G' || buf[2] != NGM_PROTOCOL_VERSION || buf[3] != NGM_PKT_SEALED) return -1;
    for (i = 15; i >= 8; i--) ctr = (ctr << 8) | buf[i];
    session_nonce(nonce, dir, ctr);
    if (ngm_aead_open(out, key, nonce, buf, 16, buf + 16, n - 16) != 0) return -1;
    if (counter) *counter = ctr;
    return (int)(n - 32);
}

void ngm_key_fingerprint(const uint8_t key[32], char out[40]) {
    static const char h[] = "0123456789abcdef";
    uint8_t d[32];
    int i, o = 0;
    ngm_sha256_digest(key, 32, d);
    for (i = 0; i < 16; i++) {
        if (i && !(i & 1)) out[o++] = ':';
        out[o++] = h[d[i] >> 4];
        out[o++] = h[d[i] & 15];
    }
    out[o] = 0;
}

/* ------------------------------------------------------------ random */

int ngm_random(void *buf, size_t len) {
#ifdef _WIN32
    return BCryptGenRandom(NULL, (PUCHAR)buf, (ULONG)len, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0 ? 0 : -1;
#else
#if defined(__FreeBSD__) || defined(NGM_PS5)
    /* The PS5 kernel is FreeBSD: kern.arandom works inside a payload, where
       /dev/urandom may not be reachable. At most 256 bytes per call. */
    {
        int mib[2] = {CTL_KERN, KERN_ARND};
        uint8_t *p = (uint8_t *)buf;
        size_t left = len;
        while (left) {
            size_t n = left < 256 ? left : 256;
            if (sysctl(mib, 2, p, &n, NULL, 0) != 0 || n == 0) break;
            p += n;
            left -= n;
        }
        if (!left) return 0;
    }
#endif
    {
        FILE *f = fopen("/dev/urandom", "rb");
        size_t n = 0;
        if (!f) return -1;
        n = fread(buf, 1, len, f);
        fclose(f);
        return n == len ? 0 : -1;
    }
#endif
}
