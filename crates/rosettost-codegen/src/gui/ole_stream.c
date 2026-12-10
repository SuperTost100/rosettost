/* ============================ ole32 streams and allocators, urlmon, UI Automation ============================ */

/* ---- CreateStreamOnHGlobal: an IStream over a global memory block ----
   The stream owns a heap block (HGLOBALs are heap pointers here) that grows on Write and
   SetSize; with fDeleteOnRelease the last Release frees it. */
typedef struct {
    uint64_t vtbl;
    uint32_t refs;
    uint8_t *mem;
    uint64_t size, pos;
    bool delete_on_release;
} RtHgStream;
static uint64_t g_hgstream_vtbl[14];
#define RT_STG_E_INVALIDFUNCTION 0x80030001u
#define RT_STG_E_MEDIUMFULL 0x80030070u

static bool rt_hgstream_reserve(RtHgStream *s, uint64_t n) {
    uint64_t have = s->mem ? rt_win_heap_size(s->mem) : 0;
    if (n <= have && s->mem) return true;
    uint64_t cap = have ? have : 256;
    while (cap < n) cap *= 2;
    uint8_t *m = s->mem ? (uint8_t *)(uintptr_t)rt_win_heap_realloc(8, s->mem, (size_t)cap) : (uint8_t *)(uintptr_t)rt_win_heap_alloc(8, (size_t)cap);
    if (!m) return false;
    s->mem = m;
    return true;
}
RT_GUI_API(rt_hgstream_qi) {
    RtHgStream *s = GP(0);
    const uint8_t *iid = GP(1);
    static const uint8_t seq4[8] = { 0xAD, 0xE5, 0x00, 0xAA, 0x00, 0x44, 0x77, 0x3D };
    /* IUnknown, IStream {0000000C-...}, ISequentialStream {0C733A30-2A1C-11CE-ADE5-00AA0044773D} */
    bool ok = rt_iid_ole(iid, 0) || rt_iid_ole(iid, 0x0000000Cu) || rt_guid_is(iid, 0x0C733A30u, 0x2A1C, 0x11CE, seq4);
    if (!GP(2)) { GRET(RT_E_POINTER_HR); return; }
    rt_com_out(GP(2), ok ? (uint64_t)(uintptr_t)s : 0);
    if (ok) s->refs++;
    GRET(ok ? RT_S_OK_HR : RT_E_NOINTERFACE_HR);
}
RT_GUI_API(rt_hgstream_add_ref) { RtHgStream *s = GP(0); GRET(++s->refs); }
RT_GUI_API(rt_hgstream_release) {
    RtHgStream *s = GP(0);
    uint32_t r = --s->refs;
    if (!r) { if (s->delete_on_release && s->mem) rt_win_heap_free(s->mem); free(s); }
    GRET(r);
}
/* Read(pv, cb, pcbRead): S_FALSE when fewer bytes than asked were left */
RT_GUI_API(rt_hgstream_read) {
    RtHgStream *s = GP(0);
    uint32_t cb = GU(2);
    if (!GP(1) && cb) { GRET(0x80030009u); return; } /* STG_E_INVALIDPOINTER */
    uint64_t n = s->pos >= s->size ? 0 : RT_MIN((uint64_t)cb, s->size - s->pos);
    if (n) memcpy(GP(1), s->mem + s->pos, (size_t)n);
    s->pos += n;
    if (GP(3)) { uint32_t n32 = (uint32_t)n; memcpy(GP(3), &n32, 4); }
    GRET(n == cb ? RT_S_OK_HR : RT_S_FALSE_HR);
}
/* Write(pv, cb, pcbWritten) */
RT_GUI_API(rt_hgstream_write) {
    RtHgStream *s = GP(0);
    uint32_t cb = GU(2);
    if (!GP(1) && cb) { GRET(RT_E_POINTER_HR); return; }
    if (!cb) { if (GP(3)) memset(GP(3), 0, 4); GRET(RT_S_OK_HR); return; } /* nothing written: size and position stay */
    /* the same limit as SetSize, which also keeps the capacity doubling from wrapping */
    if (s->pos > 0x7FFFFFFFu - cb || !rt_hgstream_reserve(s, s->pos + cb)) { GRET(RT_STG_E_MEDIUMFULL); return; }
    memcpy(s->mem + s->pos, GP(1), cb);
    s->pos += cb;
    if (s->pos > s->size) s->size = s->pos;
    if (GP(3)) memcpy(GP(3), &cb, 4);
    GRET(RT_S_OK_HR);
}
/* Seek(LARGE_INTEGER move, DWORD origin, ULARGE_INTEGER *newpos) */
RT_GUI_API(rt_hgstream_seek) {
    RtHgStream *s = GP(0);
    int64_t mv = (int64_t)GA(1);
    uint32_t origin = GU(2);
    int64_t base = origin == 0 ? 0 : origin == 1 ? (int64_t)s->pos : origin == 2 ? (int64_t)s->size : -1;
    if (base < 0) { GRET(0x80030001u); return; } /* STG_E_INVALIDFUNCTION */
    if (base + mv < 0) { GRET(0x80030019u); return; } /* STG_E_SEEKERROR */
    s->pos = (uint64_t)(base + mv);
    if (GP(3)) memcpy(GP(3), &s->pos, 8);
    GRET(RT_S_OK_HR);
}
RT_GUI_API(rt_hgstream_set_size) {
    RtHgStream *s = GP(0);
    uint64_t n = GA(1);
    if (n > 0x7FFFFFFFu || !rt_hgstream_reserve(s, n)) { GRET(RT_STG_E_MEDIUMFULL); return; }
    if (n > s->size) memset(s->mem + s->size, 0, (size_t)(n - s->size));
    s->size = n;
    GRET(RT_S_OK_HR);
}
/* CopyTo(IStream *dst, ULARGE_INTEGER cb, ULARGE_INTEGER *read, ULARGE_INTEGER *written) */
RT_GUI_API(rt_hgstream_copy_to) {
    RtHgStream *s = GP(0);
    if (!GA(1)) { GRET(RT_E_POINTER_HR); return; }
    uint64_t n = s->pos >= s->size ? 0 : RT_MIN(GA(2), s->size - s->pos);
    uint32_t wrote = 0;
    uint32_t hr = n ? (uint32_t)rt_com_vcall(GA(1), 4, 3, (uint64_t)(uintptr_t)(s->mem + s->pos), (uint32_t)n, (uint64_t)(uintptr_t)&wrote, 0) : 0;
    s->pos += n;
    uint64_t w64 = wrote;
    if (GP(3)) memcpy(GP(3), &n, 8);
    if (GP(4)) memcpy(GP(4), &w64, 8);
    GRET(hr);
}
RT_GUI_API(rt_hgstream_commit) { GRET(RT_S_OK_HR); }   /* nothing is buffered apart from the memory */
RT_GUI_API(rt_hgstream_revert) { GRET(RT_S_OK_HR); }   /* HGLOBAL streams aren't transacted */
RT_GUI_API(rt_hgstream_lock_region) { GRET(RT_STG_E_INVALIDFUNCTION); }
/* Stat(STATSTG *, flags): type STGTY_STREAM and the size; the name is NULL */
RT_GUI_API(rt_hgstream_stat) {
    RtHgStream *s = GP(0);
    uint8_t *st = GP(1);
    if (!st) { GRET(RT_E_POINTER_HR); return; }
    memset(st, 0, 80);
    uint32_t type = 2;
    memcpy(st + 8, &type, 4); memcpy(st + 16, &s->size, 8);
    GRET(RT_S_OK_HR);
}
static uint64_t rt_hgstream_new(uint8_t *mem, uint64_t size, bool del);
/* Clone(IStream **): a second seek pointer over the same memory.
   shortcut: the clone copies the memory instead of sharing it, so writes through one aren't
   seen by the other; share the block when an app writes through a clone. */
