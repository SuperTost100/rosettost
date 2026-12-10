/* ============================ DDE ============================
   The DDE Management Library talks to other DDE applications. On the Mac there are none, so an
   instance initializes and makes string handles, and every conversation attempt finds no server
   (DMLERR_NO_CONV_ESTABLISHED), as Windows reports when nobody answers.

   DDE messages sent between windows of this process work as on Windows: their packed lParam is a
   global memory block holding the two values, as PackDDElParam makes on 64-bit Windows. */

#define RT_DMLERR_DLL_NOT_INITIALIZED 0x4003u
#define RT_DMLERR_INVALIDPARAMETER 0x4006u
#define RT_DMLERR_NO_CONV_ESTABLISHED 0x400Au
#define RT_WM_DDE_ACK 0x03E4u
#define RT_WM_DDE_ADVISE 0x03E2u
#define RT_WM_DDE_DATA 0x03E5u
#define RT_WM_DDE_POKE 0x03E7u
#define RT_WM_DDE_EXECUTE 0x03E8u

typedef struct RtDdeStr { uint16_t *s; uint32_t inst; struct RtDdeStr *next; } RtDdeStr; /* inst: the instance that made it */
static pthread_mutex_t g_dde_mu = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g_dde_next_inst = 0;
static uint32_t g_dde_insts[16];
static int g_dde_ninsts;
static RtDdeStr *g_dde_strs;
static uint32_t g_dde_last_error;

static bool rt_dde_inst_ok(uint32_t inst) {
    pthread_mutex_lock(&g_dde_mu);
    bool ok = false;
    for (int i = 0; i < g_dde_ninsts; i++) ok = ok || g_dde_insts[i] == inst;
    pthread_mutex_unlock(&g_dde_mu);
    return ok;
}
/* DdeInitializeW(DWORD *pidInst, PFNCALLBACK callback, DWORD afCmd, DWORD reserved) */
RT_GUI_API(rt_api_dde_initialize_w) {
    uint8_t *pid = (uint8_t *)GP(0);
    if (!pid || !GA(1) || GU(3)) { GRET(RT_DMLERR_INVALIDPARAMETER); return; }
    uint32_t cur; memcpy(&cur, pid, 4);
    if (cur) { GRET(rt_dde_inst_ok(cur) ? 0 : RT_DMLERR_INVALIDPARAMETER); return; } /* reinitializing keeps the instance */
    pthread_mutex_lock(&g_dde_mu);
    if (g_dde_ninsts == 16) { pthread_mutex_unlock(&g_dde_mu); GRET(0x4004u); return; } /* DMLERR_DLL_USAGE */
    uint32_t inst = ++g_dde_next_inst;
    g_dde_insts[g_dde_ninsts++] = inst;
    pthread_mutex_unlock(&g_dde_mu);
    memcpy(pid, &inst, 4);
    GRET(0);
}
RT_GUI_API(rt_api_dde_uninitialize) {
    pthread_mutex_lock(&g_dde_mu);
    bool found = false;
    for (int i = 0; i < g_dde_ninsts; i++)
        if (g_dde_insts[i] == GU(0)) { g_dde_insts[i] = g_dde_insts[--g_dde_ninsts]; found = true; break; }
    /* the instance's string handles go with it */
    RtDdeStr *gone = NULL;
    for (RtDdeStr **pp = &g_dde_strs; found && *pp;) {
        if ((*pp)->inst == GU(0)) { RtDdeStr *h = *pp; *pp = h->next; h->next = gone; gone = h; }
        else pp = &(*pp)->next;
    }
    pthread_mutex_unlock(&g_dde_mu);
    while (gone) { RtDdeStr *n = gone->next; free(gone->s); free(gone); gone = n; }
    GRET(found);
}
/* DdeCreateStringHandleW(idInst, psz, iCodePage): the handle owns a copy of the string */
RT_GUI_API(rt_api_dde_create_string_handle_w) {
    if (!rt_dde_inst_ok(GU(0))) { g_dde_last_error = RT_DMLERR_DLL_NOT_INITIALIZED; GRET(0); return; }
    if (!GP(1)) { g_dde_last_error = RT_DMLERR_INVALIDPARAMETER; GRET(0); return; }
    RtDdeStr *h = (RtDdeStr *)rt_gui_xalloc(sizeof(RtDdeStr));
    h->s = rt_gui_wdup((const uint16_t *)GP(1), -1);
    h->inst = GU(0);
    pthread_mutex_lock(&g_dde_mu);
    h->next = g_dde_strs; g_dde_strs = h;
    pthread_mutex_unlock(&g_dde_mu);
    GRET((uint64_t)(uintptr_t)h);
}
RT_GUI_API(rt_api_dde_free_string_handle) {
    pthread_mutex_lock(&g_dde_mu);
    RtDdeStr **pp = &g_dde_strs;
    while (*pp && ((uint64_t)(uintptr_t)*pp != GA(1) || (*pp)->inst != GU(0))) pp = &(*pp)->next; /* only its own instance frees it */
    RtDdeStr *h = *pp;
    if (h) *pp = h->next;
    pthread_mutex_unlock(&g_dde_mu);
    if (h) { free(h->s); free(h); }
    GRET(h != NULL);
}
/* DdeConnect(idInst, hszService, hszTopic, pCC): no DDE server runs on this system */
RT_GUI_API(rt_api_dde_connect) {
    g_dde_last_error = rt_dde_inst_ok(GU(0)) ? RT_DMLERR_NO_CONV_ESTABLISHED : RT_DMLERR_DLL_NOT_INITIALIZED;
    GRET(0);
}
/* Without a conversation there is nothing to disconnect, transact or free. */
RT_GUI_API(rt_api_dde_disconnect) { g_dde_last_error = RT_DMLERR_INVALIDPARAMETER; GRET(0); }
RT_GUI_API(rt_api_dde_client_transaction) { g_dde_last_error = RT_DMLERR_INVALIDPARAMETER; GRET(0); }
RT_GUI_API(rt_api_dde_free_data_handle) { g_dde_last_error = RT_DMLERR_INVALIDPARAMETER; GRET(0); }

