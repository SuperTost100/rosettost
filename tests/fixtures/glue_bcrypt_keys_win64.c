/* bcrypt symmetric keys (AES ECB and CBC with the FIPS 197 and SP 800-38A vectors), PBKDF2
   (RFC 6070 and RFC 7914 vectors), the documented failures of the asymmetric calls, and crypt32's
   CryptDecodeObjectEx and PFX checks. Prints "ok <check>" per check. */
#include "glue_common.h"
#include <bcrypt.h>
#include <wincrypt.h>

static int hex_eq(const UCHAR *got, const char *hex, DWORD n) {
    for (DWORD i = 0; i < n; i++) {
        int hi = hex[2 * i] <= '9' ? hex[2 * i] - '0' : hex[2 * i] - 'a' + 10;
        int lo = hex[2 * i + 1] <= '9' ? hex[2 * i + 1] - '0' : hex[2 * i + 1] - 'a' + 10;
        if (got[i] != (UCHAR)(hi * 16 + lo)) return 0;
    }
    return 1;
}
static void unhex(UCHAR *out, const char *hex, DWORD n) {
    for (DWORD i = 0; i < n; i++) {
        int hi = hex[2 * i] <= '9' ? hex[2 * i] - '0' : hex[2 * i] - 'a' + 10;
        int lo = hex[2 * i + 1] <= '9' ? hex[2 * i + 1] - '0' : hex[2 * i + 1] - 'a' + 10;
        out[i] = (UCHAR)(hi * 16 + lo);
    }
}

