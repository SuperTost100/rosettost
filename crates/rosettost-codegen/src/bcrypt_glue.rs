//! bcrypt keys: AES (ECB and CBC, with PKCS #7 block padding) for `BCryptGenerateSymmetricKey`,
//! `BCryptImportKey`, `BCryptExportKey`, `BCryptEncrypt` and `BCryptDecrypt`, PBKDF2 over the
//! HMAC providers of `security_glue.rs`, and the documented failures of the asymmetric calls.
//! crypt32's `CryptDecodeObjectEx` for the two structures libssh2 decodes, and the PFX checks.
//! Emitted after the security glue, whose hashes and algorithm handles it builds on.
//!
//! shortcut: no asymmetric provider (RSA, DSA, DH, ECDSA, ECDH) exists, so opening one fails
//! with STATUS_NOT_FOUND and the key-pair, signature and agreement calls see invalid handles.
//! Implement them on Security.framework on macOS (and a bundled or system libcrypto on Linux)
//! when an app needs SSH or TLS through CNG.

/// AES block encryption and decryption, without key- or data-dependent lookups. Emitted before
/// [`GLUE_BCRYPT_KEYS_C`].
pub const GLUE_AES_C: &str = r##"
/* --- AES (FIPS 197) for the bcrypt keys ---
   The block functions take no table lookup or branch that depends on the key or the data:
   - macOS: CommonCrypto's AES (hardware on Apple Silicon), one ECB cryptor per direction;
   - x86-64 with AES-NI: the AESENC and AESDEC instructions;
   - anywhere else: a portable cipher whose S-box lookups scan the whole table and select the
     entry with a mask, so the memory it touches is the same for every value. It is slow (about
     50,000 steps a block) and only runs where neither of the others exists.
   RT_AES_NO_HW selects the portable cipher on x86-64 too (the unit tests use it). */
#if defined(__APPLE__) && !defined(RT_AES_NO_HW)
#define RT_AES_COMMONCRYPTO 1
#endif
#ifdef RT_AES_COMMONCRYPTO
#include <CommonCrypto/CommonCryptor.h>
#elif defined(__x86_64__) && !defined(RT_AES_NO_HW)
#define RT_AES_NI 1
#include <cpuid.h>
#endif

static const uint8_t g_aes_sbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16 };

/* S-box and inverse S-box lookups that read all 256 entries and keep the one whose index (or
   value) matches, through a mask: ((v ^ x) - 1) >> 8 is 0xFFFFFF when v == x and 0 otherwise. */
static uint8_t rt_aes_ct_sub(uint8_t x) {
    uint32_t r = 0;
    for (uint32_t i = 0; i < 256; i++) r |= g_aes_sbox[i] & (((i ^ x) - 1u) >> 8);
    return (uint8_t)r;
}
static uint8_t rt_aes_ct_inv_sub(uint8_t x) {
    uint32_t r = 0;
    for (uint32_t i = 0; i < 256; i++) r |= i & ((((uint32_t)g_aes_sbox[i] ^ x) - 1u) >> 8);
    return (uint8_t)r;
}
static uint8_t rt_aes_xt(uint8_t x) { return (uint8_t)((x << 1) ^ (0x1bu & (0u - (uint32_t)(x >> 7)))); }
/* a times a public constant b in GF(2^8). */
static uint8_t rt_aes_mul(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    for (; b; b >>= 1) { if (b & 1) r ^= a; a = rt_aes_xt(a); }
    return r;
}

typedef struct {
    int rounds;
    uint8_t rk[240];   /* encryption round keys, FIPS 197 byte order */
#ifdef RT_AES_NI
    uint8_t dk[240];   /* decryption round keys for AESDEC (the equivalent inverse cipher) */
    bool ni;
#endif
#ifdef RT_AES_COMMONCRYPTO
    CCCryptorRef enc, dec;
#endif
} RtAes;

#ifdef RT_AES_NI
static bool rt_aes_ni_present(void) {
    unsigned a, b, c, d;
    return __get_cpuid(1, &a, &b, &c, &d) && (c & (1u << 25)); /* CPUID.1:ECX.AES */
}
/* The AES-NI builtins directly: <wmmintrin.h> pulls in mm_malloc.h, whose posix_memalign
   clashes with the x86 runtime's allocator names. */
typedef long long RtV2di __attribute__((vector_size(16)));
static RtV2di rt_aes_ni_load(const uint8_t *p) { RtV2di v; memcpy(&v, p, 16); return v; }
__attribute__((target("aes,sse2"))) static void rt_aes_ni_inverse_keys(RtAes *k) {
    memcpy(k->dk, k->rk + 16 * k->rounds, 16);
    for (int r = 1; r < k->rounds; r++) {
        RtV2di v = __builtin_ia32_aesimc128(rt_aes_ni_load(k->rk + 16 * (k->rounds - r)));
        memcpy(k->dk + 16 * r, &v, 16);
    }
    memcpy(k->dk + 16 * k->rounds, k->rk, 16);
}
__attribute__((target("aes,sse2"))) static void rt_aes_ni_block(const uint8_t *keys, int rounds, bool enc, const uint8_t *in, uint8_t *out) {
    RtV2di s = rt_aes_ni_load(in) ^ rt_aes_ni_load(keys);
    for (int r = 1; r < rounds; r++) {
        RtV2di rk = rt_aes_ni_load(keys + 16 * r);
        s = enc ? __builtin_ia32_aesenc128(s, rk) : __builtin_ia32_aesdec128(s, rk);
    }
    RtV2di last = rt_aes_ni_load(keys + 16 * rounds);
    s = enc ? __builtin_ia32_aesenclast128(s, last) : __builtin_ia32_aesdeclast128(s, last);
    memcpy(out, &s, 16);
}
#endif