static bool rt_dde_packed(uint32_t msg) {
    return msg == RT_WM_DDE_ACK || msg == RT_WM_DDE_ADVISE || msg == RT_WM_DDE_DATA || msg == RT_WM_DDE_POKE;
}
/* UnpackDDElParam(msg, lParam, PUINT_PTR lo, PUINT_PTR hi) */
RT_GUI_API(rt_api_unpack_dde_lparam) {
    uint32_t msg = GU(0);
    uint64_t lp = GA(1), lo = 0, hi = 0;
    bool ok = true;
    if (rt_dde_packed(msg)) {
        if (lp && rt_win_heap_size((void *)(uintptr_t)lp) >= 16) { memcpy(&lo, (void *)(uintptr_t)lp, 8); memcpy(&hi, (const uint8_t *)(uintptr_t)lp + 8, 8); }
        else ok = false;
    } else if (msg == RT_WM_DDE_EXECUTE) hi = lp;
    else { lo = lp & 0xFFFFu; hi = (lp >> 16) & 0xFFFFu; }
    if (GP(2)) memcpy(GP(2), &lo, 8);
    if (GP(3)) memcpy(GP(3), &hi, 8);
    GRET(ok);
}
/* ReuseDDElParam(lParam, msgIn, msgOut, lo, hi): the packed block is reused, freed or made as
   the two messages need */
RT_GUI_API(rt_api_reuse_dde_lparam) {
    uint64_t lp = GA(0), lo = GA(3), hi = GA(4);
    bool in = rt_dde_packed(GU(1)), out = rt_dde_packed(GU(2));
    if (out) {
        uint8_t *blk = in && lp && rt_win_heap_size((void *)(uintptr_t)lp) >= 16 ? (uint8_t *)(uintptr_t)lp
                                                                                  : (uint8_t *)(uintptr_t)rt_win_global_alloc(0, 16);
        if (!blk) { GRET(0); return; }
        memcpy(blk, &lo, 8); memcpy(blk + 8, &hi, 8);
        GRET((uint64_t)(uintptr_t)blk);
        return;
    }
    if (in && lp) rt_win_heap_free((void *)(uintptr_t)lp);
    GRET(GU(2) == RT_WM_DDE_EXECUTE ? hi : ((lo & 0xFFFFu) | ((hi & 0xFFFFu) << 16)));
}
