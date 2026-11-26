pub const GLUE_REGISTRY_C: &str = r#"
#define RT_HANDLE_REG_OFFSET 0x400000ULL
#define RT_MAX_REG_KEYS 256

typedef struct {
    bool in_use;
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

static bool rt_reg_resolve_base(uint64_t hkey, char *out, size_t cap) {
    const char *root = rt_reg_root_name(hkey);
    if (root) {
        int n = snprintf(out, cap, "%s", root);
        return n > 0 && (size_t)n < cap;
    }
    if (hkey >= RT_HANDLE_REG_OFFSET && hkey < RT_HANDLE_REG_OFFSET + RT_MAX_REG_KEYS) {
        size_t idx = (size_t)(hkey - RT_HANDLE_REG_OFFSET);
        if (g_reg_keys[idx].in_use) {
            int n = snprintf(out, cap, "%s", g_reg_keys[idx].full_path);
            return n > 0 && (size_t)n < cap;
        }
    }
    return false;
}

static bool rt_reg_join_subkey(uint64_t hkey, const char *subkey, char *out, size_t cap) {
    char base[1024];
    if (!rt_reg_resolve_base(hkey, base, sizeof(base))) return false;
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

static void rt_reg_make_entry_key(const char *key_path, const char *val_name, char *out, size_t cap) {
    char vnorm[256];
    const char *src = (val_name && *val_name) ? val_name : "(default)";
    size_t i = 0;
    for (; src[i] && i + 1 < sizeof(vnorm); i++) {
        vnorm[i] = (char)tolower((unsigned char)src[i]);
    }
    vnorm[i] = '\0';
    snprintf(out, cap, "%s::%s", key_path, vnorm);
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
    CFPreferencesAppSynchronize(app_id);
    CFRelease(cf_data);
    CFRelease(cf_key);
    CFRelease(app_id);
    return true;
}

static bool rt_reg_store_delete(const char *entry_key) {
    CFStringRef app_id = rt_reg_app_id();
    CFStringRef cf_key = CFStringCreateWithCString(kCFAllocatorDefault, entry_key, kCFStringEncodingUTF8);
    if (!app_id || !cf_key) {
        if (app_id) CFRelease(app_id);
        if (cf_key) CFRelease(cf_key);
        return false;
    }
    CFPreferencesSetAppValue(cf_key, NULL, app_id);
    CFPreferencesAppSynchronize(app_id);
    CFRelease(cf_key);
    CFRelease(app_id);
    return true;
}
#else
static bool rt_reg_file_path(const char *entry_key, char *out, size_t cap) {
    const char *dir = getenv("ROSETTOST_REG_DIR");
    char base[1024];
    if (dir && *dir) {
        snprintf(base, sizeof(base), "%s", dir);
    } else {
        const char *home = getenv("HOME");
        if (!home) home = "/tmp";
        snprintf(base, sizeof(base), "%s/.config/rosettost/%s/registry", home, g_app_name ? g_app_name : "app");
    }
    /* Create directory hierarchy. */
    for (char *p = base + 1; *p; p++) {
        if (*p == '/') { *p = '\0'; mkdir(base, 0700); *p = '/'; }
    }
    mkdir(base, 0700);
    /* Hex-encode entry_key into a safe filename. */
    size_t klen = strlen(entry_key);
    if (klen > 200) klen = 200;
    char hex[401];
    static const char hx[] = "0123456789abcdef";
    for (size_t i = 0; i < klen; i++) {
        uint8_t b = (uint8_t)entry_key[i];
        hex[i * 2] = hx[b >> 4];
        hex[i * 2 + 1] = hx[b & 0xF];
    }
    hex[klen * 2] = '\0';
    int n = snprintf(out, cap, "%s/%s.reg", base, hex);
    return n > 0 && (size_t)n < cap;
}

static bool rt_reg_store_read(const char *entry_key, uint32_t *type_out, uint8_t **data_out, size_t *len_out) {
    char path[2048];
    if (!rt_reg_file_path(entry_key, path, sizeof(path))) return false;
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    uint32_t ty = 0;
    if (fread(&ty, 4, 1, fp) != 1) { fclose(fp); return false; }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    if (sz < 4) { fclose(fp); return false; }
    size_t payload_len = (size_t)(sz - 4);
    fseek(fp, 4, SEEK_SET);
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
    char path[2048];
    if (!rt_reg_file_path(entry_key, path, sizeof(path))) return false;
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    bool ok = (fwrite(&reg_type, 4, 1, fp) == 1) && (len == 0 || fwrite(data, 1, len, fp) == len);
    fclose(fp);
    return ok;
}

static bool rt_reg_store_delete(const char *entry_key) {
    char path[2048];
    if (!rt_reg_file_path(entry_key, path, sizeof(path))) return false;
    return unlink(path) == 0;
}
#endif

static uint64_t rt_reg_alloc_handle_locked(const char *full_path) {
    for (size_t i = 0; i < RT_MAX_REG_KEYS; i++) {
        if (!g_reg_keys[i].in_use) {
            g_reg_keys[i].in_use = true;
            snprintf(g_reg_keys[i].full_path, sizeof(g_reg_keys[i].full_path), "%s", full_path);
            return RT_HANDLE_REG_OFFSET + i;
        }
    }
    return 0;
}

static uint64_t rt_win_reg_create_key_a(uint64_t hkey, const char *subkey, uint64_t *phk, uint32_t *disp) {
    if (!phk) return 87; /* ERROR_INVALID_PARAMETER */
    pthread_mutex_lock(&g_reg_mu);
    char full[1024];
    if (!rt_reg_join_subkey(hkey, subkey, full, sizeof(full))) { pthread_mutex_unlock(&g_reg_mu); return 6; }
    char marker[1200];
    rt_reg_make_entry_key(full, ".__key__", marker, sizeof(marker));
    bool existed = rt_reg_store_read(marker, NULL, NULL, NULL);
    if (!existed) {
        uint8_t one = 1;
        rt_reg_store_write(marker, 0, &one, 1);
    }
    uint64_t h = rt_reg_alloc_handle_locked(full);
    pthread_mutex_unlock(&g_reg_mu);
    if (!h) return 8;
    *phk = h;
    if (disp) *disp = existed ? 2u : 1u; /* REG_OPENED_EXISTING_KEY : REG_CREATED_NEW_KEY */
    return 0;
}

static uint64_t rt_win_reg_create_key_w(uint64_t hkey, const uint16_t *wsub, uint64_t *phk, uint32_t *disp) {
    char sub[1024] = "";
    if (wsub && !rt_utf16_to_utf8(wsub, sub, sizeof(sub))) return 206;
    return rt_win_reg_create_key_a(hkey, sub, phk, disp);
}

static uint64_t rt_win_reg_open_key_a(uint64_t hkey, const char *subkey, uint64_t *phk) {
    if (!phk) return 87;
    pthread_mutex_lock(&g_reg_mu);
    char full[1024];
    if (!rt_reg_join_subkey(hkey, subkey, full, sizeof(full))) { pthread_mutex_unlock(&g_reg_mu); return 6; }
    if (subkey && *subkey) {
        char marker[1200];
        rt_reg_make_entry_key(full, ".__key__", marker, sizeof(marker));
        if (!rt_reg_store_read(marker, NULL, NULL, NULL)) {
            pthread_mutex_unlock(&g_reg_mu);
            return 2; /* ERROR_FILE_NOT_FOUND */
        }
    }
    uint64_t h = rt_reg_alloc_handle_locked(full);
    pthread_mutex_unlock(&g_reg_mu);
    if (!h) return 8;
    *phk = h;
    return 0;
}

static uint64_t rt_win_reg_open_key_w(uint64_t hkey, const uint16_t *wsub, uint64_t *phk) {
    char sub[1024] = "";
    if (wsub && !rt_utf16_to_utf8(wsub, sub, sizeof(sub))) return 206;
    return rt_win_reg_open_key_a(hkey, sub, phk);
}

static uint64_t rt_win_reg_set_value_a(uint64_t hkey, const char *vname, uint32_t ty, const uint8_t *data, uint32_t cb) {
    pthread_mutex_lock(&g_reg_mu);
    char base[1024];
    if (!rt_reg_resolve_base(hkey, base, sizeof(base))) { pthread_mutex_unlock(&g_reg_mu); return 6; }
    char entry[1280];
    rt_reg_make_entry_key(base, vname, entry, sizeof(entry));
    bool ok = false;
    if ((ty == 1 || ty == 2) && data && cb > 0) {
        /* Store string values canonically as UTF-16LE so A and W callers interoperate cleanly. */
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
    char base[1024];
    if (!rt_reg_resolve_base(hkey, base, sizeof(base))) { pthread_mutex_unlock(&g_reg_mu); return 6; }
    char entry[1280];
    rt_reg_make_entry_key(base, vname, entry, sizeof(entry));
    bool ok = rt_reg_store_write(entry, ty, data, (size_t)cb);
    pthread_mutex_unlock(&g_reg_mu);
    return ok ? 0ULL : 5ULL;
}

static uint64_t rt_win_reg_query_value_w(uint64_t hkey, const uint16_t *wvname, uint32_t *ty_out, uint8_t *buf, uint32_t *cb_inout) {
    char vname[256] = "";
    if (wvname && !rt_utf16_to_utf8(wvname, vname, sizeof(vname))) return 206;
    pthread_mutex_lock(&g_reg_mu);
    char base[1024];
    if (!rt_reg_resolve_base(hkey, base, sizeof(base))) { pthread_mutex_unlock(&g_reg_mu); return 6; }
    char entry[1280];
    rt_reg_make_entry_key(base, vname, entry, sizeof(entry));
    uint32_t ty = 0;
    uint8_t *raw = NULL;
    size_t rlen = 0;
    bool found = rt_reg_store_read(entry, &ty, &raw, &rlen);
    pthread_mutex_unlock(&g_reg_mu);
    if (!found) return 2; /* ERROR_FILE_NOT_FOUND */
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
        return 234; /* ERROR_MORE_DATA */
    }
    if (rlen > 0) memcpy(buf, raw, rlen);
    *cb_inout = (uint32_t)rlen;
    free(raw);
    return 0;
}

static uint64_t rt_win_reg_query_value_a(uint64_t hkey, const char *vname, uint32_t *ty_out, uint8_t *buf, uint32_t *cb_inout) {
    pthread_mutex_lock(&g_reg_mu);
    char base[1024];
    if (!rt_reg_resolve_base(hkey, base, sizeof(base))) { pthread_mutex_unlock(&g_reg_mu); return 6; }
    char entry[1280];
    rt_reg_make_entry_key(base, vname, entry, sizeof(entry));
    uint32_t ty = 0;
    uint8_t *raw = NULL;
    size_t rlen = 0;
    bool found = rt_reg_store_read(entry, &ty, &raw, &rlen);
    pthread_mutex_unlock(&g_reg_mu);
    if (!found) return 2;
    if (ty_out) *ty_out = ty;
    if ((ty == 1 || ty == 2) && rlen >= 2) {
        /* Convert stored UTF-16LE string back to UTF-8/ANSI. */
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
    char base[1024];
    if (!rt_reg_resolve_base(hkey, base, sizeof(base))) { pthread_mutex_unlock(&g_reg_mu); return 6; }
    char entry[1280];
    rt_reg_make_entry_key(base, vname, entry, sizeof(entry));
    bool existed = rt_reg_store_read(entry, NULL, NULL, NULL);
    if (existed) rt_reg_store_delete(entry);
    pthread_mutex_unlock(&g_reg_mu);
    return existed ? 0ULL : 2ULL;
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
    char marker[1200];
    rt_reg_make_entry_key(full, ".__key__", marker, sizeof(marker));
    bool existed = rt_reg_store_read(marker, NULL, NULL, NULL);
    if (existed) rt_reg_store_delete(marker);
    pthread_mutex_unlock(&g_reg_mu);
    return existed ? 0ULL : 2ULL;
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
