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
    if ((needed & 0x0001u) && (sam & 0x80000000u)) return true; /* GENERIC_READ */
    if ((needed & 0x0002u) && (sam & 0x40000000u)) return true; /* GENERIC_WRITE */
    return (sam & needed) == needed;
}

static bool rt_reg_join_subkey(uint64_t hkey, const char *subkey, char *out, size_t cap) {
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
        norm[len++] = (char)tolower((unsigned char)ch);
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
    char marker[1100], sub_prefix[1100], val_prefix[1100], def_key[1100];
    snprintf(marker, sizeof(marker), "k:%s", full_path);
    snprintf(sub_prefix, sizeof(sub_prefix), "k:%s/", full_path);
    snprintf(val_prefix, sizeof(val_prefix), "v:%s\t", full_path);
    snprintf(def_key, sizeof(def_key), "d:%s", full_path);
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
        if (strcmp(kbuf, marker) == 0 || strcmp(kbuf, def_key) == 0 || strncmp(kbuf, val_prefix, val_len) == 0) {
            CFPreferencesSetAppValue(k, NULL, app_id);
        }
    }
    Boolean synced = CFPreferencesAppSynchronize(app_id);
    CFRelease(keys);
    CFRelease(app_id);
    return synced ? 0ULL : 5ULL;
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
    return ok;
}

static bool rt_reg_store_delete(const char *entry_key) {
#ifdef RT_ARCH_ARM64
    if (rt_a64_reg_builtin(entry_key, NULL, NULL, NULL)) return false; /* read-only: ERROR_ACCESS_DENIED */
#endif
    char path[2048];
    if (!rt_reg_file_path(entry_key, path, sizeof(path))) return false;
    return unlink(path) == 0;
}

static uint64_t rt_reg_store_delete_key_tree(const char *full_path) {
    char base[1024];
    if (!rt_reg_base_dir(base, sizeof(base))) return 5;
    DIR *d = opendir(base);
    if (!d) return 2;
    char marker[1100], sub_prefix[1100], val_prefix[1100], def_key[1100];
    snprintf(marker, sizeof(marker), "k:%s", full_path);
    snprintf(sub_prefix, sizeof(sub_prefix), "k:%s/", full_path);
    snprintf(val_prefix, sizeof(val_prefix), "v:%s\t", full_path);
    snprintf(def_key, sizeof(def_key), "d:%s", full_path);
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
            if (strcmp(kbuf, marker) == 0 || strcmp(kbuf, def_key) == 0 || strncmp(kbuf, val_prefix, val_len) == 0) {
                match = true;
            }
        }
        fclose(fp);
        if (match && unlink(fp_path) != 0) ok = false;
    }
    closedir(d);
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
    /* Create missing intermediate ancestor keys along the path. */
    uint8_t one = 1;
    char prefix[1024];
    snprintf(prefix, sizeof(prefix), "%s", full);
    for (char *p = strchr(prefix, '/'); p; p = strchr(p + 1, '/')) {
        char *next = strchr(p + 1, '/');
        if (next) *next = '\0';
        char amarker[1200];
        rt_reg_make_key_marker(prefix, amarker, sizeof(amarker));
        if (!rt_reg_store_read(amarker, NULL, NULL, NULL)) {
            if (!rt_reg_store_write(amarker, 0, &one, 1)) {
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

static uint64_t rt_win_reg_set_value_a(uint64_t hkey, const char *vname, uint32_t ty, const uint8_t *data, uint32_t cb) {
    pthread_mutex_lock(&g_reg_mu);
    char base[1024]; uint32_t sam = 0;
    if (!rt_reg_resolve_base(hkey, base, sizeof(base), &sam)) { pthread_mutex_unlock(&g_reg_mu); return 6; }
    if (!rt_reg_has_right(sam, 0x0002u)) { pthread_mutex_unlock(&g_reg_mu); return 5; }
    char entry[1280];
    rt_reg_make_value_key(base, vname, entry, sizeof(entry));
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
    bool ok = rt_reg_store_write(entry, ty, data, (size_t)cb);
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
    if ((ty == 1 || ty == 2) && rlen >= 2) {
        int n_u16 = (int)(rlen / 2);
        while (n_u16 > 0 && ((const uint16_t*)raw)[n_u16 - 1] == 0) n_u16--;
        size_t cap = (size_t)n_u16 * 4 + 2;
        char *utf8 = (char*)calloc(cap, 1);
        if (!utf8) { free(raw); return 8; }
        size_t ulen = 0;
        rt_utf16_to_utf8_n((const uint16_t*)raw, n_u16, utf8, cap, &ulen);
        size_t need = ulen + 1;
        free(raw);
        if (!buf) { if (cb_inout) *cb_inout = (uint32_t)need; free(utf8); return 0; }
        if (!cb_inout) { free(utf8); return 87; }
        if (*cb_inout < need) { *cb_inout = (uint32_t)need; free(utf8); return 234; }
        memcpy(buf, utf8, need);
        *cb_inout = (uint32_t)need;
        free(utf8);
        return 0;
    }
    if (ty == 7 && rlen >= 2) { /* REG_MULTI_SZ UTF-16LE -> ANSI/UTF-8 multi-string */
        size_t total_u16 = rlen / 2;
        const uint16_t *w = (const uint16_t*)raw;
        size_t cap = total_u16 * 4 + 4;
        char *out = (char*)calloc(cap, 1);
        if (!out) { free(raw); return 8; }
        size_t pos = 0, opos = 0;
        while (pos < total_u16) {
            size_t slen = 0;
            while (pos + slen < total_u16 && w[pos + slen] != 0) slen++;
            if (slen == 0) { out[opos++] = '\0'; break; }
            size_t ulen = 0;
            rt_utf16_to_utf8_n(w + pos, (int)slen, out + opos, cap - opos, &ulen);
            opos += ulen;
            out[opos++] = '\0';
            pos += slen + 1;
        }
        if (opos == 0 || (opos >= 1 && out[opos - 1] != '\0')) out[opos++] = '\0';
        free(raw);
        if (!buf) { if (cb_inout) *cb_inout = (uint32_t)opos; free(out); return 0; }
        if (!cb_inout) { free(out); return 87; }
        if (*cb_inout < opos) { *cb_inout = (uint32_t)opos; free(out); return 234; }
        memcpy(buf, out, opos);
        *cb_inout = (uint32_t)opos;
        free(out);
        return 0;
    }
    if (!buf) { if (cb_inout) *cb_inout = (uint32_t)rlen; free(raw); return 0; }
    if (!cb_inout) { free(raw); return 87; }
    if (*cb_inout < rlen) { *cb_inout = (uint32_t)rlen; free(raw); return 234; }
    if (rlen > 0) memcpy(buf, raw, rlen);
    *cb_inout = (uint32_t)rlen;
    free(raw);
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
"#;
