/* msvcrt strings, numbers, character classes, locale and multibyte conversion, sorting with a
   guest comparator, rand, integer helpers, time formatting, path splitting and math errno. */
#include "crt_common.h"
#include <ctype.h>
#include <wctype.h>
#include <locale.h>
#include <limits.h>
#include <math.h>
#include <time.h>
#include <stdint.h>

static int cmp_int(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}
typedef struct { const char *name; int age; } Person;
static int cmp_person(const void *a, const void *b) {
    return strcmp(((const Person *)a)->name, ((const Person *)b)->name);
}
static int cmp_desc_counted(void *ctx, const void *a, const void *b) {
    (*(int *)ctx)++;
    return cmp_int(b, a);
}

int main(void) {
    char b[128];
    char *end;
    wchar_t w[64];

    /* strtol family: Windows long is 32 bits; overflow clamps and sets ERANGE. */
    check_int("strtol", strtol("  -123abc", &end, 10), -123);
    check_str("strtol end", end, "abc");
    errno = 0;
    check_int("strtol overflow clamps", strtol("2147483648", NULL, 10), 2147483647);
    check_int("strtol overflow errno", errno, ERANGE);
    errno = 0;
    check_int("strtoul of -1", (long long)strtoul("-1", NULL, 10), 4294967295LL);
    check_int("strtoul of -1 is not an error", errno, 0);
    check_int("strtoul overflow", (long long)strtoul("4294967296", NULL, 10), 4294967295LL);
    check_int("strtoul overflow errno", errno, ERANGE);
    check_int("strtol base 0 hex", strtol("0x1A", NULL, 0), 26);
    check_int("strtol base 0 octal", strtol("077", NULL, 0), 63);
    check_int("strtol base 36", strtol("zz", NULL, 36), 1295);
    check_int("strtol no digits", strtol("xyz", &end, 10), 0);
    check_str("strtol no digits end", end, "xyz");
    check("_strtoi64 min", _strtoi64("-9223372036854775808", NULL, 10) == INT64_MIN);
    check("_strtoui64 max", _strtoui64("18446744073709551615", NULL, 10) == UINT64_MAX);
    check("_strtoui64 negates 2^63", _strtoui64("-9223372036854775808", NULL, 10) == 9223372036854775808ULL);
    check("strtod", strtod("1.5e3xyz", &end) == 1500.0 && strcmp(end, "xyz") == 0);
    {
        wchar_t *wend;
        check_int("wcstol", wcstol(L"42z", &wend, 10), 42);
        check("wcstol end", *wend == L'z');
        check("wcstod", wcstod(L"-2.5q", &wend) == -2.5 && *wend == L'q');
    }
    check_int("atoi", atoi("  77x"), 77);
    check_int("atol", atol("-5"), -5);
    check("atof", atof("2.75") == 2.75);
    check("_atoi64", _atoi64("123456789012") == 123456789012LL);
    check_int("_wtoi", _wtoi(L"314"), 314);

    check_str("_itoa negative hex", _itoa(-255, b, 16), "ffffff01");
    check_str("_itoa negative decimal", _itoa(-255, b, 10), "-255");
    check_str("_itoa binary", _itoa(5, b, 2), "101");
    check_str("_ui64toa", _ui64toa(UINT64_MAX, b, 10), "18446744073709551615");
    check_str("_i64toa", _i64toa(INT64_MIN, b, 10), "-9223372036854775808");
    check_str("_ultoa", _ultoa(0xFFFFFFFFul, b, 16), "ffffffff");
    check("_itow", wsame(_itow(-42, w, 10), L"-42"));

    /* Case-insensitive compares fold ASCII only in the C locale. */
    check_int("_stricmp equal", _stricmp("HeLLo", "hello"), 0);
    check("_stricmp order", _stricmp("a", "B") < 0);
    check_int("_strnicmp", _strnicmp("abcX", "ABCy", 3), 0);
    check_int("_wcsicmp", _wcsicmp(L"HeLLo", L"hello"), 0);
    check("_wcsicmp leaves non-ASCII in the C locale", _wcsicmp(L"\u00c4", L"\u00e4") != 0);
    {
        char t[] = "a,b;;c";
        char *tok = strtok(t, ",;");
        check_str("strtok 1", tok, "a");
        check_str("strtok 2", strtok(NULL, ",;"), "b");
        check_str("strtok 3", strtok(NULL, ",;"), "c");
        check("strtok end", strtok(NULL, ",;") == NULL);
        char t2[] = "x y";
        char *ctx = NULL;
        check_str("strtok_s", strtok_s(t2, " ", &ctx), "x");
        check_str("strtok_s next", strtok_s(NULL, " ", &ctx), "y");
    }
    {
        char *dup = _strdup("MiXed");
        check_str("_strlwr", _strlwr(dup), "mixed");
        check_str("_strupr", _strupr(dup), "MIXED");
        check_str("_strrev", _strrev(dup), "DEXIM");
        free(dup);
        char small[4];
        check_int("strcpy_s too small", strcpy_s(small, sizeof(small), "abcd"), ERANGE);
        check_int("strcpy_s too small empties", small[0], 0);
        check_int("strncpy_s truncate", strncpy_s(small, sizeof(small), "abcdef", _TRUNCATE), STRUNCATE);
        check_str("strncpy_s truncate text", small, "abc");
        check_int("strcat_s", strcpy_s(b, sizeof(b), "ab") | strcat_s(b, sizeof(b), "cd"), 0);
        check_str("strcat_s text", b, "abcd");
    }
    check_str("strerror ENOENT", strerror(ENOENT), "No such file or directory");
    check_str("strerror EACCES", strerror(EACCES), "Permission denied");
    check_str("strerror EAGAIN", strerror(EAGAIN), "Resource temporarily unavailable");

    /* Wide strings are UTF-16. */
    check_int("sizeof wchar_t", (long long)sizeof(wchar_t), 2);
    wcscpy(w, L"hello");
    wcscat(w, L" world");
    check_int("wcslen", (long long)wcslen(w), 11);
    check_int("wcscmp", wcscmp(w, L"hello world"), 0);
    check("wcsncmp", wcsncmp(w, L"help", 3) == 0 && wcsncmp(w, L"help", 4) < 0);
    check("wcschr", wcschr(w, L'o') == w + 4 && wcsrchr(w, L'o') == w + 7);
    check("wcsstr", wcsstr(w, L"wor") == w + 6 && wcsstr(w, L"xyz") == NULL);
    check_int("wcsspn", (long long)wcsspn(L"aabbc", L"ab"), 4);

    /* Character classes in the C locale: ASCII only. */
    check("isalpha", isalpha('a') && isalpha('Z') && !isalpha('1') && !isalpha(0xE9));
    check("isspace and isblank", isspace('\t') && isspace(' ') && !isspace('x'));
    check("isprint", isprint(' ') && !isprint('\t') && isprint('~'));
    check("isxdigit and ispunct", isxdigit('F') && !isxdigit('g') && ispunct('!') && !ispunct('a'));
    check("toupper and tolower", toupper('a') == 'A' && tolower('Q') == 'q' && tolower(0xC9) == 0xC9);
    check("iswalpha is Unicode", iswalpha(0x00E9) && iswalpha(L'a') && !iswalpha(L'1'));
    check("towupper ASCII", towupper(L'a') == L'A');

    /* Locale: the C locale converts bytes one to one, a UTF-8 locale uses UTF-8. */
    check_str("initial locale", setlocale(LC_ALL, NULL), "C");
    check_int("C locale MB_CUR_MAX", MB_CUR_MAX, 1);
    check_int("C locale mbstowcs", (long long)mbstowcs(w, "caf\xc3\xa9", 64), 5);
    check("C locale wctomb fails above 255", wctomb(b, 0x20AC) == -1 && errno == EILSEQ);
    check("unknown locale fails", setlocale(LC_ALL, "Klingon_Qonos.1252") == NULL);
    check("UTF-8 locale", setlocale(LC_ALL, ".UTF8") != NULL);
    check_int("UTF-8 locale MB_CUR_MAX", MB_CUR_MAX, 4);
    check_int("UTF-8 mbstowcs", (long long)mbstowcs(w, "caf\xc3\xa9 \xf0\x9f\x98\x80", 64), 7);
    check("UTF-8 surrogate pair", w[5] == 0xD83D && w[6] == 0xDE00);
    check_int("UTF-8 wcstombs", (long long)wcstombs(b, w, sizeof(b)), 10);
    check_str("UTF-8 round trip", b, "caf\xc3\xa9 \xf0\x9f\x98\x80");
    check_int("UTF-8 wctomb", wctomb(b, 0x20AC), 3);
    check("UTF-8 wctomb bytes", (unsigned char)b[0] == 0xE2 && (unsigned char)b[1] == 0x82 && (unsigned char)b[2] == 0xAC);
    check_str("decimal point", localeconv()->decimal_point, ".");
    setlocale(LC_ALL, "C");

    /* qsort, qsort_s and bsearch call back into the guest. */
    {
        int v[] = { 5, -3, 9, 0, 9, 2, -8, 7, 1, 4, 3, 6 };
        qsort(v, 12, sizeof(int), cmp_int);
        int ok = 1;
        for (int i = 1; i < 12; i++) ok &= v[i - 1] <= v[i];
        check("qsort ints", ok && v[0] == -8 && v[11] == 9);
        int key = 7;
        int *hit = bsearch(&key, v, 12, sizeof(int), cmp_int);
        check("bsearch hit", hit && *hit == 7);
        key = 8;
        check("bsearch miss", bsearch(&key, v, 12, sizeof(int), cmp_int) == NULL);
        int calls = 0;
        qsort_s(v, 12, sizeof(int), cmp_desc_counted, &calls);
        check("qsort_s with context", v[0] == 9 && v[11] == -8 && calls > 0);
        Person p[] = { { "carol", 3 }, { "alice", 1 }, { "bob", 2 } };
        qsort(p, 3, sizeof(Person), cmp_person);
        check("qsort structs", strcmp(p[0].name, "alice") == 0 && p[2].age == 3);
    }

    /* rand is the Windows generator. */
    srand(1);
    int r1 = rand(), r2 = rand(), r3 = rand();
    check("rand sequence", r1 == 41 && r2 == 18467 && r3 == 6334);

    {
        div_t q = div(7, -2);
        ldiv_t lq = ldiv(-7L, 2L);
        lldiv_t llq = lldiv(-9000000001LL, 2LL);
        check("div", q.quot == -3 && q.rem == 1);
        check("ldiv", lq.quot == -3 && lq.rem == -1);
        check("lldiv", llq.quot == -4500000000LL && llq.rem == -1);
        check("abs and labs", abs(-5) == 5 && labs(-7L) == 7);
        check("_byteswap_ulong", _byteswap_ulong(0x11223344ul) == 0x44332211ul);
        check("_rotl", _rotl(0x80000001u, 1) == 3u);
    }

    /* Time formatting in the C locale. */
    {
        struct tm t = { 0 };
        t.tm_year = 124; t.tm_mon = 1; t.tm_mday = 29; t.tm_hour = 13; t.tm_min = 5; t.tm_sec = 9;
        t.tm_wday = 4; t.tm_yday = 59;
        strftime(b, sizeof(b), "%Y-%m-%d %H:%M:%S|%a %b|%c|%x|%X|%#d|%j|%p|%I", &t);
        check_str("strftime", b, "2024-02-29 13:05:09|Thu Feb|02/29/24 13:05:09|02/29/24|13:05:09|29|060|PM|01");
        strftime(b, sizeof(b), "%#x", &t);
        check_str("strftime long date", b, "Thursday, February 29, 2024");
        check_str("asctime", asctime(&t), "Thu Feb 29 13:05:09 2024\n");
        __time64_t g = _mkgmtime64(&t);
        check("_mkgmtime64", g == 1709211909LL);
        struct tm *gt = _gmtime64(&g);
        check("_gmtime64", gt && gt->tm_year == 124 && gt->tm_mon == 1 && gt->tm_mday == 29 && gt->tm_hour == 13 && gt->tm_wday == 4);
        __time64_t neg = -1;
        check("_gmtime64 rejects times before 1970", _gmtime64(&neg) == NULL);
        check("time is 64-bit", sizeof(time_t) == 8 && time(NULL) > 1700000000);
    }

    /* Paths. */
    {
        char drive[8], dir[64], fname[64], ext[16];
        _splitpath("C:\\dir\\sub\\file.tar.gz", drive, dir, fname, ext);
        check("_splitpath", strcmp(drive, "C:") == 0 && strcmp(dir, "\\dir\\sub\\") == 0 &&
              strcmp(fname, "file.tar") == 0 && strcmp(ext, ".gz") == 0);
        _makepath(b, "C", "\\dir", "file", "txt");
        check_str("_makepath", b, "C:\\dir\\file.txt");
    }

    /* Math that MinGW imports from msvcrt.dll (it builds sqrt, pow, frexp and friends itself,
       with x87 code, so the UCRT fixture covers those). */
    {
        errno = 0;
        check("_hypot", _hypot(3.0, 4.0) == 5.0);
        check("_isnan and _finite", _isnan(NAN) && !_finite(INFINITY) && _finite(1.0));
        check("_copysign and _chgsign", _copysign(3.0, -1.0) == -3.0 && _chgsign(2.0) == -2.0);
    }
    return finish("crt_strings");
}
