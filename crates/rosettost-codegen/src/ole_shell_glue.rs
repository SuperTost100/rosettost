//! oleaut32 BSTRs and VARIANTs, the ole32 COM basics (apartment counts, CoCreateInstance with no
//! registered classes, the task allocator), LoadLibraryEx, ShellExecute through the host's
//! `open` command, and the user32 CharUpper/CharLower string helpers.

/// BSTR, VARIANT and COM glue. Emitted with the system information glue, which brings the heap
/// and the guest callback helper (`rt_guest_call4`) that Release and AddRef go through.
pub const GLUE_OLE_C: &str = r#"
/* --- oleaut32 / ole32 --- */
/* Every helper takes host addresses (the x86 adapters translate guest pointers), and the macros
   below are the only place that knows the guest pointer size: x86 guests store 4-byte guest
   addresses inside VARIANTs and BSTR slots. A BSTR points at UTF-16 text with its byte length in
   the 4 bytes before it and a 2-byte NUL after it. The block starts one pointer before the text,
   so the text keeps the block's 8-byte alignment on 64-bit Windows. */
#ifdef RT_ARCH_X86
#define RT_OLE_PTRSZ 4u
#define RT_OLE_HOST(va, n) ((void*)(uintptr_t)(va))
#define RT_OLE_RDP(va) ((uint64_t)(uintptr_t)rt_x86_host(rd32(va)))
#define RT_OLE_WRP(va, v) wr32((va), rt_x86_ptr_out(v))
#define RT_OLE_RD16(va) rd16(va)
#define RT_OLE_WR16(va, v) wr16((va), (v))
#define RT_OLE_RD32(va) rd32(va)
#define RT_OLE_ALLOC(n) rt_win_heap_alloc(0, (n))
#define RT_OLE_REALLOC(va, n) rt_win_heap_realloc(0, (void*)(uintptr_t)(va), (n))
#define RT_OLE_FREE(va) rt_win_heap_free((void*)(uintptr_t)(va))
#else
#define RT_OLE_PTRSZ 8u
#define RT_OLE_HOST(va, n) ((void*)(uintptr_t)(va))
#define RT_OLE_RDP(va) rd64(va)
#define RT_OLE_WRP(va, v) wr64((va), (v))
#define RT_OLE_RD16(va) rd16(va)
#define RT_OLE_WR16(va, v) wr16((va), (v))
#define RT_OLE_RD32(va) rd32(va)
#define RT_OLE_ALLOC(n) rt_win_heap_alloc(0, (n))
#define RT_OLE_REALLOC(va, n) rt_win_heap_realloc(0, (void*)(uintptr_t)(va), (n))
#define RT_OLE_FREE(va) rt_win_heap_free((void*)(uintptr_t)(va))
#endif
/* VARIANT: vt at 0, three reserved WORDs, then a union of 8 bytes or two pointers (BRECORD), so
   16 bytes on 32-bit Windows and 24 on 64-bit. */
#define RT_VARIANT_SIZE (8u + 2u * RT_OLE_PTRSZ)
#define RT_BSTR_HDR RT_OLE_PTRSZ

#define RT_S_OK 0u
#define RT_S_FALSE 1u
#define RT_OLE_E_POINTER 0x80004003u
#define RT_OLE_E_INVALIDARG 0x80070057u
#define RT_OLE_E_OUTOFMEMORY 0x8007000Eu
#define RT_DISP_E_BADVARTYPE 0x80020008u
#define RT_RPC_E_CHANGED_MODE 0x80010106u
#define RT_CO_E_NOTINITIALIZED 0x800401F0u
#define RT_REGDB_E_CLASSNOTREG 0x80040154u

#define RT_VT_EMPTY 0u
#define RT_VT_NULL 1u
#define RT_VT_BSTR 8u
#define RT_VT_DISPATCH 9u
#define RT_VT_UNKNOWN 13u
#define RT_VT_VOID 24u
#define RT_VT_RECORD 36u
#define RT_VT_CLSID 72u
#define RT_VT_VECTOR 0x1000u
#define RT_VT_ARRAY 0x2000u
#define RT_VT_BYREF 0x4000u
#define RT_VT_RESERVED 0x8000u

/* UTF-16 code units before the NUL. */
static uint32_t rt_ole_wlen(uint64_t s) {
    uint32_t n = 0;
    while (RT_OLE_RD16(s + 2u * (uint64_t)n)) n++;
    return n;
}

/* A new BSTR of nbytes bytes copied from src (left zeroed when src is 0), or 0. */
static uint64_t rt_bstr_alloc(uint64_t src, uint64_t nbytes) {
    if (nbytes > 0xFFFFFFFFu - 64u) return 0;
    uint64_t blk = RT_OLE_ALLOC((size_t)(RT_BSTR_HDR + nbytes + 2u));
    if (!blk) return 0;
    uint8_t *p = (uint8_t*)RT_OLE_HOST(blk, RT_BSTR_HDR + nbytes + 2u);
    uint32_t n32 = (uint32_t)nbytes;
    memset(p, 0, RT_BSTR_HDR);
    memcpy(p + RT_BSTR_HDR - 4u, &n32, 4);
    if (src && nbytes) memmove(p + RT_BSTR_HDR, RT_OLE_HOST(src, nbytes), (size_t)nbytes);
    else memset(p + RT_BSTR_HDR, 0, (size_t)nbytes);
    p[RT_BSTR_HDR + nbytes] = 0;
    p[RT_BSTR_HDR + nbytes + 1u] = 0;
    return blk + RT_BSTR_HDR;
}

static uint32_t rt_bstr_byte_len(uint64_t b) { return b ? RT_OLE_RD32(b - 4u) : 0u; }

static void rt_bstr_free(uint64_t b) { if (b) RT_OLE_FREE(b - RT_BSTR_HDR); }

/* SysReAllocString(Len): the new string is built before the old one is freed, because the
   source may point into the old string. */
static uint32_t rt_bstr_realloc(uint64_t pbstr, uint64_t src, uint64_t nbytes) {
    if (!pbstr) return 0;
    uint64_t nb = rt_bstr_alloc(src, nbytes);
    if (!nb) return 0;
    rt_bstr_free(RT_OLE_RDP(pbstr));
    RT_OLE_WRP(pbstr, nb);
    return 1;
}

/* Calls IUnknown method `slot` (1 = AddRef, 2 = Release) of a guest object. */
static uint32_t rt_com_call(CpuState *c, uint64_t obj, uint32_t slot) {
    uint64_t fn = RT_OLE_RDP(RT_OLE_RDP(obj) + (uint64_t)slot * RT_OLE_PTRSZ);
    return (uint32_t)rt_guest_call4(c, fn, obj, 0, 0, 0);
}

/* The types a VARIANT may hold, as oleaut32 checks them. */
static uint32_t rt_variant_check_type(uint16_t vt) {
    uint32_t extra = vt & 0xF000u, base = vt & 0x0FFFu;
    if (extra & (RT_VT_VECTOR | RT_VT_RESERVED)) return RT_DISP_E_BADVARTYPE;
    if (!(base < RT_VT_VOID || base == RT_VT_RECORD || base == RT_VT_CLSID)) return RT_DISP_E_BADVARTYPE;
    if ((extra & (RT_VT_BYREF | RT_VT_ARRAY)) && base <= RT_VT_NULL) return RT_DISP_E_BADVARTYPE;
    if (base == 15u) return RT_DISP_E_BADVARTYPE;
    return RT_S_OK;
}

/* shortcut: there is no SAFEARRAY or IRecordInfo support, so a VARIANT holding a non-NULL array
   or record is refused with DISP_E_BADVARTYPE and left unchanged; free and copy them here once
   SafeArray* is lowered. */
