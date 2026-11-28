/* msvcp60.dll's std::string (VC6 basic_string<char>) and std::_Lockit, called the way VC6 apps
   call them. MinGW can't produce MSVC-mangled names, so crt_msvcp60.def imports each export
   under a C name. The object is declared with VC6's x64 layout and read directly, as the
   inlined members of a VC6 app do: _Ptr at +8, _Len at +16, _Res at +24 and the reference
   count at _Ptr[-1]. */
#include "crt_common.h"
#include <stddef.h>

typedef struct VcStr {
    unsigned char alloc;
    char *ptr;
    size_t len;
    size_t res;
} VcStr;
typedef char vcstr_is_32_bytes[sizeof(VcStr) == 32 && offsetof(VcStr, ptr) == 8 && offsetof(VcStr, len) == 16 && offsetof(VcStr, res) == 24 ? 1 : -1];
typedef struct { unsigned char unused; } VcAlloc;

VcStr *str_ctor(VcStr *s, const VcAlloc *a);
VcStr *str_ctor_cstr(VcStr *s, const char *p, const VcAlloc *a);
VcStr *str_ctor_cstr_n(VcStr *s, const char *p, size_t n, const VcAlloc *a);
VcStr *str_ctor_fill(VcStr *s, size_t n, char ch, const VcAlloc *a);
VcStr *str_ctor_copy(VcStr *s, const VcStr *x);
VcStr *str_ctor_sub(VcStr *s, const VcStr *x, size_t pos, size_t n, const VcAlloc *a);
void str_dtor(VcStr *s);
VcStr *str_assign(VcStr *s, const VcStr *x);
VcStr *str_assign_cstr(VcStr *s, const char *p);
VcStr *str_append_cstr(VcStr *s, const char *p);
VcStr *str_append_char(VcStr *s, char ch);
char *str_at(VcStr *s, size_t i);
VcStr *str_erase(VcStr *s, size_t pos, size_t n);
VcStr *str_insert(VcStr *s, size_t pos, const char *p, size_t n);
size_t str_find(const VcStr *s, const char *p, size_t pos);
_Bool str_eq(const VcStr *a, const VcStr *b);
_Bool str_ne(const VcStr *a, const VcStr *b);
_Bool str_lt(const VcStr *a, const VcStr *b);
_Bool str_eq_cstr(const VcStr *a, const char *b);
_Bool str_ne_cstr(const VcStr *a, const char *b);
void *lockit_ctor(void *l);
void lockit_dtor(void *l);
/* Data exports: the import slot holds the variable's address. */
extern const size_t *__imp_str_npos;
extern const char *__imp_str_nullstr;

static const VcAlloc g_al;
#define NPOS ((size_t)-1)

static unsigned refcnt(const VcStr *s) { return (unsigned char)s->ptr[-1]; }
/* c_str() as VC6 inlines it. */
static const char *cstr(const VcStr *s) { return s->ptr ? s->ptr : __imp_str_nullstr; }
/* Fills the object with garbage first, as an uninitialized stack slot would be. */
static VcStr *junk(VcStr *s) { memset(s, 0xAB, sizeof *s); return s; }

static void layout_and_data(void) {
    check_int("npos", (long long)*__imp_str_npos, -1);
    check("nullstr_empty", __imp_str_nullstr && *__imp_str_nullstr == 0);

    VcStr s;
    check("ctor_returns_this", str_ctor(junk(&s), &g_al) == &s);
    check("ctor_empty_fields", s.ptr == NULL && s.len == 0 && s.res == 0);
    check("ctor_empty_cstr", cstr(&s) == __imp_str_nullstr);
    str_dtor(&s);

    check("cstr_returns_this", str_ctor_cstr(junk(&s), "hello", &g_al) == &s);
    check_str("cstr_text", s.ptr, "hello");
    check_int("cstr_len", (long long)s.len, 5);
    /* VC6 rounds a capacity up with | 31 (_MIN_SIZE). */
    check_int("cstr_res", (long long)s.res, 31);
    check_int("cstr_refcnt", refcnt(&s), 0);
    check("cstr_nul", s.ptr[5] == 0);
    str_dtor(&s);
    check("dtor_clears", s.ptr == NULL && s.len == 0 && s.res == 0);

    str_ctor_cstr(junk(&s), "", &g_al);
    check("cstr_empty_no_buffer", s.ptr == NULL && s.len == 0);
    str_dtor(&s);

    check("cstr_n_returns_this", str_ctor_cstr_n(junk(&s), "hello world", 5, &g_al) == &s);
    check_str("cstr_n_text", s.ptr, "hello");
    str_dtor(&s);
    str_ctor_cstr_n(junk(&s), "a\0b", 3, &g_al);
    check("cstr_n_embedded_nul", s.len == 3 && s.ptr[0] == 'a' && s.ptr[1] == 0 && s.ptr[2] == 'b' && s.ptr[3] == 0);
    str_dtor(&s);

    check("fill_returns_this", str_ctor_fill(junk(&s), 3, 'x', &g_al) == &s);
    check_str("fill_text", s.ptr, "xxx");
    str_dtor(&s);
    str_ctor_fill(junk(&s), 40, '-', &g_al);
    check_int("fill_long_len", (long long)s.len, 40);
    check_int("fill_long_res", (long long)s.res, 63);
    str_dtor(&s);
}

