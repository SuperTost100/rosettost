/* Known-answer tests for the ARM64 crypto extensions, CRC32 and the feature probes.
 *
 * The code uses the ACLE intrinsics the way real apps do (7-Zip, PuTTY, OpenSSL), and checks the
 * published test vectors: FIPS-197 for AES-128, FIPS 180 for SHA-1, SHA-256 and SHA-512, and the
 * standard CRC-32 and CRC-32C check values. PMULL and the SHA-3 instructions are compared with
 * values computed independently (carry-less products and rotates done bit by bit in Python).
 * Then it asks Windows what the CPU supports, through IsProcessorFeaturePresent and the
 * HKLM\HARDWARE\DESCRIPTION\System\CentralProcessor\0 "CP 4030" value, as 7-Zip does.
 *
 * Built as a Windows ARM64 PE with -march=armv8.2-a+aes+sha2+sha3+crc. Every line prints "ok"
 * or "BAD"; the test requires no "BAD" lines. */

#include <arm_neon.h>
#include <arm_acle.h>

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;

typedef void *HANDLE;
__declspec(dllimport) HANDLE __stdcall GetStdHandle(u32);
__declspec(dllimport) int __stdcall WriteFile(HANDLE, const void *, u32, u32 *, void *);
__declspec(dllimport) void __stdcall ExitProcess(u32);
__declspec(dllimport) int __stdcall IsProcessorFeaturePresent(u32);
__declspec(dllimport) long __stdcall RegOpenKeyExW(HANDLE, const u16 *, u32, u32, HANDLE *);
__declspec(dllimport) long __stdcall RegQueryValueExW(HANDLE, const u16 *, u32 *, u32 *, u8 *, u32 *);
__declspec(dllimport) long __stdcall RegCloseKey(HANDLE);
__declspec(dllimport) long __stdcall RegSetValueExW(HANDLE, const u16 *, u32, u32, const u8 *, u32);
__declspec(dllimport) long __stdcall RegDeleteValueW(HANDLE, const u16 *);
__declspec(dllimport) long __stdcall RegEnumValueW(HANDLE, u32, u16 *, u32 *, u32 *, u32 *, u8 *, u32 *);
__declspec(dllimport) long __stdcall RegEnumKeyExW(HANDLE, u32, u16 *, u32 *, u32 *, u16 *, u32 *, void *);
__declspec(dllimport) long __stdcall RegQueryInfoKeyW(HANDLE, u16 *, u32 *, u32 *, u32 *, u32 *, u32 *, u32 *, u32 *, u32 *, u32 *, void *);

static HANDLE g_out;
static void ws(const char *s) {
    u32 n = 0, w;
    while (s[n]) n++;
    WriteFile(g_out, s, n, &w, 0);
}
static void wx(u64 v) {
    char b[17];
    for (int i = 15; i >= 0; i--) {
        u32 d = v & 15;
        b[i] = (char)(d < 10 ? '0' + d : 'a' + d - 10);
        v >>= 4;
    }
    b[16] = 0;
    ws(b);
}
static int g_bad;
static void check(const char *name, u64 got, u64 want) {
    ws(name);
    ws(got == want ? " ok " : " BAD ");
    wx(got);
    if (got != want) {
        g_bad++;
        ws(" want ");
        wx(want);
    }
    ws("\n");
}
/* Compares `n` bytes with a lowercase hex string. */
static void check_hex(const char *name, const u8 *got, u32 n, const char *want) {
    static const char digits[] = "0123456789abcdef";
    int same = 1;
    for (u32 i = 0; i < n; i++) {
        if (digits[got[i] >> 4] != want[2 * i] || digits[got[i] & 15] != want[2 * i + 1]) same = 0;
    }
    ws(name);
    ws(same ? " ok\n" : " BAD\n");
    if (!same) g_bad++;
}

/* Byte copies with volatile stores, so the compiler cannot turn them into memcpy calls. */
static void copy(u8 *d, const u8 *s, u32 n) {
    for (u32 i = 0; i < n; i++) ((volatile u8 *)d)[i] = s[i];
}

static const u32 K256[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};
static const u32 H256[8] = {
    0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au, 0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
};
static const u64 K512[80] = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
    0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL,
};
static const u64 H512[8] = {
    0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
    0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL, 0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL,
};
static const u8 SBOX[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16,
};