static bool rt_variant_unsupported(uint64_t v, uint16_t vt) {
    if (vt & RT_VT_BYREF) return false;
    if (vt & RT_VT_ARRAY) return RT_OLE_RDP(v + 8u) != 0;
    if (vt == RT_VT_RECORD) return RT_OLE_RDP(v + 8u + RT_OLE_PTRSZ) != 0;
    return false;
}

static uint32_t rt_variant_clear(CpuState *c, uint64_t v) {
    if (!v) return RT_OLE_E_INVALIDARG;
    uint16_t vt = RT_OLE_RD16(v);
    uint32_t hr = rt_variant_check_type(vt);
    if (hr) return hr;
    if (rt_variant_unsupported(v, vt)) return RT_DISP_E_BADVARTYPE;
    /* A VT_BYREF value belongs to someone else: only the type is reset. */
    /* Only BSTR and object payloads are pointers; reading a scalar as one would trap on x86. */
    if (vt == RT_VT_BSTR) rt_bstr_free(RT_OLE_RDP(v + 8u));
    else if (vt == RT_VT_DISPATCH || vt == RT_VT_UNKNOWN) {
        uint64_t val = RT_OLE_RDP(v + 8u);
        if (val) rt_com_call(c, val, 2);
    }
    RT_OLE_WR16(v, RT_VT_EMPTY);
    return RT_S_OK;
}

/* PropVariantClear(pvar): frees what the PROPVARIANT owns, then zeroes it. Beyond VARIANT's types
   it holds CoTaskMemAlloc'd strings, CLSIDs, blobs and clipboard data, stream and storage
   objects, and counted vectors (VT_VECTOR) of them. A NULL pointer is fine, and an array or a type
   PROPVARIANT doesn't have is refused with DISP_E_BADVARTYPE and left as it is. */
static void rt_propvariant_free_elem(CpuState *c, uint16_t t, uint64_t at) {
    if (t == RT_VT_BSTR) rt_bstr_free(RT_OLE_RDP(at));
    else if (t == 30 || t == 31 || t == 72) { uint64_t p = RT_OLE_RDP(at); if (p) RT_OLE_FREE(p); } /* VT_LPSTR, VT_LPWSTR, VT_CLSID */
    else if (t == RT_VT_UNKNOWN || t == RT_VT_DISPATCH) { uint64_t p = RT_OLE_RDP(at); if (p) rt_com_call(c, p, 2); }
}
static uint32_t rt_propvariant_clear(CpuState *c, uint64_t v) {
    if (!v) return RT_S_OK;
    uint16_t vt = RT_OLE_RD16(v);
    uint64_t val = v + 8u;
    const size_t size = RT_OLE_PTRSZ == 8 ? 24u : 16u;
    uint16_t base = vt & 0x0FFFu;
    bool known = base <= 31u || (base >= 64u && base <= 72u);
    if (!known || (vt & 0x8000u) || ((vt & RT_VT_BYREF) && (vt & 0x1000u))) return RT_DISP_E_BADVARTYPE;
    if (vt & RT_VT_BYREF) { memset((void*)(uintptr_t)v, 0, size); return RT_S_OK; }
    if (vt & RT_VT_ARRAY) return RT_DISP_E_BADVARTYPE;
    if (vt & 0x1000u) { /* VT_VECTOR: { ULONG cElems; T *pElems } */
        uint32_t n = RT_OLE_RD32(val);
        uint64_t elems = RT_OLE_RDP(val + RT_OLE_PTRSZ);
        size_t es = (base == RT_VT_BSTR || base == 30 || base == 31 || base == RT_VT_UNKNOWN || base == RT_VT_DISPATCH) ? RT_OLE_PTRSZ : 0;
        for (uint32_t i = 0; es && elems && i < n; i++) rt_propvariant_free_elem(c, base, elems + (uint64_t)i * es);
        /* VT_VARIANT: each element is a PROPVARIANT of its own; VT_CF: CLIPDATA { ULONG cbSize;
           LONG ulClipFmt; BYTE *pClipData } held by value. */
        for (uint32_t i = 0; base == 12 && elems && i < n; i++) rt_propvariant_clear(c, elems + (uint64_t)i * size);
        for (uint32_t i = 0; base == 71 && elems && i < n; i++) {
            uint64_t p = RT_OLE_RDP(elems + (uint64_t)i * (8u + RT_OLE_PTRSZ) + 8u);
            if (p) RT_OLE_FREE(p);
        }
        if (elems) RT_OLE_FREE(elems);
    } else switch (base) {
    case 0: case 1: case 2: case 3: case 4: case 5: case 6: case 7: case 10: case 11: case 14:
    case 16: case 17: case 18: case 19: case 20: case 21: case 22: case 23: case 64: /* scalars, FILETIME */
        break;
    case RT_VT_BSTR: case 30: case 31: case 72: case RT_VT_UNKNOWN: case RT_VT_DISPATCH:
        rt_propvariant_free_elem(c, base, val);
        break;
    case 66: case 67: case 68: case 69: { /* VT_STREAM, VT_STORAGE, VT_STREAMED_OBJECT, VT_STORED_OBJECT */
        uint64_t p = RT_OLE_RDP(val);
        if (p) rt_com_call(c, p, 2);
        break;
    }
    case 65: case 70: { /* VT_BLOB, VT_BLOB_OBJECT: { ULONG cbSize; BYTE *pBlobData } */
        uint64_t p = RT_OLE_RDP(val + RT_OLE_PTRSZ);
        if (p) RT_OLE_FREE(p);
        break;
    }
    case 71: { /* VT_CF: CLIPDATA * { ULONG cbSize; LONG ulClipFmt; BYTE *pClipData } */
        uint64_t cd = RT_OLE_RDP(val);
        if (cd) { uint64_t p = RT_OLE_RDP(cd + 8u); if (p) RT_OLE_FREE(p); RT_OLE_FREE(cd); }
        break;
    }
    default: return RT_DISP_E_BADVARTYPE;
    }
    memset((void*)(uintptr_t)v, 0, size);
    return RT_S_OK;
}

/* Clears dst, copies src into it, then gives dst its own BSTR or its own object reference. */
static uint32_t rt_variant_copy(CpuState *c, uint64_t dst, uint64_t src) {
    if (!dst || !src) return RT_OLE_E_INVALIDARG;
    uint16_t vt = RT_OLE_RD16(src);
    uint32_t hr = rt_variant_check_type(vt);
    if (hr) return hr;
    if (dst == src) return RT_S_OK;
    if (rt_variant_unsupported(src, vt)) return RT_DISP_E_BADVARTYPE;
    hr = rt_variant_clear(c, dst);
    if (hr) return hr;
    memmove(RT_OLE_HOST(dst, RT_VARIANT_SIZE), RT_OLE_HOST(src, RT_VARIANT_SIZE), RT_VARIANT_SIZE);
    if (vt != RT_VT_BSTR && vt != RT_VT_DISPATCH && vt != RT_VT_UNKNOWN) return RT_S_OK;
    uint64_t val = RT_OLE_RDP(src + 8u);
    if (vt == RT_VT_BSTR && val) {
        uint64_t b = rt_bstr_alloc(val, rt_bstr_byte_len(val));
        RT_OLE_WRP(dst + 8u, b);
        if (!b) return RT_OLE_E_OUTOFMEMORY;
    } else if ((vt == RT_VT_DISPATCH || vt == RT_VT_UNKNOWN) && val) {
        rt_com_call(c, val, 1);
    }
    return RT_S_OK;
}

/* SAFEARRAY: cDims (2), fFeatures (2), cbElements (4), cLocks (4), pvData (a pointer, aligned),
   then one SAFEARRAYBOUND (cElements, lLbound) per dimension, stored last dimension first.
   SafeArrayCreateVector puts the descriptor and the data in one block, with the VARTYPE in the
   4 bytes before the descriptor (FADF_HAVEVARTYPE). */