static void copy_on_write(void) {
    VcStr a, b, c;
    str_ctor_cstr(junk(&a), "shared text", &g_al);
    check("copy_returns_this", str_ctor_copy(junk(&b), &a) == &b);
    check("copy_shares_buffer", b.ptr == a.ptr && b.len == a.len && b.res == a.res);
    check_int("copy_refcnt", refcnt(&a), 1);

    /* Changing the copy gives it its own buffer and leaves the original alone. */
    str_append_char(&b, '!');
    check("append_unshares", b.ptr != a.ptr);
    check_str("append_unshared_text", b.ptr, "shared text!");
    check_str("original_untouched", a.ptr, "shared text");
    check_int("original_refcnt_back", refcnt(&a), 0);

    /* operator= shares too, and the destructor of one owner leaves the buffer to the other. */
    check("assign_returns_this", str_assign(&b, &a) == &b);
    check("assign_shares", b.ptr == a.ptr && refcnt(&a) == 1);
    str_dtor(&b);
    check_int("dtor_shared_drops_ref", refcnt(&a), 0);
    check_str("dtor_shared_keeps_text", a.ptr, "shared text");

    /* operator[] freezes the buffer: it is unshared first and never shared again. */
    str_ctor_copy(junk(&b), &a);
    char *p = str_at(&b, 0);
    check("at_unshares", b.ptr != a.ptr && p == b.ptr);
    check_int("at_freezes", refcnt(&b), 255);
    check_int("at_releases_original", refcnt(&a), 0);
    *p = 'S';
    check_str("at_write_copy", b.ptr, "Shared text");
    check_str("at_write_original", a.ptr, "shared text");
    str_ctor_copy(junk(&c), &b);
    check("frozen_not_shared", c.ptr != b.ptr && refcnt(&b) == 255 && refcnt(&c) == 0);
    check_str("frozen_copy_text", c.ptr, "Shared text");
    check("at_end_is_nul", str_at(&c, c.len) == c.ptr + c.len && *str_at(&c, c.len) == 0);
    check("at_past_end_nullstr", str_at(&c, c.len + 1) == __imp_str_nullstr);
    str_dtor(&c);
    str_ctor(junk(&c), &g_al);
    check("at_no_buffer_nullstr", str_at(&c, 0) == __imp_str_nullstr);
    str_dtor(&c);
    str_dtor(&b);

    /* Erasing from a shared string unshares it first. */
    str_ctor_copy(junk(&b), &a);
    check("erase_returns_this", str_erase(&b, 0, 7) == &b);
    check_str("erase_shared_text", b.ptr, "text");
    check_str("erase_shared_original", a.ptr, "shared text");
    check_int("erase_shared_refcnt", refcnt(&a), 0);
    str_dtor(&b);

    /* A substring copies; the whole string shares. */
    check("sub_returns_this", str_ctor_sub(junk(&b), &a, 7, 3, &g_al) == &b);
    check_str("sub_text", b.ptr, "tex");
    check("sub_copies", b.ptr != a.ptr && refcnt(&a) == 0);
    str_dtor(&b);
    str_ctor_sub(junk(&b), &a, 7, NPOS, &g_al);
    check_str("sub_to_end", b.ptr, "text");
    str_dtor(&b);
    str_ctor_sub(junk(&b), &a, 0, NPOS, &g_al);
    check("sub_whole_shares", b.ptr == a.ptr && refcnt(&a) == 1);
    str_dtor(&b);
    str_ctor_sub(junk(&b), &a, a.len, 5, &g_al);
    check("sub_at_end_empty", b.len == 0 && *cstr(&b) == 0);
    str_dtor(&b);

    /* Self-assignment keeps the text. */
    str_assign(&a, &a);
    check_str("self_assign", a.ptr, "shared text");
    str_dtor(&a);
}