/* ---- AES-128 (FIPS-197 appendix C.1) ---- */
static void aes128_expand(const u8 key[16], uint8x16_t rk[11]) {
    u8 w[176];
    copy(w, key, 16);
    u8 rcon = 1;
    for (int i = 16; i < 176; i += 4) {
        u8 t0 = w[i - 4], t1 = w[i - 3], t2 = w[i - 2], t3 = w[i - 1];
        if (i % 16 == 0) {
            u8 r = t0;
            t0 = (u8)(SBOX[t1] ^ rcon);
            t1 = SBOX[t2];
            t2 = SBOX[t3];
            t3 = SBOX[r];
            rcon = (u8)((rcon << 1) ^ ((rcon >> 7) * 0x1b));
        }
        w[i] = w[i - 16] ^ t0;
        w[i + 1] = w[i - 15] ^ t1;
        w[i + 2] = w[i - 14] ^ t2;
        w[i + 3] = w[i - 13] ^ t3;
    }
    for (int r = 0; r < 11; r++) rk[r] = vld1q_u8(w + 16 * r);
}

static void test_aes(void) {
    static const u8 key[16] = {0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f};
    static const u8 pt[16] = {0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff};
    uint8x16_t rk[11], dk[11];
    aes128_expand(key, rk);
    uint8x16_t b = vld1q_u8(pt);
    for (int r = 0; r < 9; r++) b = vaesmcq_u8(vaeseq_u8(b, rk[r]));
    b = veorq_u8(vaeseq_u8(b, rk[9]), rk[10]);
    u8 ct[16];
    vst1q_u8(ct, b);
    check_hex("aes128_encrypt", ct, 16, "69c4e0d86a7b0430d8cdb78070b4c55a");

    /* Equivalent inverse cipher: round keys in reverse, the middle ones through InvMixColumns. */
    dk[0] = rk[10];
    for (int r = 1; r < 10; r++) dk[r] = vaesimcq_u8(rk[10 - r]);
    dk[10] = rk[0];
    for (int r = 0; r < 9; r++) b = vaesimcq_u8(vaesdq_u8(b, dk[r]));
    b = veorq_u8(vaesdq_u8(b, dk[9]), dk[10]);
    u8 back[16];
    vst1q_u8(back, b);
    check_hex("aes128_decrypt", back, 16, "00112233445566778899aabbccddeeff");
}

/* ---- SHA-1 ---- */
static void sha1_block(u32 st[5], const u8 *p) {
    uint32x4_t abcd = vld1q_u32(st), msg[4];
    u32 e0 = st[4];
    for (int i = 0; i < 4; i++) msg[i] = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(p + 16 * i)));
    static const u32 k[4] = {0x5a827999u, 0x6ed9eba1u, 0x8f1bbcdcu, 0xca62c1d6u};
    uint32x4_t save = abcd;
    for (int i = 0; i < 20; i++) {
        uint32x4_t wk = vaddq_u32(msg[i & 3], vdupq_n_u32(k[i / 5]));
        u32 e1 = vsha1h_u32(vgetq_lane_u32(abcd, 0));
        if (i < 5) abcd = vsha1cq_u32(abcd, e0, wk);
        else if (i < 10 || i >= 15) abcd = vsha1pq_u32(abcd, e0, wk);
        else abcd = vsha1mq_u32(abcd, e0, wk);
        e0 = e1;
        if (i < 16) {
            msg[i & 3] = vsha1su1q_u32(vsha1su0q_u32(msg[i & 3], msg[(i + 1) & 3], msg[(i + 2) & 3]),
                                       msg[(i + 3) & 3]);
        }
    }
    vst1q_u32(st, vaddq_u32(abcd, save));
    st[4] += e0;
}

/* ---- SHA-256 ---- */
static void sha256_block(u32 st[8], const u8 *p) {
    uint32x4_t s0 = vld1q_u32(st), s1 = vld1q_u32(st + 4), msg[4];
    uint32x4_t save0 = s0, save1 = s1;
    for (int i = 0; i < 4; i++) msg[i] = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(p + 16 * i)));
    for (int i = 0; i < 16; i++) {
        uint32x4_t wk = vaddq_u32(msg[i & 3], vld1q_u32(K256 + 4 * i));
        uint32x4_t old0 = s0;
        s0 = vsha256hq_u32(s0, s1, wk);
        s1 = vsha256h2q_u32(s1, old0, wk);
        if (i < 12) {
            msg[i & 3] = vsha256su1q_u32(vsha256su0q_u32(msg[i & 3], msg[(i + 1) & 3]),
                                         msg[(i + 2) & 3], msg[(i + 3) & 3]);
        }
    }
    vst1q_u32(st, vaddq_u32(s0, save0));
    vst1q_u32(st + 4, vaddq_u32(s1, save1));
}