#define RT_SA_DATA (RT_OLE_PTRSZ == 8u ? 16u : 12u)
#define RT_SA_BOUNDS (RT_SA_DATA + RT_OLE_PTRSZ)
#define RT_DISP_E_BADINDEX 0x8002000Bu
#define RT_DISP_E_ARRAYISLOCKED 0x8002000Du
static uint32_t rt_sa_elem_size(uint32_t vt) {
    switch (vt) {
    case 16: case 17: return 1;                          /* VT_I1, VT_UI1 */
    case 2: case 18: case 11: return 2;                  /* VT_I2, VT_UI2, VT_BOOL */
    case 3: case 19: case 4: case 22: case 23: case 10: return 4; /* I4, UI4, R4, INT, UINT, ERROR */
    case 5: case 6: case 7: case 20: case 21: return 8;  /* R8, CY, DATE, I8, UI8 */
    case RT_VT_BSTR: case RT_VT_UNKNOWN: case RT_VT_DISPATCH: return RT_OLE_PTRSZ;
    case 12: return RT_VARIANT_SIZE;                     /* VT_VARIANT */
    default: return 0;
    }
}
/* SafeArrayCreateVector(vt, lLbound, cElements) */
static uint64_t rt_sa_create_vector(uint32_t vt, int32_t lbound, uint32_t count) {
    uint32_t es = rt_sa_elem_size(vt);
    if (!es || (uint64_t)es * count > 0x7FFFFFFFu) return 0;
    uint64_t hdr = 8u + RT_SA_BOUNDS + 8u; /* VARTYPE slot (8 keeps alignment), descriptor, one bound */
    uint64_t blk = RT_OLE_ALLOC((size_t)(hdr + (uint64_t)es * count));
    if (!blk) return 0;
    memset(RT_OLE_HOST(blk, hdr + (uint64_t)es * count), 0, (size_t)(hdr + (uint64_t)es * count));
    uint64_t sa = blk + 8u;
    uint16_t feat = 0x2000u | 0x80u; /* FADF_CREATEVECTOR | FADF_HAVEVARTYPE */
    if (vt == RT_VT_BSTR) feat |= 0x100u;
    else if (vt == RT_VT_UNKNOWN) feat |= 0x200u;
    else if (vt == RT_VT_DISPATCH) feat |= 0x400u;
    else if (vt == 12) feat |= 0x800u;
    wr32(sa - 4u, vt);
    RT_OLE_WR16(sa, 1); RT_OLE_WR16(sa + 2u, feat);
    wr32(sa + 4u, es); wr32(sa + 8u, 0);
    RT_OLE_WRP(sa + RT_SA_DATA, blk + hdr);
    wr32(sa + RT_SA_BOUNDS, count); wr32(sa + RT_SA_BOUNDS + 4u, (uint32_t)lbound);
    return sa;
}
/* The address of the element rgIndices names, or 0 when an index is out of range. */
static uint64_t rt_sa_elem(uint64_t sa, uint64_t idx) {
    uint32_t dims = RT_OLE_RD16(sa), es = RT_OLE_RD32(sa + 4u);
    uint64_t off = 0, mult = 1;
    for (uint32_t i = 0; i < dims; i++) {
        uint64_t b = sa + RT_SA_BOUNDS + 8u * (uint64_t)(dims - 1u - i);
        int64_t k = (int64_t)(int32_t)RT_OLE_RD32(idx + 4u * i) - (int64_t)(int32_t)RT_OLE_RD32(b + 4u);
        uint32_t n = RT_OLE_RD32(b);
        if (k < 0 || k >= (int64_t)n) return 0;
        off += (uint64_t)k * mult;
        mult *= n;
    }
    return RT_OLE_RDP(sa + RT_SA_DATA) + off * es;
}
/* SafeArrayPutElement(psa, rgIndices, pv): BSTRs are copied, interfaces AddRef'd, VARIANTs
   copied with VariantCopy, everything else copied by value. */
static uint32_t rt_sa_put(CpuState *c, uint64_t sa, uint64_t idx, uint64_t pv) {
    if (!sa || !idx) return RT_OLE_E_INVALIDARG;
    uint16_t feat = RT_OLE_RD16(sa + 2u);
    uint64_t e = rt_sa_elem(sa, idx);
    if (!e) return RT_DISP_E_BADINDEX;
    if (feat & 0x100u) {
        uint64_t b = pv ? rt_bstr_alloc(pv, rt_bstr_byte_len(pv)) : 0;
        if (pv && !b) return RT_OLE_E_OUTOFMEMORY;
        rt_bstr_free(RT_OLE_RDP(e));
        RT_OLE_WRP(e, b);
    } else if (feat & 0x600u) {
        if (pv) rt_com_call(c, pv, 1);
        uint64_t old = RT_OLE_RDP(e);
        if (old) rt_com_call(c, old, 2);
        RT_OLE_WRP(e, pv);
    } else if (feat & 0x800u) {
        if (!pv) return RT_OLE_E_INVALIDARG;
        return rt_variant_copy(c, e, pv);
    } else {
        if (!pv) return RT_OLE_E_INVALIDARG;
        uint32_t es = RT_OLE_RD32(sa + 4u);
        memcpy(RT_OLE_HOST(e, es), RT_OLE_HOST(pv, es), es);
    }
    return RT_S_OK;
}
/* SafeArrayDestroy for the vectors SafeArrayCreateVector makes. */
static uint32_t rt_sa_destroy(CpuState *c, uint64_t sa) {
    if (!sa) return RT_S_OK;
    if (RT_OLE_RD32(sa + 8u)) return RT_DISP_E_ARRAYISLOCKED;
    uint16_t feat = RT_OLE_RD16(sa + 2u);
    if (!(feat & 0x2000u)) return RT_OLE_E_INVALIDARG; /* only vectors are created here */
    uint32_t n = RT_OLE_RD32(sa + RT_SA_BOUNDS), es = RT_OLE_RD32(sa + 4u);
    uint64_t data = RT_OLE_RDP(sa + RT_SA_DATA);
    for (uint32_t i = 0; i < n; i++) {
        uint64_t e = data + (uint64_t)i * es;
        if (feat & 0x100u) rt_bstr_free(RT_OLE_RDP(e));
        else if (feat & 0x600u) { uint64_t o = RT_OLE_RDP(e); if (o) rt_com_call(c, o, 2); }
        else if (feat & 0x800u) rt_variant_clear(c, e);
    }
    RT_OLE_FREE(sa - 8u);
    return RT_S_OK;
}

/* COM apartments: each thread counts its CoInitialize calls and remembers its first concurrency
   model. Threads that never initialized COM join the multithreaded apartment implicitly while
   any thread is in it. */
static _Thread_local uint32_t g_com_inits;
static _Thread_local bool g_com_sta;
static uint32_t g_com_mta_threads;
static _Thread_local uint64_t g_msg_filter = 0; /* CoRegisterMessageFilter's, while the STA lasts */

static uint32_t rt_co_initialize_ex(uint32_t flags) {
    bool sta = (flags & 2u) != 0; /* COINIT_APARTMENTTHREADED */
    if (g_com_inits) {
        if (g_com_sta != sta) return RT_RPC_E_CHANGED_MODE;
        g_com_inits++;
        return RT_S_FALSE;
    }
    g_com_inits = 1;
    g_com_sta = sta;
    if (!sta) __atomic_add_fetch(&g_com_mta_threads, 1u, __ATOMIC_SEQ_CST);
    return RT_S_OK;
}

/* The last CoUninitialize closes the apartment and releases the message filter it holds. */
static void rt_co_uninitialize(CpuState *c) {
    if (!g_com_inits) return;
    if (--g_com_inits) return;
    if (!g_com_sta) __atomic_sub_fetch(&g_com_mta_threads, 1u, __ATOMIC_SEQ_CST);
    uint64_t filter = g_msg_filter;
    g_msg_filter = 0;
    if (filter) rt_com_call(c, filter, 2);
}

