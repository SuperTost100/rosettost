//! Windows Registry glue: keys and values in a per-app store (CFPreferences on macOS, one file
//! per entry on Linux), the handle table, and the advapi32 `Reg*` helpers.

pub const GLUE_REGISTRY_C: &str = r#"
#define RT_HANDLE_REG_OFFSET 0x400000ULL
#define RT_MAX_REG_KEYS 256

typedef struct {
    bool in_use;
    uint32_t sam;
    char full_path[1024];
} RtRegKey;

static RtRegKey g_reg_keys[RT_MAX_REG_KEYS];
static pthread_mutex_t g_reg_mu = PTHREAD_MUTEX_INITIALIZER;
/* Bumped on every store change, so cached enumeration listings know when they are stale. */
static uint64_t g_reg_gen;

static const char *rt_reg_root_name(uint64_t hkey) {
    uint64_t hi = hkey >> 32;
    if (hi != 0ULL && hi != 0xFFFFFFFFULL) return NULL;
    switch ((uint32_t)hkey) {
    case 0x80000000u: return "HKCR";
    case 0x80000001u: return "HKCU";
    case 0x80000002u: return "HKLM";
    case 0x80000003u: return "HKU";
    case 0x80000005u: return "HKCC";
    default: return NULL;
    }
}

static bool rt_reg_resolve_base(uint64_t hkey, char *out, size_t cap, uint32_t *sam_out) {
    const char *root = rt_reg_root_name(hkey);
    if (root) {
        int n = snprintf(out, cap, "%s", root);
        if (sam_out) *sam_out = 0x000F003Fu; /* KEY_ALL_ACCESS */
        return n > 0 && (size_t)n < cap;
    }
    if (hkey >= RT_HANDLE_REG_OFFSET && hkey < RT_HANDLE_REG_OFFSET + RT_MAX_REG_KEYS) {
        size_t idx = (size_t)(hkey - RT_HANDLE_REG_OFFSET);
        if (g_reg_keys[idx].in_use) {
            int n = snprintf(out, cap, "%s", g_reg_keys[idx].full_path);
            if (sam_out) *sam_out = g_reg_keys[idx].sam;
            return n > 0 && (size_t)n < cap;
        }
    }
    return false;
}

static bool rt_reg_has_right(uint32_t sam, uint32_t needed) {
    if (sam == 0) return true;
    if (sam & 0x12000000u) return true; /* GENERIC_ALL | MAXIMUM_ALLOWED */
    uint32_t granted = sam & 0x00FFFFFFu;
    if (sam & 0xA0000000u) granted |= 0x00020019u; /* GENERIC_READ, GENERIC_EXECUTE -> KEY_READ */
    if (sam & 0x40000000u) granted |= 0x00020006u; /* GENERIC_WRITE -> KEY_WRITE */
    return (granted & needed) == needed;
}

/* Full store path of `subkey` under `hkey`. Store paths are lowercase; `keep_case` returns the same
   path (same length, same separators) with the subkey spelled as the caller wrote it. */
static bool rt_reg_join_subkey_ex(uint64_t hkey, const char *subkey, char *out, size_t cap, bool keep_case) {
    char base[1024];
    if (!rt_reg_resolve_base(hkey, base, sizeof(base), NULL)) return false;
    if (!subkey || !*subkey) {
        int n = snprintf(out, cap, "%s", base);
        return n > 0 && (size_t)n < cap;
    }
    char norm[1024];
    size_t len = 0;
    for (const char *p = subkey; *p && len + 1 < sizeof(norm); p++) {
        char ch = (*p == '\\') ? '/' : *p;
        if (ch == '/' && (len == 0 || norm[len - 1] == '/')) continue;
        norm[len++] = keep_case ? ch : (char)tolower((unsigned char)ch);
    }
    while (len > 0 && norm[len - 1] == '/') len--;
    norm[len] = '\0';
    if (len == 0) {
        int n = snprintf(out, cap, "%s", base);
        return n > 0 && (size_t)n < cap;
    }
    int n = snprintf(out, cap, "%s/%s", base, norm);
    return n > 0 && (size_t)n < cap;
}

static bool rt_reg_join_subkey(uint64_t hkey, const char *subkey, char *out, size_t cap) {
    return rt_reg_join_subkey_ex(hkey, subkey, out, cap, false);
}

/* Distinct prefixes prevent any legal value name from colliding with key markers or default values. */
static void rt_reg_make_key_marker(const char *key_path, char *out, size_t cap) {
    snprintf(out, cap, "k:%s", key_path);
}

static void rt_reg_make_value_key(const char *key_path, const char *val_name, char *out, size_t cap) {
    if (!val_name || !*val_name) {
        snprintf(out, cap, "d:%s", key_path);
        return;
    }
    char vnorm[256];
    size_t i = 0;
    for (; val_name[i] && i + 1 < sizeof(vnorm); i++) {
        vnorm[i] = (char)tolower((unsigned char)val_name[i]);
    }
    vnorm[i] = '\0';
    snprintf(out, cap, "v:%s\t%s", key_path, vnorm);
}

/* Store entry keys: "k:<path>" marks a key (its data, type 1, is the key's own spelling), "v:<path>\t<name>"
   holds a value, "d:<path>" the default value and "n:<path>\t<name>" a value name's spelling when it
   has capitals. A growable list of entry keys: */
typedef struct { char **v; size_t n, cap; } RtRegStrs;

static void rt_reg_strs_free(RtRegStrs *s) {
    for (size_t i = 0; i < s->n; i++) free(s->v[i]);
    free(s->v);
    s->v = NULL; s->n = 0; s->cap = 0;
}

static bool rt_reg_strs_push(RtRegStrs *s, const char *str) {
    if (s->n == s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 32;
        char **v = (char**)realloc(s->v, cap * sizeof(char*));
        if (!v) return false;
        s->v = v; s->cap = cap;
    }
    char *dup = strdup(str);
    if (!dup) return false;
    s->v[s->n++] = dup;
    return true;
}

#ifdef __APPLE__
static CFStringRef rt_reg_app_id(void) {
    char slug[256];
    size_t j = 0;
    const char *p = g_app_name ? g_app_name : "app";
    for (; *p && j + 1 < sizeof(slug); p++) {
        slug[j++] = isalnum((unsigned char)*p) ? (char)tolower((unsigned char)*p) : '-';
    }
    slug[j] = '\0';
    char domain[320];
    snprintf(domain, sizeof(domain), "dev.rosettost.app.%s", slug);
    return CFStringCreateWithCString(kCFAllocatorDefault, domain, kCFStringEncodingUTF8);
}

static bool rt_reg_store_read(const char *entry_key, uint32_t *type_out, uint8_t **data_out, size_t *len_out) {
#ifdef RT_ARCH_ARM64
    if (rt_a64_reg_builtin(entry_key, type_out, data_out, len_out)) return true; /* the CPU description */
#endif
    CFStringRef app_id = rt_reg_app_id();
    CFStringRef cf_key = CFStringCreateWithCString(kCFAllocatorDefault, entry_key, kCFStringEncodingUTF8);
    if (!app_id || !cf_key) {
        if (app_id) CFRelease(app_id);
        if (cf_key) CFRelease(cf_key);
        return false;
    }
    CFPropertyListRef prop = CFPreferencesCopyAppValue(cf_key, app_id);
    CFRelease(cf_key);
    CFRelease(app_id);
    if (!prop) return false;
    if (CFGetTypeID(prop) != CFDataGetTypeID()) { CFRelease(prop); return false; }
    CFDataRef data = (CFDataRef)prop;
    CFIndex total = CFDataGetLength(data);
    if (total < 4) { CFRelease(prop); return false; }
    const uint8_t *ptr = CFDataGetBytePtr(data);
    uint32_t ty = 0;
    memcpy(&ty, ptr, 4);
    size_t payload_len = (size_t)(total - 4);
    if (type_out) *type_out = ty;
    if (len_out) *len_out = payload_len;
    if (data_out) {
        uint8_t *buf = (uint8_t*)malloc(payload_len ? payload_len : 1);
        if (!buf) { CFRelease(prop); return false; }
        if (payload_len > 0) memcpy(buf, ptr + 4, payload_len);
        *data_out = buf;
    }
    CFRelease(prop);
    return true;
}

static bool rt_reg_store_write(const char *entry_key, uint32_t reg_type, const uint8_t *data, size_t len) {
#ifdef RT_ARCH_ARM64
    if (rt_a64_reg_builtin(entry_key, NULL, NULL, NULL)) return false; /* read-only: ERROR_ACCESS_DENIED */
#endif
    CFStringRef app_id = rt_reg_app_id();
    CFStringRef cf_key = CFStringCreateWithCString(kCFAllocatorDefault, entry_key, kCFStringEncodingUTF8);
    if (!app_id || !cf_key) {
        if (app_id) CFRelease(app_id);
        if (cf_key) CFRelease(cf_key);
        return false;
    }
    size_t total = 4 + len;
    uint8_t *raw = (uint8_t*)malloc(total);
    if (!raw) { CFRelease(cf_key); CFRelease(app_id); return false; }
    memcpy(raw, &reg_type, 4);
    if (len > 0 && data) memcpy(raw + 4, data, len);
    CFDataRef cf_data = CFDataCreate(kCFAllocatorDefault, raw, (CFIndex)total);
    free(raw);
    if (!cf_data) { CFRelease(cf_key); CFRelease(app_id); return false; }
    CFPreferencesSetAppValue(cf_key, cf_data, app_id);
    g_reg_gen++;
    Boolean synced = CFPreferencesAppSynchronize(app_id);
    CFRelease(cf_data);
    CFRelease(cf_key);
    CFRelease(app_id);
    return synced != 0;
}

static bool rt_reg_store_delete(const char *entry_key) {
#ifdef RT_ARCH_ARM64
    if (rt_a64_reg_builtin(entry_key, NULL, NULL, NULL)) return false; /* read-only: ERROR_ACCESS_DENIED */
#endif
    CFStringRef app_id = rt_reg_app_id();
    CFStringRef cf_key = CFStringCreateWithCString(kCFAllocatorDefault, entry_key, kCFStringEncodingUTF8);
    if (!app_id || !cf_key) {
        if (app_id) CFRelease(app_id);
        if (cf_key) CFRelease(cf_key);
        return false;
    }
    CFPreferencesSetAppValue(cf_key, NULL, app_id);
    g_reg_gen++;
    Boolean synced = CFPreferencesAppSynchronize(app_id);
    CFRelease(cf_key);
    CFRelease(app_id);
    return synced != 0;
}