static void edits(void) {
    VcStr s;
    str_ctor(junk(&s), &g_al);
    check("assign_cstr_returns_this", str_assign_cstr(&s, "abc") == &s);
    check_str("assign_cstr_text", s.ptr, "abc");
    check("append_cstr_returns_this", str_append_cstr(&s, "def") == &s);
    check_str("append_cstr_text", s.ptr, "abcdef");
    check("append_char_returns_this", str_append_char(&s, 'g') == &s);
    check_str("append_char_text", s.ptr, "abcdefg");
    str_append_cstr(&s, "0123456789012345678901234567890123456789");
    check_int("append_grow_len", (long long)s.len, 47);
    check_int("append_grow_res", (long long)s.res, 63);
    check("append_grow_tail", s.ptr[46] == '9' && s.ptr[47] == 0);

    /* Sources inside the string's own buffer. */
    str_assign_cstr(&s, "hello");
    str_append_cstr(&s, s.ptr);
    check_str("append_self", s.ptr, "hellohello");
    str_assign_cstr(&s, s.ptr + 5);
    check_str("assign_own_tail", s.ptr, "hello");

    check("insert_returns_this", str_insert(&s, 1, "XYZ", 2) == &s);
    check_str("insert_middle", s.ptr, "hXYello");
    str_insert(&s, s.len, "!", 1);
    check_str("insert_end", s.ptr, "hXYello!");
    str_insert(&s, 0, "ignored", 0);
    check_str("insert_nothing", s.ptr, "hXYello!");
    str_insert(&s, 0, s.ptr + 1, 2);
    check_str("insert_self", s.ptr, "XYhXYello!");

    str_erase(&s, 2, 3);
    check_str("erase_middle", s.ptr, "XYello!");
    str_erase(&s, 4, NPOS);
    check_str("erase_to_end", s.ptr, "XYel");
    str_erase(&s, 1, 100);
    check_str("erase_clamped", s.ptr, "X");
    str_erase(&s, 0, NPOS);
    check("erase_all_keeps_buffer", s.ptr != NULL && s.len == 0 && s.ptr[0] == 0);
    str_erase(&s, 0, 0);
    check("erase_empty", s.len == 0);

    str_assign_cstr(&s, "");
    check("assign_empty_frees", s.ptr == NULL && s.len == 0 && s.res == 0);
    str_dtor(&s);
}

static void find_and_compare(void) {
    VcStr s, t, e;
    str_ctor_cstr(junk(&s), "hello world, hello", &g_al);
    check_int("find_first", (long long)str_find(&s, "lo", 0), 3);
    check_int("find_from", (long long)str_find(&s, "hello", 1), 13);
    check_int("find_at_pos", (long long)str_find(&s, "l", 3), 3);
    check_int("find_last_char", (long long)str_find(&s, "o", 17), 17);
    check("find_missing", str_find(&s, "zz", 0) == *__imp_str_npos);
    check("find_too_long", str_find(&s, "hello!", 13) == NPOS);
    check_int("find_empty", (long long)str_find(&s, "", 4), 4);
    check_int("find_empty_at_end", (long long)str_find(&s, "", s.len), (long long)s.len);
    check("find_empty_past_end", str_find(&s, "", s.len + 1) == NPOS);
    str_ctor(junk(&e), &g_al);
    check("find_in_empty", str_find(&e, "a", 0) == NPOS && str_find(&e, "", 0) == 0);

    str_ctor_cstr(junk(&t), "hello world, hello", &g_al);
    check("eq_same", str_eq(&s, &t) && !str_ne(&s, &t) && !str_lt(&s, &t));
    str_assign_cstr(&t, "hello world, help");
    check("lt_byte", str_lt(&s, &t) && !str_lt(&t, &s) && str_ne(&s, &t) && !str_eq(&s, &t));
    str_assign_cstr(&t, "hello");
    check("lt_prefix", str_lt(&t, &s) && !str_lt(&s, &t));
    str_assign_cstr(&t, "\xe9");
    check("lt_unsigned_bytes", str_lt(&s, &t));
    check("eq_empty", str_eq(&e, &e) && str_lt(&e, &s) && !str_lt(&s, &e));
    check("eq_cstr", str_eq_cstr(&s, "hello world, hello") && !str_ne_cstr(&s, "hello world, hello"));
    check("ne_cstr", str_ne_cstr(&s, "hello world") && !str_eq_cstr(&s, "hello world"));
    check("eq_cstr_empty", str_eq_cstr(&e, "") && str_ne_cstr(&e, "x"));
    str_dtor(&e);
    str_dtor(&t);
    str_dtor(&s);
}

/* Buffers come from the allocator behind msvcrt's operator new and free, so code that takes
   over a buffer can free it there. */
static void allocator_and_lock(void) {
    VcStr s;
    str_ctor_cstr(junk(&s), "owned by the caller", &g_al);
    char *block = s.ptr - 1;
    s.ptr = NULL;
    s.len = s.res = 0;
    block = realloc(block, 200);
    check("buffer_realloc", block != NULL && strcmp(block + 1, "owned by the caller") == 0);
    free(block);
    str_dtor(&s);

    unsigned char l1, l2;
    check("lockit_returns_this", lockit_ctor(&l1) == &l1);
    check("lockit_nested", lockit_ctor(&l2) == &l2);
    lockit_dtor(&l2);
    lockit_dtor(&l1);
}

int main(void) {
    layout_and_data();
    copy_on_write();
    edits();
    find_and_compare();
    allocator_and_lock();
    return finish("crt_msvcp60");
}