/* ---- SHA-512 (the round structure of Linux's sha512-ce-core.S) ---- */
static void sha512_block(u64 st[8], const u8 *p) {
    static const u8 perm[5][5] = {{0, 1, 2, 3, 4}, {3, 0, 4, 2, 1}, {2, 3, 1, 4, 0}, {4, 2, 0, 1, 3}, {1, 4, 3, 0, 2}};
    uint64x2_t v[5], w[8], save[4];
    for (int i = 0; i < 4; i++) save[i] = v[i] = vld1q_u64(st + 2 * i);
    v[4] = vdupq_n_u64(0);
    for (int i = 0; i < 8; i++) w[i] = vreinterpretq_u64_u8(vrev64q_u8(vld1q_u8(p + 16 * i)));
    for (int k = 0; k < 40; k++) {
        const u8 *r = perm[k % 5];
        int n = k & 7;
        uint64x2_t t5 = vaddq_u64(vld1q_u64(K512 + 2 * k), w[n]);
        uint64x2_t t6 = vextq_u64(v[r[2]], v[r[3]], 1);
        t5 = vextq_u64(t5, t5, 1);
        uint64x2_t t7 = vextq_u64(v[r[1]], v[r[2]], 1);
        v[r[3]] = vaddq_u64(v[r[3]], t5);
        if (k < 32) {
            uint64x2_t t8 = vextq_u64(w[(n + 4) & 7], w[(n + 5) & 7], 1);
            w[n] = vsha512su0q_u64(w[n], w[(n + 1) & 7]);
            v[r[3]] = vsha512hq_u64(v[r[3]], t6, t7);
            w[n] = vsha512su1q_u64(w[n], w[(n + 7) & 7], t8);
        } else {
            v[r[3]] = vsha512hq_u64(v[r[3]], t6, t7);
        }
        v[r[4]] = vaddq_u64(v[r[1]], v[r[3]]);
        v[r[3]] = vsha512h2q_u64(v[r[3]], v[r[1]], v[r[0]]);
    }
    for (int i = 0; i < 4; i++) vst1q_u64(st + 2 * i, vaddq_u64(v[i], save[i]));
}

/* Pads `msg` (`len` bytes, at most 111) into one or two blocks with a big-endian bit length. */
static u32 pad(u8 *buf, const char *msg, u32 len, u32 block, u32 len_bytes) {
    u32 n = (len + 1 + len_bytes + block - 1) / block * block;
    for (u32 i = 0; i < n; i++) ((volatile u8 *)buf)[i] = 0;
    copy(buf, (const u8 *)msg, len);
    buf[len] = 0x80;
    u64 bits = (u64)len * 8;
    for (u32 i = 0; i < 8; i++) buf[n - 1 - i] = (u8)(bits >> (8 * i));
    return n;
}

static void put_be32(u8 *d, const u32 *v, u32 n) {
    for (u32 i = 0; i < n; i++)
        for (u32 j = 0; j < 4; j++) d[4 * i + j] = (u8)(v[i] >> (24 - 8 * j));
}