/* RoInitialize(RO_INIT_SINGLETHREADED 0 or RO_INIT_MULTITHREADED 1) enters a COM apartment. */
static uint32_t rt_ro_initialize(uint32_t type) {
    if (type > 1u) return RT_OLE_E_INVALIDARG;
    return rt_co_initialize_ex(type == 0u ? 2u : 0u);
}

/* RoActivateInstance and RoGetActivationFactory: no Windows Runtime class is registered. */
static uint32_t rt_ro_activate(uint64_t class_id, uint64_t out) {
    if (!out) return RT_OLE_E_POINTER;
    RT_OLE_WRP(out, 0);
    if (!class_id) return RT_OLE_E_INVALIDARG;
    if (!g_com_inits && !__atomic_load_n(&g_com_mta_threads, __ATOMIC_SEQ_CST)) return RT_CO_E_NOTINITIALIZED;
    return RT_REGDB_E_CLASSNOTREG;
}

/* No COM servers are registered on a Mac, so every class is unknown. */
static uint32_t rt_co_create_instance(uint64_t ppv) {
    if (!ppv) return RT_OLE_E_POINTER;
    RT_OLE_WRP(ppv, 0);
    if (!g_com_inits && !__atomic_load_n(&g_com_mta_threads, __ATOMIC_SEQ_CST)) return RT_CO_E_NOTINITIALIZED;
    return RT_REGDB_E_CLASSNOTREG;
}

/* CoLockObjectExternal(punk, fLock, fLastUnlockReleases): a lock holds a strong reference on the
   object until the matching unlock; an unlock without a lock changes nothing. The last unlock
   gives back the last reference held, as fLastUnlockReleases asks. An object is known by its COM
   identity, the IUnknown pointer that QueryInterface returns for every interface on the same
   object (Microsoft's "Rules for Implementing QueryInterface"), so a lock taken through one
   interface is undone through another. The reference that QueryInterface takes is the lock's
   own, held before the count says the object is locked.
   shortcut: locks are counted for up to 256 objects at once. */
typedef struct { uint64_t obj; uint32_t locks; } RtComLock;
static RtComLock g_com_locks[256];
static pthread_mutex_t g_com_lock_mu = PTHREAD_MUTEX_INITIALIZER;
static const uint8_t k_iid_iunknown[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46 };
/* The object's IUnknown identity, with a reference taken on it; the pointer itself (with a
   reference taken) when QueryInterface refuses IUnknown, which a COM object never should. */
static uint64_t rt_com_identity(CpuState *c, uint64_t obj) {
    uint64_t out = 0;
    uint64_t qi = RT_OLE_RDP(RT_OLE_RDP(obj));
    uint32_t hr = (uint32_t)rt_guest_call4(c, qi, obj, (uint64_t)(uintptr_t)k_iid_iunknown, (uint64_t)(uintptr_t)&out, 0);
    if ((hr & 0x80000000u) || !out) {
        rt_com_call(c, obj, 1);
        return obj;
    }
    return out;
}
static uint32_t rt_co_lock_object_external(CpuState *c, uint64_t obj, bool lock) {
    if (!obj) return RT_OLE_E_INVALIDARG;
    uint64_t id = rt_com_identity(c, obj);
    pthread_mutex_lock(&g_com_lock_mu);
    RtComLock *e = NULL, *free_slot = NULL;
    for (int i = 0; i < 256 && !e; i++) {
        if (g_com_locks[i].obj == id) e = &g_com_locks[i];
        else if (!g_com_locks[i].obj && !free_slot) free_slot = &g_com_locks[i];
    }
    if (lock) {
        if (!e) e = free_slot;
        if (e) { e->obj = id; e->locks++; }
        pthread_mutex_unlock(&g_com_lock_mu);
        if (!e) { rt_com_call(c, id, 2); return RT_OLE_E_OUTOFMEMORY; }
        return RT_S_OK; /* the identity's reference is the lock's */
    }
    bool held = e && e->locks;
    if (held && --e->locks == 0) e->obj = 0;
    pthread_mutex_unlock(&g_com_lock_mu);
    rt_com_call(c, id, 2); /* the reference rt_com_identity took */
    if (held) rt_com_call(c, id, 2); /* the lock's */
    return RT_S_OK;
}

/* StringFromGUID2(rguid, buf, cch): "{XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX}", 39 units with the
   NUL, or 0 when the buffer is smaller. */
static uint32_t rt_string_from_guid2(const uint8_t *g, uint16_t *out, int32_t cch) {
    if (!g || !out || cch < 39) return 0;
    uint32_t d1; uint16_t d2, d3;
    memcpy(&d1, g, 4); memcpy(&d2, g + 4, 2); memcpy(&d3, g + 6, 2);
    char s[40];
    snprintf(s, sizeof(s), "{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", d1, d2, d3, g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15]);
    for (int i = 0; i < 39; i++) out[i] = (uint16_t)(unsigned char)s[i];
    return 39;
}

/* CoRegisterMessageFilter(new, &old): the calling thread's message filter. The new one is held,
   and the old one goes to the caller, or is released when it doesn't ask for it. Only a thread
   in a single-threaded apartment has one; elsewhere nothing changes. No call ever waits on
   another apartment here, so the filter is never consulted. */
static uint32_t rt_co_register_message_filter(CpuState *c, uint64_t filter, uint64_t old_out) {
    if (!g_com_inits || !g_com_sta) return 0x80004021u; /* CO_E_NOT_SUPPORTED */
    if (filter) rt_com_call(c, filter, 1);
    uint64_t old = g_msg_filter;
    g_msg_filter = filter;
    if (old_out) RT_OLE_WRP(old_out, old);
    else if (old) rt_com_call(c, old, 2);
    return RT_S_OK;
}

/* CoCreateGuid: a random (version 4, RFC 4122 variant) GUID from the system's random source. */
static uint32_t rt_co_create_guid(uint8_t *g) {
    if (!g) return RT_OLE_E_INVALIDARG;
#ifdef __APPLE__
    arc4random_buf(g, 16);
#else
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    size_t got = 0;
    while (fd >= 0 && got < 16) { ssize_t n = read(fd, g + got, 16 - got); if (n <= 0) break; got += (size_t)n; }
    if (fd >= 0) close(fd);
    if (got < 16) return 0x80004005u; /* E_FAIL */
#endif
    uint16_t d3; memcpy(&d3, g + 6, 2);
    d3 = (uint16_t)((d3 & 0x0FFFu) | 0x4000u);
    memcpy(g + 6, &d3, 2);
    g[8] = (uint8_t)((g[8] & 0x3Fu) | 0x80u);
    return RT_S_OK;
}

/* CLSIDFromProgID(progid, clsid): ProgIDs name registered COM classes, and none are registered on
   a Mac, so every ProgID is unknown: CO_E_CLASSSTRING with CLSID_NULL, as on Windows. */
static uint32_t rt_clsid_from_progid(uint64_t progid, uint8_t *clsid) {
    if (!progid || !clsid) return RT_OLE_E_INVALIDARG;
    memset(clsid, 0, 16);
    return 0x800401F3u;
}

/* CoTaskMemRealloc: NULL allocates, a size of 0 frees and returns NULL. */
static uint64_t rt_co_task_mem_realloc(uint64_t p, size_t n) {
    if (!p) return RT_OLE_ALLOC(n);
    if (n == 0) { RT_OLE_FREE(p); return 0; }
    return RT_OLE_REALLOC(p, n);
}
"#;