static void aes_checks(void) {
    BCRYPT_ALG_HANDLE aes = NULL;
    check("open_aes", BCryptOpenAlgorithmProvider(&aes, BCRYPT_AES_ALGORITHM, NULL, 0) == 0);
    DWORD v = 0, got = 0;
    check("aes_block_length", BCryptGetProperty(aes, BCRYPT_BLOCK_LENGTH, (PUCHAR)&v, 4, &got, 0) == 0 && v == 16 && got == 4);
    WCHAR mode[32];
    check("aes_default_cbc", BCryptGetProperty(aes, BCRYPT_CHAINING_MODE, (PUCHAR)mode, sizeof(mode), &got, 0) == 0 && wseq(mode, BCRYPT_CHAIN_MODE_CBC));
    BCRYPT_KEY_LENGTHS_STRUCT kl;
    check("aes_key_lengths", BCryptGetProperty(aes, BCRYPT_KEY_LENGTHS, (PUCHAR)&kl, sizeof(kl), &got, 0) == 0 && kl.dwMinLength == 128 && kl.dwMaxLength == 256 && kl.dwIncrement == 64);
    check("aes_gcm_not_supported", BCryptSetProperty(aes, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_GCM, sizeof(BCRYPT_CHAIN_MODE_GCM), 0) == (NTSTATUS)0xC00000BB);

    /* FIPS 197 C.1 and C.3 in ECB mode. */
    check("aes_set_ecb", BCryptSetProperty(aes, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_ECB, sizeof(BCRYPT_CHAIN_MODE_ECB), 0) == 0);
    UCHAR key[32], pt[64], ct[80], back[80];
    unhex(key, "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", 32);
    unhex(pt, "00112233445566778899aabbccddeeff", 16);
    BCRYPT_KEY_HANDLE k128 = NULL, k256 = NULL;
    check("generate_key_128", BCryptGenerateSymmetricKey(aes, &k128, NULL, 0, key, 16, 0) == 0);
    check("generate_key_256", BCryptGenerateSymmetricKey(aes, &k256, NULL, 0, key, 32, 0) == 0);
    BCRYPT_KEY_HANDLE bad = NULL;
    check("bad_key_length", BCryptGenerateSymmetricKey(aes, &bad, NULL, 0, key, 15, 0) == (NTSTATUS)0xC000000D);
    ULONG n = 0;
    check("ecb_128", BCryptEncrypt(k128, pt, 16, NULL, NULL, 0, ct, 16, &n, 0) == 0 && n == 16 && hex_eq(ct, "69c4e0d86a7b0430d8cdb78070b4c55a", 16));
    check("ecb_256", BCryptEncrypt(k256, pt, 16, NULL, NULL, 0, ct, 16, &n, 0) == 0 && hex_eq(ct, "8ea2b7ca516745bfeafc49904b496089", 16));
    check("ecb_256_decrypt", BCryptDecrypt(k256, ct, 16, NULL, NULL, 0, back, 16, &n, 0) == 0 && hex_eq(back, "00112233445566778899aabbccddeeff", 16));
    check("unaligned_needs_padding", BCryptEncrypt(k128, pt, 15, NULL, NULL, 0, ct, 16, &n, 0) == (NTSTATUS)0xC0000206);
    DWORD klen = 0;
    check("key_length", BCryptGetProperty(k256, BCRYPT_KEY_LENGTH, (PUCHAR)&klen, 4, &got, 0) == 0 && klen == 256);
    BCryptDestroyKey(k128);
    BCryptDestroyKey(k256);

    /* SP 800-38A F.2.1, CBC-AES128, through an imported key blob; the IV advances. */
    check("aes_set_cbc", BCryptSetProperty(aes, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_CBC, sizeof(BCRYPT_CHAIN_MODE_CBC), 0) == 0);
    UCHAR blob[12 + 16];
    BCRYPT_KEY_DATA_BLOB_HEADER *hdr = (BCRYPT_KEY_DATA_BLOB_HEADER*)blob;
    hdr->dwMagic = BCRYPT_KEY_DATA_BLOB_MAGIC; hdr->dwVersion = BCRYPT_KEY_DATA_BLOB_VERSION1; hdr->cbKeyData = 16;
    unhex(blob + 12, "2b7e151628aed2a6abf7158809cf4f3c", 16);
    BCRYPT_KEY_HANDLE kc = NULL;
    check("import_key", BCryptImportKey(aes, NULL, BCRYPT_KEY_DATA_BLOB, &kc, NULL, 0, blob, sizeof(blob), 0) == 0);
    unhex(pt, "6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51", 32);
    UCHAR iv[16];
    unhex(iv, "000102030405060708090a0b0c0d0e0f", 16);
    check("cbc_two_blocks", BCryptEncrypt(kc, pt, 32, NULL, iv, 16, ct, 32, &n, 0) == 0 && n == 32 &&
          hex_eq(ct, "7649abac8119b246cee98e9b12e9197d5086cb9b507219ee95db113a917678b2", 32));
    check("cbc_iv_advanced", hex_eq(iv, "5086cb9b507219ee95db113a917678b2", 16));
    UCHAR ex[64]; ULONG exn = 0;
    check("export_key", BCryptExportKey(kc, NULL, BCRYPT_KEY_DATA_BLOB, ex, sizeof(ex), &exn, 0) == 0 && exn == 28 && hex_eq(ex + 12, "2b7e151628aed2a6abf7158809cf4f3c", 16));

    /* Block padding: 20 bytes become 32, the size query says so, and decryption strips it. */
    unhex(iv, "000102030405060708090a0b0c0d0e0f", 16);
    check("padded_size_query", BCryptEncrypt(kc, pt, 20, NULL, iv, 16, NULL, 0, &n, BCRYPT_BLOCK_PADDING) == 0 && n == 32);
    check("padded_encrypt", BCryptEncrypt(kc, pt, 20, NULL, iv, 16, ct, sizeof(ct), &n, BCRYPT_BLOCK_PADDING) == 0 && n == 32);
    unhex(iv, "000102030405060708090a0b0c0d0e0f", 16);
    check("padded_decrypt", BCryptDecrypt(kc, ct, 32, NULL, iv, 16, back, sizeof(back), &n, BCRYPT_BLOCK_PADDING) == 0 && n == 20 &&
          hex_eq(back, "6bc1bee22e409f96e93d7e117393172aae2d8a57", 20));
    unhex(iv, "000102030405060708090a0b0c0d0e0f", 16);
    check("bad_padding", BCryptDecrypt(kc, pt, 32, NULL, iv, 16, back, sizeof(back), &n, BCRYPT_BLOCK_PADDING) == (NTSTATUS)0xC000003E);
    check("small_output", BCryptEncrypt(kc, pt, 32, NULL, NULL, 0, ct, 16, &n, 0) == (NTSTATUS)0xC0000023);
    /* Padding 0xFFFFFFF8 bytes needs 2^32 bytes of output, more than a ULONG can count. */
    n = 7;
    check("padded_size_overflow", BCryptEncrypt(kc, pt, 0xFFFFFFF8u, NULL, NULL, 0, NULL, 0, &n, BCRYPT_BLOCK_PADDING) == (NTSTATUS)0xC0000095);
    check("destroy_key", BCryptDestroyKey(kc) == 0);
    BCryptCloseAlgorithmProvider(aes, 0);
}