RT_GUI_API(rt_hgstream_clone) {
    RtHgStream *s = GP(0);
    if (!GP(1)) { GRET(RT_E_POINTER_HR); return; }
    uint8_t *m = (uint8_t *)(uintptr_t)rt_win_heap_alloc(8, (size_t)RT_MAX(s->size, (uint64_t)1));
    if (!m) { GRET(RT_E_OUTOFMEMORY_HR); return; }
    if (s->size) memcpy(m, s->mem, (size_t)s->size);
    uint64_t c2 = rt_hgstream_new(m, s->size, true);
    ((RtHgStream *)(uintptr_t)c2)->pos = s->pos;
    rt_com_out(GP(1), c2);
    GRET(RT_S_OK_HR);
}
static void rt_hgstream_init(void) {
    RtGuiNativeFn fns[14] = { rt_hgstream_qi, rt_hgstream_add_ref, rt_hgstream_release, rt_hgstream_read, rt_hgstream_write,
                              rt_hgstream_seek, rt_hgstream_set_size, rt_hgstream_copy_to, rt_hgstream_commit, rt_hgstream_revert,
                              rt_hgstream_lock_region, rt_hgstream_lock_region, rt_hgstream_stat, rt_hgstream_clone };
    rt_com_vtbl(g_hgstream_vtbl, fns, 14);
}
static uint64_t rt_hgstream_new(uint8_t *mem, uint64_t size, bool del) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, rt_hgstream_init);
    RtHgStream *s = (RtHgStream *)rt_gui_xalloc(sizeof(RtHgStream));
    s->vtbl = (uint64_t)(uintptr_t)g_hgstream_vtbl;
    s->refs = 1; s->mem = mem; s->size = size; s->delete_on_release = del;
    return (uint64_t)(uintptr_t)s;
}
/* CreateStreamOnHGlobal(HGLOBAL h, BOOL fDeleteOnRelease, IStream **) */
RT_GUI_API(rt_api_create_stream_on_hglobal) {
    if (!GP(2)) { GRET(RT_E_INVALIDARG_HR); return; }
    uint8_t *mem = (uint8_t *)GP(0);
    uint64_t size = 0;
    if (mem) {
        size = rt_win_heap_size(mem);
        if (size == ~0ULL) { rt_com_out(GP(2), 0); GRET(RT_E_INVALIDARG_HR); return; }
    }
    rt_com_out(GP(2), rt_hgstream_new(mem, size, GU(1) != 0));
    GRET(RT_S_OK_HR);
}