/// The DLL search directories (AddDllDirectory, SetDllDirectory, SetDefaultDllDirectories).
/// Every module is linked in at conversion time, so they change no lookup, but the calls check
/// their arguments and keep their state as Windows does. Emitted with the file glue, which brings
/// path mapping.
pub const GLUE_DLL_DIRS_C: &str = r#"
/* --- DLL search directories --- */
#define RT_MAX_DLL_DIRS 64
static char *g_dll_dirs[RT_MAX_DLL_DIRS];
static char *g_dll_directory; /* SetDllDirectory; NULL restores the default order */
static uint32_t g_dll_default_flags = 0;
static pthread_mutex_t g_dll_dirs_mu = PTHREAD_MUTEX_INITIALIZER;

/* A fully qualified path: "X:\..." or "\\server\share...". */
static bool rt_dll_dir_absolute(const char *p) {
    if (!p) return false;
    if (((p[0] | 0x20) >= 'a' && (p[0] | 0x20) <= 'z') && p[1] == ':' && (p[2] == '\\' || p[2] == '/')) return true;
    return (p[0] == '\\' || p[0] == '/') && (p[1] == '\\' || p[1] == '/');
}

/* AddDllDirectory: a cookie for an existing directory given by a fully qualified path. The
   cookie is the slot number plus one, which fits the 32-bit cookies of x86 guests. */
static uint64_t rt_win_add_dll_directory(const char *dir) {
    if (!rt_dll_dir_absolute(dir)) { g_last_error = 87; return 0; }
    char host[2048];
    if (!rt_map_win_path(dir, host, sizeof(host))) return 0;
    struct stat st;
    if (stat(host, &st) != 0) { g_last_error = (errno == ENOENT) ? 2u : rt_errno_to_win32(errno); return 0; }
    if (!S_ISDIR(st.st_mode)) { g_last_error = 267; return 0; } /* ERROR_DIRECTORY */
    char *copy = strdup(dir);
    if (!copy) { g_last_error = 8; return 0; }
    pthread_mutex_lock(&g_dll_dirs_mu);
    for (size_t i = 0; i < RT_MAX_DLL_DIRS; i++) {
        if (!g_dll_dirs[i]) { g_dll_dirs[i] = copy; pthread_mutex_unlock(&g_dll_dirs_mu); return (uint64_t)i + 1u; }
    }
    pthread_mutex_unlock(&g_dll_dirs_mu);
    free(copy);
    g_last_error = 8;
    return 0;
}

static uint64_t rt_win_remove_dll_directory(uint64_t cookie) {
    if (cookie == 0 || cookie > RT_MAX_DLL_DIRS) { g_last_error = 87; return 0; }
    size_t i = (size_t)(cookie - 1u);
    pthread_mutex_lock(&g_dll_dirs_mu);
    char *old = g_dll_dirs[i];
    g_dll_dirs[i] = NULL;
    pthread_mutex_unlock(&g_dll_dirs_mu);
    if (!old) { g_last_error = 87; return 0; }
    free(old);
    return 1;
}

/* SetDefaultDllDirectories: a combination of the LOAD_LIBRARY_SEARCH_* directory flags. */
static uint64_t rt_win_set_default_dll_directories(uint32_t flags) {
    const uint32_t valid = 0x200u | 0x400u | 0x800u | 0x1000u;
    if (flags == 0 || (flags & ~valid)) { g_last_error = 87; return 0; }
    g_dll_default_flags = flags;
    return 1;
}

/* SetDllDirectory(path): NULL restores the default search order, "" removes the current
   directory from it, anything else must name a directory. */
static uint64_t rt_win_set_dll_directory(const char *dir) {
    char *copy = NULL;
    if (dir && *dir) {
        char host[2048];
        if (!rt_map_win_path(dir, host, sizeof(host))) return 0;
        struct stat st;
        if (stat(host, &st) != 0 || !S_ISDIR(st.st_mode)) { g_last_error = 2; return 0; }
    }
    if (dir && !(copy = strdup(dir))) { g_last_error = 8; return 0; }
    pthread_mutex_lock(&g_dll_dirs_mu);
    free(g_dll_directory);
    g_dll_directory = copy;
    pthread_mutex_unlock(&g_dll_dirs_mu);
    return 1;
}

/* GetDllDirectory(nBufferLength, lpBuffer): the length copied without the terminator, or the
   size needed with it when the buffer is too small. */
static uint64_t rt_win_get_dll_directory(uint32_t cap, void *buf, bool wide) {
    char cur[2048] = "";
    pthread_mutex_lock(&g_dll_dirs_mu);
    if (g_dll_directory) snprintf(cur, sizeof(cur), "%s", g_dll_directory);
    pthread_mutex_unlock(&g_dll_dirs_mu);
    size_t need = wide ? rt_utf8_to_utf16_n(cur, -1, NULL, 0) : strlen(cur) + 1;
    if (!buf || cap < need) { if (buf && cap) { if (wide) ((uint16_t *)buf)[0] = 0; else ((char *)buf)[0] = 0; } return (uint64_t)need; }
    if (wide) rt_utf8_to_utf16_n(cur, -1, (uint16_t *)buf, cap);
    else memcpy(buf, cur, need);
    return (uint64_t)(need - 1);
}
"#;

/// ShellExecute glue. Emitted with the process glue, which brings path mapping and the file
/// system error codes.
pub const GLUE_SHELL_EXECUTE_C: &str = r#"
/* --- shell32 ShellExecute --- */
#include <spawn.h>
#include <sys/wait.h>
#define RT_SE_ERR_FNF 2u
#define RT_SE_ERR_PNF 3u
#define RT_SE_ERR_BAD_FORMAT 11u
#define RT_SE_ERR_NOASSOC 31u
#define RT_SE_OK 42u

/* "scheme:" with at least two characters, so "C:\x" stays a path. */
static bool rt_shell_is_url(const char *s) {
    if (!isalpha((unsigned char)s[0])) return false;
    size_t i = 1;
    while (isalnum((unsigned char)s[i]) || s[i] == '+' || s[i] == '-' || s[i] == '.') i++;
    return i >= 2 && s[i] == ':';
}

static bool rt_shell_ends_with(const char *s, const char *suffix) {
    size_t n = strlen(s), m = strlen(suffix);
    return n >= m && strcasecmp(s + n - m, suffix) == 0;
}

/* Opens a URL or an existing file with the host's default handler: /usr/bin/open on macOS and
   xdg-open elsewhere, started without a shell. Only the default verb and "open" are known.
   Parameters only matter for programs, and Windows programs cannot run here, so they are not
   passed on. */
static uint64_t rt_shell_execute(const char *verb, const char *file, const char *dir) {
    if (!file || !*file) { g_last_error = 2; return RT_SE_ERR_FNF; }
    char target[2048];
    if (rt_shell_is_url(file)) {
        if (strlen(file) >= sizeof(target)) { g_last_error = 206; return RT_SE_ERR_FNF; }
        snprintf(target, sizeof(target), "%s", file);
    } else {
        char win[2048];
        bool absolute = file[0] == '\\' || file[0] == '/' || (isalpha((unsigned char)file[0]) && file[1] == ':');
        int n = (dir && *dir && !absolute) ? snprintf(win, sizeof(win), "%s\\%s", dir, file) : snprintf(win, sizeof(win), "%s", file);
        if (n < 0 || (size_t)n >= sizeof(win)) { g_last_error = 206; return RT_SE_ERR_FNF; }
        struct stat st;
        if (!rt_map_existing(win, target, sizeof(target), &st)) {
            if (g_last_error != 3) g_last_error = 2;
            return g_last_error;
        }
        if (rt_shell_ends_with(win, ".exe") || rt_shell_ends_with(win, ".com")) { g_last_error = 11; return RT_SE_ERR_BAD_FORMAT; }
    }
    if (verb && *verb && strcasecmp(verb, "open") != 0) { g_last_error = 1155; return RT_SE_ERR_NOASSOC; }
    extern char **environ;
#ifdef __APPLE__
    char *argv[] = { (char*)"open", target, NULL };
    const char *prog = "/usr/bin/open";
#else
    char *argv[] = { (char*)"xdg-open", target, NULL };
    const char *prog = "xdg-open";
#endif
    pid_t pid;
    if (posix_spawnp(&pid, prog, NULL, NULL, argv, environ) != 0) { g_last_error = 1155; return RT_SE_ERR_NOASSOC; }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) { g_last_error = 1155; return RT_SE_ERR_NOASSOC; }
    return RT_SE_OK;
}
"#;