/* Expands a 16, 24 or 32 byte key. Returns false when the backend can't take the key. */
static bool rt_aes_setkey(RtAes *k, const uint8_t *key, size_t len) {
    memset(k, 0, sizeof(*k));
    int nk = (int)len / 4;
    k->rounds = nk + 6;
    memcpy(k->rk, key, len);
    uint8_t rcon = 1;
    for (int i = nk; i < 4 * (k->rounds + 1); i++) {
        uint8_t t[4];
        memcpy(t, k->rk + 4 * (i - 1), 4);
        if (i % nk == 0) {
            uint8_t u = t[0];
            t[0] = (uint8_t)(rt_aes_ct_sub(t[1]) ^ rcon); t[1] = rt_aes_ct_sub(t[2]); t[2] = rt_aes_ct_sub(t[3]); t[3] = rt_aes_ct_sub(u);
            rcon = rt_aes_xt(rcon);
        } else if (nk > 6 && i % nk == 4) {
            for (int j = 0; j < 4; j++) t[j] = rt_aes_ct_sub(t[j]);
        }
        for (int j = 0; j < 4; j++) k->rk[4 * i + j] = (uint8_t)(k->rk[4 * (i - nk) + j] ^ t[j]);
    }
#ifdef RT_AES_NI
    k->ni = rt_aes_ni_present();
    if (k->ni) rt_aes_ni_inverse_keys(k);
#endif
#ifdef RT_AES_COMMONCRYPTO
    if (CCCryptorCreate(kCCEncrypt, kCCAlgorithmAES, kCCOptionECBMode, key, len, NULL, &k->enc) != kCCSuccess) return false;
    if (CCCryptorCreate(kCCDecrypt, kCCAlgorithmAES, kCCOptionECBMode, key, len, NULL, &k->dec) != kCCSuccess) {
        CCCryptorRelease(k->enc);
        k->enc = NULL;
        return false;
    }
#endif
    return true;
}

/* Releases what rt_aes_setkey made and wipes the key schedule. */
static void rt_aes_clear(RtAes *k) {
#ifdef RT_AES_COMMONCRYPTO
    if (k->enc) CCCryptorRelease(k->enc);
    if (k->dec) CCCryptorRelease(k->dec);
#endif
    volatile uint8_t *p = (volatile uint8_t *)k;
    for (size_t i = 0; i < sizeof(*k); i++) p[i] = 0;
}

static void rt_aes_portable_encrypt(const RtAes *k, const uint8_t *in, uint8_t *out) {
    uint8_t s[16];
    for (int i = 0; i < 16; i++) s[i] = (uint8_t)(in[i] ^ k->rk[i]);
    for (int r = 1; r <= k->rounds; r++) {
        uint8_t t[16];
        for (int i = 0; i < 16; i++) t[i] = rt_aes_ct_sub(s[(i + 4 * (i % 4)) % 16]); /* SubBytes + ShiftRows */
        if (r != k->rounds) {
            for (int c = 0; c < 4; c++) {
                uint8_t *col = t + 4 * c, a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
                col[0] = (uint8_t)(rt_aes_xt(a0) ^ rt_aes_xt(a1) ^ a1 ^ a2 ^ a3);
                col[1] = (uint8_t)(a0 ^ rt_aes_xt(a1) ^ rt_aes_xt(a2) ^ a2 ^ a3);
                col[2] = (uint8_t)(a0 ^ a1 ^ rt_aes_xt(a2) ^ rt_aes_xt(a3) ^ a3);
                col[3] = (uint8_t)(rt_aes_xt(a0) ^ a0 ^ a1 ^ a2 ^ rt_aes_xt(a3));
            }
        }
        for (int i = 0; i < 16; i++) s[i] = (uint8_t)(t[i] ^ k->rk[16 * r + i]);
    }
    memcpy(out, s, 16);
}
static void rt_aes_portable_decrypt(const RtAes *k, const uint8_t *in, uint8_t *out) {
    uint8_t s[16];
    for (int i = 0; i < 16; i++) s[i] = (uint8_t)(in[i] ^ k->rk[16 * k->rounds + i]);
    for (int r = k->rounds - 1; r >= 0; r--) {
        uint8_t t[16];
        for (int i = 0; i < 16; i++) t[(i + 4 * (i % 4)) % 16] = rt_aes_ct_inv_sub(s[i]); /* InvShiftRows + InvSubBytes */
        for (int i = 0; i < 16; i++) t[i] ^= k->rk[16 * r + i];
        if (r != 0) {
            for (int c = 0; c < 4; c++) {
                uint8_t *col = t + 4 * c, a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
                col[0] = (uint8_t)(rt_aes_mul(a0, 14) ^ rt_aes_mul(a1, 11) ^ rt_aes_mul(a2, 13) ^ rt_aes_mul(a3, 9));
                col[1] = (uint8_t)(rt_aes_mul(a0, 9) ^ rt_aes_mul(a1, 14) ^ rt_aes_mul(a2, 11) ^ rt_aes_mul(a3, 13));
                col[2] = (uint8_t)(rt_aes_mul(a0, 13) ^ rt_aes_mul(a1, 9) ^ rt_aes_mul(a2, 14) ^ rt_aes_mul(a3, 11));
                col[3] = (uint8_t)(rt_aes_mul(a0, 11) ^ rt_aes_mul(a1, 13) ^ rt_aes_mul(a2, 9) ^ rt_aes_mul(a3, 14));
            }
        }
        memcpy(s, t, 16);
    }
    memcpy(out, s, 16);
}

static void rt_aes_encrypt_block(const RtAes *k, const uint8_t *in, uint8_t *out) {
#ifdef RT_AES_COMMONCRYPTO
    size_t moved = 0;
    if (CCCryptorUpdate(k->enc, in, 16, out, 16, &moved) == kCCSuccess && moved == 16) return;
    rt_trap("CommonCrypto AES block encryption failed");
#elif defined(RT_AES_NI)
    if (k->ni) { rt_aes_ni_block(k->rk, k->rounds, true, in, out); return; }
#endif
    rt_aes_portable_encrypt(k, in, out);
}
static void rt_aes_decrypt_block(const RtAes *k, const uint8_t *in, uint8_t *out) {
#ifdef RT_AES_COMMONCRYPTO
    size_t moved = 0;
    if (CCCryptorUpdate(k->dec, in, 16, out, 16, &moved) == kCCSuccess && moved == 16) return;
    rt_trap("CommonCrypto AES block decryption failed");
#elif defined(RT_AES_NI)
    if (k->ni) { rt_aes_ni_block(k->dk, k->rounds, false, in, out); return; }
#endif
    rt_aes_portable_decrypt(k, in, out);
}
"##;