static uint64_t rt_reg_store_delete_key_tree(const char *full_path) {
    CFStringRef app_id = rt_reg_app_id();
    if (!app_id) return 5;
    CFArrayRef keys = CFPreferencesCopyKeyList(app_id, kCFPreferencesCurrentUser, kCFPreferencesAnyHost);
    if (!keys) { CFRelease(app_id); return 2; }
    char marker[1100], sub_prefix[1100], val_prefix[1100], def_key[1100], name_prefix[1100];
    snprintf(marker, sizeof(marker), "k:%s", full_path);
    snprintf(sub_prefix, sizeof(sub_prefix), "k:%s/", full_path);
    snprintf(val_prefix, sizeof(val_prefix), "v:%s\t", full_path);
    snprintf(def_key, sizeof(def_key), "d:%s", full_path);
    snprintf(name_prefix, sizeof(name_prefix), "n:%s\t", full_path);
    size_t sub_len = strlen(sub_prefix), val_len = strlen(val_prefix);

    bool found_marker = false;
    bool has_subkey = false;
    CFIndex cnt = CFArrayGetCount(keys);
    for (CFIndex i = 0; i < cnt; i++) {
        CFStringRef k = (CFStringRef)CFArrayGetValueAtIndex(keys, i);
        char kbuf[1536];
        if (!CFStringGetCString(k, kbuf, sizeof(kbuf), kCFStringEncodingUTF8)) continue;
        if (strcmp(kbuf, marker) == 0) found_marker = true;
        else if (strncmp(kbuf, sub_prefix, sub_len) == 0) has_subkey = true;
    }
    if (!found_marker) { CFRelease(keys); CFRelease(app_id); return 2; }
    if (has_subkey) { CFRelease(keys); CFRelease(app_id); return 5; } /* ERROR_ACCESS_DENIED */

    for (CFIndex i = 0; i < cnt; i++) {
        CFStringRef k = (CFStringRef)CFArrayGetValueAtIndex(keys, i);
        char kbuf[1536];
        if (!CFStringGetCString(k, kbuf, sizeof(kbuf), kCFStringEncodingUTF8)) continue;
        if (strcmp(kbuf, marker) == 0 || strcmp(kbuf, def_key) == 0 || strncmp(kbuf, val_prefix, val_len) == 0
            || strncmp(kbuf, name_prefix, val_len) == 0) {
            CFPreferencesSetAppValue(k, NULL, app_id);
        }
    }
    g_reg_gen++;
    Boolean synced = CFPreferencesAppSynchronize(app_id);
    CFRelease(keys);
    CFRelease(app_id);
    return synced ? 0ULL : 5ULL;
}

/* Every entry key in the app's preferences domain. */
static bool rt_reg_store_list(RtRegStrs *out) {
    CFStringRef app_id = rt_reg_app_id();
    if (!app_id) return false;
    CFArrayRef keys = CFPreferencesCopyKeyList(app_id, kCFPreferencesCurrentUser, kCFPreferencesAnyHost);
    CFRelease(app_id);
    if (!keys) return true; /* an empty domain has no key list */
    bool ok = true;
    CFIndex cnt = CFArrayGetCount(keys);
    for (CFIndex i = 0; i < cnt && ok; i++) {
        CFStringRef k = (CFStringRef)CFArrayGetValueAtIndex(keys, i);
        char kbuf[1536];
        if (!CFStringGetCString(k, kbuf, sizeof(kbuf), kCFStringEncodingUTF8)) continue;
        ok = rt_reg_strs_push(out, kbuf);
    }
    CFRelease(keys);
    return ok;
}

static bool rt_reg_store_flush(void) {
    CFStringRef app_id = rt_reg_app_id();
    if (!app_id) return false;
    Boolean synced = CFPreferencesAppSynchronize(app_id);
    CFRelease(app_id);
    return synced != 0;
}
#else
static bool rt_reg_base_dir(char *base, size_t cap) {
    const char *dir = getenv("ROSETTOST_REG_DIR");
    int n;
    if (dir && *dir) {
        n = snprintf(base, cap, "%s", dir);
    } else {
        const char *home = getenv("HOME");
        if (!home) home = "/tmp";
        n = snprintf(base, cap, "%s/.config/rosettost/%s/registry", home, g_app_name ? g_app_name : "app");
    }
    if (n <= 0 || (size_t)n >= cap) return false;
    for (char *p = base + 1; *p; p++) {
        if (*p == '/') { *p = '\0'; mkdir(base, 0700); *p = '/'; }
    }
    mkdir(base, 0700);
    return true;
}

/* Bounded 128-bit FNV-1a derived filename keeps paths well under 255 bytes regardless of key length. */
static bool rt_reg_file_path(const char *entry_key, char *out, size_t cap) {
    char base[1024];
    if (!rt_reg_base_dir(base, sizeof(base))) return false;
    uint64_t h1 = 0xcbf29ce484222325ULL;
    uint64_t h2 = 0x84222325cbf29ce4ULL;
    for (const unsigned char *p = (const unsigned char*)entry_key; *p; p++) {
        h1 ^= (uint64_t)(*p); h1 *= 0x100000001b3ULL;
        h2 ^= (uint64_t)(*p ^ 0x5Au); h2 *= 0x100000001b3ULL;
    }
    int n = snprintf(out, cap, "%s/%016llx%016llx.reg", base, (unsigned long long)h1, (unsigned long long)h2);
    return n > 0 && (size_t)n < cap;
}

static bool rt_reg_store_read(const char *entry_key, uint32_t *type_out, uint8_t **data_out, size_t *len_out) {
#ifdef RT_ARCH_ARM64
    if (rt_a64_reg_builtin(entry_key, type_out, data_out, len_out)) return true; /* the CPU description */
#endif
    char path[2048];
    if (!rt_reg_file_path(entry_key, path, sizeof(path))) return false;
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    uint32_t klen = 0, ty = 0;
    if (fread(&klen, 4, 1, fp) != 1 || klen > 4096) { fclose(fp); return false; }
    char *stored_key = (char*)malloc((size_t)klen + 1);
    if (!stored_key) { fclose(fp); return false; }
    if (fread(stored_key, 1, klen, fp) != klen) { free(stored_key); fclose(fp); return false; }
    stored_key[klen] = '\0';
    if (strcmp(stored_key, entry_key) != 0) { free(stored_key); fclose(fp); return false; }
    free(stored_key);
    if (fread(&ty, 4, 1, fp) != 1) { fclose(fp); return false; }
    long cur = ftell(fp);
    fseek(fp, 0, SEEK_END);
    long end = ftell(fp);
    if (end < cur) { fclose(fp); return false; }
    size_t payload_len = (size_t)(end - cur);
    fseek(fp, cur, SEEK_SET);
    if (type_out) *type_out = ty;
    if (len_out) *len_out = payload_len;
    if (data_out) {
        uint8_t *buf = (uint8_t*)malloc(payload_len ? payload_len : 1);
        if (!buf) { fclose(fp); return false; }
        if (payload_len > 0 && fread(buf, 1, payload_len, fp) != payload_len) { free(buf); fclose(fp); return false; }
        *data_out = buf;
    }
    fclose(fp);
    return true;
}

static bool rt_reg_store_write(const char *entry_key, uint32_t reg_type, const uint8_t *data, size_t len) {
#ifdef RT_ARCH_ARM64
    if (rt_a64_reg_builtin(entry_key, NULL, NULL, NULL)) return false; /* read-only: ERROR_ACCESS_DENIED */
#endif
    char path[2048];
    if (!rt_reg_file_path(entry_key, path, sizeof(path))) return false;
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    uint32_t klen = (uint32_t)strlen(entry_key);
    bool ok = (fwrite(&klen, 4, 1, fp) == 1)
        && (fwrite(entry_key, 1, klen, fp) == klen)
        && (fwrite(&reg_type, 4, 1, fp) == 1)
        && (len == 0 || fwrite(data, 1, len, fp) == len);
    if (fclose(fp) != 0) ok = false;
    g_reg_gen++;
    return ok;
}

static bool rt_reg_store_delete(const char *entry_key) {
#ifdef RT_ARCH_ARM64
    if (rt_a64_reg_builtin(entry_key, NULL, NULL, NULL)) return false; /* read-only: ERROR_ACCESS_DENIED */
#endif
    char path[2048];
    if (!rt_reg_file_path(entry_key, path, sizeof(path))) return false;
    g_reg_gen++;
    return unlink(path) == 0;
}

/* Every entry key in the store directory, read from the files' headers. */
static bool rt_reg_store_list(RtRegStrs *out) {
    char base[1024];
    if (!rt_reg_base_dir(base, sizeof(base))) return false;
    DIR *d = opendir(base);
    if (!d) return false;
    bool ok = true;
    struct dirent *ent;
    while (ok && (ent = readdir(d)) != NULL) {
        size_t nl = strlen(ent->d_name);
        if (ent->d_name[0] == '.' || nl < 4 || strcmp(ent->d_name + nl - 4, ".reg") != 0) continue;
        char fp_path[2048];
        snprintf(fp_path, sizeof(fp_path), "%s/%s", base, ent->d_name);
        FILE *fp = fopen(fp_path, "rb");
        if (!fp) continue;
        uint32_t klen = 0;
        char kbuf[1536];
        if (fread(&klen, 4, 1, fp) == 1 && klen < sizeof(kbuf) && fread(kbuf, 1, klen, fp) == klen) {
            kbuf[klen] = '\0';
            ok = rt_reg_strs_push(out, kbuf);
        }
        fclose(fp);
    }
    closedir(d);
    return ok;
}

/* Each write closes its file before returning, so there is nothing left to flush. */
static bool rt_reg_store_flush(void) { return true; }

static uint64_t rt_reg_store_delete_key_tree(const char *full_path) {
    char base[1024];
    if (!rt_reg_base_dir(base, sizeof(base))) return 5;
    DIR *d = opendir(base);
    if (!d) return 2;
    char marker[1100], sub_prefix[1100], val_prefix[1100], def_key[1100], name_prefix[1100];
    snprintf(marker, sizeof(marker), "k:%s", full_path);
    snprintf(sub_prefix, sizeof(sub_prefix), "k:%s/", full_path);
    snprintf(val_prefix, sizeof(val_prefix), "v:%s\t", full_path);
    snprintf(def_key, sizeof(def_key), "d:%s", full_path);
    snprintf(name_prefix, sizeof(name_prefix), "n:%s\t", full_path);
    size_t sub_len = strlen(sub_prefix), val_len = strlen(val_prefix);

    bool found_marker = false;
    bool has_subkey = false;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        char fp_path[2048];
        snprintf(fp_path, sizeof(fp_path), "%s/%s", base, ent->d_name);
        FILE *fp = fopen(fp_path, "rb");
        if (!fp) continue;
        uint32_t klen = 0;
        char kbuf[1536];
        if (fread(&klen, 4, 1, fp) == 1 && klen < sizeof(kbuf) && fread(kbuf, 1, klen, fp) == klen) {
            kbuf[klen] = '\0';
            if (strcmp(kbuf, marker) == 0) found_marker = true;
            else if (strncmp(kbuf, sub_prefix, sub_len) == 0) has_subkey = true;
        }
        fclose(fp);
    }
    closedir(d);
    if (!found_marker) return 2;
    if (has_subkey) return 5; /* ERROR_ACCESS_DENIED */

    d = opendir(base);
    if (!d) return 5;
    bool ok = true;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        char fp_path[2048];
        snprintf(fp_path, sizeof(fp_path), "%s/%s", base, ent->d_name);
        FILE *fp = fopen(fp_path, "rb");
        if (!fp) continue;
        uint32_t klen = 0;
        char kbuf[1536];
        bool match = false;
        if (fread(&klen, 4, 1, fp) == 1 && klen < sizeof(kbuf) && fread(kbuf, 1, klen, fp) == klen) {
            kbuf[klen] = '\0';
            if (strcmp(kbuf, marker) == 0 || strcmp(kbuf, def_key) == 0 || strncmp(kbuf, val_prefix, val_len) == 0
                || strncmp(kbuf, name_prefix, val_len) == 0) {
                match = true;
            }
        }
        fclose(fp);
        if (match && unlink(fp_path) != 0) ok = false;
    }
    closedir(d);
    g_reg_gen++;
    return ok ? 0ULL : 5ULL;
}
#endif

