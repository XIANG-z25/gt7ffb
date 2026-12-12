// SPDX-License-Identifier: GPL-2.0-only
// Minimal Salsa20/20 (256-bit key, 64-bit nonce) and the GT7 telemetry packet cipher.
#pragma once
#include <stdint.h>
#include <string.h>
#include <stddef.h>

namespace s20 {

static inline uint32_t rotl(uint32_t v, int c) { return (v << c) | (v >> (32 - c)); }
static inline uint32_t ld32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void core(uint8_t out[64], const uint32_t in[16]) {
    uint32_t x[16];
    memcpy(x, in, sizeof x);
    for (int i = 0; i < 10; i++) {
        x[ 4] ^= rotl(x[ 0] + x[12],  7); x[ 8] ^= rotl(x[ 4] + x[ 0],  9);
        x[12] ^= rotl(x[ 8] + x[ 4], 13); x[ 0] ^= rotl(x[12] + x[ 8], 18);
        x[ 9] ^= rotl(x[ 5] + x[ 1],  7); x[13] ^= rotl(x[ 9] + x[ 5],  9);
        x[ 1] ^= rotl(x[13] + x[ 9], 13); x[ 5] ^= rotl(x[ 1] + x[13], 18);
        x[14] ^= rotl(x[10] + x[ 6],  7); x[ 2] ^= rotl(x[14] + x[10],  9);
        x[ 6] ^= rotl(x[ 2] + x[14], 13); x[10] ^= rotl(x[ 6] + x[ 2], 18);
        x[ 3] ^= rotl(x[15] + x[11],  7); x[ 7] ^= rotl(x[ 3] + x[15],  9);
        x[11] ^= rotl(x[ 7] + x[ 3], 13); x[15] ^= rotl(x[11] + x[ 7], 18);
        x[ 1] ^= rotl(x[ 0] + x[ 3],  7); x[ 2] ^= rotl(x[ 1] + x[ 0],  9);
        x[ 3] ^= rotl(x[ 2] + x[ 1], 13); x[ 0] ^= rotl(x[ 3] + x[ 2], 18);
        x[ 6] ^= rotl(x[ 5] + x[ 4],  7); x[ 7] ^= rotl(x[ 6] + x[ 5],  9);
        x[ 4] ^= rotl(x[ 7] + x[ 6], 13); x[ 5] ^= rotl(x[ 4] + x[ 7], 18);
        x[11] ^= rotl(x[10] + x[ 9],  7); x[ 8] ^= rotl(x[11] + x[10],  9);
        x[ 9] ^= rotl(x[ 8] + x[11], 13); x[10] ^= rotl(x[ 9] + x[ 8], 18);
        x[12] ^= rotl(x[15] + x[14],  7); x[13] ^= rotl(x[12] + x[15],  9);
        x[14] ^= rotl(x[13] + x[12], 13); x[15] ^= rotl(x[14] + x[13], 18);
    }
    for (int i = 0; i < 16; i++) {
        uint32_t v = x[i] + in[i];
        out[4 * i + 0] = (uint8_t)v;
        out[4 * i + 1] = (uint8_t)(v >> 8);
        out[4 * i + 2] = (uint8_t)(v >> 16);
        out[4 * i + 3] = (uint8_t)(v >> 24);
    }
}

// XOR data with the Salsa20 key stream (encrypt == decrypt).
static inline void xor_stream(uint8_t* data, size_t n, const uint8_t key[32], const uint8_t nonce[8]) {
    uint32_t st[16];
    st[0] = 0x61707865; st[5] = 0x3320646e; st[10] = 0x79622d32; st[15] = 0x6b206574;
    for (int i = 0; i < 4; i++) { st[1 + i] = ld32(key + 4 * i); st[11 + i] = ld32(key + 16 + 4 * i); }
    st[6] = ld32(nonce); st[7] = ld32(nonce + 4);
    uint64_t ctr = 0;
    uint8_t ks[64];
    for (size_t off = 0; off < n; off += 64, ctr++) {
        st[8] = (uint32_t)ctr; st[9] = (uint32_t)(ctr >> 32);
        core(ks, st);
        size_t m = (n - off) < 64 ? (n - off) : 64;
        for (size_t i = 0; i < m; i++) data[off + i] ^= ks[i];
    }
}

}  // namespace s20

// GT7 "Simulator Interface": key = first 32 bytes of "Simulator Interface Packet GT7 ver 0.0",
// nonce = (iv ^ typeKey, iv) little endian, iv = uint32 at offset 0x40 of the encrypted packet.
static const uint8_t kGt7Key[32] = {
    'S','i','m','u','l','a','t','o','r',' ','I','n','t','e','r','f',
    'a','c','e',' ','P','a','c','k','e','t',' ','G','T','7',' ','v'};

inline void gt7_nonce(uint32_t iv1, uint32_t xorKey, uint8_t nonce[8]) {
    uint32_t iv2 = iv1 ^ xorKey;
    for (int i = 0; i < 4; i++) { nonce[i] = (uint8_t)(iv2 >> (8 * i)); nonce[4 + i] = (uint8_t)(iv1 >> (8 * i)); }
}

// Decrypts `in` into `out`; true when the GT7 magic ("0S7G") appears.
inline bool gt7_decrypt(const uint8_t* in, size_t n, uint8_t* out, uint32_t xorKey) {
    if (n < 0x44) return false;
    memcpy(out, in, n);
    uint8_t nonce[8];
    gt7_nonce(s20::ld32(in + 0x40), xorKey, nonce);
    s20::xor_stream(out, n, kGt7Key, nonce);
    return s20::ld32(out) == 0x47375330u;
}

// For tests: encrypts a plaintext packet the way GT7 does.
inline void gt7_encrypt(uint8_t* buf, size_t n, uint32_t iv1, uint32_t xorKey) {
    uint8_t nonce[8];
    gt7_nonce(iv1, xorKey, nonce);
    s20::xor_stream(buf, n, kGt7Key, nonce);
    for (int i = 0; i < 4; i++) buf[0x40 + i] = (uint8_t)(iv1 >> (8 * i));
}