pub const GLUE_BCRYPT_KEYS_C: &str = r##"
/* --- bcrypt symmetric keys --- */
#define RT_STATUS_INVALID_HANDLE 0xC0000008u
#define RT_STATUS_INVALID_PARAMETER 0xC000000Du
#define RT_STATUS_NO_MEMORY 0xC0000017u
#define RT_STATUS_BUFFER_TOO_SMALL 0xC0000023u
#define RT_STATUS_DATA_ERROR 0xC000003Eu
#define RT_STATUS_NOT_SUPPORTED 0xC00000BBu
#define RT_STATUS_INVALID_BUFFER_SIZE 0xC0000206u
#define RT_BALG_AES 7
#define RT_CHAIN_ECB 0
#define RT_CHAIN_CBC 1
#define RT_BKEY_MAGIC 0x5254424B45594B59ULL
typedef struct { uint64_t magic; int chain; uint32_t key_len; uint8_t key[32]; RtAes aes; } RtBKey;
static RtBKey *rt_bkey(uint64_t h) { RtBKey *k = (RtBKey*)(uintptr_t)h; return (k && k->magic == RT_BKEY_MAGIC) ? k : NULL; }
static int rt_balg_chain(const RtBAlg *a) { return a->chain; }

static const char *rt_chain_name(int chain) { return chain == RT_CHAIN_ECB ? "ChainingModeECB" : "ChainingModeCBC"; }
static int rt_chain_from(const uint8_t *val, uint32_t cb) {
    char s[64];
    size_t n = cb / 2 < sizeof(s) - 1 ? cb / 2 : sizeof(s) - 1;
    for (size_t i = 0; i < n; i++) { uint16_t ch; memcpy(&ch, val + 2 * i, 2); s[i] = ch < 0x80 ? (char)ch : '?'; if (!ch) { n = i; break; } }
    s[n] = 0;
    if (!strcmp(s, "ChainingModeECB")) return RT_CHAIN_ECB;
    if (!strcmp(s, "ChainingModeCBC")) return RT_CHAIN_CBC;
    return -1; /* CFB, CCM, GCM and N/A are not implemented */
}

static uint32_t rt_bkey_new(uint64_t *out, int chain, const uint8_t *secret, uint32_t len) {
    if (!out || !secret || (len != 16 && len != 24 && len != 32)) return RT_STATUS_INVALID_PARAMETER;
    RtBKey *k = (RtBKey*)calloc(1, sizeof(RtBKey));
    if (!k) return RT_STATUS_NO_MEMORY;
    k->magic = RT_BKEY_MAGIC; k->chain = chain; k->key_len = len;
    memcpy(k->key, secret, len);
    if (!rt_aes_setkey(&k->aes, secret, len)) { rt_aes_clear(&k->aes); free(k); return RT_STATUS_NO_MEMORY; }
    *out = (uint64_t)(uintptr_t)k;
    return 0;
}

/* BCryptGenerateSymmetricKey(hAlgorithm, phKey, pbKeyObject, cbKeyObject, pbSecret, cbSecret,
   dwFlags). The key object buffer the caller passes is not needed. */
static uint32_t rt_bcrypt_generate_symmetric_key(uint64_t alg, uint64_t *out, const uint8_t *secret, uint32_t len) {
    RtBAlg *a = rt_balg(alg);
    if (!a) return RT_STATUS_INVALID_HANDLE;
    if (a->alg != RT_BALG_AES) return RT_STATUS_NOT_SUPPORTED;
    return rt_bkey_new(out, rt_balg_chain(a), secret, len);
}

/* BCryptImportKey(hAlgorithm, hImportKey, pszBlobType, phKey, pbKeyObject, cbKeyObject,
   pbInput, cbInput, dwFlags): a BCRYPT_KEY_DATA_BLOB ("KDBM", version 1, length, key). */
static uint32_t rt_bcrypt_import_key(uint64_t alg, uint64_t wrap, const uint16_t *wtype, uint64_t *out, const uint8_t *in, uint32_t cb) {
    RtBAlg *a = rt_balg(alg);
    char type[64];
    if (!a) return RT_STATUS_INVALID_HANDLE;
    if (a->alg != RT_BALG_AES) return RT_STATUS_NOT_SUPPORTED;
    if (wrap) return RT_STATUS_NOT_SUPPORTED; /* wrapped (encrypted) key blobs */
    if (!wtype || !in || !rt_utf16_to_utf8(wtype, type, sizeof(type))) return RT_STATUS_INVALID_PARAMETER;
    if (strcmp(type, "KeyDataBlob") != 0) return RT_STATUS_NOT_SUPPORTED;
    uint32_t magic, ver, len;
    if (cb < 12) return RT_STATUS_INVALID_PARAMETER;
    memcpy(&magic, in, 4); memcpy(&ver, in + 4, 4); memcpy(&len, in + 8, 4);
    if (magic != 0x4d42444bu || ver != 1 || len > cb - 12) return RT_STATUS_INVALID_PARAMETER;
    return rt_bkey_new(out, rt_balg_chain(a), in + 12, len);
}

/* BCryptExportKey(hKey, hExportKey, pszBlobType, pbOutput, cbOutput, pcbResult, dwFlags). */
static uint32_t rt_bcrypt_export_key(uint64_t key, uint64_t wrap, const uint16_t *wtype, uint8_t *out, uint32_t cb, uint32_t *got) {
    RtBKey *k = rt_bkey(key);
    char type[64];
    if (!k) return RT_STATUS_INVALID_HANDLE;
    if (wrap) return RT_STATUS_NOT_SUPPORTED;
    if (!wtype || !got || !rt_utf16_to_utf8(wtype, type, sizeof(type))) return RT_STATUS_INVALID_PARAMETER;
    if (strcmp(type, "KeyDataBlob") != 0) return RT_STATUS_NOT_SUPPORTED;
    uint32_t need = 12 + k->key_len;
    *got = need;
    if (!out) return 0;
    if (cb < need) return RT_STATUS_BUFFER_TOO_SMALL;
    uint32_t hdr[3] = { 0x4d42444bu, 1u, k->key_len };
    memcpy(out, hdr, 12);
    memcpy(out + 12, k->key, k->key_len);
    return 0;
}