static uint64_t rt_reg_alloc_handle_locked(const char *full_path, uint32_t sam) {
    for (size_t i = 0; i < RT_MAX_REG_KEYS; i++) {
        if (!g_reg_keys[i].in_use) {
            g_reg_keys[i].in_use = true;
            g_reg_keys[i].sam = sam;
            snprintf(g_reg_keys[i].full_path, sizeof(g_reg_keys[i].full_path), "%s", full_path);
            return RT_HANDLE_REG_OFFSET + i;
        }
    }
    return 0;
}

static uint64_t rt_win_reg_create_key_a(uint64_t hkey, const char *subkey, uint32_t sam, uint64_t *phk, uint32_t *disp) {
    if (!phk) return 87; /* ERROR_INVALID_PARAMETER */
    pthread_mutex_lock(&g_reg_mu);
    char full[1024];
    if (!rt_reg_join_subkey(hkey, subkey, full, sizeof(full))) { pthread_mutex_unlock(&g_reg_mu); return 6; }
    char marker[1200];
    rt_reg_make_key_marker(full, marker, sizeof(marker));
    bool existed = rt_reg_store_read(marker, NULL, NULL, NULL);
    /* The caller's spelling of each new key goes into its marker, for enumeration. */
    char spelled[1024];
    if (!rt_reg_join_subkey_ex(hkey, subkey, spelled, sizeof(spelled), true) || strlen(spelled) != strlen(full)) {
        snprintf(spelled, sizeof(spelled), "%s", full);
    }
    /* Create missing intermediate ancestor keys along the path. */
    char prefix[1024];
    snprintf(prefix, sizeof(prefix), "%s", full);
    for (char *p = strchr(prefix, '/'); p; p = strchr(p + 1, '/')) {
        char *next = strchr(p + 1, '/');
        if (next) *next = '\0';
        char amarker[1200];
        rt_reg_make_key_marker(prefix, amarker, sizeof(amarker));
        if (!rt_reg_store_read(amarker, NULL, NULL, NULL)) {
            size_t leaf = (size_t)(p + 1 - prefix);
            if (!rt_reg_store_write(amarker, 1, (const uint8_t*)spelled + leaf, strlen(prefix) - leaf)) {
                pthread_mutex_unlock(&g_reg_mu);
                return 5; /* ERROR_ACCESS_DENIED */
            }
        }
        if (next) *next = '/';
    }
    uint64_t h = rt_reg_alloc_handle_locked(full, sam ? sam : 0x000F003Fu);
    pthread_mutex_unlock(&g_reg_mu);
    if (!h) return 8;
    *phk = h;
    if (disp) *disp = existed ? 2u : 1u;
    return 0;
}

static uint64_t rt_win_reg_create_key_w(uint64_t hkey, const uint16_t *wsub, uint32_t sam, uint64_t *phk, uint32_t *disp) {
    char sub[1024] = "";
    if (wsub && !rt_utf16_to_utf8(wsub, sub, sizeof(sub))) return 206;
    return rt_win_reg_create_key_a(hkey, sub, sam, phk, disp);
}

static uint64_t rt_win_reg_open_key_a(uint64_t hkey, const char *subkey, uint32_t sam, uint64_t *phk) {
    if (!phk) return 87;
    pthread_mutex_lock(&g_reg_mu);
    char full[1024];
    if (!rt_reg_join_subkey(hkey, subkey, full, sizeof(full))) { pthread_mutex_unlock(&g_reg_mu); return 6; }
    if (subkey && *subkey) {
        char marker[1200];
        rt_reg_make_key_marker(full, marker, sizeof(marker));
        if (!rt_reg_store_read(marker, NULL, NULL, NULL)) {
            pthread_mutex_unlock(&g_reg_mu);
            return 2; /* ERROR_FILE_NOT_FOUND */
        }
    }
    uint64_t h = rt_reg_alloc_handle_locked(full, sam ? sam : 0x00020019u);
    pthread_mutex_unlock(&g_reg_mu);
    if (!h) return 8;
    *phk = h;
    return 0;
}

static uint64_t rt_win_reg_open_key_w(uint64_t hkey, const uint16_t *wsub, uint32_t sam, uint64_t *phk) {
    char sub[1024] = "";
    if (wsub && !rt_utf16_to_utf8(wsub, sub, sizeof(sub))) return 206;
    return rt_win_reg_open_key_a(hkey, sub, sam, phk);
}

/* Remembers a new value's spelling when it has capitals, so enumeration returns it as written. */
static void rt_reg_note_value_name(const char *base, const char *vname) {
    if (!vname || !*vname) return;
    bool upper = false;
    for (const char *p = vname; *p; p++) if (isupper((unsigned char)*p)) { upper = true; break; }
    if (!upper) return;
    char nk[1280];
    rt_reg_make_value_key(base, vname, nk, sizeof(nk));
    nk[0] = 'n';
    rt_reg_store_write(nk, 1, (const uint8_t*)vname, strlen(vname));
}

static uint64_t rt_win_reg_set_value_a(uint64_t hkey, const char *vname, uint32_t ty, const uint8_t *data, uint32_t cb) {
    pthread_mutex_lock(&g_reg_mu);
    char base[1024]; uint32_t sam = 0;
    if (!rt_reg_resolve_base(hkey, base, sizeof(base), &sam)) { pthread_mutex_unlock(&g_reg_mu); return 6; }
    if (!rt_reg_has_right(sam, 0x0002u)) { pthread_mutex_unlock(&g_reg_mu); return 5; }
    char entry[1280];
    rt_reg_make_value_key(base, vname, entry, sizeof(entry));
    bool existed = rt_reg_store_read(entry, NULL, NULL, NULL);
    bool ok = false;
    if ((ty == 1 || ty == 2) && data && cb > 0) {
        size_t slen = 0;
        while (slen < cb && data[slen] != 0) slen++;
        size_t need = rt_utf8_to_utf16_n((const char*)data, (int)slen, NULL, 0) + 1;
        uint16_t *wbuf = (uint16_t*)calloc(need, sizeof(uint16_t));
        if (wbuf) {
            size_t written = rt_utf8_to_utf16_n((const char*)data, (int)slen, wbuf, need);
            wbuf[written] = 0;
            ok = rt_reg_store_write(entry, ty, (const uint8_t*)wbuf, (written + 1) * 2);
            free(wbuf);
        }
    } else if (ty == 7 && data && cb > 0) { /* REG_MULTI_SZ */
        size_t cap = (size_t)cb + 2;
        uint16_t *wbuf = (uint16_t*)calloc(cap, sizeof(uint16_t));
        if (wbuf) {
            size_t pos = 0, wpos = 0;
            while (pos < cb) {
                size_t slen = 0;
                while (pos + slen < cb && data[pos + slen] != 0) slen++;
                if (slen == 0) { wbuf[wpos++] = 0; break; }
                wpos += rt_utf8_to_utf16_n((const char*)(data + pos), (int)slen, wbuf + wpos, cap - wpos);
                if (wpos < cap) wbuf[wpos++] = 0;
                pos += slen + 1;
            }
            if (wpos == 0 || (wpos == 1 && wbuf[0] != 0) || (wpos >= 2 && wbuf[wpos - 1] != 0)) {
                if (wpos < cap) wbuf[wpos++] = 0;
            }
            if (wpos < 2 || wbuf[wpos - 2] != 0) {
                if (wpos < cap) wbuf[wpos++] = 0;
            }
            ok = rt_reg_store_write(entry, ty, (const uint8_t*)wbuf, wpos * 2);
            free(wbuf);
        }
    } else {
        ok = rt_reg_store_write(entry, ty, data, (size_t)cb);
    }
    if (ok && !existed) rt_reg_note_value_name(base, vname);
    pthread_mutex_unlock(&g_reg_mu);
    return ok ? 0ULL : 5ULL;
}

static uint64_t rt_win_reg_set_value_w(uint64_t hkey, const uint16_t *wvname, uint32_t ty, const uint8_t *data, uint32_t cb) {
    char vname[256] = "";
    if (wvname && !rt_utf16_to_utf8(wvname, vname, sizeof(vname))) return 206;
    pthread_mutex_lock(&g_reg_mu);
    char base[1024]; uint32_t sam = 0;
    if (!rt_reg_resolve_base(hkey, base, sizeof(base), &sam)) { pthread_mutex_unlock(&g_reg_mu); return 6; }
    if (!rt_reg_has_right(sam, 0x0002u)) { pthread_mutex_unlock(&g_reg_mu); return 5; }
    char entry[1280];
    rt_reg_make_value_key(base, vname, entry, sizeof(entry));
    bool existed = rt_reg_store_read(entry, NULL, NULL, NULL);
    bool ok = rt_reg_store_write(entry, ty, data, (size_t)cb);
    if (ok && !existed) rt_reg_note_value_name(base, vname);
    pthread_mutex_unlock(&g_reg_mu);
    return ok ? 0ULL : 5ULL;
}