static void pbkdf2_checks(void) {
    BCRYPT_ALG_HANDLE sha1 = NULL, sha256 = NULL, plain = NULL;
    BCryptOpenAlgorithmProvider(&sha1, BCRYPT_SHA1_ALGORITHM, NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG);
    BCryptOpenAlgorithmProvider(&sha256, BCRYPT_SHA256_ALGORITHM, NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG);
    BCryptOpenAlgorithmProvider(&plain, BCRYPT_SHA256_ALGORITHM, NULL, 0);
    UCHAR dk[64];
    check("pbkdf2_sha1_c1", BCryptDeriveKeyPBKDF2(sha1, (PUCHAR)"password", 8, (PUCHAR)"salt", 4, 1, dk, 20, 0) == 0 &&
          hex_eq(dk, "0c60c80f961f0e71f3a9b524af6012062fe037a6", 20));
    check("pbkdf2_sha1_c4096", BCryptDeriveKeyPBKDF2(sha1, (PUCHAR)"password", 8, (PUCHAR)"salt", 4, 4096, dk, 20, 0) == 0 &&
          hex_eq(dk, "4b007901b765489abead49d926f721d065a429c1", 20));
    check("pbkdf2_sha1_long", BCryptDeriveKeyPBKDF2(sha1, (PUCHAR)"passwordPASSWORDpassword", 24, (PUCHAR)"saltSALTsaltSALTsaltSALTsaltSALTsalt", 36, 4096, dk, 25, 0) == 0 &&
          hex_eq(dk, "3d2eec4fe41c849b80c8d83662c0e44a8b291a964cf2f07038", 25));
    check("pbkdf2_sha256_64", BCryptDeriveKeyPBKDF2(sha256, (PUCHAR)"passwd", 6, (PUCHAR)"salt", 4, 1, dk, 64, 0) == 0 &&
          hex_eq(dk, "55ac046e56e3089fec1691c22544b605f94185216dde0465e68b9d57c20dacbc49ca9cccf179b645991664b39d77ef317c71b845b1e30bd509112041d3a19783", 64));
    check("pbkdf2_needs_hmac", BCryptDeriveKeyPBKDF2(plain, (PUCHAR)"p", 1, (PUCHAR)"s", 1, 1, dk, 16, 0) == (NTSTATUS)0xC000000D);
    check("pbkdf2_zero_iterations", BCryptDeriveKeyPBKDF2(sha1, (PUCHAR)"p", 1, (PUCHAR)"s", 1, 0, dk, 16, 0) == (NTSTATUS)0xC000000D);
    BCryptCloseAlgorithmProvider(sha1, 0);
    BCryptCloseAlgorithmProvider(sha256, 0);
    BCryptCloseAlgorithmProvider(plain, 0);
}

static void asymmetric_checks(void) {
    BCRYPT_ALG_HANDLE rsa = NULL;
    check("no_rsa_provider", BCryptOpenAlgorithmProvider(&rsa, BCRYPT_RSA_ALGORITHM, NULL, 0) == (NTSTATUS)0xC0000225 && rsa == NULL);
    BCRYPT_KEY_HANDLE kp = NULL;
    check("generate_key_pair_invalid", BCryptGenerateKeyPair((BCRYPT_ALG_HANDLE)0x1234, &kp, 2048, 0) == (NTSTATUS)0xC0000008);
    check("verify_invalid", BCryptVerifySignature((BCRYPT_KEY_HANDLE)0x1234, NULL, (PUCHAR)"x", 1, (PUCHAR)"y", 1, 0) == (NTSTATUS)0xC0000008);
}

static BYTE g_arena[256];
static int g_custom_allocs;
static LPVOID WINAPI custom_alloc(size_t n) { g_custom_allocs++; return n <= sizeof(g_arena) ? g_arena : NULL; }
static VOID WINAPI custom_free(LPVOID p) { (void)p; }