/* CoGetMalloc(MEMCTX_TASK, IMalloc **): the allocator SHGetMalloc hands out */
RT_GUI_API(rt_api_co_get_malloc) {
    if (GU(0) != 1) { GRET(RT_E_INVALIDARG_HR); return; }
    CpuState t = *c;
    t.rcx = c->rdx;
    rt_api_sh_get_malloc(&t);
    GRET(t.rax);
}
/* CoSetProxyBlanket(proxy, ...): it asks the proxy for IClientSecurity; the glue's COM objects
   are all in-process, so none is a proxy. */
RT_GUI_API(rt_api_co_set_proxy_blanket) { GRET(GA(0) ? RT_E_NOINTERFACE_HR : RT_E_INVALIDARG_HR); }
/* CoInternetGetSession(mode, IInternetSession **, reserved): urlmon's protocol handlers serve
   the web browser control, which no lowering provides. */
RT_GUI_API(rt_api_co_internet_get_session) {
    if (GP(1)) rt_com_out(GP(1), 0);
    GRET(RT_E_NOTIMPL_HR);
}

/* ---- UI Automation ----
   There are no UI Automation clients on the Mac: Windows' screen readers talk to apps through
   it, and VoiceOver doesn't. So WM_GETOBJECT never asks for a provider, raising an event has no
   listener to reach (which Windows reports as S_OK), and UiaHostProviderFromHwnd has no
   automation core to wrap the window in.
   shortcut: no accessibility bridge; map providers to NSAccessibility when an app should be
   usable with VoiceOver. */
RT_GUI_API(rt_api_uia_return_raw_element_provider) { GRET(0); }
RT_GUI_API(rt_api_uia_raise_automation_event) { GRET(GA(0) ? RT_S_OK_HR : RT_E_INVALIDARG_HR); }
RT_GUI_API(rt_api_uia_raise_structure_changed_event) { GRET(GA(0) ? RT_S_OK_HR : RT_E_INVALIDARG_HR); }
RT_GUI_API(rt_api_uia_host_provider_from_hwnd) {
    if (GP(1)) rt_com_out(GP(1), 0);
    GRET(!GA(0) || !GP(1) ? RT_E_INVALIDARG_HR : RT_E_NOTIMPL_HR);
}
/* UiaGetReservedNotSupportedValue(IUnknown **): a fixed object whose identity marks "not
   supported" property values */
RT_GUI_API(rt_uia_reserved_qi) {
    bool ok = rt_iid_ole((const uint8_t *)GP(1), 0);
    if (!GP(2)) { GRET(RT_E_POINTER_HR); return; }
    rt_com_out(GP(2), ok ? GA(0) : 0);
    GRET(ok ? RT_S_OK_HR : RT_E_NOINTERFACE_HR);
}
RT_GUI_API(rt_uia_reserved_ref) { GRET(1); }
static uint64_t g_uia_reserved_vtbl[3], g_uia_reserved_obj;
static void rt_uia_reserved_init(void) {
    RtGuiNativeFn fns[3] = { rt_uia_reserved_qi, rt_uia_reserved_ref, rt_uia_reserved_ref };
    rt_com_vtbl(g_uia_reserved_vtbl, fns, 3);
    g_uia_reserved_obj = (uint64_t)(uintptr_t)g_uia_reserved_vtbl;
}
RT_GUI_API(rt_api_uia_get_reserved_not_supported_value) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    if (!GP(0)) { GRET(RT_E_INVALIDARG_HR); return; }
    pthread_once(&once, rt_uia_reserved_init);
    rt_com_out(GP(0), (uint64_t)(uintptr_t)&g_uia_reserved_obj);
    GRET(RT_S_OK_HR);
}