/* BCryptEncrypt / BCryptDecrypt for AES keys. With BCRYPT_BLOCK_PADDING (1) the plaintext gets
   PKCS #7 padding (a whole block when it is already aligned); without it the input must be a
   whole number of blocks. A CBC IV is updated in place with the last ciphertext block, as CNG
   does, so chained calls continue the stream. A NULL output asks for the size. */
static uint32_t rt_bcrypt_crypt(bool enc, uint64_t key, const uint8_t *in, uint32_t cb_in, uint64_t padinfo, uint8_t *iv, uint32_t cb_iv,
                                uint8_t *out, uint32_t cb_out, uint32_t *got, uint32_t flags) {
    RtBKey *k = rt_bkey(key);
    if (!k) return RT_STATUS_INVALID_HANDLE;
    if (!got || (cb_in && !in)) return RT_STATUS_INVALID_PARAMETER;
    if (padinfo) return RT_STATUS_INVALID_PARAMETER; /* padding info is for asymmetric and authenticated modes */
    if (flags & ~1u) return RT_STATUS_INVALID_PARAMETER;
    bool pad = (flags & 1u) != 0;
    if (iv && k->chain == RT_CHAIN_CBC && cb_iv != 16) return RT_STATUS_INVALID_PARAMETER;
    uint32_t need;
    if (enc) {
        if (!pad && cb_in % 16) return RT_STATUS_INVALID_BUFFER_SIZE;
        uint64_t padded = ((uint64_t)cb_in / 16 + 1) * 16;
        if (pad && padded > UINT32_MAX) return 0xC0000095u; /* STATUS_INTEGER_OVERFLOW */
        need = pad ? (uint32_t)padded : cb_in;
    } else {
        if (cb_in % 16 || (pad && cb_in == 0)) return RT_STATUS_INVALID_BUFFER_SIZE;
        need = cb_in;
    }
    if (!out) { *got = need; return 0; }
    if (cb_out < (enc ? need : (pad ? cb_in - 16 : cb_in))) { *got = need; return RT_STATUS_BUFFER_TOO_SMALL; }
    uint8_t chain[16];
    memset(chain, 0, 16);
    if (iv && k->chain == RT_CHAIN_CBC) memcpy(chain, iv, 16);
    uint32_t nblocks = enc ? need / 16 : cb_in / 16;
    uint8_t last[16];
    for (uint32_t b = 0; b < nblocks; b++) {
        uint8_t blk[16], res[16];
        if (enc) {
            uint32_t off = b * 16, have = cb_in > off ? cb_in - off : 0;
            if (have >= 16) memcpy(blk, in + off, 16);
            else { memcpy(blk, in + off, have); memset(blk + have, (int)(16 - have), 16 - have); }
            if (k->chain == RT_CHAIN_CBC) for (int i = 0; i < 16; i++) blk[i] ^= chain[i];
            rt_aes_encrypt_block(&k->aes, blk, res);
            if (k->chain == RT_CHAIN_CBC) memcpy(chain, res, 16);
            memcpy(out + off, res, 16);
        } else {
            memcpy(blk, in + b * 16, 16);
            rt_aes_decrypt_block(&k->aes, blk, res);
            if (k->chain == RT_CHAIN_CBC) { for (int i = 0; i < 16; i++) res[i] ^= chain[i]; memcpy(chain, blk, 16); }
            if (pad && b == nblocks - 1) { memcpy(last, res, 16); break; }
            memcpy(out + b * 16, res, 16);
        }
    }
    if (!enc && pad) {
        uint8_t n = last[15];
        if (n == 0 || n > 16) return RT_STATUS_DATA_ERROR;
        for (int i = 16 - n; i < 16; i++) if (last[i] != n) return RT_STATUS_DATA_ERROR;
        uint32_t keep = 16u - n, total = cb_in - 16 + keep;
        if (cb_out < total) { *got = total; return RT_STATUS_BUFFER_TOO_SMALL; }
        memcpy(out + cb_in - 16, last, keep);
        need = total;
    }
    if (iv && k->chain == RT_CHAIN_CBC) memcpy(iv, chain, 16);
    *got = need;
    return 0;
}

/* BCryptDeriveKeyPBKDF2(hPrf, pbPassword, cbPassword, pbSalt, cbSalt, cIterations,
   pbDerivedKey, cbDerivedKey, dwFlags): RFC 8018 PBKDF2 with the HMAC provider hPrf. */
static uint32_t rt_bcrypt_pbkdf2(uint64_t prf, const uint8_t *pw, uint32_t pw_len, const uint8_t *salt, uint32_t salt_len,
                                 uint64_t iters, uint8_t *out, uint32_t out_len, uint32_t flags) {
    RtBAlg *a = rt_balg(prf);
    if (!a) return RT_STATUS_INVALID_HANDLE;
    if (a->alg < 1 || a->alg > 5 || !a->hmac) return RT_STATUS_INVALID_PARAMETER;
    if (!iters || !out || !out_len || flags || (pw_len && !pw) || (salt_len && !salt)) return RT_STATUS_INVALID_PARAMETER;
    size_t dl = rt_hash_digest_size(a->alg);
    uint8_t *ublk = (uint8_t*)malloc((size_t)salt_len + 4);
    if (!ublk) return RT_STATUS_NO_MEMORY;
    if (salt_len) memcpy(ublk, salt, salt_len);
    for (uint32_t block = 1, done = 0; done < out_len; block++) {
        uint8_t be[4] = { (uint8_t)(block >> 24), (uint8_t)(block >> 16), (uint8_t)(block >> 8), (uint8_t)block };
        memcpy(ublk + salt_len, be, 4);
        uint8_t u[64], t[64];
        RtHashObj *h = rt_hash_obj_new(a->alg, pw, pw_len, true);
        if (!h) { free(ublk); return RT_STATUS_NO_MEMORY; }
        rt_hash_update(&h->inner, ublk, (size_t)salt_len + 4);
        rt_hash_obj_finish(h);
        memcpy(u, h->digest, dl); memcpy(t, u, dl);
        free(h);
        for (uint64_t i = 1; i < iters; i++) {
            h = rt_hash_obj_new(a->alg, pw, pw_len, true);
            if (!h) { free(ublk); return RT_STATUS_NO_MEMORY; }
            rt_hash_update(&h->inner, u, dl);
            rt_hash_obj_finish(h);
            memcpy(u, h->digest, dl);
            free(h);
            for (size_t j = 0; j < dl; j++) t[j] ^= u[j];
        }
        uint32_t take = out_len - done < dl ? out_len - done : (uint32_t)dl;
        memcpy(out + done, t, take);
        done += take;
    }
    free(ublk);
    return 0;
}