static uint64_t rt_win_reg_query_value_w(uint64_t hkey, const uint16_t *wvname, uint32_t *ty_out, uint8_t *buf, uint32_t *cb_inout) {
    char vname[256] = "";
    if (wvname && !rt_utf16_to_utf8(wvname, vname, sizeof(vname))) return 206;
    pthread_mutex_lock(&g_reg_mu);
    char base[1024]; uint32_t sam = 0;
    if (!rt_reg_resolve_base(hkey, base, sizeof(base), &sam)) { pthread_mutex_unlock(&g_reg_mu); return 6; }
    if (!rt_reg_has_right(sam, 0x0001u)) { pthread_mutex_unlock(&g_reg_mu); return 5; }
    char entry[1280];
    rt_reg_make_value_key(base, vname, entry, sizeof(entry));
    uint32_t ty = 0;
    uint8_t *raw = NULL;
    size_t rlen = 0;
    bool found = rt_reg_store_read(entry, &ty, &raw, &rlen);
    pthread_mutex_unlock(&g_reg_mu);
    if (!found) return 2;
    if (ty_out) *ty_out = ty;
    if (!buf) {
        if (cb_inout) *cb_inout = (uint32_t)rlen;
        free(raw);
        return 0;
    }
    if (!cb_inout) { free(raw); return 87; }
    if (*cb_inout < rlen) {
        *cb_inout = (uint32_t)rlen;
        free(raw);
        return 234;
    }
    if (rlen > 0) memcpy(buf, raw, rlen);
    *cb_inout = (uint32_t)rlen;
    free(raw);
    return 0;
}

/* Stored string data is UTF-16. The A functions return REG_SZ, REG_EXPAND_SZ and REG_MULTI_SZ as
   ANSI (UTF-8) strings; other data passes through. Takes ownership of `raw`. */
static bool rt_reg_data_to_ansi(uint32_t ty, uint8_t *raw, size_t rlen, uint8_t **out, size_t *olen) {
    if ((ty == 1 || ty == 2) && rlen >= 2) {
        int n_u16 = (int)(rlen / 2);
        while (n_u16 > 0 && ((const uint16_t*)raw)[n_u16 - 1] == 0) n_u16--;
        size_t cap = (size_t)n_u16 * 4 + 2;
        char *utf8 = (char*)calloc(cap, 1);
        if (!utf8) { free(raw); return false; }
        size_t ulen = 0;
        rt_utf16_to_utf8_n((const uint16_t*)raw, n_u16, utf8, cap, &ulen);
        free(raw);
        *out = (uint8_t*)utf8;
        *olen = ulen + 1;
        return true;
    }
    if (ty == 7 && rlen >= 2) { /* REG_MULTI_SZ UTF-16LE -> ANSI/UTF-8 multi-string */
        size_t total_u16 = rlen / 2;
        const uint16_t *w = (const uint16_t*)raw;
        size_t cap = total_u16 * 4 + 4;
        char *o = (char*)calloc(cap, 1);
        if (!o) { free(raw); return false; }
        size_t pos = 0, opos = 0;
        while (pos < total_u16) {
            size_t slen = 0;
            while (pos + slen < total_u16 && w[pos + slen] != 0) slen++;
            if (slen == 0) { o[opos++] = '\0'; break; }
            size_t ulen = 0;
            rt_utf16_to_utf8_n(w + pos, (int)slen, o + opos, cap - opos, &ulen);
            opos += ulen;
            o[opos++] = '\0';
            pos += slen + 1;
        }
        if (opos == 0 || (opos >= 1 && o[opos - 1] != '\0')) o[opos++] = '\0';
        free(raw);
        *out = (uint8_t*)o;
        *olen = opos;
        return true;
    }
    *out = raw;
    *olen = rlen;
    return true;
}

static uint64_t rt_win_reg_query_value_a(uint64_t hkey, const char *vname, uint32_t *ty_out, uint8_t *buf, uint32_t *cb_inout) {
    pthread_mutex_lock(&g_reg_mu);
    char base[1024]; uint32_t sam = 0;
    if (!rt_reg_resolve_base(hkey, base, sizeof(base), &sam)) { pthread_mutex_unlock(&g_reg_mu); return 6; }
    if (!rt_reg_has_right(sam, 0x0001u)) { pthread_mutex_unlock(&g_reg_mu); return 5; }
    char entry[1280];
    rt_reg_make_value_key(base, vname, entry, sizeof(entry));
    uint32_t ty = 0;
    uint8_t *raw = NULL;
    size_t rlen = 0;
    bool found = rt_reg_store_read(entry, &ty, &raw, &rlen);
    pthread_mutex_unlock(&g_reg_mu);
    if (!found) return 2;
    if (ty_out) *ty_out = ty;
    uint8_t *data = NULL;
    size_t dlen = 0;
    if (!rt_reg_data_to_ansi(ty, raw, rlen, &data, &dlen)) return 8;
    if (!buf) { if (cb_inout) *cb_inout = (uint32_t)dlen; free(data); return 0; }
    if (!cb_inout) { free(data); return 87; }
    if (*cb_inout < dlen) { *cb_inout = (uint32_t)dlen; free(data); return 234; }
    if (dlen > 0) memcpy(buf, data, dlen);
    *cb_inout = (uint32_t)dlen;
    free(data);
    return 0;
}

static uint64_t rt_win_reg_delete_value_a(uint64_t hkey, const char *vname) {
    pthread_mutex_lock(&g_reg_mu);
    char base[1024]; uint32_t sam = 0;
    if (!rt_reg_resolve_base(hkey, base, sizeof(base), &sam)) { pthread_mutex_unlock(&g_reg_mu); return 6; }
    if (!rt_reg_has_right(sam, 0x0002u)) { pthread_mutex_unlock(&g_reg_mu); return 5; }
    char entry[1280];
    rt_reg_make_value_key(base, vname, entry, sizeof(entry));
    bool existed = rt_reg_store_read(entry, NULL, NULL, NULL);
    if (!existed) { pthread_mutex_unlock(&g_reg_mu); return 2; }
    bool ok = rt_reg_store_delete(entry);
    if (ok && entry[0] == 'v') { entry[0] = 'n'; rt_reg_store_delete(entry); }
    pthread_mutex_unlock(&g_reg_mu);
    return ok ? 0ULL : 5ULL;
}

static uint64_t rt_win_reg_delete_value_w(uint64_t hkey, const uint16_t *wvname) {
    char vname[256] = "";
    if (wvname && !rt_utf16_to_utf8(wvname, vname, sizeof(vname))) return 206;
    return rt_win_reg_delete_value_a(hkey, vname);
}

static uint64_t rt_win_reg_delete_key_a(uint64_t hkey, const char *subkey) {
    pthread_mutex_lock(&g_reg_mu);
    char full[1024];
    if (!rt_reg_join_subkey(hkey, subkey, full, sizeof(full))) { pthread_mutex_unlock(&g_reg_mu); return 6; }
    uint64_t st = rt_reg_store_delete_key_tree(full);
    pthread_mutex_unlock(&g_reg_mu);
    return st;
}

static uint64_t rt_win_reg_delete_key_w(uint64_t hkey, const uint16_t *wsub) {
    char sub[1024] = "";
    if (wsub && !rt_utf16_to_utf8(wsub, sub, sizeof(sub))) return 206;
    return rt_win_reg_delete_key_a(hkey, sub);
}

static uint64_t rt_win_reg_close_key(uint64_t hkey) {
    if (rt_reg_root_name(hkey)) return 0;
    if (hkey < RT_HANDLE_REG_OFFSET || hkey >= RT_HANDLE_REG_OFFSET + RT_MAX_REG_KEYS) return 6;
    pthread_mutex_lock(&g_reg_mu);
    size_t idx = (size_t)(hkey - RT_HANDLE_REG_OFFSET);
    bool was = g_reg_keys[idx].in_use;
    g_reg_keys[idx].in_use = false;
    pthread_mutex_unlock(&g_reg_mu);
    return was ? 0ULL : 6ULL;
}

/* --- Enumeration, key information, typed reads, trees and the calls Rosettost refuses --- */