/// ShellExecuteEx glue. Emitted after the process glue it starts programs with.
pub const GLUE_SHELL_EXECUTE_EX_C: &str = r#"
/* --- shell32 ShellExecuteEx ---
   SHELLEXECUTEINFOW (112 bytes): cbSize 0, fMask 4, hwnd 8, lpVerb 16, lpFile 24, lpParameters
   32, lpDirectory 40, nShow 48, hInstApp 56, lpIDList 64, ..., hProcess 104.
   Documents, folders and URLs open with the Mac's default app through the same path as
   ShellExecute; "open", "edit" (Mac apps view and edit with the same app) and "explore" (folders
   only) are the verbs. A program (.exe, .com) starts through CreateProcess, which finds its
   translated native build; with SEE_MASK_NOCLOSEPROCESS the caller gets its process handle.
   A document opened by another app has no process to hand out, so hProcess stays NULL, which
   Windows also does when it reuses a running app. "runas" fails with ERROR_NOT_SUPPORTED:
   there is no elevation to offer, and starting the program unelevated would mislead the app.
   Property sheets and printing have no handler: ERROR_NO_ASSOCIATION. */
#define RT_SEE_MASK_IDLIST 0x00000004u
#define RT_SEE_MASK_NOCLOSEPROCESS 0x00000040u
#define RT_SEE_MASK_DOENVSUBST 0x00000200u

static bool rt_see_is_program(const char *f) {
    return rt_shell_ends_with(f, ".exe") || rt_shell_ends_with(f, ".com");
}
/* The Windows path in one of the GUI glue's item ID lists (the last item holds it), or false. */
static bool rt_see_pidl_path(uint64_t pidl, char *out, size_t cap) {
    const uint16_t *path = NULL;
    for (uint64_t q = pidl; q && rd16(q) != 0; q += rd16(q)) {
        if (rd16(q) < 8 || rd32(q + 2) != 0x31445052u) return false; /* "RPD1" */
        path = (const uint16_t *)(uintptr_t)(q + 6);
    }
    return path && rt_utf16_to_utf8(path, out, cap);
}
static bool rt_see_utf8(uint64_t w, char *out, size_t cap) {
    if (!w) { out[0] = 0; return true; }
    return rt_utf16_to_utf8((const uint16_t *)(uintptr_t)w, out, cap);
}

static uint64_t rt_shell_execute_ex_w(uint8_t *sei) {
    if (!sei) { g_last_error = 87; return 0; }
    uint32_t cb, mask;
    memcpy(&cb, sei, 4); memcpy(&mask, sei + 4, 4);
    if (cb != 112u) { g_last_error = 5; return 0; } /* ERROR_ACCESS_DENIED, as for a wrong cbSize on Windows */
    uint64_t verb_p, file_p, params_p, dir_p, idl_p;
    memcpy(&verb_p, sei + 16, 8); memcpy(&file_p, sei + 24, 8); memcpy(&params_p, sei + 32, 8); memcpy(&dir_p, sei + 40, 8); memcpy(&idl_p, sei + 64, 8);
    uint64_t zero = 0, inst = 0;
    memcpy(sei + 104, &zero, 8);
    char verb[64], file[2048], params[4096], dir[2048];
    if (!rt_see_utf8(verb_p, verb, sizeof(verb)) || !rt_see_utf8(params_p, params, sizeof(params)) || !rt_see_utf8(dir_p, dir, sizeof(dir))) { g_last_error = 206; inst = 2; goto fail; }
    if (file_p) { if (!rt_see_utf8(file_p, file, sizeof(file))) { g_last_error = 206; inst = 2; goto fail; } }
    else if ((mask & RT_SEE_MASK_IDLIST) && idl_p) { if (!rt_see_pidl_path(idl_p, file, sizeof(file))) { g_last_error = 2; inst = 2; goto fail; } }
    else { g_last_error = 2; inst = 2; goto fail; }
    if (!verb[0] || strcasecmp(verb, "open") == 0 || strcasecmp(verb, "edit") == 0) {
        /* the default verb */
    } else if (strcasecmp(verb, "explore") == 0) {
        /* only folders explore; a relative one is in lpDirectory, for the check and the open */
        char host[2048]; struct stat st;
        if (rt_shell_is_url(file)) { g_last_error = 1155; inst = 31; goto fail; }
        bool absolute = file[0] == '\\' || file[0] == '/' || (isalpha((unsigned char)file[0]) && file[1] == ':');
        if (dir[0] && !absolute) {
            char joined[2048];
            int jn = snprintf(joined, sizeof(joined), "%s\\%s", dir, file);
            if (jn < 0 || (size_t)jn >= sizeof(joined)) { g_last_error = 206; inst = 2; goto fail; }
            memcpy(file, joined, (size_t)jn + 1);
        }
        if (!rt_map_existing(file, host, sizeof(host), &st)) { if (g_last_error != 3) g_last_error = 2; inst = g_last_error; goto fail; }
        if (!S_ISDIR(st.st_mode)) { g_last_error = 1155; inst = 31; goto fail; }
    } else if (strcasecmp(verb, "runas") == 0) {
        g_last_error = 50; inst = 31; goto fail;
    } else {
        g_last_error = 1155; inst = 31; goto fail; /* ERROR_NO_ASSOCIATION, SE_ERR_NOASSOC */
    }
    if (!rt_shell_is_url(file) && rt_see_is_program(file)) {
        /* a program: CreateProcess with "file" params, in lpDirectory */
        char win[2048];
        bool absolute = file[0] == '\\' || file[0] == '/' || (isalpha((unsigned char)file[0]) && file[1] == ':');
        int n = (dir[0] && !absolute && (strchr(file, '\\') || strchr(file, '/'))) ? snprintf(win, sizeof(win), "%s\\%s", dir, file) : snprintf(win, sizeof(win), "%s", file);
        if (n < 0 || (size_t)n >= sizeof(win)) { g_last_error = 206; inst = 2; goto fail; }
        size_t cl = strlen(win) + strlen(params) + 4;
        char *cmd = (char*)malloc(cl);
        if (!cmd) { g_last_error = 8; inst = 8; goto fail; }
        snprintf(cmd, cl, params[0] ? "\"%s\" %s" : "\"%s\"", win, params);
        uint8_t pi[24]; memset(pi, 0, sizeof(pi));
        uint8_t si[104]; memset(si, 0, sizeof(si));
        uint32_t sicb = 104; memcpy(si, &sicb, 4);
        uint64_t ok = rt_win_create_process(NULL, cmd, false, 0, NULL, dir[0] ? dir : NULL, si, pi);
        free(cmd);
        if (!ok) { inst = g_last_error == 193 ? 11 : g_last_error < 32 ? g_last_error : 31; goto fail; }
        uint64_t hp, ht; memcpy(&hp, pi, 8); memcpy(&ht, pi + 8, 8);
        rt_win_close_handle(ht);
        if (mask & RT_SEE_MASK_NOCLOSEPROCESS) memcpy(sei + 104, &hp, 8);
        else rt_win_close_handle(hp);
        inst = 42;
        memcpy(sei + 56, &inst, 8);
        g_last_error = 0;
        return 1;
    }
    inst = rt_shell_execute(NULL, file, dir[0] ? dir : NULL);
    if (inst <= 32) goto fail;
    memcpy(sei + 56, &inst, 8);
    return 1;
fail:
    memcpy(sei + 56, &inst, 8);
    return 0;
}
"#;