/* BCryptGetProperty and BCryptSetProperty on AES providers and keys; other handles go to the
   hash provider properties. */
static uint32_t rt_bcrypt_put_u32(uint32_t v, uint8_t *out, uint32_t cb, uint32_t *got) {
    if (got) *got = 4;
    if (!out) return 0;
    if (cb < 4) return RT_STATUS_BUFFER_TOO_SMALL;
    memcpy(out, &v, 4);
    return 0;
}
static uint32_t rt_bcrypt_get_property_any(uint64_t h, const uint16_t *wprop, uint8_t *out, uint32_t cb, uint32_t *got) {
    RtBAlg *a = rt_balg(h);
    RtBKey *k = a ? NULL : rt_bkey(h);
    if (!(a && a->alg == RT_BALG_AES) && !k) return rt_bcrypt_property(h, wprop, out, cb, got);
    char prop[64];
    if (!wprop || !rt_utf16_to_utf8(wprop, prop, sizeof(prop))) return RT_STATUS_INVALID_PARAMETER;
    if (!strcmp(prop, "ObjectLength") || !strcmp(prop, "KeyObjectLength")) return rt_bcrypt_put_u32((uint32_t)sizeof(RtBKey), out, cb, got);
    if (!strcmp(prop, "BlockLength")) return rt_bcrypt_put_u32(16u, out, cb, got);
    if (k && !strcmp(prop, "KeyLength")) return rt_bcrypt_put_u32(k->key_len * 8u, out, cb, got);
    if (!strcmp(prop, "KeyLengths")) {
        if (got) *got = 12;
        if (!out) return 0;
        if (cb < 12) return RT_STATUS_BUFFER_TOO_SMALL;
        uint32_t v[3] = { 128u, 256u, 64u }; /* BCRYPT_KEY_LENGTHS_STRUCT: min, max, increment */
        memcpy(out, v, 12);
        return 0;
    }
    if (!strcmp(prop, "ChainingMode")) {
        const char *s = rt_chain_name(k ? k->chain : rt_balg_chain(a));
        uint32_t need = (uint32_t)(strlen(s) + 1) * 2u;
        if (got) *got = need;
        if (!out) return 0;
        if (cb < need) return RT_STATUS_BUFFER_TOO_SMALL;
        for (size_t i = 0; i <= strlen(s); i++) { uint16_t ch = (uint8_t)s[i]; memcpy(out + 2 * i, &ch, 2); }
        return 0;
    }
    return RT_STATUS_NOT_SUPPORTED;
}
/* BCryptSetProperty(hObject, pszProperty, pbInput, cbInput, dwFlags): the chaining mode of an
   AES provider or key. */
static uint32_t rt_bcrypt_set_property(uint64_t h, const uint16_t *wprop, const uint8_t *in, uint32_t cb) {
    RtBAlg *a = rt_balg(h);
    RtBKey *k = a ? NULL : rt_bkey(h);
    RtHashObj *ho = (a || k) ? NULL : rt_hash_obj(h);
    if (!a && !k && !ho) return RT_STATUS_INVALID_HANDLE;
    char prop[64];
    if (!wprop || !rt_utf16_to_utf8(wprop, prop, sizeof(prop))) return RT_STATUS_INVALID_PARAMETER;
    if (strcmp(prop, "ChainingMode") != 0 || ho || (a && a->alg != RT_BALG_AES)) return RT_STATUS_NOT_SUPPORTED;
    if (!in) return RT_STATUS_INVALID_PARAMETER;
    int chain = rt_chain_from(in, cb);
    if (chain < 0) return RT_STATUS_NOT_SUPPORTED;
    if (k) k->chain = chain;
    else a->chain = chain;
    return 0;
}

/* --- crypt32: CryptDecodeObjectEx for X509_SEQUENCE_OF_ANY (34) and X509_MULTI_BYTE_UINT
   (38), the structures libssh2 decodes its keys with --- */
/* One DER element at p (n bytes left): its tag, content offset and content length. */
static bool rt_der_elem(const uint8_t *p, uint32_t n, uint8_t *tag, uint32_t *hdr, uint32_t *len) {
    if (n < 2) return false;
    *tag = p[0];
    uint32_t l = p[1], h = 2;
    if (l & 0x80u) {
        uint32_t nb = l & 0x7Fu;
        if (nb == 0 || nb > 4 || n < 2 + nb) return false;
        l = 0;
        for (uint32_t i = 0; i < nb; i++) l = (l << 8) | p[2 + i];
        h += nb;
    }
    if (l > n - h) return false;
    *hdr = h; *len = l;
    return true;
}
/* Where a decoded structure of `need` bytes goes: the caller's buffer (pvStructInfo NULL asks
   for the size), or with CRYPT_DECODE_ALLOC_FLAG (0x8000) a new block whose address is stored at
   pvStructInfo. The block comes from CRYPT_DECODE_PARA's pfnAlloc when the caller gives one
   (cbSize, pfnAlloc at 8, pfnFree at 16) and from LocalAlloc otherwise, as crypt32 does.
   Returns NULL with *done set when only the size was asked for, and NULL with the last error
   on failure. */