static int rt_reg_cmp_strs(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* Store names (lowercase) of the immediate subkeys ('k') or values ('v') of `path`, sorted so that
   enumeration indexes are stable. The default value has the empty name, which sorts first. */
#ifdef RT_ARCH_ARM64
typedef struct { RtRegStrs *strs; bool ok; } RtRegBuiltinAdd;
static void rt_reg_add_builtin(const char *entry_key, void *ctx) {
    RtRegBuiltinAdd *a = (RtRegBuiltinAdd *)ctx;
    for (size_t i = 0; i < a->strs->n; i++) if (strcmp(a->strs->v[i], entry_key) == 0) return;
    if (a->ok) a->ok = rt_reg_strs_push(a->strs, entry_key);
}
#endif
static bool rt_reg_children(const char *path, char kind, RtRegStrs *out) {
    RtRegStrs all = {0};
    if (!rt_reg_store_list(&all)) { rt_reg_strs_free(&all); return false; }
#ifdef RT_ARCH_ARM64
    /* The read-only CPU description is listed with the stored entries. */
    RtRegBuiltinAdd add = { &all, true };
    rt_a64_reg_builtin_each(rt_reg_add_builtin, &add);
    if (!add.ok) { rt_reg_strs_free(&all); return false; }
#endif
    char pfx[1100], def_key[1100];
    if (kind == 'k') snprintf(pfx, sizeof(pfx), "k:%s/", path);
    else snprintf(pfx, sizeof(pfx), "v:%s\t", path);
    snprintf(def_key, sizeof(def_key), "d:%s", path);
    size_t pl = strlen(pfx);
    bool ok = true;
    for (size_t i = 0; i < all.n && ok; i++) {
        const char *e = all.v[i];
        if (kind == 'v' && strcmp(e, def_key) == 0) ok = rt_reg_strs_push(out, "");
        else if (strncmp(e, pfx, pl) == 0 && e[pl] && !(kind == 'k' && strchr(e + pl, '/'))) ok = rt_reg_strs_push(out, e + pl);
    }
    rt_reg_strs_free(&all);
    if (out->n > 1) qsort(out->v, out->n, sizeof(char*), rt_reg_cmp_strs);
    return ok;
}

/* The last listing of each kind, so walking indexes 0..n reads the store once. Index 0 always
   lists again, which also picks up changes other processes made between enumerations. */
typedef struct { bool valid; uint64_t gen; char path[1024]; RtRegStrs names; } RtRegEnumCache;
static RtRegEnumCache g_reg_enum_cache[2];

static RtRegStrs *rt_reg_children_cached(const char *path, char kind, bool refresh) {
    RtRegEnumCache *ce = &g_reg_enum_cache[kind == 'k' ? 0 : 1];
    if (!refresh && ce->valid && ce->gen == g_reg_gen && strcmp(ce->path, path) == 0) return &ce->names;
    rt_reg_strs_free(&ce->names);
    ce->valid = false;
    if (!rt_reg_children(path, kind, &ce->names)) { rt_reg_strs_free(&ce->names); return NULL; }
    ce->valid = true;
    ce->gen = g_reg_gen;
    snprintf(ce->path, sizeof(ce->path), "%s", path);
    return &ce->names;
}

/* The spelling a subkey or value was created with, from its marker or name entry; the lowercase
   store name when none was recorded. */
static void rt_reg_display_name(const char *path, char kind, const char *lower, char *out, size_t cap) {
    snprintf(out, cap, "%s", lower);
    if (!*lower) return;
    char ek[1400];
    if (kind == 'k') snprintf(ek, sizeof(ek), "k:%s/%s", path, lower);
    else snprintf(ek, sizeof(ek), "n:%s\t%s", path, lower);
    uint32_t ty = 0;
    uint8_t *d = NULL;
    size_t n = 0;
    if (rt_reg_store_read(ek, &ty, &d, &n) && ty == 1 && n == strlen(lower) && n < cap) {
        bool same = true;
        for (size_t i = 0; i < n && same; i++) same = (char)tolower(d[i]) == lower[i];
        if (same) { memcpy(out, d, n); out[n] = '\0'; }
    }
    free(d);
}

static size_t rt_reg_name_units(const char *name, bool wide) {
    size_t len = strlen(name);
    return wide ? rt_utf8_to_utf16_n(name, (int)len, NULL, 0) : len;
}

/* Copies a name into a buffer of *cch characters; on success *cch is its length without the
   terminator. Too small a buffer gives ERROR_MORE_DATA. Windows NT then leaves *cch alone; here it
   receives the size the name needs, terminator included, so a retry with it succeeds. */
static uint64_t rt_reg_put_name(const char *name, void *buf, uint32_t *cch, bool wide) {
    size_t len = strlen(name);
    size_t units = rt_reg_name_units(name, wide);
    if (*cch <= units) { *cch = (uint32_t)(units + 1); return 234; }
    if (wide) {
        uint16_t *w = (uint16_t*)buf;
        rt_utf8_to_utf16_n(name, (int)len, w, units);
        w[units] = 0;
    } else {
        memcpy(buf, name, len);
        ((char*)buf)[len] = '\0';
    }
    *cch = (uint32_t)units;
    return 0;
}

/* Keys have no class strings in this store: the class is always empty. */
static void rt_reg_put_empty_class(void *cls, uint32_t *cls_cch, bool wide) {
    if (cls && cls_cch && *cls_cch > 0) {
        if (wide) { uint16_t z = 0; memcpy(cls, &z, 2); } else *(char*)cls = '\0';
    }
    if (cls_cch) *cls_cch = 0;
}

/* shortcut: the store keeps no write times, so last-write FILETIMEs are 0; stamp each key marker
   on every change if an app needs real times. */
static void rt_reg_put_no_time(uint8_t *ft) {
    if (ft) memset(ft, 0, 8);
}

static uint64_t rt_win_reg_enum_key(uint64_t hkey, uint32_t index, void *name, uint32_t *cch, bool wide,
                                    void *cls, uint32_t *cls_cch, uint8_t *ft) {
    if (!name || !cch) return 87;
    pthread_mutex_lock(&g_reg_mu);
    char base[1024]; uint32_t sam = 0;
    if (!rt_reg_resolve_base(hkey, base, sizeof(base), &sam)) { pthread_mutex_unlock(&g_reg_mu); return 6; }
    if (!rt_reg_has_right(sam, 0x0008u)) { pthread_mutex_unlock(&g_reg_mu); return 5; }
    RtRegStrs *kids = rt_reg_children_cached(base, 'k', index == 0);
    if (!kids) { pthread_mutex_unlock(&g_reg_mu); return 1016; } /* ERROR_REGISTRY_IO_FAILED */
    if (index >= kids->n) { pthread_mutex_unlock(&g_reg_mu); return 259; }
    char disp[512];
    rt_reg_display_name(base, 'k', kids->v[index], disp, sizeof(disp));
    pthread_mutex_unlock(&g_reg_mu);
    uint64_t st = rt_reg_put_name(disp, name, cch, wide);
    if (st) return st;
    rt_reg_put_empty_class(cls, cls_cch, wide);
    rt_reg_put_no_time(ft);
    return 0;
}

/* RegEnumValue: names as for RegEnumKeyEx, type and data as RegQueryValueEx returns them. */
static uint64_t rt_win_reg_enum_value(uint64_t hkey, uint32_t index, void *name, uint32_t *cch,
                                      uint32_t *ty_out, uint8_t *data, uint32_t *cb, bool wide) {
    if (!name || !cch || (data && !cb)) return 87;
    pthread_mutex_lock(&g_reg_mu);
    char base[1024]; uint32_t sam = 0;
    if (!rt_reg_resolve_base(hkey, base, sizeof(base), &sam)) { pthread_mutex_unlock(&g_reg_mu); return 6; }
    if (!rt_reg_has_right(sam, 0x0001u)) { pthread_mutex_unlock(&g_reg_mu); return 5; }
    RtRegStrs *vals = rt_reg_children_cached(base, 'v', index == 0);
    if (!vals) { pthread_mutex_unlock(&g_reg_mu); return 1016; }
    if (index >= vals->n) { pthread_mutex_unlock(&g_reg_mu); return 259; }
    char disp[512], entry[1280];
    rt_reg_display_name(base, 'v', vals->v[index], disp, sizeof(disp));
    rt_reg_make_value_key(base, vals->v[index], entry, sizeof(entry));
    uint32_t ty = 0;
    uint8_t *raw = NULL;
    size_t rlen = 0;
    bool found = rt_reg_store_read(entry, &ty, &raw, &rlen);
    pthread_mutex_unlock(&g_reg_mu);
    if (!found) return 259; /* deleted since the listing */
    uint8_t *val = raw;
    size_t vlen = rlen;
    if (!wide && !rt_reg_data_to_ansi(ty, raw, rlen, &val, &vlen)) return 8;
    uint64_t st = rt_reg_put_name(disp, name, cch, wide);
    if (st) { free(val); return st; }
    if (ty_out) *ty_out = ty;
    if (cb) {
        if (data && *cb < vlen) st = 234;
        else if (data && vlen) memcpy(data, val, vlen);
        *cb = (uint32_t)vlen;
    }
    free(val);
    return st;
}

/* RegQueryInfoKey. Lengths are in characters without terminators (UTF-16 units for W, bytes of
   UTF-8 for A); the longest data is in bytes as the same form's RegQueryValueEx returns it. The
   security descriptor size is the one RegGetKeySecurity returns. */
#define RT_REG_SD_SIZE 20u
static uint64_t rt_win_reg_query_info_key(uint64_t hkey, void *cls, uint32_t *cls_cch, uint32_t *n_sub,
                                          uint32_t *max_sub, uint32_t *max_cls, uint32_t *n_val,
                                          uint32_t *max_vname, uint32_t *max_vdata, uint32_t *sd_size,
                                          uint8_t *ft, bool wide) {
    pthread_mutex_lock(&g_reg_mu);
    char base[1024]; uint32_t sam = 0;
    if (!rt_reg_resolve_base(hkey, base, sizeof(base), &sam)) { pthread_mutex_unlock(&g_reg_mu); return 6; }
    if (!rt_reg_has_right(sam, 0x0001u)) { pthread_mutex_unlock(&g_reg_mu); return 5; }
    RtRegStrs *kids = rt_reg_children_cached(base, 'k', true);
    RtRegStrs *vals = kids ? rt_reg_children_cached(base, 'v', true) : NULL;
    if (!kids || !vals) { pthread_mutex_unlock(&g_reg_mu); return 1016; }
    size_t mk = 0, mvn = 0, mvd = 0;
    char disp[512], entry[1280];
    for (size_t i = 0; i < kids->n; i++) {
        rt_reg_display_name(base, 'k', kids->v[i], disp, sizeof(disp));
        size_t u = rt_reg_name_units(disp, wide);
        if (u > mk) mk = u;
    }
    for (size_t i = 0; i < vals->n; i++) {
        rt_reg_display_name(base, 'v', vals->v[i], disp, sizeof(disp));
        size_t u = rt_reg_name_units(disp, wide);
        if (u > mvn) mvn = u;
        rt_reg_make_value_key(base, vals->v[i], entry, sizeof(entry));
        uint32_t ty = 0;
        uint8_t *raw = NULL, *val = NULL;
        size_t rlen = 0, vlen = 0;
        if (!rt_reg_store_read(entry, &ty, &raw, &rlen)) continue;
        if (wide) { val = raw; vlen = rlen; }
        else if (!rt_reg_data_to_ansi(ty, raw, rlen, &val, &vlen)) continue;
        if (vlen > mvd) mvd = vlen;
        free(val);
    }
    uint32_t nk = (uint32_t)kids->n, nv = (uint32_t)vals->n;
    pthread_mutex_unlock(&g_reg_mu);
    rt_reg_put_empty_class(cls, cls_cch, wide);
    if (n_sub) *n_sub = nk;
    if (max_sub) *max_sub = (uint32_t)mk;
    if (max_cls) *max_cls = 0;
    if (n_val) *n_val = nv;
    if (max_vname) *max_vname = (uint32_t)mvn;
    if (max_vdata) *max_vdata = (uint32_t)mvd;
    if (sd_size) *sd_size = RT_REG_SD_SIZE;
    rt_reg_put_no_time(ft);
    return 0;
}

/* ExpandEnvironmentStrings for REG_EXPAND_SZ data: %NAME% becomes the variable's value (looked up as
   written, then in capitals), unknown names stay as written. Writes at most cap - 1 bytes and a
   terminator; returns the expanded length without it. */
static size_t rt_reg_expand(const char *in, char *out, size_t cap) {
    size_t o = 0;
#define RT_REG_PUT(ch) do { if (out && o + 1 < cap) out[o] = (ch); o++; } while (0)
    for (const char *p = in; *p;) {
        const char *end = (*p == '%') ? strchr(p + 1, '%') : NULL;
        if (end && end > p + 1 && end - p - 1 < 256) {
            char name[256];
            size_t n = (size_t)(end - p - 1);
            memcpy(name, p + 1, n);
            name[n] = '\0';
            const char *val = getenv(name);
            if (!val) {
                for (size_t i = 0; i < n; i++) name[i] = (char)toupper((unsigned char)name[i]);
                val = getenv(name);
            }
            if (val) { for (const char *v = val; *v; v++) RT_REG_PUT(*v); }
            else { for (const char *q = p; q <= end; q++) RT_REG_PUT(*q); }
            p = end + 1;
            continue;
        }
        RT_REG_PUT(*p);
        p++;
    }
#undef RT_REG_PUT
    if (out && cap) out[o < cap ? o : cap - 1] = '\0';
    return o;
}

/* Expands REG_EXPAND_SZ data in place (UTF-16 when `wide`, UTF-8 otherwise); the result ends in
   one terminator. */
static bool rt_reg_expand_data(uint8_t **data, size_t *len, bool wide) {
    char *in = NULL;
    if (wide) {
        size_t n16 = *len / 2;
        const uint16_t *w = (const uint16_t*)*data;
        while (n16 > 0 && w[n16 - 1] == 0) n16--;
        size_t cap = n16 * 3 + 1;
        in = (char*)malloc(cap);
        if (!in) return false;
        if (!rt_utf16_to_utf8_n(w, (int)n16, in, cap, NULL)) { free(in); return false; }
    } else {
        in = (char*)malloc(*len + 1);
        if (!in) return false;
        if (*len) memcpy(in, *data, *len);
        in[*len] = '\0';
    }
    size_t need = rt_reg_expand(in, NULL, 0);
    char *exp = (char*)malloc(need + 1);
    if (!exp) { free(in); return false; }
    rt_reg_expand(in, exp, need + 1);
    free(in);
    uint8_t *res = (uint8_t*)exp;
    size_t rlen = need + 1;
    if (wide) {
        size_t n16 = rt_utf8_to_utf16_n(exp, (int)need, NULL, 0);
        uint16_t *w = (uint16_t*)calloc(n16 + 1, sizeof(uint16_t));
        if (!w) { free(exp); return false; }
        rt_utf8_to_utf16_n(exp, (int)need, w, n16 + 1);
        free(exp);
        res = (uint8_t*)w;
        rlen = (n16 + 1) * 2;
    }
    free(*data);
    *data = res;
    *len = rlen;
    return true;
}

/* RegGetValue returns string data terminated even when it was stored without: REG_SZ and
   REG_EXPAND_SZ end in one NUL character, REG_MULTI_SZ in two. `unit` is the character size. */
static bool rt_reg_terminate(uint32_t ty, uint8_t **data, size_t *len, size_t unit) {
    if (ty != 1 && ty != 2 && ty != 7) return true;
    size_t want = (ty == 7) ? 2 : 1;
    size_t full = (*len + unit - 1) / unit * unit;
    uint8_t *buf = (uint8_t*)calloc(full + want * unit, 1);
    if (!buf) return false;
    if (*len) memcpy(buf, *data, *len);
    size_t zeros = 0;
    while (zeros < want && (zeros + 1) * unit <= full) {
        const uint8_t *ch = buf + full - (zeros + 1) * unit;
        bool z = true;
        for (size_t i = 0; i < unit; i++) z = z && ch[i] == 0;
        if (!z) break;
        zeros++;
    }
    free(*data);
    *data = buf;
    *len = full + (want - zeros) * unit;
    return true;
}

/* RRF_RT_* filtering: ERROR_UNSUPPORTED_TYPE for a type outside the mask, ERROR_DATATYPE_MISMATCH
   for REG_DWORD/REG_QWORD data of the wrong size. RRF_RT_DWORD and RRF_RT_QWORD also take REG_BINARY
   data of 4 and 8 bytes. */
static uint64_t rt_reg_type_check(uint32_t flags, uint32_t ty, size_t len) {
    uint32_t want = flags & 0xFFFFu;
    if (want == 0xFFFFu) return 0; /* RRF_RT_ANY */
    uint32_t mask = 0;
    switch (ty) {
    case 0: mask = 0x01u; break;
    case 1: mask = 0x02u; break;
    case 2: mask = 0x04u; break;
    case 3: mask = 0x08u; break;
    case 4: mask = 0x10u; break;
    case 7: mask = 0x20u; break;
    case 11: mask = 0x40u; break;
    default: break;
    }
    if (!(want & mask)) return 1630;
    if (ty == 4 && len != 4) return 1629;
    if (ty == 11 && len != 8) return 1629;
    if (ty == 3) {
        bool as_dword = (want & 0x18u) == 0x18u, as_qword = (want & 0x48u) == 0x48u;
        if (as_dword && !as_qword && len != 4) return 1629;
        if (as_qword && !as_dword && len != 8) return 1629;
        if (as_dword && as_qword && len != 4 && len != 8) return 1629;
    }
    return 0;
}

static uint64_t rt_reg_get_value(uint64_t hkey, const char *sub, const char *vname, uint32_t flags,
                                 uint32_t *ty_out, uint8_t *buf, uint32_t *pcb, bool wide) {
    uint32_t want = flags & 0xFFFFu;
    const uint32_t noexpand = 0x10000000u, zero_on_failure = 0x20000000u;
    if ((buf && !pcb) || want == 0) return 87;
    if ((want & 0x04u) && !(flags & noexpand) && want != 0xFFFFu) return 87;
    uint32_t cap = pcb ? *pcb : 0;
    uint64_t st = 0;
    uint32_t ty = 0;
    uint8_t *data = NULL;
    size_t len = 0;
    char base[1024]; uint32_t sam = 0;
    pthread_mutex_lock(&g_reg_mu);
    if (sub && *sub) {
        char marker[1200];
        if (!rt_reg_join_subkey(hkey, sub, base, sizeof(base))) st = 6;
        else {
            rt_reg_make_key_marker(base, marker, sizeof(marker));
            if (!rt_reg_store_read(marker, NULL, NULL, NULL)) st = 2;
        }
    } else if (!rt_reg_resolve_base(hkey, base, sizeof(base), &sam)) st = 6;
    else if (!rt_reg_has_right(sam, 0x0001u)) st = 5;
    if (st == 0) {
        char entry[1280];
        rt_reg_make_value_key(base, vname, entry, sizeof(entry));
        if (!rt_reg_store_read(entry, &ty, &data, &len)) st = 2;
    }
    pthread_mutex_unlock(&g_reg_mu);
    if (st == 0 && !wide) {
        uint8_t *a = NULL;
        size_t alen = 0;
        if (rt_reg_data_to_ansi(ty, data, len, &a, &alen)) { data = a; len = alen; }
        else { data = NULL; st = 8; }
    }
    if (st == 0 && ty == 2 && !(flags & noexpand)) {
        if (rt_reg_expand_data(&data, &len, wide)) ty = 1;
        else st = 8;
    }
    if (st == 0) st = rt_reg_type_check(flags, ty, len);
    if (st == 0 && !rt_reg_terminate(ty, &data, &len, wide ? 2 : 1)) st = 8;
    if (st == 0) {
        if (ty_out) *ty_out = ty;
        if (pcb) *pcb = (uint32_t)len;
        if (buf && cap < len) st = 234;
        else if (buf && len) memcpy(buf, data, len);
    }
    if (st != 0 && (flags & zero_on_failure) && buf && cap) memset(buf, 0, cap);
    free(data);
    return st;
}

static uint64_t rt_win_reg_get_value_w(uint64_t hkey, const uint16_t *wsub, const uint16_t *wvname, uint32_t flags,
                                       uint32_t *ty_out, uint8_t *buf, uint32_t *pcb) {
    char sub[1024] = "", vname[256] = "";
    if (wsub && !rt_utf16_to_utf8(wsub, sub, sizeof(sub))) return 206;
    if (wvname && !rt_utf16_to_utf8(wvname, vname, sizeof(vname))) return 206;
    return rt_reg_get_value(hkey, sub, vname, flags, ty_out, buf, pcb, true);
}

/* Deletes `subkey` with everything below it, or, without a subkey, everything below `hkey` and
   its values while the key itself stays. */
static uint64_t rt_win_reg_delete_tree_a(uint64_t hkey, const char *subkey) {
    bool self = subkey && *subkey;
    pthread_mutex_lock(&g_reg_mu);
    char full[1024]; uint32_t sam = 0;
    if (!rt_reg_resolve_base(hkey, full, sizeof(full), &sam) || !rt_reg_join_subkey(hkey, subkey, full, sizeof(full))) {
        pthread_mutex_unlock(&g_reg_mu);
        return 6;
    }
    if (self) {
        char marker[1200];
        rt_reg_make_key_marker(full, marker, sizeof(marker));
        if (!rt_reg_store_read(marker, NULL, NULL, NULL)) { pthread_mutex_unlock(&g_reg_mu); return 2; }
    } else if (!rt_reg_has_right(sam, 0x000Bu)) { /* KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_ENUMERATE_SUB_KEYS */
        pthread_mutex_unlock(&g_reg_mu);
        return 5;
    }
    RtRegStrs all = {0};
    if (!rt_reg_store_list(&all)) { rt_reg_strs_free(&all); pthread_mutex_unlock(&g_reg_mu); return 1016; }
    size_t fl = strlen(full);
    bool ok = true;
    for (size_t i = 0; i < all.n; i++) {
        const char *e = all.v[i];
        if (strlen(e) < 2 || e[1] != ':' || strncmp(e + 2, full, fl) != 0) continue;
        char after = e[2 + fl];
        bool match = after == '/'                                   /* everything below */
            || ((e[0] == 'v' || e[0] == 'n') && after == '\t')      /* own values and their names */
            || (e[0] == 'd' && after == '\0')                       /* own default value */
            || (self && e[0] == 'k' && after == '\0');              /* the key itself */
        if (match && !rt_reg_store_delete(e)) ok = false;
    }
    rt_reg_strs_free(&all);
    pthread_mutex_unlock(&g_reg_mu);
    return ok ? 0ULL : 5ULL;
}

static uint64_t rt_win_reg_delete_tree_w(uint64_t hkey, const uint16_t *wsub) {
    char sub[1024] = "";
    if (wsub && !rt_utf16_to_utf8(wsub, sub, sizeof(sub))) return 206;
    return rt_win_reg_delete_tree_a(hkey, wsub ? sub : NULL);
}

/* RegCopyTree: the values and subkeys (recursively) of `src`\`subkey` are copied into `dst`. */
static uint64_t rt_win_reg_copy_tree_a(uint64_t src, const char *subkey, uint64_t dst) {
    pthread_mutex_lock(&g_reg_mu);
    char from[1024], to[1024]; uint32_t sam = 0;
    if (!rt_reg_join_subkey(src, subkey, from, sizeof(from)) || !rt_reg_resolve_base(dst, to, sizeof(to), &sam)) {
        pthread_mutex_unlock(&g_reg_mu);
        return 6;
    }
    if (!rt_reg_has_right(sam, 0x0006u)) { pthread_mutex_unlock(&g_reg_mu); return 5; } /* KEY_SET_VALUE | KEY_CREATE_SUB_KEY */
    if (subkey && *subkey) {
        char marker[1200];
        rt_reg_make_key_marker(from, marker, sizeof(marker));
        if (!rt_reg_store_read(marker, NULL, NULL, NULL)) { pthread_mutex_unlock(&g_reg_mu); return 2; }
    }
    RtRegStrs all = {0};
    if (!rt_reg_store_list(&all)) { rt_reg_strs_free(&all); pthread_mutex_unlock(&g_reg_mu); return 1016; }
    size_t fl = strlen(from);
    bool ok = true;
    for (size_t i = 0; i < all.n && ok; i++) {
        const char *e = all.v[i];
        if (strlen(e) < 2 || e[1] != ':' || strncmp(e + 2, from, fl) != 0) continue;
        char after = e[2 + fl];
        bool copy = after == '/'
            || ((e[0] == 'v' || e[0] == 'n') && after == '\t')
            || (e[0] == 'd' && after == '\0');
        if (!copy) continue;
        char target[1600];
        int n = snprintf(target, sizeof(target), "%c:%s%s", e[0], to, e + 2 + fl);
        if (n <= 0 || (size_t)n >= sizeof(target)) { ok = false; break; }
        uint32_t ty = 0;
        uint8_t *d = NULL;
        size_t len = 0;
        if (!rt_reg_store_read(e, &ty, &d, &len)) continue;
        if (!rt_reg_store_write(target, ty, d, len)) ok = false;
        free(d);
    }
    rt_reg_strs_free(&all);
    pthread_mutex_unlock(&g_reg_mu);
    return ok ? 0ULL : 5ULL;
}

static uint64_t rt_win_reg_copy_tree_w(uint64_t src, const uint16_t *wsub, uint64_t dst) {
    char sub[1024] = "";
    if (wsub && !rt_utf16_to_utf8(wsub, sub, sizeof(sub))) return 206;
    return rt_win_reg_copy_tree_a(src, sub, dst);
}

/* RegSetKeyValue creates the subkey when it is missing, like RegCreateKey. */
static uint64_t rt_win_reg_set_key_value(uint64_t hkey, const char *sub, const void *vname, uint32_t ty,
                                         const uint8_t *data, uint32_t cb, bool wide) {
    uint64_t target = hkey;
    if (sub && *sub) {
        uint64_t st = rt_win_reg_create_key_a(hkey, sub, 0x0002u, &target, NULL);
        if (st) return st;
    }
    uint64_t st = wide ? rt_win_reg_set_value_w(target, (const uint16_t*)vname, ty, data, cb)
                       : rt_win_reg_set_value_a(target, (const char*)vname, ty, data, cb);
    if (target != hkey) rt_win_reg_close_key(target);
    return st;
}

static uint64_t rt_win_reg_delete_key_value(uint64_t hkey, const char *sub, const char *vname) {
    uint64_t target = hkey;
    if (sub && *sub) {
        uint64_t st = rt_win_reg_open_key_a(hkey, sub, 0x0002u, &target);
        if (st) return st;
    }
    uint64_t st = rt_win_reg_delete_value_a(target, vname);
    if (target != hkey) rt_win_reg_close_key(target);
    return st;
}

static uint64_t rt_win_reg_flush_key(uint64_t hkey) {
    char base[1024];
    pthread_mutex_lock(&g_reg_mu);
    bool valid = rt_reg_resolve_base(hkey, base, sizeof(base), NULL);
    bool ok = valid && rt_reg_store_flush();
    pthread_mutex_unlock(&g_reg_mu);
    if (!valid) return 6;
    return ok ? 0ULL : 1016ULL;
}

/* RegConnectRegistry: this machine (NULL, "", ".", "localhost" or its host name, with or without
   leading backslashes) gives back the predefined key itself; other machines are unreachable. */
static bool rt_reg_is_local_machine(const char *m) {
    if (!m) return true;
    while (*m == '\\') m++;
    if (!*m || strcmp(m, ".") == 0 || strcasecmp(m, "localhost") == 0) return true;
    char host[256];
    if (gethostname(host, sizeof(host)) != 0) return false;
    host[255] = '\0';
    if (strcasecmp(m, host) == 0) return true;
    char *dot = strchr(host, '.');
    if (dot) { *dot = '\0'; if (strcasecmp(m, host) == 0) return true; }
    return false;
}

static uint64_t rt_win_reg_connect_registry(const char *machine, uint64_t hkey, uint64_t *phk) {
    if (!phk) return 87;
    if (!rt_reg_is_local_machine(machine)) return 53; /* ERROR_BAD_NETPATH */
    if (!rt_reg_root_name(hkey)) return 6;
    *phk = hkey;
    return 0;
}

static uint64_t rt_win_reg_connect_registry_w(const uint16_t *wmachine, uint64_t hkey, uint64_t *phk) {
    char machine[256] = "";
    if (wmachine && !rt_utf16_to_utf8(wmachine, machine, sizeof(machine))) return 53;
    return rt_win_reg_connect_registry(wmachine ? machine : NULL, hkey, phk);
}

/* The store has no access control lists. RegGetKeySecurity describes that truthfully: a
   self-relative descriptor with no owner or group and, when the DACL is asked for, a NULL DACL
   (everyone has full access). A SACL needs SeSecurityPrivilege, which nobody holds here. */
static uint64_t rt_win_reg_get_key_security(uint64_t hkey, uint32_t info, uint8_t *sd, uint32_t *cb) {
    char base[1024];
    pthread_mutex_lock(&g_reg_mu);
    bool valid = rt_reg_resolve_base(hkey, base, sizeof(base), NULL);
    pthread_mutex_unlock(&g_reg_mu);
    if (!valid) return 6;
    if (!cb) return 87;
    if (info & 0x8u) return 1314; /* SACL_SECURITY_INFORMATION */
    if (!sd || *cb < RT_REG_SD_SIZE) { *cb = RT_REG_SD_SIZE; return 122; } /* ERROR_INSUFFICIENT_BUFFER */
    memset(sd, 0, RT_REG_SD_SIZE);
    sd[0] = 1; /* SECURITY_DESCRIPTOR_REVISION */
    uint16_t control = 0x8000u | ((info & 0x4u) ? 0x0004u : 0u); /* SE_SELF_RELATIVE | SE_DACL_PRESENT */
    memcpy(sd + 2, &control, 2);
    *cb = RT_REG_SD_SIZE;
    return 0;
}

/* There are no ACLs to change, so RegSetKeySecurity fails with ERROR_CALL_NOT_IMPLEMENTED rather
   than claiming a change that never happens. */
static uint64_t rt_win_reg_set_key_security(uint64_t hkey) {
    char base[1024];
    pthread_mutex_lock(&g_reg_mu);
    bool valid = rt_reg_resolve_base(hkey, base, sizeof(base), NULL);
    pthread_mutex_unlock(&g_reg_mu);
    return valid ? 120ULL : 6ULL;
}
"#;

/// RegNotifyChangeKeyValue. It signals events, so it is emitted after the kernel object table;
/// `RT_REG_NOTIFY_EVENTS` is defined when that table is compiled in.
pub const GLUE_REGISTRY_NOTIFY_C: &str = r#"
/* RegNotifyChangeKeyValue polls the store: a fingerprint of the watched entries is taken when the
   call is made and compared every RT_REG_POLL_MS. Changes made by other processes count too.
   shortcut: polling costs a store scan per tick and up to RT_REG_POLL_MS of latency; move to
   inotify/FSEvents or CFPreferences change notifications if apps watch many keys. */
#define RT_REG_POLL_MS 200

static uint64_t rt_reg_fnv(uint64_t h, const void *p, size_t n) {
    const uint8_t *b = (const uint8_t*)p;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 0x100000001b3ULL; }
    return h;
}