/// The C body of one of these lowerings.
pub fn api_body(sym: &str) -> Option<&'static str> {
    Some(match sym {
        // BSTRs. SysAllocString(psz), SysAllocStringLen(str, cch), SysAllocStringByteLen(psz, cb).
        // No COM object sets error information, so there is never any to return.
        // shortcut: there is no type library reader, so every type library fails to load as one
        // that isn't there would; MFC and ATL apps check the result.
        "rt_api_load_type_lib" => {
            "if (!c->rdx) c->rax = RT_OLE_E_INVALIDARG; else { RT_OLE_WRP(c->rdx, 0); c->rax = 0x80029C4Au; } /* TYPE_E_CANTLOADLIBRARY */"
        }
        "rt_api_load_type_lib_ex" => {
            "if (!c->r8) c->rax = RT_OLE_E_INVALIDARG; else { RT_OLE_WRP(c->r8, 0); c->rax = 0x80029C4Au; }"
        }
        "rt_api_co_register_message_filter" => {
            "c->rax = rt_co_register_message_filter(c, c->rcx, c->rdx);"
        }
        "rt_api_get_error_info" => {
            "uint64_t *_pp = (uint64_t*)(uintptr_t)c->rdx; if ((uint32_t)c->rcx != 0 || !_pp) c->rax = 0x80070057u; /* E_INVALIDARG */ else { *_pp = 0; c->rax = 1; /* S_FALSE */ }"
        }
        "rt_api_sys_alloc_string" => {
            "c->rax = c->rcx ? rt_bstr_alloc(c->rcx, 2u * (uint64_t)rt_ole_wlen(c->rcx)) : 0;"
        }
        "rt_api_sys_alloc_string_len" => {
            "c->rax = rt_bstr_alloc(c->rcx, 2u * (uint64_t)(uint32_t)c->rdx);"
        }
        "rt_api_sys_alloc_string_byte_len" => "c->rax = rt_bstr_alloc(c->rcx, (uint32_t)c->rdx);",
        // SysReAllocString(pbstr, psz), SysReAllocStringLen(pbstr, psz, cch). A NULL psz gives an
        // empty string in the first and an uninitialized one (zeroed here) in the second.
        "rt_api_sys_realloc_string" => {
            "c->rax = rt_bstr_realloc(c->rcx, c->rdx, c->rdx ? 2u * (uint64_t)rt_ole_wlen(c->rdx) : 0u);"
        }
        "rt_api_sys_realloc_string_len" => {
            "c->rax = rt_bstr_realloc(c->rcx, c->rdx, 2u * (uint64_t)(uint32_t)c->r8);"
        }
        "rt_api_sys_free_string" => "rt_bstr_free(c->rcx);",
        "rt_api_sys_string_len" => "c->rax = rt_bstr_byte_len(c->rcx) / 2u;",
        "rt_api_sys_string_byte_len" => "c->rax = rt_bstr_byte_len(c->rcx);",
        // VariantInit(pvarg), VariantClear(pvarg), VariantCopy(pvargDest, pvargSrc).
        "rt_api_variant_init" => "if (c->rcx) RT_OLE_WR16(c->rcx, RT_VT_EMPTY);",
        "rt_api_variant_clear" => "c->rax = rt_variant_clear(c, c->rcx);",
        "rt_api_prop_variant_clear" => "c->rax = rt_propvariant_clear(c, c->rcx);",
        "rt_api_variant_copy" => "c->rax = rt_variant_copy(c, c->rcx, c->rdx);",
        // SafeArrayCreateVector(vt, lLbound, cElements), SafeArrayPutElement(psa, rgIndices, pv),
        // SafeArrayDestroy(psa).
        "rt_api_safe_array_create_vector" => {
            "c->rax = rt_sa_create_vector((uint32_t)(uint16_t)c->rcx, (int32_t)c->rdx, (uint32_t)c->r8);"
        }
        "rt_api_safe_array_put_element" => "c->rax = rt_sa_put(c, c->rcx, c->rdx, c->r8);",
        "rt_api_safe_array_destroy" => "c->rax = rt_sa_destroy(c, c->rcx);",
        // CoInitialize(pvReserved), CoInitializeEx(pvReserved, dwCoInit), CoUninitialize(),
        // CoCreateInstance(rclsid, pUnkOuter, dwClsContext, riid, ppv at [rsp+0x20]).
        "rt_api_co_initialize" => "c->rax = rt_co_initialize_ex(2u);",
        "rt_api_co_initialize_ex" => "c->rax = rt_co_initialize_ex((uint32_t)c->rdx);",
        "rt_api_co_uninitialize" | "rt_api_ro_uninitialize" => "rt_co_uninitialize(c);",
        "rt_api_ro_initialize" => "c->rax = rt_ro_initialize((uint32_t)c->rcx);",
        "rt_api_ro_activate_instance" => "c->rax = rt_ro_activate(c->rcx, c->rdx);",
        "rt_api_ro_get_activation_factory" => "c->rax = rt_ro_activate(c->rcx, c->r8);",
        "rt_api_co_create_instance" => "c->rax = rt_co_create_instance(rd64(c->rsp + 0x20));",
        // CoTaskMemAlloc(cb), CoTaskMemRealloc(pv, cb), CoTaskMemFree(pv).
        "rt_api_co_task_mem_alloc" => "c->rax = RT_OLE_ALLOC((size_t)c->rcx);",
        "rt_api_co_task_mem_realloc" => "c->rax = rt_co_task_mem_realloc(c->rcx, (size_t)c->rdx);",
        "rt_api_co_task_mem_free" => "if (c->rcx) RT_OLE_FREE(c->rcx);",
        // LoadLibraryEx(name, hFile, flags). Every module is linked in at conversion time, so the
        // search-path flags change nothing, DONT_RESOLVE_DLL_REFERENCES returns the handle of the
        // module that is already initialized, and a data-file load of a loaded module gets its
        // normal handle, as on Windows. hFile must be NULL, and LOAD_WITH_ALTERED_SEARCH_PATH
        // cannot be combined with a LOAD_LIBRARY_SEARCH_* flag.
        // shortcut: a data-file or image-resource load of a file that was not linked in fails
        // with ERROR_MOD_NOT_FOUND; map the file and teach FindResource about data-file handles
        // if an app loads resource-only DLLs that way.
        "rt_api_load_library_ex_a" => {
            "uint32_t _f = (uint32_t)c->r8; if (!c->rcx || c->rdx || ((_f & 0x8u) && (_f & 0x5F00u))) { g_last_error = 87; c->rax = 0; } else { c->rax = rt_win_load_library_a((const char*)(uintptr_t)c->rcx); if (!c->rax) g_last_error = 126; }"
        }
        "rt_api_load_library_ex_w" => {
            "uint32_t _f = (uint32_t)c->r8; if (!c->rcx || c->rdx || ((_f & 0x8u) && (_f & 0x5F00u))) { g_last_error = 87; c->rax = 0; } else { c->rax = rt_win_load_library_w((const uint16_t*)(uintptr_t)c->rcx); if (!c->rax) g_last_error = 126; }"
        }
        // OleInitialize lives in the GUI glue. CLSIDFromProgID(progid, clsid),
        // StringFromGUID2(rguid, lpsz, cchMax), CoCreateGuid(pguid).
        "rt_api_co_lock_object_external" => {
            "c->rax = rt_co_lock_object_external(c, c->rcx, (uint32_t)c->rdx != 0);"
        }
        "rt_api_clsid_from_prog_id" => {
            "c->rax = rt_clsid_from_progid(c->rcx, (uint8_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_string_from_guid2" => {
            "c->rax = rt_string_from_guid2((const uint8_t*)(uintptr_t)c->rcx, (uint16_t*)(uintptr_t)c->rdx, (int32_t)(uint32_t)c->r8);"
        }
        "rt_api_co_create_guid" => "c->rax = rt_co_create_guid((uint8_t*)(uintptr_t)c->rcx);",
        // ShellExecuteExW(SHELLEXECUTEINFOW *).
        "rt_api_shell_execute_ex_w" => {
            "c->rax = rt_shell_execute_ex_w((uint8_t*)(uintptr_t)c->rcx);"
        }
        // AddDllDirectory(NewDirectory), RemoveDllDirectory(Cookie),
        // SetDefaultDllDirectories(DirectoryFlags), SetDllDirectory(lpPathName),
        // GetDllDirectory(nBufferLength, lpBuffer).
        "rt_api_add_dll_directory" => {
            "char _d[2048]; if (!c->rcx || !rt_utf16_to_utf8((const uint16_t*)(uintptr_t)c->rcx, _d, sizeof(_d))) { g_last_error = 87; c->rax = 0; return; } c->rax = rt_win_add_dll_directory(_d);"
        }
        "rt_api_remove_dll_directory" => "c->rax = rt_win_remove_dll_directory(c->rcx);",
        "rt_api_set_default_dll_directories" => {
            "c->rax = rt_win_set_default_dll_directories((uint32_t)c->rcx);"
        }
        "rt_api_set_dll_directory_a" => {
            "c->rax = rt_win_set_dll_directory((const char*)(uintptr_t)c->rcx);"
        }
        "rt_api_set_dll_directory_w" => {
            "char _d[2048]; if (c->rcx && !rt_utf16_to_utf8((const uint16_t*)(uintptr_t)c->rcx, _d, sizeof(_d))) { g_last_error = 206; c->rax = 0; return; } c->rax = rt_win_set_dll_directory(c->rcx ? _d : NULL);"
        }
        "rt_api_get_dll_directory_a" => {
            "c->rax = rt_win_get_dll_directory((uint32_t)c->rcx, (void*)(uintptr_t)c->rdx, false);"
        }
        "rt_api_get_dll_directory_w" => {
            "c->rax = rt_win_get_dll_directory((uint32_t)c->rcx, (void*)(uintptr_t)c->rdx, true);"
        }
        // ShellExecute(hwnd, lpOperation, lpFile, lpParameters, lpDirectory at [rsp+0x20],
        // nShowCmd at [rsp+0x28]).
        "rt_api_shell_execute_a" => {
            "c->rax = rt_shell_execute((const char*)(uintptr_t)c->rdx, (const char*)(uintptr_t)c->r8, (const char*)(uintptr_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_shell_execute_w" => {
            "char _v[64], _f[2048], _d[2048]; const uint16_t *_wv = (const uint16_t*)(uintptr_t)c->rdx, *_wf = (const uint16_t*)(uintptr_t)c->r8, *_wd = (const uint16_t*)(uintptr_t)rd64(c->rsp + 0x20); if (_wv && !rt_utf16_to_utf8(_wv, _v, sizeof(_v))) { g_last_error = 1155; c->rax = 31; return; } if (_wf && !rt_utf16_to_utf8(_wf, _f, sizeof(_f))) { g_last_error = 2; c->rax = 2; return; } if (_wd && !rt_utf16_to_utf8(_wd, _d, sizeof(_d))) { g_last_error = 3; c->rax = 3; return; } c->rax = rt_shell_execute(_wv ? _v : NULL, _wf ? _f : NULL, _wd ? _d : NULL);"
        }
        // CharUpper/CharLower(psz): an argument whose high word is zero is one character, and
        // the converted character comes back; otherwise the string changes in place and the
        // pointer comes back. CharUpperBuff/CharLowerBuff(psz, cch) convert cch characters and
        // return cch. The case mapping is LCMapString's.
        // shortcut: only ASCII letters change case, like the LCMapString and CompareString glue;
        // use full Unicode case tables when the locale glue gets them.
        "rt_api_char_upper_a" => {
            "if ((c->rcx >> 16) == 0) { uint8_t _ch = (uint8_t)c->rcx; c->rax = (_ch >= 'a' && _ch <= 'z') ? _ch - 32u : _ch; } else { for (uint8_t *_p = (uint8_t*)(uintptr_t)c->rcx; *_p; _p++) if (*_p >= 'a' && *_p <= 'z') *_p -= 32u; c->rax = c->rcx; }"
        }
        "rt_api_char_lower_a" => {
            "if ((c->rcx >> 16) == 0) { uint8_t _ch = (uint8_t)c->rcx; c->rax = (_ch >= 'A' && _ch <= 'Z') ? _ch + 32u : _ch; } else { for (uint8_t *_p = (uint8_t*)(uintptr_t)c->rcx; *_p; _p++) if (*_p >= 'A' && *_p <= 'Z') *_p += 32u; c->rax = c->rcx; }"
        }
        "rt_api_char_upper_w" => {
            "if ((c->rcx >> 16) == 0) { uint16_t _ch = (uint16_t)c->rcx; c->rax = (_ch >= 'a' && _ch <= 'z') ? _ch - 32u : _ch; } else { for (uint64_t _p = c->rcx; rd16(_p); _p += 2) { uint16_t _ch = rd16(_p); if (_ch >= 'a' && _ch <= 'z') wr16(_p, (uint16_t)(_ch - 32u)); } c->rax = c->rcx; }"
        }
        "rt_api_char_lower_w" => {
            "if ((c->rcx >> 16) == 0) { uint16_t _ch = (uint16_t)c->rcx; c->rax = (_ch >= 'A' && _ch <= 'Z') ? _ch + 32u : _ch; } else { for (uint64_t _p = c->rcx; rd16(_p); _p += 2) { uint16_t _ch = rd16(_p); if (_ch >= 'A' && _ch <= 'Z') wr16(_p, (uint16_t)(_ch + 32u)); } c->rax = c->rcx; }"
        }
        "rt_api_char_upper_buff_a" => {
            "uint32_t _n = (uint32_t)c->rdx; uint8_t *_p = (uint8_t*)(uintptr_t)c->rcx; if (!_p) { c->rax = 0; return; } for (uint32_t _i = 0; _i < _n; _i++) if (_p[_i] >= 'a' && _p[_i] <= 'z') _p[_i] -= 32u; c->rax = _n;"
        }
        "rt_api_char_lower_buff_a" => {
            "uint32_t _n = (uint32_t)c->rdx; uint8_t *_p = (uint8_t*)(uintptr_t)c->rcx; if (!_p) { c->rax = 0; return; } for (uint32_t _i = 0; _i < _n; _i++) if (_p[_i] >= 'A' && _p[_i] <= 'Z') _p[_i] += 32u; c->rax = _n;"
        }
        "rt_api_char_upper_buff_w" => {
            "uint32_t _n = (uint32_t)c->rdx; uint64_t _p = c->rcx; if (!_p) { c->rax = 0; return; } for (uint32_t _i = 0; _i < _n; _i++) { uint16_t _ch = rd16(_p + 2u * _i); if (_ch >= 'a' && _ch <= 'z') wr16(_p + 2u * _i, (uint16_t)(_ch - 32u)); } c->rax = _n;"
        }
        "rt_api_char_lower_buff_w" => {
            "uint32_t _n = (uint32_t)c->rdx; uint64_t _p = c->rcx; if (!_p) { c->rax = 0; return; } for (uint32_t _i = 0; _i < _n; _i++) { uint16_t _ch = rd16(_p + 2u * _i); if (_ch >= 'A' && _ch <= 'Z') wr16(_p + 2u * _i, (uint16_t)(_ch + 32u)); } c->rax = _n;"
        }
        _ => return None,
    })
}