static uint8_t *rt_crypt_decode_dest(CpuState *c, uint64_t need, uint32_t flags, uint64_t para, uint8_t *out, uint32_t *size, bool *done) {
    *done = false;
    if (need > UINT32_MAX) { g_last_error = 534u; return NULL; } /* ERROR_ARITHMETIC_OVERFLOW */
    if (!(flags & 0x8000u)) {
        if (!out) { *size = (uint32_t)need; *done = true; return NULL; }
        if (*size < need) { *size = (uint32_t)need; g_last_error = 234; return NULL; } /* ERROR_MORE_DATA */
        return out;
    }
    if (!out) { g_last_error = 87; return NULL; }
    uint8_t *dst;
    if (para && rd32(para) >= 16u && rd64(para + 8)) dst = (uint8_t*)(uintptr_t)rt_guest_call4(c, rd64(para + 8), need, 0, 0, 0);
    else dst = (uint8_t*)(uintptr_t)rt_win_global_alloc(0x40u /* LPTR */, (size_t)need);
    if (!dst) { g_last_error = 8; return NULL; }
    memset(dst, 0, (size_t)need);
    uint64_t p = (uint64_t)(uintptr_t)dst;
    memcpy(out, &p, 8);
    return dst;
}

/* CryptDecodeObjectEx. CRYPT_SEQUENCE_OF_ANY is { cValue, rgValue }, rgValue an array of
   CRYPT_DER_BLOB { cbData, pbData } pointing into the copy that follows it; CRYPT_UINT_BLOB is
   { cbData, pbData } with the integer's bytes little-endian. Sizes are worked out in 64 bits:
   a structure larger than a DWORD can count fails with ERROR_ARITHMETIC_OVERFLOW. */
static uint64_t rt_crypt_decode_object_ex(CpuState *c, uint32_t enc, uint64_t type, const uint8_t *der, uint32_t cb, uint32_t flags,
                                          uint64_t para, uint8_t *out, uint32_t *size) {
    if (!size || !der) { g_last_error = 87; return 0; }
    if ((enc & 0xFFFFu) != 1u) { g_last_error = 0x80092002u; return 0; } /* CRYPT_E_BAD_ENCODE: X509_ASN_ENCODING only */
    uint8_t tag; uint32_t hdr, len;
    if (!rt_der_elem(der, cb, &tag, &hdr, &len)) { g_last_error = 0x80093102u; return 0; } /* CRYPT_E_ASN1_EOD */
    bool done = false;
    if (type == 34) {
        if (tag != 0x30) { g_last_error = 0x8009310Bu; return 0; } /* CRYPT_E_ASN1_BADTAG */
        uint64_t count = 0;
        for (uint32_t o = 0; o < len; ) {
            uint8_t t2; uint32_t h2, l2;
            if (!rt_der_elem(der + hdr + o, len - o, &t2, &h2, &l2)) { g_last_error = 0x80093102u; return 0; }
            o += h2 + l2; count++;
        }
        uint64_t need = 16 + 16 * count + (uint64_t)len;
        uint8_t *dst = rt_crypt_decode_dest(c, need, flags, para, out, size, &done);
        if (!dst) return done ? 1 : 0;
        uint8_t *copy = dst + 16 + 16 * count;
        memcpy(copy, der + hdr, len);
        uint64_t arr = (uint64_t)(uintptr_t)(dst + 16);
        uint32_t count32 = (uint32_t)count;
        memcpy(dst, &count32, 4); memcpy(dst + 8, &arr, 8);
        uint64_t i = 0;
        for (uint32_t o = 0; o < len; i++) {
            uint8_t t2; uint32_t h2, l2;
            rt_der_elem(copy + o, len - o, &t2, &h2, &l2);
            uint32_t el = h2 + l2;
            uint64_t ptr = (uint64_t)(uintptr_t)(copy + o);
            memcpy(dst + 16 + 16 * i, &el, 4); memcpy(dst + 16 + 16 * i + 8, &ptr, 8);
            o += el;
        }
        *size = (uint32_t)need;
        return 1;
    }
    if (type == 38) {
        if (tag != 0x02 || len == 0) { g_last_error = 0x8009310Bu; return 0; }
        const uint8_t *v = der + hdr;
        uint32_t n = len;
        while (n > 1 && v[0] == 0) { v++; n--; } /* the sign byte of an unsigned value */
        uint64_t need = 16 + (uint64_t)n;
        uint8_t *dst = rt_crypt_decode_dest(c, need, flags, para, out, size, &done);
        if (!dst) return done ? 1 : 0;
        for (uint32_t i = 0; i < n; i++) dst[16 + i] = v[n - 1 - i];
        uint64_t ptr = (uint64_t)(uintptr_t)(dst + 16);
        memcpy(dst, &n, 4); memcpy(dst + 8, &ptr, 8);
        *size = (uint32_t)need;
        return 1;
    }
    /* shortcut: other structures have no decoder here, which crypt32 reports as a missing
       OID function (ERROR_FILE_NOT_FOUND). Add decoders as apps need them. */
    g_last_error = 2;
    return 0;
}

/* PFXIsPFXBlob(pPFX): a DER PFX (RFC 7292) is SEQUENCE { version INTEGER 3, authSafe
   ContentInfo, macData OPTIONAL }, and ContentInfo is SEQUENCE { contentType, [0] EXPLICIT
   content } with id-data or id-signedData as the type. */
static bool rt_pfx_is_blob(const uint8_t *blob) {
    if (!blob) return false;
    uint32_t cb; uint64_t p;
    memcpy(&cb, blob, 4); memcpy(&p, blob + 8, 8);
    const uint8_t *der = (const uint8_t*)(uintptr_t)p;
    uint8_t tag; uint32_t hdr, len;
    if (!der || !rt_der_elem(der, cb, &tag, &hdr, &len) || tag != 0x30) return false;
    uint8_t t2; uint32_t h2, l2;
    if (!rt_der_elem(der + hdr, len, &t2, &h2, &l2) || t2 != 0x02 || l2 != 1 || der[hdr + h2] != 3) return false;
    uint32_t o = hdr + h2 + l2, rest = len - (h2 + l2);
    uint8_t t3; uint32_t h3, l3;
    if (!rt_der_elem(der + o, rest, &t3, &h3, &l3) || t3 != 0x30) return false;
    const uint8_t *ci = der + o + h3;
    uint8_t t4; uint32_t h4, l4;
    if (!rt_der_elem(ci, l3, &t4, &h4, &l4) || t4 != 0x06 || l4 != 9) return false;
    static const uint8_t pkcs7[8] = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x07 }; /* 1.2.840.113549.1.7 */
    if (memcmp(ci + h4, pkcs7, 8) != 0 || (ci[h4 + 8] != 1 && ci[h4 + 8] != 2)) return false;
    uint8_t t5; uint32_t h5, l5;
    return rt_der_elem(ci + h4 + l4, l3 - (h4 + l4), &t5, &h5, &l5) && t5 == 0xA0;
}
"##;