/* Fingerprint of what the filter watches under `path`: the key's own marker always (deleting the
   key fires), subkey names for REG_NOTIFY_CHANGE_NAME, value names, types and data for
   REG_NOTIFY_CHANGE_LAST_SET, and with `subtree` the same for every descendant. Attributes and
   security descriptors never change in this store, so those filter bits alone never fire. */
static uint64_t rt_reg_fingerprint(const char *path, bool subtree, uint32_t filter) {
    RtRegStrs all = {0};
    pthread_mutex_lock(&g_reg_mu);
    uint64_t sum = rt_reg_store_list(&all) ? 0 : 1;
    size_t pl = strlen(path);
    for (size_t i = 0; i < all.n; i++) {
        const char *e = all.v[i];
        if (strlen(e) < 2 || e[1] != ':' || strncmp(e + 2, path, pl) != 0) continue;
        char after = e[2 + pl];
        bool own = after == '\0' || after == '\t';
        bool below = after == '/';
        bool include = false;
        if (e[0] == 'k') {
            bool child = below && !strchr(e + 3 + pl, '/');
            include = (after == '\0') || ((filter & 0x1u) && (child || (below && subtree)));
        } else if (e[0] == 'v' || e[0] == 'd') {
            include = (filter & 0x4u) && (own || (below && subtree));
        }
        if (!include) continue;
        uint64_t h = rt_reg_fnv(0xcbf29ce484222325ULL, e, strlen(e));
        if (e[0] != 'k') {
            uint32_t ty = 0;
            uint8_t *d = NULL;
            size_t len = 0;
            if (rt_reg_store_read(e, &ty, &d, &len)) {
                h = rt_reg_fnv(h, &ty, sizeof(ty));
                h = rt_reg_fnv(h, d, len);
            }
            free(d);
        }
        sum += h; /* order-independent: directory listings come in any order */
    }
    pthread_mutex_unlock(&g_reg_mu);
    rt_reg_strs_free(&all);
    return sum;
}

