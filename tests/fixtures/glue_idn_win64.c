/* normaliz.dll IDN conversions: IdnToAscii, IdnToUnicode and IdnToNameprepUnicode, with the
   lengths, flags and errors Windows uses. curl calls them as
   IdnToAscii(IDN_ALLOW_UNASSIGNED, in, -1, out, 255) and IdnToUnicode(0, in, wcslen(in) + 1, out, 255). */
#include "glue_common.h"

static WCHAR g_buf[300];

static int wlen(const WCHAR *s) { int n = 0; while (s[n]) n++; return n; }

/* Prints "  <name> -> <result>", with non-ASCII characters as \uXXXX. */
static void show(const char *name, const WCHAR *s) {
    static const char hex[] = "0123456789abcdef";
    char b[600];
    int j = 0;
    for (int i = 0; s[i] && j < 590; i++) {
        WCHAR c = s[i];
        if (c >= 0x20 && c < 0x7F) { b[j++] = (char)c; continue; }
        b[j++] = '\\'; b[j++] = 'u';
        for (int k = 12; k >= 0; k -= 4) b[j++] = hex[(c >> k) & 15];
    }
    b[j] = 0;
    put("  "); put(name); put(" -> "); put(b); put("\n");
}

/* IdnToAscii(flags, in, -1, g_buf, 255) must return expect (with its NUL). */
static void to_ascii(const char *name, DWORD flags, const WCHAR *in, const WCHAR *expect) {
    zero(g_buf, sizeof g_buf);
    int n = IdnToAscii(flags, in, -1, g_buf, 255);
    show(name, g_buf);
    check_num(name, n == wlen(expect) + 1 && wseq(g_buf, expect), (unsigned)n);
}

/* IdnToUnicode the way curl calls it. */
static void to_unicode(const char *name, const WCHAR *in, const WCHAR *expect) {
    zero(g_buf, sizeof g_buf);
    int n = IdnToUnicode(0, in, wlen(in) + 1, g_buf, 255);
    show(name, g_buf);
    check_num(name, n == wlen(expect) + 1 && wseq(g_buf, expect), (unsigned)n);
}