/// Lowering bodies.
pub fn api_body(sym: &str) -> Option<&'static str> {
    Some(match sym {
        "rt_api_bcrypt_set_property" => {
            "c->rax = rt_bcrypt_set_property(c->rcx, (const uint16_t*)(uintptr_t)c->rdx, (const uint8_t*)(uintptr_t)c->r8, (uint32_t)c->r9);"
        }
        "rt_api_bcrypt_generate_symmetric_key" => {
            "c->rax = rt_bcrypt_generate_symmetric_key(c->rcx, (uint64_t*)(uintptr_t)c->rdx, (const uint8_t*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28));"
        }
        "rt_api_bcrypt_import_key" => {
            "c->rax = rt_bcrypt_import_key(c->rcx, c->rdx, (const uint16_t*)(uintptr_t)c->r8, (uint64_t*)(uintptr_t)c->r9, (const uint8_t*)(uintptr_t)rd64(c->rsp + 0x30), (uint32_t)rd64(c->rsp + 0x38));"
        }
        "rt_api_bcrypt_export_key" => {
            "c->rax = rt_bcrypt_export_key(c->rcx, c->rdx, (const uint16_t*)(uintptr_t)c->r8, (uint8_t*)(uintptr_t)c->r9, (uint32_t)rd64(c->rsp + 0x20), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x28));"
        }
        "rt_api_bcrypt_encrypt" => {
            "c->rax = rt_bcrypt_crypt(true, c->rcx, (const uint8_t*)(uintptr_t)c->rdx, (uint32_t)c->r8, c->r9, (uint8_t*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28), (uint8_t*)(uintptr_t)rd64(c->rsp + 0x30), (uint32_t)rd64(c->rsp + 0x38), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x40), (uint32_t)rd64(c->rsp + 0x48));"
        }
        "rt_api_bcrypt_decrypt" => {
            "c->rax = rt_bcrypt_crypt(false, c->rcx, (const uint8_t*)(uintptr_t)c->rdx, (uint32_t)c->r8, c->r9, (uint8_t*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28), (uint8_t*)(uintptr_t)rd64(c->rsp + 0x30), (uint32_t)rd64(c->rsp + 0x38), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x40), (uint32_t)rd64(c->rsp + 0x48));"
        }
        "rt_api_bcrypt_destroy_key" => {
            "RtBKey *_k = rt_bkey(c->rcx); if (!_k) c->rax = RT_STATUS_INVALID_HANDLE; else { rt_aes_clear(&_k->aes); memset(_k, 0, sizeof(*_k)); free(_k); c->rax = 0; }"
        }
        "rt_api_bcrypt_derive_key_pbkdf2" => {
            "c->rax = rt_bcrypt_pbkdf2(c->rcx, (const uint8_t*)(uintptr_t)c->rdx, (uint32_t)c->r8, (const uint8_t*)(uintptr_t)c->r9, (uint32_t)rd64(c->rsp + 0x20), rd64(c->rsp + 0x28), (uint8_t*)(uintptr_t)rd64(c->rsp + 0x30), (uint32_t)rd64(c->rsp + 0x38), (uint32_t)rd64(c->rsp + 0x40));"
        }
        // No asymmetric provider opens (see the module comment), so every handle these get is
        // invalid.
        "rt_api_bcrypt_no_asymmetric_key" => "c->rax = RT_STATUS_INVALID_HANDLE;",
        "rt_api_crypt_decode_object_ex" => {
            "c->rax = rt_crypt_decode_object_ex(c, (uint32_t)c->rcx, c->rdx, (const uint8_t*)(uintptr_t)c->r8, (uint32_t)c->r9, (uint32_t)rd64(c->rsp + 0x20), rd64(c->rsp + 0x28), (uint8_t*)(uintptr_t)rd64(c->rsp + 0x30), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x38));"
        }
        "rt_api_pfx_is_pfx_blob" => {
            "c->rax = rt_pfx_is_blob((const uint8_t*)(uintptr_t)c->rcx) ? 1 : 0;"
        }
        // PFXImportCertStore(pPFX, szPassword, dwFlags). shortcut: PKCS #12 import (decrypting
        // the bags, building a store) is not implemented; a real PFX fails with
        // ERROR_NOT_SUPPORTED and anything else with ERROR_INVALID_PARAMETER.
        "rt_api_pfx_import_cert_store" => {
            "g_last_error = rt_pfx_is_blob((const uint8_t*)(uintptr_t)c->rcx) ? 50u : 87u; c->rax = 0;"
        }
        _ => return None,
    })
}

#[cfg(test)]
mod tests {
    use super::GLUE_AES_C;
    use std::process::Command;

