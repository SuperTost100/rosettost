/* Security and crypto: tokens for the current user, SIDs, security descriptors and SDDL,
   privileges, random numbers, CryptoAPI and bcrypt hashes (known test vectors), profile
   folders, IsTextUnicode, ImageNtHeader, vectored handler registration, SSPI failures and the
   certificate stores. */
#include "glue_common.h"
#include <sddl.h>
#include <aclapi.h>
#include <wincrypt.h>
#include <bcrypt.h>
#include <userenv.h>
#define SECURITY_WIN32
#include <sspi.h>
#include <ntsecapi.h>
#include <winnetwk.h>

BOOLEAN WINAPI SystemFunction036(PVOID buf, ULONG len);
PIMAGE_NT_HEADERS WINAPI ImageNtHeader(PVOID base);

static unsigned char g_tok[1024];
static WCHAR g_w[1024];
static char g_s[1024];

static int hex_is(const unsigned char *d, DWORD n, const char *hex) {
    static const char digits[] = "0123456789abcdef";
    for (DWORD i = 0; i < n; i++) {
        if (hex[2 * i] != digits[d[i] >> 4] || hex[2 * i + 1] != digits[d[i] & 15]) return 0;
    }
    return hex[2 * n] == 0;
}

static int bcrypt_digest(LPCWSTR alg, ULONG flags, const char *key, const char *msg, unsigned char *out, ULONG outlen) {
    BCRYPT_ALG_HANDLE a = NULL; BCRYPT_HASH_HANDLE h = NULL;
    if (BCryptOpenAlgorithmProvider(&a, alg, NULL, flags) != 0) return 0;
    DWORD dl = 0, got = 0;
    if (BCryptGetProperty(a, BCRYPT_HASH_LENGTH, (PUCHAR)&dl, sizeof(dl), &got, 0) != 0 || dl != outlen) return 0;
    if (BCryptCreateHash(a, &h, NULL, 0, (PUCHAR)key, key ? slen(key) : 0, 0) != 0) return 0;
    BCryptHashData(h, (PUCHAR)msg, slen(msg), 0);
    int ok = BCryptFinishHash(h, out, outlen, 0) == 0;
    BCryptDestroyHash(h);
    BCryptCloseAlgorithmProvider(a, 0);
    return ok;
}

static int crypt_digest(ALG_ID id, const char *msg, unsigned char *out, DWORD outlen) {
    HCRYPTPROV p = 0; HCRYPTHASH h = 0;
    if (!CryptAcquireContextW(&p, NULL, NULL, PROV_RSA_AES, CRYPT_VERIFYCONTEXT)) return 0;
    if (!CryptCreateHash(p, id, 0, 0, &h)) return 0;
    CryptHashData(h, (const BYTE *)msg, slen(msg), 0);
    DWORD size = 0, sl = sizeof(size);
    int ok = CryptGetHashParam(h, HP_HASHSIZE, (BYTE *)&size, &sl, 0) && size == outlen;
    DWORD len = outlen;
    ok = ok && CryptGetHashParam(h, HP_HASHVAL, out, &len, 0) && len == outlen;
    CryptDestroyHash(h);
    CryptReleaseContext(p, 0);
    return ok;
}

/* The length of the DER element at d (header and contents), or 0 when its header is malformed. */
static DWORD der_len(const BYTE *d, DWORD n) {
    if (n < 2) return 0;
    DWORD len = d[1], hdr = 2;
    if (len & 0x80) {
        DWORD k = len & 0x7F;
        if (k == 0 || k > 4 || n < 2 + k) return 0;
        len = 0;
        for (DWORD i = 0; i < k; i++) len = (len << 8) | d[2 + i];
        hdr += k;
    }
    return hdr + len;
}
static int has_ext(const CERT_INFO *ci, const char *oid) {
    for (DWORD i = 0; i < ci->cExtension; i++) if (seq(ci->rgExtension[i].pszObjId, oid)) return 1;
    return 0;
}
static int is_oid(const char *s) {
    if (!s || *s < '0' || *s > '9') return 0;
    for (; *s; s++) if ((*s < '0' || *s > '9') && *s != '.') return 0;
    return 1;
}
static DWORD count_certs(HCERTSTORE st) {
    DWORD n = 0;
    PCCERT_CONTEXT c = NULL;
    while (st && (c = CertEnumCertificatesInStore(st, c)) != NULL) n++;
    return n;
}