typedef struct {
    uint64_t hkey, event, start;
    bool subtree;
    uint32_t filter;
    char path[1024];
} RtRegWatch;

static bool rt_reg_handle_still_open(uint64_t hkey, const char *path) {
    if (rt_reg_root_name(hkey)) return true;
    if (hkey < RT_HANDLE_REG_OFFSET || hkey >= RT_HANDLE_REG_OFFSET + RT_MAX_REG_KEYS) return false;
    pthread_mutex_lock(&g_reg_mu);
    size_t idx = (size_t)(hkey - RT_HANDLE_REG_OFFSET);
    bool open = g_reg_keys[idx].in_use && strcmp(g_reg_keys[idx].full_path, path) == 0;
    pthread_mutex_unlock(&g_reg_mu);
    return open;
}

/* Returns once the watched entries change or the key handle is closed (which also signals). */
static void rt_reg_watch_wait(const RtRegWatch *w) {
    for (;;) {
        usleep(RT_REG_POLL_MS * 1000u);
        if (!rt_reg_handle_still_open(w->hkey, w->path)) return;
        if (rt_reg_fingerprint(w->path, w->subtree, w->filter) != w->start) return;
    }
}

#ifdef RT_REG_NOTIFY_EVENTS
static void *rt_reg_watch_thread(void *arg) {
    RtRegWatch *w = (RtRegWatch*)arg;
    rt_reg_watch_wait(w);
    rt_win_event_op(w->event, 0); /* SetEvent */
    free(w);
    return NULL;
}
#endif