    /// A stand-in for macOS's `<CommonCrypto/CommonCryptor.h>` with the same declarations, so the
    /// CommonCrypto backend compiles and runs on any host. The test supplies the cipher.
    const COMMONCRYPTO_STUB_H: &str = r#"
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef int32_t CCCryptorStatus;
typedef uint32_t CCOperation, CCAlgorithm, CCOptions;
typedef struct _CCCryptor *CCCryptorRef;
enum { kCCSuccess = 0, kCCParamError = -4300 };
enum { kCCEncrypt = 0, kCCDecrypt = 1 };
enum { kCCAlgorithmAES = 0 };
enum { kCCOptionPKCS7Padding = 0x0001, kCCOptionECBMode = 0x0002 };
struct _CCCryptor { CCOperation op; uint8_t key[32]; size_t len; };
extern void (*g_cc_hook)(CCOperation op, const uint8_t *key, size_t len, const void *in, void *out);
static CCCryptorStatus CCCryptorCreate(CCOperation op, CCAlgorithm alg, CCOptions options, const void *key, size_t keyLength, const void *iv, CCCryptorRef *ref) {
    (void)iv;
    if (alg != kCCAlgorithmAES || options != kCCOptionECBMode || keyLength > 32) return kCCParamError;
    CCCryptorRef r = (CCCryptorRef)calloc(1, sizeof(*r));
    r->op = op; memcpy(r->key, key, keyLength); r->len = keyLength;
    *ref = r;
    return kCCSuccess;
}
static CCCryptorStatus CCCryptorUpdate(CCCryptorRef ref, const void *in, size_t inLen, void *out, size_t outAvail, size_t *moved) {
    if (inLen != 16 || outAvail < 16) return kCCParamError;
    g_cc_hook(ref->op, ref->key, ref->len, in, out);
    *moved = 16;
    return kCCSuccess;
}
static CCCryptorStatus CCCryptorRelease(CCCryptorRef ref) { free(ref); return kCCSuccess; }
"#;

    /// The FIPS 197 appendix C vectors (AES-128, -192 and -256) through the glue, and 64 random
    /// blocks per key compared with the portable cipher.
    const HARNESS_C: &str = r#"
static int run_vectors(void) {
    static const char *vec[][3] = {
        { "000102030405060708090a0b0c0d0e0f", "00112233445566778899aabbccddeeff", "69c4e0d86a7b0430d8cdb78070b4c55a" },
        { "000102030405060708090a0b0c0d0e0f1011121314151617", "00112233445566778899aabbccddeeff", "dda97ca4864cdfe06eaf70a0ec0d7191" },
        { "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", "00112233445566778899aabbccddeeff", "8ea2b7ca516745bfeafc49904b496089" } };
    int fails = 0;
    for (int v = 0; v < 3; v++) {
        uint8_t key[32], pt[16], ct[16], out[16], back[16];
        size_t kl = strlen(vec[v][0]) / 2;
        for (size_t i = 0; i < kl; i++) sscanf(vec[v][0] + 2 * i, "%2hhx", &key[i]);
        for (size_t i = 0; i < 16; i++) { sscanf(vec[v][1] + 2 * i, "%2hhx", &pt[i]); sscanf(vec[v][2] + 2 * i, "%2hhx", &ct[i]); }
        RtAes k;
        if (!rt_aes_setkey(&k, key, kl)) return 99;
        rt_aes_encrypt_block(&k, pt, out);
        rt_aes_decrypt_block(&k, out, back);
        if (memcmp(out, ct, 16) || memcmp(back, pt, 16)) { printf("FAIL aes-%zu\n", kl * 8); fails++; }
        for (int b = 0; b < 64; b++) {
            uint8_t in[16], e1[16], e2[16];
            for (int i = 0; i < 16; i++) in[i] = (uint8_t)(rand() & 0xFF);
            rt_aes_encrypt_block(&k, in, e1);
            rt_aes_portable_encrypt(&k, in, e2);
            rt_aes_decrypt_block(&k, e1, back);
            if (memcmp(e1, e2, 16) || memcmp(back, in, 16)) { printf("FAIL aes-%zu random block\n", kl * 8); fails++; break; }
        }
        rt_aes_clear(&k);
    }
    puts(fails ? "aes=fail" : "aes=ok");
    return fails;
}
#ifdef RT_AES_COMMONCRYPTO
static void cc_hook(CCOperation op, const uint8_t *key, size_t len, const void *in, void *out) {
    RtAes t;
    rt_aes_setkey(&t, key, len);
    if (op == kCCEncrypt) rt_aes_portable_encrypt(&t, in, out); else rt_aes_portable_decrypt(&t, in, out);
    rt_aes_clear(&t);
}
void (*g_cc_hook)(CCOperation, const uint8_t *, size_t, const void *, void *) = cc_hook;
#endif
int main(void) { return run_vectors(); }
"#;

    fn run_aes(name: &str, defines: &[&str]) {
        let dir = std::env::temp_dir().join(format!("rosettost_aes_{name}_{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(dir.join("CommonCrypto")).unwrap();
        std::fs::write(
            dir.join("CommonCrypto/CommonCryptor.h"),
            COMMONCRYPTO_STUB_H,
        )
        .unwrap();
        let src = format!(
            "#include <stdbool.h>\n#include <stdint.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n\
             static void rt_trap(const char *m) {{ fprintf(stderr, \"%s\\n\", m); exit(2); }}\n{GLUE_AES_C}\n{HARNESS_C}"
        );
        std::fs::write(dir.join("aes.c"), src).unwrap();
        let bin = dir.join("aes");
        let cc = Command::new("clang")
            .args(["-O2", "-Wall", "-Werror", "-Wno-unused-function", "-I"])
            .arg(&dir)
            .args(defines)
            .arg(dir.join("aes.c"))
            .arg("-o")
            .arg(&bin)
            .output()
            .expect("clang is required to build Rosettost output");
        assert!(
            cc.status.success(),
            "{name}: {}",
            String::from_utf8_lossy(&cc.stderr)
        );
        let out = Command::new(&bin).output().unwrap();
        let stdout = String::from_utf8_lossy(&out.stdout);
        assert!(
            out.status.success() && stdout.contains("aes=ok"),
            "{name}: {stdout}"
        );
        let _ = std::fs::remove_dir_all(&dir);
    }

    /// The host backend: AES-NI on an x86-64 host that has it.
    #[test]
    fn aes_host_backend_matches_fips_197() {
        run_aes("host", &[]);
    }

    /// The portable masked-lookup cipher, which hosts without AES hardware use.
    #[test]
    fn aes_portable_backend_matches_fips_197() {
        run_aes("portable", &["-DRT_AES_NO_HW"]);
    }

    /// The macOS CommonCrypto backend, compiled against a stand-in header.
    #[test]
    fn aes_commoncrypto_backend_compiles_and_round_trips() {
        run_aes("commoncrypto", &["-DRT_AES_COMMONCRYPTO"]);
    }
}