static BYTE g_eku[4096];

/* ROOT serves the host's trust anchors with Windows semantics; MY opens empty. The Rust test
   sets ROSETTOST_NO_CA_BUNDLE when the host has no bundle, which skips the content checks. */
static void cert_store_checks(void) {
    char env[8];
    int have_bundle = GetEnvironmentVariableA("ROSETTOST_NO_CA_BUNDLE", env, sizeof(env)) == 0;
    HCERTSTORE root = CertOpenSystemStoreA(0, "ROOT");
    check("root_store_opens", root != NULL);
    DWORD certs = 0, der_bad = 0, layout_bad = 0, time_bad = 0, eku_bad = 0, ku_bad = 0, no_eku = 0, ku_sign = 0, named = 0, name_bad = 0;
    PCCERT_CONTEXT ctx = NULL;
    while (root && (ctx = CertEnumCertificatesInStore(root, ctx)) != NULL) {
        certs++;
        const CERT_INFO *ci = ctx->pCertInfo;
        if (ctx->dwCertEncodingType != (X509_ASN_ENCODING | PKCS_7_ASN_ENCODING) || ctx->hCertStore != root || !ci
            || !ci->Subject.cbData || ci->Subject.pbData[0] != 0x30 || !ci->Issuer.cbData || ci->Issuer.pbData[0] != 0x30) {
            layout_bad++;
            continue;
        }
        if (!ctx->pbCertEncoded || ctx->pbCertEncoded[0] != 0x30 || der_len(ctx->pbCertEncoded, ctx->cbCertEncoded) != ctx->cbCertEncoded) der_bad++;
        if (CompareFileTime(&ci->NotBefore, &ci->NotAfter) >= 0) time_bad++;

        /* Enhanced key usage: no extension means good for all uses (CRYPT_E_NOT_FOUND). */
        DWORD sz = 0, sz2 = sizeof(g_eku);
        CERT_ENHKEY_USAGE *u = (CERT_ENHKEY_USAGE *)g_eku;
        SetLastError(5);
        if (!CertGetEnhancedKeyUsage(ctx, 0, NULL, &sz) || sz < sizeof(CERT_ENHKEY_USAGE) || sz > sizeof(g_eku)) eku_bad++;
        else {
            SetLastError(5);
            BOOL ok = CertGetEnhancedKeyUsage(ctx, 0, u, &sz2);
            DWORD err = GetLastError();
            if (!ok || sz2 != sz) eku_bad++;
            else if (!has_ext(ci, szOID_ENHANCED_KEY_USAGE)) {
                if (u->cUsageIdentifier != 0 || err != (DWORD)CRYPT_E_NOT_FOUND) eku_bad++;
                else no_eku++;
            } else {
                if (u->cUsageIdentifier == 0 && err != 0) eku_bad++;
                for (DWORD i = 0; i < u->cUsageIdentifier; i++) {
                    BYTE *s = (BYTE *)u->rgpszUsageIdentifier[i];
                    if (s < g_eku || s >= g_eku + sz || !is_oid((const char *)s)) eku_bad++;
                }
            }
        }

        /* Intended key usage: the keyUsage bits, or FALSE with last error 0 without one. */
        BYTE ku[2] = { 0xFF, 0xFF };
        SetLastError(5);
        BOOL kok = CertGetIntendedKeyUsage(ctx->dwCertEncodingType, (PCERT_INFO)ci, ku, sizeof(ku));
        if (has_ext(ci, szOID_KEY_USAGE)) {
            if (!kok) ku_bad++;
            else if (ku[0] & CERT_KEY_CERT_SIGN_KEY_USAGE) ku_sign++;
        } else if (kok || GetLastError() != 0 || ku[0] || ku[1]) ku_bad++;

        DWORD need = CertGetNameStringA(ctx, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, NULL, NULL, 0);
        DWORD got = CertGetNameStringA(ctx, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, NULL, g_s, sizeof(g_s));
        if (need != got || got != slen(g_s) + 1) name_bad++;
        else if (got > 1) named++;
    }
    check("root_enum_ends_not_found", root && GetLastError() == (DWORD)CRYPT_E_NOT_FOUND);
    if (have_bundle) {
        check_num("root_has_certificates", certs > 0, certs);
        check_num("root_context_layout", !layout_bad, layout_bad);
        check_num("root_der_sequence_length", !der_bad, der_bad);
        check_num("root_not_before_after", !time_bad, time_bad);
        check_num("root_enhanced_key_usage", !eku_bad, eku_bad);
        check_num("root_no_eku_good_for_all", no_eku > 0, no_eku);
        check_num("root_intended_key_usage", !ku_bad, ku_bad);
        check_num("root_key_cert_sign", ku_sign > 0, ku_sign);
        check_num("root_display_names", !name_bad && named > 0, name_bad);
    } else {
        put("skip root store contents: the host has no CA bundle\n");
    }

    /* Contexts are reference counted and keep their store alive past CertCloseStore. */
    if (root && certs) {
        PCCERT_CONTEXT first = CertEnumCertificatesInStore(root, NULL);
        PCCERT_CONTEXT dup = CertDuplicateCertificateContext(first);
        check("duplicate_same_context", first && dup == first);
        PCCERT_CONTEXT second = CertEnumCertificatesInStore(root, first);
        check("enum_frees_previous", certs == 1 || second != NULL);
        CertFreeCertificateContext(second);
        DWORD small = 4;
        check("eku_more_data", !CertGetEnhancedKeyUsage(dup, 0, (CERT_ENHKEY_USAGE *)g_eku, &small) && GetLastError() == ERROR_MORE_DATA && small >= sizeof(CERT_ENHKEY_USAGE));
        SetLastError(0);
        check("close_pending", !CertCloseStore(root, CERT_CLOSE_STORE_CHECK_FLAG) && GetLastError() == (DWORD)CRYPT_E_PENDING_CLOSE);
        check("context_outlives_store", dup->pbCertEncoded[0] == 0x30 && CertGetNameStringA(dup, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, NULL, g_s, sizeof(g_s)) >= 1);
        check("free_last_context", CertFreeCertificateContext(dup));
    } else if (root) {
        check("close_root", CertCloseStore(root, 0));
    }

    /* The same anchors through the wide name (any case) and CertOpenStore. */
    HCERTSTORE rootw = CertOpenSystemStoreW(0, L"root");
    DWORD wn = count_certs(rootw);
    check_num("root_store_wide_name", rootw && wn == certs && CertCloseStore(rootw, 0), wn);
    HCERTSTORE sys = CertOpenStore(CERT_STORE_PROV_SYSTEM_A, 0, 0, CERT_SYSTEM_STORE_LOCAL_MACHINE | CERT_STORE_READONLY_FLAG, "ROOT");
    DWORD sn = count_certs(sys);
    check_num("root_store_open_store", sys && sn == certs && CertCloseStore(sys, 0), sn);

    HCERTSTORE my = CertOpenSystemStoreA(0, "MY");
    SetLastError(0);
    check("my_store_empty", my && CertEnumCertificatesInStore(my, NULL) == NULL && GetLastError() == (DWORD)CRYPT_E_NOT_FOUND && CertCloseStore(my, 0));
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD len = 0;

    /* The process token describes the current user. */
    HANDLE tok = NULL;
    check("open_process_token", OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok) && tok);
    SetLastError(0);
    check_num("token_user_size", !GetTokenInformation(tok, TokenUser, NULL, 0, &len) && GetLastError() == ERROR_INSUFFICIENT_BUFFER && len > 16, GetLastError());
    check("token_user", GetTokenInformation(tok, TokenUser, g_tok, sizeof(g_tok), &len));
    PSID user = ((TOKEN_USER *)g_tok)->User.Sid;
    LPSTR sidstr = NULL;
    check("user_sid_string", IsValidSid(user) && ConvertSidToStringSidA(user, &sidstr) && contains(sidstr, "S-1-5-21-"));
    LocalFree(sidstr);
    TOKEN_ELEVATION el; el.TokenIsElevated = 7;
    check("token_elevation", GetTokenInformation(tok, TokenElevation, &el, sizeof(el), &len) && el.TokenIsElevated <= 1);
    static unsigned char groups[1024];
    check("token_groups", GetTokenInformation(tok, TokenGroups, groups, sizeof(groups), &len) && ((TOKEN_GROUPS *)groups)->GroupCount >= 3);

    /* SIDs. */
    SID_IDENTIFIER_AUTHORITY world = SECURITY_WORLD_SID_AUTHORITY, nt = SECURITY_NT_AUTHORITY;
    PSID everyone = NULL, admins = NULL, parsed = NULL;
    check("allocate_sid", AllocateAndInitializeSid(&world, 1, SECURITY_WORLD_RID, 0, 0, 0, 0, 0, 0, 0, &everyone));
    check("allocate_admins", AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &admins));
    BOOL member = FALSE;
    check("member_of_everyone", CheckTokenMembership(NULL, everyone, &member) && member);
    check("string_sid", ConvertStringSidToSidA("S-1-5-32-544", &parsed) && EqualSid(parsed, admins) && GetLengthSid(admins) == 16);
    check("sid_fields", *GetSidSubAuthorityCount(admins) == 2 && *GetSidSubAuthority(admins, 1) == DOMAIN_ALIAS_RID_ADMINS);
    static unsigned char copy[64];
    SetLastError(0);
    check_num("copy_sid_small", !CopySid(8, copy, admins) && GetLastError() == ERROR_INSUFFICIENT_BUFFER, GetLastError());
    check("copy_sid", CopySid(sizeof(copy), copy, admins) && EqualSid(copy, admins) && !EqualSid(copy, everyone));
    DWORD nlen = 64, dlen = 64; SID_NAME_USE use;
    static char name[64], dom[64];
    check("lookup_account_sid", LookupAccountSidA(NULL, admins, name, &nlen, dom, &dlen, &use) && seq(name, "Administrators") && seq(dom, "BUILTIN"));
    nlen = 64; dlen = 64;
    check("lookup_user_sid", LookupAccountSidA(NULL, user, name, &nlen, dom, &dlen, &use) && use == SidTypeUser && nlen > 0);
    /* LookupAccountName is LookupAccountSid backwards: "name" or "DOMAIN\name" */
    static BYTE named[68]; static WCHAR wdom[64]; static char user_name[64];
    DWORD sl = sizeof(named), wdl = 64;
    check("lookup_account_name", LookupAccountNameW(NULL, L"BUILTIN\\Administrators", named, &sl, wdom, &wdl, &use)
          && EqualSid(named, admins) && use == SidTypeAlias && wdl == 7);
    memcpy(user_name, name, sizeof(user_name));
    sl = sizeof(named); dlen = 64;
    check("lookup_user_name", LookupAccountNameA(NULL, user_name, named, &sl, dom, &dlen, &use) && EqualSid(named, user) && use == SidTypeUser);
    sl = 4; wdl = 64;
    SetLastError(0);
    check_num("lookup_account_name_small", !LookupAccountNameW(NULL, L"Everyone", named, &sl, wdom, &wdl, &use) && GetLastError() == ERROR_INSUFFICIENT_BUFFER && sl == 12, sl);
    sl = sizeof(named); wdl = 64;
    SetLastError(0);
    check_num("lookup_account_name_unknown", !LookupAccountNameW(NULL, L"no_such_account_rosettost", named, &sl, wdom, &wdl, &use) && GetLastError() == ERROR_NONE_MAPPED, GetLastError());
    /* this computer by name is local; another computer can't be reached */
    static WCHAR here[64]; DWORD hl = 64;
    GetComputerNameW(here, &hl);
    sl = sizeof(named); wdl = 64;
    check("lookup_account_name_here", LookupAccountNameW(here, L"BUILTIN\\Administrators", named, &sl, wdom, &wdl, &use) && EqualSid(named, admins));
    sl = sizeof(named); dlen = 64;
    SetLastError(0);
    check_num("lookup_account_name_remote", !LookupAccountNameA("\\\\no-such-host-rosettost", user_name, named, &sl, dom, &dlen, &use) && GetLastError() == RPC_S_SERVER_UNAVAILABLE, GetLastError());

    /* LSA: a standard user opens the policy for lookups, and can't change account rights */
    LSA_OBJECT_ATTRIBUTES oa; zero(&oa, sizeof oa);
    LSA_HANDLE pol = NULL, pol2 = NULL;
    check("lsa_open_lookup", LsaOpenPolicy(NULL, &oa, POLICY_LOOKUP_NAMES, &pol) == 0 && pol);
    static WCHAR right_name[] = L"SeLockMemoryPrivilege";
    LSA_UNICODE_STRING right = { sizeof(right_name) - 2, sizeof(right_name), right_name };
    check("lsa_add_rights_denied", LsaAddAccountRights(pol, user, &right, 1) == (NTSTATUS)0xC0000022);
    check("lsa_close", LsaClose(pol) == 0 && LsaClose((LSA_HANDLE)(ULONG_PTR)0x1234) == (NTSTATUS)0xC0000008);
    /* a closed handle is gone */
    check("lsa_closed_handle", LsaClose(pol) == (NTSTATUS)0xC0000008 && LsaAddAccountRights(pol, user, &right, 1) == (NTSTATUS)0xC0000008);
    check("lsa_open_create_denied", LsaOpenPolicy(NULL, &oa, POLICY_CREATE_ACCOUNT | POLICY_LOOKUP_NAMES, &pol2) == (NTSTATUS)0xC0000022 && !pol2);
    LSA_UNICODE_STRING sys = { (USHORT)(hl * 2), (USHORT)(hl * 2), here };
    pol = NULL;
    check("lsa_open_here", LsaOpenPolicy(&sys, &oa, POLICY_LOOKUP_NAMES, &pol) == 0 && pol && LsaClose(pol) == 0);
    static WCHAR far_host[] = L"\\\\no-such-host-rosettost";
    LSA_UNICODE_STRING far_sys = { sizeof(far_host) - 2, sizeof(far_host), far_host };
    pol = NULL;
    NTSTATUS st = LsaOpenPolicy(&far_sys, &oa, POLICY_LOOKUP_NAMES, &pol);
    check_num("lsa_open_remote", st == (NTSTATUS)0xC0020017 && !pol, (unsigned)st); /* RPC_NT_SERVER_UNAVAILABLE */

    /* mpr: no Windows network provider */
    HANDLE en = NULL;
    check("wnet_open_enum_no_network", WNetOpenEnumW(RESOURCE_GLOBALNET, RESOURCETYPE_ANY, 0, NULL, &en) == ERROR_NO_NETWORK);
    static WCHAR remote[260]; DWORD rl = 260;
    check("wnet_get_connection", WNetGetConnectionW(L"Z:", remote, &rl) == ERROR_NO_NETWORK);
    DWORD wec = 7; static WCHAR web[16], wnb[16];
    web[0] = 'x'; wnb[0] = 'x';
    check("wnet_last_error", WNetGetLastErrorW(&wec, web, 16, wnb, 16) == NO_ERROR && wec == 0 && web[0] == 0 && wnb[0] == 0);
    /* nNameBufSize is a DWORD: a 0 capacity with garbage in the upper half of its slot writes nothing */
    DWORD (WINAPI *last_error64)(LPDWORD, LPWSTR, DWORD, LPWSTR, DWORD64) = (void *)WNetGetLastErrorW;
    wnb[0] = 'x';
    check("wnet_last_error_dword", last_error64(&wec, web, 16, wnb, 0xFFFFFFFF00000000ull) == NO_ERROR && wnb[0] == 'x');
    check("wnet_close_enum_bad_handle", WNetCloseEnum(NULL) == ERROR_INVALID_HANDLE);
    LocalFree(parsed);
    FreeSid(admins);

    /* Privileges and impersonation. */
    LUID luid;
    check("lookup_privilege", LookupPrivilegeValueW(NULL, L"SeDebugPrivilege", &luid) && luid.LowPart == 20);
    SetLastError(0);
    check_num("unknown_privilege", !LookupPrivilegeValueA(NULL, "SeNoSuchPrivilege", &luid) && GetLastError() == ERROR_NO_SUCH_PRIVILEGE, GetLastError());
    TOKEN_PRIVILEGES tp; tp.PrivilegeCount = 1; tp.Privileges[0].Luid.LowPart = 20; tp.Privileges[0].Luid.HighPart = 0; tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    SetLastError(0);
    check_num("adjust_privileges_not_held", AdjustTokenPrivileges(tok, FALSE, &tp, sizeof(tp), NULL, NULL) && GetLastError() == ERROR_NOT_ALL_ASSIGNED, GetLastError());
    HANDLE tt = NULL;
    SetLastError(0);
    check_num("no_thread_token", !OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &tt) && GetLastError() == ERROR_NO_TOKEN, GetLastError());
    check("impersonate_self", ImpersonateSelf(SecurityImpersonation) && OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &tt) && tt);
    CloseHandle(tt);
    check("revert_to_self", RevertToSelf());
    CloseHandle(tok);
    DWORD ul = 2;
    SetLastError(0);
    check_num("user_name_size", !GetUserNameW(g_w, &ul) && GetLastError() == ERROR_INSUFFICIENT_BUFFER && ul > 1, GetLastError());
    ul = 1024;
    check("user_name", GetUserNameA(g_s, &ul) && ul == slen(g_s) + 1);

    /* Security descriptors. */
    SECURITY_DESCRIPTOR sd;
    BOOL present = FALSE, defaulted = TRUE; PACL dacl = (PACL)1;
    check("security_descriptor", InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION) && SetSecurityDescriptorDacl(&sd, TRUE, NULL, FALSE)
          && GetSecurityDescriptorDacl(&sd, &present, &dacl, &defaulted) && present && dacl == NULL && !defaulted);
    /* An absolute descriptor's length starts at its own size, a self-relative one's at 20. */
    check_num("sd_length_absolute", GetSecurityDescriptorLength(&sd) == sizeof(SECURITY_DESCRIPTOR), GetSecurityDescriptorLength(&sd));
    PSECURITY_DESCRIPTOR psd = NULL; ULONG sdlen = 0;
    check("sddl", ConvertStringSecurityDescriptorToSecurityDescriptorW(L"O:BAD:P(A;OICI;GA;;;WD)(A;;0x1200a9;;;BU)", SDDL_REVISION_1, &psd, &sdlen) && sdlen > 20);
    PSID owner = NULL; BOOL od = TRUE;
    PSID admins2 = NULL; ConvertStringSidToSidW(L"BA", &admins2);
    check("sddl_owner", GetSecurityDescriptorOwner(psd, &owner, &od) && admins2 && EqualSid(owner, admins2));
    check("sddl_dacl", GetSecurityDescriptorDacl(psd, &present, &dacl, &defaulted) && present && dacl && dacl->AceCount == 2);
    LocalFree(psd);
    PSID group = NULL, system = NULL; BOOL gd = TRUE, sacl_present = TRUE; PACL sacl = (PACL)1;
    ConvertStringSidToSidW(L"SY", &system);
    check("sddl_group", ConvertStringSecurityDescriptorToSecurityDescriptorW(L"O:BAG:SYD:(A;;GA;;;WD)", SDDL_REVISION_1, &psd, NULL)
          && GetSecurityDescriptorGroup(psd, &group, &gd) && system && EqualSid(group, system) && !gd
          && GetSecurityDescriptorSacl(psd, &sacl_present, &sacl, &gd) && !sacl_present && sacl == NULL);
    SECURITY_DESCRIPTOR_CONTROL sdc = 0; DWORD sdrev = 0;
    check_num("sd_control", GetSecurityDescriptorControl(psd, &sdc, &sdrev) && (sdc & SE_SELF_RELATIVE) && (sdc & SE_DACL_PRESENT) && !(sdc & SE_SACL_PRESENT) && sdrev == SECURITY_DESCRIPTOR_REVISION, sdc);
    LocalFree(psd); LocalFree(admins2); LocalFree(system);
    SetLastError(0);
    check_num("sddl_bad", !ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(Z;;GA;;;WD)", SDDL_REVISION_1, &psd, NULL) && GetLastError() == ERROR_INVALID_PARAMETER, GetLastError());
    HANDLE f = CreateFileA("owned.txt", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    CloseHandle(f);
    PSECURITY_DESCRIPTOR fsd = NULL; PSID fowner = NULL; PACL fdacl = NULL;
    DWORD err = GetNamedSecurityInfoW(L"owned.txt", SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &fowner, NULL, &fdacl, NULL, &fsd);
    check_num("file_owner_is_user", err == ERROR_SUCCESS && fowner && EqualSid(fowner, user) && fdacl && fdacl->AceCount == 3, err);
    /* The length comes from the descriptor itself, so a copy of it has the same one (Go's
       x/sys/windows copies the descriptor and then asks). */
    DWORD fsd_len = fsd ? GetSecurityDescriptorLength(fsd) : 0;
    static unsigned char sd_copy[1024];
    if (fsd_len && fsd_len <= sizeof(sd_copy)) for (DWORD i = 0; i < fsd_len; i++) sd_copy[i] = ((unsigned char *)fsd)[i];
    check_num("sd_length_of_a_copy", fsd_len > 20 && fsd_len <= sizeof(sd_copy) && GetSecurityDescriptorLength(sd_copy) == fsd_len, fsd_len);
    LocalFree(fsd);

    /* Random numbers. */
    unsigned char rnd[32]; zero(rnd, sizeof(rnd));
    check("bcrypt_gen_random", BCryptGenRandom(NULL, rnd, sizeof(rnd), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0);
    int nonzero = 0; for (int i = 0; i < 32; i++) nonzero |= rnd[i];
    check("random_bytes", nonzero);
    check("rtl_gen_random", SystemFunction036(rnd, sizeof(rnd)));
    check("bcrypt_rng_needs_handle_or_flag", BCryptGenRandom(NULL, rnd, sizeof(rnd), 0) != 0);

    /* Hashes. */
    unsigned char d[64];
    check("sha256_abc", bcrypt_digest(BCRYPT_SHA256_ALGORITHM, 0, NULL, "abc", d, 32) && hex_is(d, 32, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    check("sha256_two_blocks", bcrypt_digest(BCRYPT_SHA256_ALGORITHM, 0, NULL, "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", d, 32) && hex_is(d, 32, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
    check("hmac_sha256", bcrypt_digest(BCRYPT_SHA256_ALGORITHM, BCRYPT_ALG_HANDLE_HMAC_FLAG, "key", "The quick brown fox jumps over the lazy dog", d, 32) && hex_is(d, 32, "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8"));
    check("sha512_abc", bcrypt_digest(BCRYPT_SHA512_ALGORITHM, 0, NULL, "abc", d, 64) && hex_is(d, 64, "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f"));
    check("sha384_abc", bcrypt_digest(BCRYPT_SHA384_ALGORITHM, 0, NULL, "abc", d, 48) && hex_is(d, 48, "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed8086072ba1e7cc2358baeca134c825a7"));
    check("md5_abc", crypt_digest(CALG_MD5, "abc", d, 16) && hex_is(d, 16, "900150983cd24fb0d6963f7d28e17f72"));
    check("sha1_abc", crypt_digest(CALG_SHA1, "abc", d, 20) && hex_is(d, 20, "a9993e364706816aba3e25717850c26c9cd0d89d"));
    check("sha256_cryptoapi", crypt_digest(CALG_SHA_256, "", d, 32) && hex_is(d, 32, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    BCRYPT_ALG_HANDLE bad = NULL;
    check("unknown_algorithm", BCryptOpenAlgorithmProvider(&bad, L"NOPE", NULL, 0) != 0);

    /* Profile folders, text detection, PE headers, handler registration. */
    DWORD psz = 1024;
    check("profile_directory", GetUserProfileDirectoryW(NULL, g_w, &psz) && g_w[0] == 'C' && g_w[1] == ':' && psz > 3);
    check("is_text_unicode", IsTextUnicode(L"hello world", 22, NULL));
    PIMAGE_NT_HEADERS nth = ImageNtHeader(GetModuleHandleA(NULL));
    check("image_nt_header", nth && nth->Signature == IMAGE_NT_SIGNATURE);
    PVOID veh = AddVectoredExceptionHandler(1, (PVECTORED_EXCEPTION_HANDLER)entry);
    check("vectored_handler", veh && RemoveVectoredExceptionHandler(veh) && !RemoveVectoredExceptionHandler(veh));

    /* SSPI fails with its documented code. */
    CredHandle cred; TimeStamp ts;
    check("sspi_no_package", AcquireCredentialsHandleA(NULL, "Negotiate", SECPKG_CRED_OUTBOUND, NULL, NULL, NULL, NULL, &cred, &ts) == SEC_E_SECPKG_NOT_FOUND);

    cert_store_checks();

    FreeSid(everyone);
    /* The pseudo token of GetCurrentProcessToken(), which Rust's std::env::home_dir passes. */
    WCHAR prof[MAX_PATH];
    DWORD prof_len = MAX_PATH;
    check("profile_dir_pseudo_token", GetUserProfileDirectoryW((HANDLE)(LONG_PTR)-4, prof, &prof_len) && prof[1] == L':');
    BYTE tu[256];
    DWORD tu_len = 0;
    check("token_user_pseudo_token", GetTokenInformation((HANDLE)(LONG_PTR)-4, TokenUser, tu, sizeof(tu), &tu_len) && tu_len > 0);

    /* IsWellKnownSid against SIDs built for well-known types. */
    BYTE wk[SECURITY_MAX_SID_SIZE];
    DWORD wk_len = sizeof(wk);
    check("well_known_world", CreateWellKnownSid(WinWorldSid, NULL, wk, &wk_len) && IsWellKnownSid(wk, WinWorldSid) && !IsWellKnownSid(wk, WinBuiltinAdministratorsSid));
    wk_len = sizeof(wk);
    check("well_known_admins", CreateWellKnownSid(WinBuiltinAdministratorsSid, NULL, wk, &wk_len) && IsWellKnownSid(wk, WinBuiltinAdministratorsSid) && !IsWellKnownSid(wk, WinWorldSid));
    /* Against a literal SID, so the two calls can't agree on the same wrong mapping: S-1-5-4 is
       Interactive (type 11); Creator Group (type 4) is S-1-3-1. */
    PSID interactive = NULL;
    wk_len = sizeof(wk);
    check("well_known_interactive", ConvertStringSidToSidA("S-1-5-4", &interactive) && IsWellKnownSid(interactive, WinInteractiveSid)
          && !IsWellKnownSid(interactive, WinCreatorGroupSid)
          && CreateWellKnownSid(WinInteractiveSid, NULL, wk, &wk_len) && EqualSid(wk, interactive));
    if (interactive) LocalFree(interactive);

    finish("glue_security");
}