static void crypt32_checks(void) {
    /* SEQUENCE { INTEGER 0x00ff, OCTET STRING "ab" } */
    static const BYTE seq[] = { 0x30, 0x08, 0x02, 0x02, 0x00, 0xff, 0x04, 0x02, 'a', 'b' };
    DWORD size = 0;
    check("decode_seq_size", CryptDecodeObjectEx(X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, X509_SEQUENCE_OF_ANY, seq, sizeof(seq), 0, NULL, NULL, &size) && size > 0);
    BYTE buf[256];
    size = sizeof(buf);
    int ok = CryptDecodeObjectEx(X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, X509_SEQUENCE_OF_ANY, seq, sizeof(seq), 0, NULL, buf, &size);
    CRYPT_SEQUENCE_OF_ANY *any = (CRYPT_SEQUENCE_OF_ANY*)buf;
    check("decode_seq", ok && any->cValue == 2 && any->rgValue[0].cbData == 4 && any->rgValue[0].pbData[0] == 0x02 &&
          any->rgValue[1].cbData == 4 && any->rgValue[1].pbData[2] == 'a');
    size = sizeof(buf);
    ok = CryptDecodeObjectEx(X509_ASN_ENCODING, X509_MULTI_BYTE_UINT, any->rgValue[0].pbData, any->rgValue[0].cbData, 0, NULL, buf + 128, &size);
    CRYPT_UINT_BLOB *u = (CRYPT_UINT_BLOB*)(buf + 128);
    check("decode_uint", ok && u->cbData == 1 && u->pbData[0] == 0xff);
    size = 4;
    check("decode_more_data", !CryptDecodeObjectEx(X509_ASN_ENCODING, X509_SEQUENCE_OF_ANY, seq, sizeof(seq), 0, NULL, buf, &size) && GetLastError() == ERROR_MORE_DATA);
    BYTE *alloc = NULL;
    size = 0;
    check("decode_alloc", CryptDecodeObjectEx(X509_ASN_ENCODING, X509_SEQUENCE_OF_ANY, seq, sizeof(seq), CRYPT_DECODE_ALLOC_FLAG, NULL, &alloc, &size) &&
          alloc && ((CRYPT_SEQUENCE_OF_ANY*)alloc)->cValue == 2);
    LocalFree(alloc);
    static const BYTE notseq[] = { 0x04, 0x01, 0x00 };
    size = sizeof(buf);
    check("decode_bad_tag", !CryptDecodeObjectEx(X509_ASN_ENCODING, X509_SEQUENCE_OF_ANY, notseq, sizeof(notseq), 0, NULL, buf, &size) && GetLastError() == (DWORD)CRYPT_E_ASN1_BADTAG);

    /* CRYPT_DECODE_PARA's allocator gets the allocation when the caller supplies one. */
    CRYPT_DECODE_PARA para = { sizeof(para), custom_alloc, custom_free };
    alloc = NULL;
    size = 0;
    check("decode_custom_alloc", CryptDecodeObjectEx(X509_ASN_ENCODING, X509_SEQUENCE_OF_ANY, seq, sizeof(seq), CRYPT_DECODE_ALLOC_FLAG, &para, &alloc, &size) &&
          g_custom_allocs == 1 && alloc == g_arena && ((CRYPT_SEQUENCE_OF_ANY*)alloc)->cValue == 2);

    /* PFX { version 3, authSafe ContentInfo { id-data, [0] { OCTET STRING } } } */
    static BYTE pfx[] = { 0x30, 0x16, 0x02, 0x01, 0x03, 0x30, 0x11, 0x06, 0x09, 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x07, 0x01,
                          0xa0, 0x04, 0x04, 0x02, 0x30, 0x00 };
    CRYPT_DATA_BLOB b = { sizeof(pfx), pfx };
    check("pfx_is_blob", PFXIsPFXBlob(&b));
    CRYPT_DATA_BLOB nb = { sizeof(seq), (BYTE*)seq };
    check("not_pfx_blob", !PFXIsPFXBlob(&nb));
    static BYTE no_authsafe[] = { 0x30, 0x05, 0x02, 0x01, 0x03, 0x30, 0x00 };
    CRYPT_DATA_BLOB eb = { sizeof(no_authsafe), no_authsafe };
    check("pfx_needs_content_info", !PFXIsPFXBlob(&eb));
    check("pfx_import_fails", PFXImportCertStore(&b, L"", 0) == NULL && GetLastError() == ERROR_NOT_SUPPORTED);
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    aes_checks();
    pbkdf2_checks();
    asymmetric_checks();
    crypt32_checks();
    finish("glue_bcrypt_keys");
}