static uint64_t rt_win_reg_notify_change(uint64_t hkey, bool subtree, uint32_t filter, uint64_t event, bool async) {
    if (filter & ~0x1000000Fu) return 87; /* REG_NOTIFY_CHANGE_* | REG_NOTIFY_THREAD_AGNOSTIC */
    if (async && !event) return 87;
    RtRegWatch *w = (RtRegWatch*)calloc(1, sizeof(RtRegWatch));
    if (!w) return 8;
    pthread_mutex_lock(&g_reg_mu);
    bool valid = rt_reg_resolve_base(hkey, w->path, sizeof(w->path), NULL);
    pthread_mutex_unlock(&g_reg_mu);
    if (!valid) { free(w); return 6; }
    w->hkey = hkey;
    w->event = event;
    w->subtree = subtree;
    w->filter = filter;
    w->start = rt_reg_fingerprint(w->path, subtree, filter);
    if (!async) {
        rt_reg_watch_wait(w);
        free(w);
        return 0;
    }
#ifdef RT_REG_NOTIFY_EVENTS
    pthread_mutex_lock(&g_ko_mu);
    RtKObj *o = rt_ko_get_locked(event);
    bool is_event = o && o->type == RT_KO_EVENT;
    pthread_mutex_unlock(&g_ko_mu);
    if (!is_event) { free(w); return 6; }
    pthread_t t;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int rc = pthread_create(&t, &attr, rt_reg_watch_thread, w);
    pthread_attr_destroy(&attr);
    if (rc != 0) { free(w); return 8; }
    return 0;
#else
    /* Without the kernel object table the app has created no events, so `event` cannot be one. */
    free(w);
    return 6;
#endif
}
"#;

/// The C body of a registry lowering added after the first set in `apis.rs` (enumeration, key
/// information, typed reads, trees and the calls that fail honestly). Win64 arguments: rcx, rdx,
/// r8, r9, then the stack from `rsp + 0x20`. Every one returns an LSTATUS in rax.
pub fn api_body(sym: &str) -> Option<&'static str> {
    Some(match sym {
        "rt_api_reg_enum_key_ex_a" => {
            "c->rax = rt_win_reg_enum_key(c->rcx, (uint32_t)c->rdx, (void*)(uintptr_t)c->r8, (uint32_t*)(uintptr_t)c->r9, false, (void*)(uintptr_t)rd64(c->rsp + 0x28), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x30), (uint8_t*)(uintptr_t)rd64(c->rsp + 0x38));"
        }
        "rt_api_reg_enum_key_ex_w" => {
            "c->rax = rt_win_reg_enum_key(c->rcx, (uint32_t)c->rdx, (void*)(uintptr_t)c->r8, (uint32_t*)(uintptr_t)c->r9, true, (void*)(uintptr_t)rd64(c->rsp + 0x28), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x30), (uint8_t*)(uintptr_t)rd64(c->rsp + 0x38));"
        }
        "rt_api_reg_enum_key_a" => {
            "uint32_t _cch = (uint32_t)c->r9; c->rax = rt_win_reg_enum_key(c->rcx, (uint32_t)c->rdx, (void*)(uintptr_t)c->r8, &_cch, false, NULL, NULL, NULL);"
        }
        "rt_api_reg_enum_key_w" => {
            "uint32_t _cch = (uint32_t)c->r9; c->rax = rt_win_reg_enum_key(c->rcx, (uint32_t)c->rdx, (void*)(uintptr_t)c->r8, &_cch, true, NULL, NULL, NULL);"
        }
        "rt_api_reg_enum_value_a" => {
            "c->rax = rt_win_reg_enum_value(c->rcx, (uint32_t)c->rdx, (void*)(uintptr_t)c->r8, (uint32_t*)(uintptr_t)c->r9, (uint32_t*)(uintptr_t)rd64(c->rsp + 0x28), (uint8_t*)(uintptr_t)rd64(c->rsp + 0x30), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x38), false);"
        }
        "rt_api_reg_enum_value_w" => {
            "c->rax = rt_win_reg_enum_value(c->rcx, (uint32_t)c->rdx, (void*)(uintptr_t)c->r8, (uint32_t*)(uintptr_t)c->r9, (uint32_t*)(uintptr_t)rd64(c->rsp + 0x28), (uint8_t*)(uintptr_t)rd64(c->rsp + 0x30), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x38), true);"
        }
        "rt_api_reg_query_info_key_a" => {
            "c->rax = rt_win_reg_query_info_key(c->rcx, (void*)(uintptr_t)c->rdx, (uint32_t*)(uintptr_t)c->r8, (uint32_t*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x28), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x30), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x38), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x40), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x48), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x50), (uint8_t*)(uintptr_t)rd64(c->rsp + 0x58), false);"
        }
        "rt_api_reg_query_info_key_w" => {
            "c->rax = rt_win_reg_query_info_key(c->rcx, (void*)(uintptr_t)c->rdx, (uint32_t*)(uintptr_t)c->r8, (uint32_t*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x28), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x30), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x38), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x40), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x48), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x50), (uint8_t*)(uintptr_t)rd64(c->rsp + 0x58), true);"
        }
        "rt_api_reg_get_value_a" => {
            "c->rax = rt_reg_get_value(c->rcx, (const char*)(uintptr_t)c->rdx, (const char*)(uintptr_t)c->r8, (uint32_t)c->r9, (uint32_t*)(uintptr_t)rd64(c->rsp + 0x20), (uint8_t*)(uintptr_t)rd64(c->rsp + 0x28), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x30), false);"
        }
        "rt_api_reg_get_value_w" => {
            "c->rax = rt_win_reg_get_value_w(c->rcx, (const uint16_t*)(uintptr_t)c->rdx, (const uint16_t*)(uintptr_t)c->r8, (uint32_t)c->r9, (uint32_t*)(uintptr_t)rd64(c->rsp + 0x20), (uint8_t*)(uintptr_t)rd64(c->rsp + 0x28), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x30));"
        }
        // RegCreateKey and RegOpenKey: the 16-bit era forms, with full access.
        "rt_api_reg_create_key_a" => {
            "c->rax = rt_win_reg_create_key_a(c->rcx, (const char*)(uintptr_t)c->rdx, 0x000F003Fu, (uint64_t*)(uintptr_t)c->r8, NULL);"
        }
        "rt_api_reg_create_key_w" => {
            "c->rax = rt_win_reg_create_key_w(c->rcx, (const uint16_t*)(uintptr_t)c->rdx, 0x000F003Fu, (uint64_t*)(uintptr_t)c->r8, NULL);"
        }
        "rt_api_reg_open_key_a" => {
            "c->rax = rt_win_reg_open_key_a(c->rcx, (const char*)(uintptr_t)c->rdx, 0x02000000u, (uint64_t*)(uintptr_t)c->r8);"
        }
        "rt_api_reg_open_key_w" => {
            "c->rax = rt_win_reg_open_key_w(c->rcx, (const uint16_t*)(uintptr_t)c->rdx, 0x02000000u, (uint64_t*)(uintptr_t)c->r8);"
        }
        // There is one registry view, so the WOW64 view flags in samDesired change nothing.
        "rt_api_reg_delete_key_ex_a" => {
            "c->rax = rt_win_reg_delete_key_a(c->rcx, (const char*)(uintptr_t)c->rdx);"
        }
        "rt_api_reg_delete_key_ex_w" => {
            "c->rax = rt_win_reg_delete_key_w(c->rcx, (const uint16_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_reg_delete_tree_a" => {
            "c->rax = rt_win_reg_delete_tree_a(c->rcx, (const char*)(uintptr_t)c->rdx);"
        }
        "rt_api_reg_delete_tree_w" => {
            "c->rax = rt_win_reg_delete_tree_w(c->rcx, (const uint16_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_reg_copy_tree_a" => {
            "c->rax = rt_win_reg_copy_tree_a(c->rcx, (const char*)(uintptr_t)c->rdx, c->r8);"
        }
        "rt_api_reg_copy_tree_w" => {
            "c->rax = rt_win_reg_copy_tree_w(c->rcx, (const uint16_t*)(uintptr_t)c->rdx, c->r8);"
        }
        "rt_api_reg_flush_key" => "c->rax = rt_win_reg_flush_key(c->rcx);",
        "rt_api_reg_set_key_value_a" => {
            "c->rax = rt_win_reg_set_key_value(c->rcx, (const char*)(uintptr_t)c->rdx, (const void*)(uintptr_t)c->r8, (uint32_t)c->r9, (const uint8_t*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28), false);"
        }
        "rt_api_reg_set_key_value_w" => {
            "char _sub[1024] = \"\"; const uint16_t *_ws = (const uint16_t*)(uintptr_t)c->rdx; if (_ws && !rt_utf16_to_utf8(_ws, _sub, sizeof(_sub))) { c->rax = 206; return; } c->rax = rt_win_reg_set_key_value(c->rcx, _sub, (const void*)(uintptr_t)c->r8, (uint32_t)c->r9, (const uint8_t*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t)rd64(c->rsp + 0x28), true);"
        }
        "rt_api_reg_delete_key_value_a" => {
            "c->rax = rt_win_reg_delete_key_value(c->rcx, (const char*)(uintptr_t)c->rdx, (const char*)(uintptr_t)c->r8);"
        }
        "rt_api_reg_delete_key_value_w" => {
            "char _sub[1024] = \"\", _val[256] = \"\"; const uint16_t *_ws = (const uint16_t*)(uintptr_t)c->rdx, *_wv = (const uint16_t*)(uintptr_t)c->r8; if ((_ws && !rt_utf16_to_utf8(_ws, _sub, sizeof(_sub))) || (_wv && !rt_utf16_to_utf8(_wv, _val, sizeof(_val)))) { c->rax = 206; return; } c->rax = rt_win_reg_delete_key_value(c->rcx, _sub, _val);"
        }
        // Loading, saving and restoring hives need SeBackupPrivilege/SeRestorePrivilege on
        // Windows too; nobody holds them here.
        "rt_api_reg_privilege_not_held" => "c->rax = 1314;",
        "rt_api_reg_connect_registry_a" => {
            "c->rax = rt_win_reg_connect_registry((const char*)(uintptr_t)c->rcx, c->rdx, (uint64_t*)(uintptr_t)c->r8);"
        }
        "rt_api_reg_connect_registry_w" => {
            "c->rax = rt_win_reg_connect_registry_w((const uint16_t*)(uintptr_t)c->rcx, c->rdx, (uint64_t*)(uintptr_t)c->r8);"
        }
        "rt_api_reg_get_key_security" => {
            "c->rax = rt_win_reg_get_key_security(c->rcx, (uint32_t)c->rdx, (uint8_t*)(uintptr_t)c->r8, (uint32_t*)(uintptr_t)c->r9);"
        }
        "rt_api_reg_set_key_security" => "c->rax = rt_win_reg_set_key_security(c->rcx);",
        "rt_api_reg_notify_change_key_value" => {
            "c->rax = rt_win_reg_notify_change(c->rcx, (uint32_t)c->rdx != 0, (uint32_t)c->r8, c->r9, (uint32_t)rd64(c->rsp + 0x20) != 0);"
        }
        _ => return None,
    })
}