/* The call returned 0 and set the last error to err. */
static void fails(const char *name, int n, DWORD err) {
    DWORD got = GetLastError();
    check_num(name, n == 0 && got == err, n ? 1000000u + (unsigned)n : got);
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);

    /* The basic conversions, as curl makes them. */
    to_ascii("ascii_buecher", IDN_ALLOW_UNASSIGNED, L"bücher.example", L"xn--bcher-kva.example");
    to_ascii("ascii_muenchen_upper", IDN_ALLOW_UNASSIGNED, L"MÜNCHEN.de", L"xn--mnchen-3ya.de");
    to_ascii("ascii_japanese", IDN_ALLOW_UNASSIGNED, L"例え.テスト", L"xn--r8jz45g.xn--zckzah");
    to_ascii("ascii_ideographic_full_stop", 0, L"例え。テスト", L"xn--r8jz45g.xn--zckzah");
    to_ascii("ascii_fullwidth_full_stop", 0, L"bücher．example", L"xn--bcher-kva.example");
    to_ascii("ascii_unchanged", IDN_ALLOW_UNASSIGNED, L"example.com", L"example.com");
    to_ascii("ascii_root_dot", 0, L"bücher.example.", L"xn--bcher-kva.example.");
    to_ascii("ascii_combining_mark_nfc", 0, L"bücher.example", L"xn--bcher-kva.example");
    to_ascii("ascii_sharp_s_transitional", 0, L"faß.de", L"fass.de");
    to_ascii("ascii_already_punycode", 0, L"xn--bcher-kva.example", L"xn--bcher-kva.example");
    to_ascii("ascii_underscore_without_std3", 0, L"a_b.example", L"a_b.example");

    /* IdnToUnicode, and round trips through it. */
    to_unicode("unicode_buecher", L"xn--bcher-kva.example", L"bücher.example");
    to_unicode("unicode_japanese", L"xn--r8jz45g.xn--zckzah", L"例え.テスト");
    to_unicode("unicode_ascii", L"example.com", L"example.com");
    {
        WCHAR ace[256];
        zero(ace, sizeof ace);
        int n = IdnToAscii(IDN_ALLOW_UNASSIGNED, L"München.例え", -1, ace, 255);
        check_num("round_trip_to_ascii", n > 0, (unsigned)n);
        to_unicode("round_trip_back", ace, L"münchen.例え");
    }

    /* Lengths: the size query, explicit lengths without a NUL, and the limits. */
    {
        int n = IdnToAscii(IDN_ALLOW_UNASSIGNED, L"bücher.example", -1, NULL, 0);
        check_num("size_query_counts_nul", n == 22, (unsigned)n);
        n = IdnToUnicode(0, L"xn--bcher-kva.example", -1, NULL, 0);
        check_num("unicode_size_query", n == 15, (unsigned)n);

        for (int i = 0; i < 20; i++) g_buf[i] = L'#';
        n = IdnToAscii(0, L"bücher", 6, g_buf, 255);
        check_num("explicit_length_no_nul", n == 13 && wstarts(g_buf, L"xn--bcher-kva") && g_buf[13] == L'#', (unsigned)n);
        n = IdnToAscii(0, L"bücher", 7, g_buf, 255);
        check_num("explicit_length_with_nul", n == 14 && wseq(g_buf, L"xn--bcher-kva"), (unsigned)n);

        n = IdnToAscii(0, L"bücher.example", -1, g_buf, 5);
        fails("buffer_too_small", n, ERROR_INSUFFICIENT_BUFFER);
        n = IdnToAscii(0, L"bücher.example", -1, g_buf, 21); /* one short: the NUL */
        fails("buffer_short_by_the_nul", n, ERROR_INSUFFICIENT_BUFFER);
        n = IdnToAscii(0, L"bücher.example", -1, g_buf, 22);
        check_num("buffer_exact", n == 22, (unsigned)n);

        WCHAR label[80];
        for (int i = 0; i < 63; i++) label[i] = L'a';
        label[63] = L'.'; label[64] = L'd'; label[65] = L'e'; label[66] = 0;
        n = IdnToAscii(0, label, -1, g_buf, 255);
        check_num("label_63_ok", n == 67, (unsigned)n);
        for (int i = 0; i < 64; i++) label[i] = L'a';
        label[64] = L'.'; label[65] = L'd'; label[66] = L'e'; label[67] = 0;
        n = IdnToAscii(0, label, -1, g_buf, 255);
        fails("label_too_long", n, ERROR_INVALID_NAME);
        /* 60 u-umlauts fit in 63 characters as Unicode but not as Punycode with its prefix. */
        for (int i = 0; i < 60; i++) label[i] = 0xfc;
        label[60] = 0;
        n = IdnToAscii(0, label, -1, g_buf, 255);
        fails("punycode_label_too_long", n, ERROR_INVALID_NAME);
        WCHAR big[300];
        int k = 0;
        for (int l = 0; l < 4; l++) { for (int i = 0; i < 63; i++) big[k++] = L'a'; big[k++] = L'.'; }
        big[k++] = L'a'; big[k] = 0; /* 4 * 64 + 1 = 257 characters */
        n = IdnToAscii(0, big, -1, g_buf, 300);
        fails("name_too_long", n, ERROR_INVALID_NAME);
    }

    /* Invalid input, flags and parameters. */
    fails("empty_label", IdnToAscii(0, L"a..example", -1, g_buf, 255), ERROR_INVALID_NAME);
    fails("space", IdnToAscii(0, L"a b.example", -1, g_buf, 255), ERROR_INVALID_NAME);
    fails("std3_underscore", IdnToAscii(IDN_USE_STD3_ASCII_RULES, L"a_b.example", -1, g_buf, 255), ERROR_INVALID_NAME);
    fails("std3_leading_hyphen", IdnToAscii(IDN_USE_STD3_ASCII_RULES, L"-ab.example", -1, g_buf, 255), ERROR_INVALID_NAME);
    fails("leading_combining_mark", IdnToAscii(0, L"̈a.example", -1, g_buf, 255), ERROR_INVALID_NAME);
    fails("bad_punycode", IdnToUnicode(0, L"xn--a.example", -1, g_buf, 255), ERROR_INVALID_NAME);
    fails("unicode_input_not_ascii", IdnToUnicode(0, L"bücher.example", -1, g_buf, 255), ERROR_INVALID_NAME);
    fails("bidi_rule", IdnToAscii(0, L"aאb.example", -1, g_buf, 255), ERROR_INVALID_NAME);
    fails("unknown_flag", IdnToAscii(0x10, L"example.com", -1, g_buf, 255), ERROR_INVALID_FLAGS);
    fails("null_input", IdnToAscii(0, NULL, -1, g_buf, 255), ERROR_INVALID_PARAMETER);
    fails("zero_length_input", IdnToAscii(0, L"example.com", 0, g_buf, 255), ERROR_INVALID_PARAMETER);
    {
        WCHAR lone[] = { L'a', 0xd800, L'b', 0 };
        fails("unpaired_surrogate", IdnToAscii(0, lone, -1, g_buf, 255), ERROR_NO_UNICODE_TRANSLATION);
    }

    /* The other flags and IdnToNameprepUnicode. */
    to_ascii("email_address", IDN_EMAIL_ADDRESS, L"joe@bücher.example", L"joe@xn--bcher-kva.example");
    to_ascii("raw_punycode_keeps_case", IDN_RAW_PUNYCODE, L"BÜcher.DE", L"xn--Bcher-2pa.DE");
    {
        zero(g_buf, sizeof g_buf);
        int n = IdnToNameprepUnicode(0, L"Bücher。DE", -1, g_buf, 255);
        show("nameprep", g_buf);
        check_num("nameprep", n == 10 && wseq(g_buf, L"bücher.de"), (unsigned)n);
    }

    finish("glue_idn");
}