static void test_sha(void) {
    static const char abc[] = "abc";
    static const char two[] = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    u8 buf[256], out[64];

    u32 s1[5] = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u, 0xc3d2e1f0u};
    pad(buf, abc, 3, 64, 8);
    sha1_block(s1, buf);
    put_be32(out, s1, 5);
    check_hex("sha1_abc", out, 20, "a9993e364706816aba3e25717850c26c9cd0d89d");

    u32 s256[8];
    for (int i = 0; i < 8; i++) s256[i] = H256[i];
    pad(buf, abc, 3, 64, 8);
    sha256_block(s256, buf);
    put_be32(out, s256, 8);
    check_hex("sha256_abc", out, 32, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    for (int i = 0; i < 8; i++) s256[i] = H256[i];
    u32 n = pad(buf, two, 56, 64, 8);
    for (u32 off = 0; off < n; off += 64) sha256_block(s256, buf + off);
    put_be32(out, s256, 8);
    check_hex("sha256_two_blocks", out, 32, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

    u64 s512[8];
    for (int i = 0; i < 8; i++) s512[i] = H512[i];
    pad(buf, abc, 3, 128, 16);
    sha512_block(s512, buf);
    for (u32 i = 0; i < 8; i++)
        for (u32 j = 0; j < 8; j++) out[8 * i + j] = (u8)(s512[i] >> (56 - 8 * j));
    check_hex("sha512_abc", out, 64,
              "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
              "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
}

/* ---- PMULL and the SHA-3 instructions ---- */
static const u64 A[2] = {0x0123456789abcdefULL, 0xfedcba9876543210ULL};
static const u64 B[2] = {0xf0e1d2c3b4a59687ULL, 0x1122334455667788ULL};
static const u64 C[2] = {0x0f0f0f0f0f0f0f0fULL, 0x00ff00ff00ff00ffULL};

static void check_q(const char *name, uint64x2_t v, u64 lo, u64 hi) {
    check(name, vgetq_lane_u64(v, 0) ^ (vgetq_lane_u64(v, 1) * 3), lo ^ (hi * 3));
}

static void test_pmull_sha3(void) {
    uint64x2_t a = vld1q_u64(A), b = vld1q_u64(B), c = vld1q_u64(C);
    poly128_t p = vmull_p64((poly64_t)A[0], (poly64_t)B[0]);
    check("pmull_1q", (u64)p ^ ((u64)(p >> 64) * 3), 0x20cff3c15703840dULL ^ (0x00efd3e17723a42dULL * 3));
    p = vmull_high_p64(vreinterpretq_p64_u64(a), vreinterpretq_p64_u64(b));
    check("pmull2_1q", (u64)p ^ ((u64)(p >> 64) * 3), 0xb79598ecc7a1e880ULL ^ (0x0f0d20347f395058ULL * 3));
    poly16x8_t p8 = vmull_p8(vreinterpret_p8_u64(vget_low_u64(a)), vreinterpret_p8_u64(vget_low_u64(b)));
    check_q("pmull_8h", vreinterpretq_u64_p16(p8), 0x5f1442e768fe750dULL, 0x00f01d03371a2ae9ULL);
    p8 = vmull_high_p8(vreinterpretq_p8_u64(a), vreinterpretq_p8_u64(b));
    check_q("pmull2_8h", vreinterpretq_u64_p16(p8), 0x1b4e1e78097e0880ULL, 0x0f1e1a381d2e2460ULL);
    check_q("eor3", veor3q_u64(a, b, c), 0xfecd98ab32015467ULL, 0xef01892323cd4567ULL);
    check_q("bcax", vbcaxq_u64(a, b, c), 0xf1c395a7390b5d6fULL, 0xefdc899823544510ULL);
    check_q("rax1", vrax1q_u64(a, b), 0xe0e0e0e0e0e0e0e0ULL, 0xdc98dc10dc98dd00ULL);
    check_q("xar", vxarq_u64(a, b, 13), 0xdb478e14bd21e872ULL, 0x2cc77ff44ee11992ULL);
}

/* ---- CRC32 and CRC32C of "123456789", fed in every operand width ---- */
static void test_crc(void) {
    static const u8 s[9] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    u64 d = 0;
    u32 w0 = 0, w1 = 0;
    for (int i = 7; i >= 0; i--) d = (d << 8) | s[i];
    for (int i = 3; i >= 0; i--) {
        w0 = (w0 << 8) | s[i];
        w1 = (w1 << 8) | s[4 + i];
    }
    u32 c = __crc32d(0xffffffffu, d);
    check("crc32x", ~__crc32b(c, s[8]), 0xcbf43926u);
    c = __crc32w(__crc32w(0xffffffffu, w0), w1);
    check("crc32w", ~__crc32b(c, s[8]), 0xcbf43926u);
    c = 0xffffffffu;
    for (int i = 0; i < 8; i += 2) c = __crc32h(c, (u16)(s[i] | (s[i + 1] << 8)));
    check("crc32h", ~__crc32b(c, s[8]), 0xcbf43926u);
    c = __crc32cd(0xffffffffu, d);
    check("crc32cx", ~__crc32cb(c, s[8]), 0xe3069283u);
    c = __crc32cw(__crc32cw(0xffffffffu, w0), w1);
    check("crc32cw", ~__crc32cb(c, s[8]), 0xe3069283u);
    c = 0xffffffffu;
    for (int i = 0; i < 8; i += 2) c = __crc32ch(c, (u16)(s[i] | (s[i + 1] << 8)));
    check("crc32ch", ~__crc32cb(c, s[8]), 0xe3069283u);
}

/* ---- What the app is told about the CPU ---- */
static void test_features(void) {
    /* PF_ARM_V8_CRYPTO, PF_ARM_V8_CRC32, PF_ARM_V81_ATOMIC, PF_ARM_V83_LRCPC, PF_ARM_SHA3 and
     * PF_ARM_SHA512 are implemented; DotProd (43), JSCVT (44), SVE (46), I8MM (66), FP16 (67) and
     * SME (70) are not. */
    u64 present = 0, absent = 0;
    static const u32 yes[] = {19, 29, 30, 31, 34, 45, 64, 65};
    static const u32 no[] = {6, 10, 43, 44, 46, 47, 62, 66, 67, 70};
    for (u32 i = 0; i < sizeof(yes) / sizeof(yes[0]); i++) present += IsProcessorFeaturePresent(yes[i]) ? 1 : 0;
    for (u32 i = 0; i < sizeof(no) / sizeof(no[0]); i++) absent += IsProcessorFeaturePresent(no[i]) ? 0 : 1;
    check("pf_present", present, sizeof(yes) / sizeof(yes[0]));
    check("pf_absent", absent, sizeof(no) / sizeof(no[0]));

    HANDLE hk = 0;
    long st = RegOpenKeyExW((HANDLE)0x80000002ULL, (const u16 *)L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", 0, 0x20019u, &hk);
    check("reg_open_cpu0", (u64)st, 0);
    u64 isar0 = 0;
    u32 type = 0, size = sizeof(isar0);
    st = RegQueryValueExW(hk, (const u16 *)L"CP 4030", 0, &type, (u8 *)&isar0, &size);
    check("reg_cp4030_status", (u64)st | ((u64)type << 8) | ((u64)size << 16), 0 | (11u << 8) | (8u << 16));
    /* AES = 2 (with PMULL), SHA1 = 1, SHA2 = 2 (with SHA-512), CRC32 = 1, Atomic = 2, SHA3 = 1 */
    check("reg_cp4030_aes", (isar0 >> 4) & 15, 2);
    check("reg_cp4030_sha2", (isar0 >> 12) & 15, 2);
    check("reg_cp4030_atomic", (isar0 >> 20) & 15, 2);
    check("reg_cp4030_dotprod", (isar0 >> 44) & 15, 0);
    RegCloseKey(hk);
    st = RegOpenKeyExW((HANDLE)0x80000002ULL, (const u16 *)L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\4096", 0, 0x20019u, &hk);
    check("reg_open_missing_cpu", (u64)st, 2);

    /* The CPU description is read-only: writes and deletes fail and change nothing. */
    st = RegOpenKeyExW((HANDLE)0x80000002ULL, (const u16 *)L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", 0, 0xF003Fu, &hk);
    check("reg_open_cpu0_all_access", (u64)st, 0);
    u64 fake = 0;
    check("reg_set_cp4030_denied", (u64)RegSetValueExW(hk, (const u16 *)L"CP 4030", 0, 11, (const u8 *)&fake, 8), 5);
    check("reg_delete_cp4030_denied", (u64)RegDeleteValueW(hk, (const u16 *)L"CP 4030"), 5);
    u64 again = 0;
    size = sizeof(again);
    st = RegQueryValueExW(hk, (const u16 *)L"CP 4030", 0, &type, (u8 *)&again, &size);
    check("reg_cp4030_unchanged", again ^ ((u64)st << 63), isar0);

    /* Enumeration lists the values a read by name finds, with their Windows spelling. */
    u32 nvals = 0, nkeys = 0;
    st = RegQueryInfoKeyW(hk, 0, 0, 0, &nkeys, 0, 0, &nvals, 0, 0, 0, 0);
    check("reg_info_cpu0_values", (u64)st | ((u64)nvals << 8), 4u << 8);
    u64 found = 0;
    for (u32 i = 0; i < 8; i++) {
        u16 name[64];
        u32 cch = 64;
        if (RegEnumValueW(hk, i, name, &cch, 0, 0, 0, 0) != 0) break;
        static const u16 cp4030[] = { 'C', 'P', ' ', '4', '0', '3', '0', 0 };
        u32 j = 0;
        while (j < 8 && name[j] == cp4030[j] && name[j]) j++;
        if (j == 7 && name[7] == 0 && cch == 7) found = 1;
    }
    check("reg_enum_finds_cp4030", found, 1);
    RegCloseKey(hk);
    st = RegOpenKeyExW((HANDLE)0x80000002ULL, (const u16 *)L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor", 0, 0x20019u, &hk);
    u16 kname[16];
    u32 kcch = 16;
    st |= RegEnumKeyExW(hk, 0, kname, &kcch, 0, 0, 0, 0);
    check("reg_enum_cpu_keys", (u64)st | ((u64)kcch << 8) | ((u64)kname[0] << 16), (1u << 8) | ((u64)'0' << 16));
    RegCloseKey(hk);
}

void entry(void) {
    g_out = GetStdHandle((u32)-11);
    ws("a64isa crypto\n");
    test_aes();
    test_sha();
    test_pmull_sha3();
    test_crc();
    test_features();
    ws(g_bad ? "FAILED\n" : "all ok\n");
    ExitProcess(g_bad ? 1 : 0);
}
