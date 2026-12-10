/* ============================ Messages, painting, input state ============================
   Every thread that owns windows or calls GetMessage has a queue. GetMessage and PeekMessage
   follow Windows' order: sent messages from other threads are delivered first, then posted
   messages, then WM_QUIT once the posted messages are gone, then input, then WM_PAINT for
   windows with an update region, then WM_TIMER. SendMessage to a window of another thread
   waits for that thread to deliver it while delivering the messages sent to the waiting
   thread, so two threads sending to each other don't deadlock. */

typedef struct RtQMsg {
    uint64_t hwnd; uint32_t msg; uint64_t wp, lp;
    uint32_t time; int32_t x, y;
    struct RtQMsg *next;
} RtQMsg;

typedef struct RtSentMsg {
    uint64_t hwnd; uint32_t msg; uint64_t wp, lp;
    bool unicode, done, notify;      /* notify: SendNotifyMessage, nobody waits */
    uint64_t result;
    uint64_t callback, cb_data;      /* SendMessageCallback */
    struct RtQueue *from;
    struct RtSentMsg *next;
} RtSentMsg;

#define RT_HOOK_TYPES 16
typedef struct RtHook {
    int type; uint64_t proc; uint64_t hmod; uint32_t tid; bool unicode; bool dead;
    uint64_t handle;
    struct RtHook *next;
} RtHook;

typedef struct RtQueue {
    uint32_t tid;
    pthread_cond_t cv;
    bool waiting;
    bool is_main;
    RtQMsg *post_h, *post_t, *in_h, *in_t;
    RtSentMsg *sent_h, *sent_t;
    RtSentMsg *done_h, *done_t;      /* SendMessageCallback replies whose completion runs here */
    RtSentMsg *cur_sent;             /* the sent message being delivered; not touched once replied */
    uint32_t cur_ismex;              /* InSendMessageEx flags of cur_sent */
    bool quit; int quit_code;
    uint32_t msg_time; int32_t msg_x, msg_y; uint64_t extra_info;
    uint32_t qs_new;                 /* QS_* bits that arrived since GetQueueStatus */
    uint64_t sent_runs;              /* rt_queue_deliver_sent calls that ran something; owner thread only */
    struct RtQueue *next;
} RtQueue;

static pthread_mutex_t g_q_mu = PTHREAD_MUTEX_INITIALIZER;
static RtQueue *g_queues = NULL;
static _Thread_local RtQueue *g_myq = NULL;
static RtHook *g_hooks = NULL;
static uint32_t g_main_tid = 0;

static void rt_platform_wake(void);              /* cocoa.c: wake the main thread's event wait */
static bool rt_platform_active(void);            /* cocoa.c: AppKit drives the main thread */
static bool rt_platform_pump(uint64_t deadline_ns); /* cocoa.c: wait for and handle AppKit events */
static void rt_gui_main_thread_init(void);

static RtQueue *rt_queue_of(uint32_t tid, bool create) {
    pthread_mutex_lock(&g_q_mu);
    RtQueue *q = g_queues;
    while (q && q->tid != tid) q = q->next;
    if (!q && create) {
        q = (RtQueue *)rt_gui_xalloc(sizeof(RtQueue));
        q->tid = tid;
        pthread_cond_init(&q->cv, NULL);
        q->next = g_queues;
        g_queues = q;
    }
    pthread_mutex_unlock(&g_q_mu);
    return q;
}
static RtQueue *rt_myq(void) {
    if (!g_myq) {
        rt_gui_main_thread_init();
        g_myq = rt_queue_of((uint32_t)rt_thread_id(), true);
        g_myq->is_main = (uint32_t)rt_thread_id() == g_main_tid;
    }
    return g_myq;
}

static uint32_t rt_msg_now(void) { return (uint32_t)(rt_monotonic_ns() / 1000000ULL); }

/* Wake the thread that owns `q`. Caller holds g_q_mu. */
static void rt_queue_wake_locked(RtQueue *q, uint32_t qs) {
    q->qs_new |= qs;
    pthread_cond_broadcast(&q->cv);
    if (q->is_main && q->waiting && rt_platform_active()) rt_platform_wake();
}

static int32_t g_cursor_x = 0, g_cursor_y = 0; /* screen coordinates of the mouse */
static uint64_t g_mouse_tracking = 0;            /* TrackMouseEvent target */
static uint32_t g_mouse_tracking_flags = 0;      /* its TME_* flags */

static bool rt_msg_post_to(RtQueue *q, uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, bool input) {
    RtQMsg *m = (RtQMsg *)rt_gui_xalloc(sizeof(RtQMsg));
    m->hwnd = hwnd; m->msg = msg; m->wp = wp; m->lp = lp;
    m->time = rt_msg_now(); m->x = g_cursor_x; m->y = g_cursor_y;
    pthread_mutex_lock(&g_q_mu);
    RtQMsg **h = input ? &q->in_h : &q->post_h, **t = input ? &q->in_t : &q->post_t;
    if (*t) (*t)->next = m; else *h = m;
    *t = m;
    uint32_t qs = 0x8u | 0x100u; /* QS_POSTMESSAGE | QS_ALLPOSTMESSAGE */
    if (input) {
        if (msg >= WM_KEYDOWN && msg <= WM_UNICHAR) qs = 0x1u;
        else if (msg == WM_MOUSEMOVE || msg == WM_NCMOUSEMOVE) qs = 0x2u;
        else qs = 0x4u;
    }
    rt_queue_wake_locked(q, qs);
    pthread_mutex_unlock(&g_q_mu);
    return true;
}

/* PostMessage: to the window's thread, or the calling thread for hwnd 0. HWND_BROADCAST
   (0xFFFF) goes to every top-level window. */
static bool rt_msg_post(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    if (hwnd == 0xFFFFu) {
        uint64_t tops[512]; int n = rt_wnd_toplevels(tops, 512);
        for (int i = 0; i < n; i++) rt_msg_post(tops[i], msg, wp, lp);
        return true;
    }
    RtQueue *q;
    if (!hwnd) q = rt_myq();
    else {
        RtWnd *w = rt_wnd(hwnd);
        if (!w) { g_last_error = 1400; return false; }
        q = rt_queue_of(w->tid, true);
    }
    return rt_msg_post_to(q, hwnd, msg, wp, lp, false);
}

#ifdef RT_HAVE_NET_GLUE
/* WSAAsyncSelect's messages come from the Winsock watcher thread. */
static int rt_gui_net_post(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) { return rt_msg_post(hwnd, msg, wp, lp); }
__attribute__((constructor)) static void rt_gui_net_hook(void) { g_net_post_msg = rt_gui_net_post; }
#endif

/* Input messages generated from AppKit events go to the thread that owns the window. */
static void rt_msg_post_input(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return;
    rt_msg_post_to(rt_queue_of(w->tid, true), hwnd, msg, wp, lp, true);
}

static uint64_t rt_msg_send_ex(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, bool unicode, uint32_t timeout_ms, bool *timed_out, bool block);

/* The receiver's last touch of a sent message (g_q_mu held): a waiting sender takes the result
   and frees it, a SendMessageCallback goes back to the sender's queue, which runs the
   completion, and a SendNotifyMessage (or a send whose sender stopped waiting) is freed. */
static void rt_sent_complete_locked(RtSentMsg *s, uint64_t r) {
    s->result = r;
    if (s->callback && s->from) {
        RtQueue *f = s->from;
        s->next = NULL;
        if (f->done_t) f->done_t->next = s; else f->done_h = s;
        f->done_t = s;
        rt_queue_wake_locked(f, 0x40u);
    } else if (s->notify) {
        free(s);
    } else {
        s->done = true;
        rt_queue_wake_locked(s->from, 0x40u);
    }
}

/* Deliver sent messages waiting for this thread, and run the SendMessageCallback completions
   of messages this thread sent. Returns whether any ran. */
static bool rt_queue_deliver_sent(RtQueue *q) {
    bool any = false;
    for (;;) {
        pthread_mutex_lock(&g_q_mu);
        RtSentMsg *d = q->done_h;
        if (d) { q->done_h = d->next; if (!q->done_h) q->done_t = NULL; }
        RtSentMsg *s = d ? NULL : q->sent_h;
        if (s) { q->sent_h = s->next; if (!q->sent_h) q->sent_t = NULL; }
        pthread_mutex_unlock(&g_q_mu);
        if (d) {
            any = true;
            rt_gui_call4(d->callback, d->hwnd, d->msg, d->cb_data, d->result);
            free(d);
            continue;
        }
        if (!s) { if (any) q->sent_runs++; return any; }
        any = true;
        RtSentMsg *prev = q->cur_sent;
        uint32_t prev_ismex = q->cur_ismex;
        q->cur_sent = s;
        q->cur_ismex = s->callback ? 0x4u : s->notify ? 0x2u : 0x1u; /* ISMEX_CALLBACK, ISMEX_NOTIFY, ISMEX_SEND */
        uint64_t r = rt_wnd_deliver(s->hwnd, s->msg, s->wp, s->lp, s->unicode);
        bool replied = (q->cur_ismex & 0x8u) != 0; /* ISMEX_REPLIED: ReplyMessage completed it */
        q->cur_sent = prev;
        q->cur_ismex = prev_ismex;
        if (replied) continue;
        pthread_mutex_lock(&g_q_mu);
        rt_sent_complete_locked(s, r);
        pthread_mutex_unlock(&g_q_mu);
    }
}

/* ReplyMessage: the sender of the message being delivered gets `r` now, while the window
   procedure goes on. */
static bool rt_reply_message(uint64_t r) {
    RtQueue *q = rt_myq();
    if (!q->cur_sent || (q->cur_ismex & 0x8u)) return false;
    pthread_mutex_lock(&g_q_mu);
    rt_sent_complete_locked(q->cur_sent, r);
    pthread_mutex_unlock(&g_q_mu);
    q->cur_ismex |= 0x8u;
    return true;
}

static void rt_nsapp_ensure(void); /* cocoa.c: start AppKit on the main thread */

static uint64_t rt_msg_send_ex(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, bool unicode, uint32_t timeout_ms, bool *timed_out, bool block) {
    if (timed_out) *timed_out = false;
    if (hwnd == 0xFFFFu) {
        uint64_t tops[512]; int n = rt_wnd_toplevels(tops, 512);
        for (int i = 0; i < n; i++) rt_msg_send_ex(tops[i], msg, wp, lp, unicode, timeout_ms, NULL, block);
        return 0;
    }
    RtWnd *w = rt_wnd(hwnd);
    if (!w) { g_last_error = 1400; return 0; }
    RtQueue *me = rt_myq();
    if (w->tid == me->tid) return rt_wnd_deliver(hwnd, msg, wp, lp, unicode);
    RtQueue *tq = rt_queue_of(w->tid, true);
    RtSentMsg *s = (RtSentMsg *)rt_gui_xalloc(sizeof(RtSentMsg));
    s->hwnd = hwnd; s->msg = msg; s->wp = wp; s->lp = lp; s->unicode = unicode; s->from = me;
    pthread_mutex_lock(&g_q_mu);
    if (tq->sent_t) tq->sent_t->next = s; else tq->sent_h = s;
    tq->sent_t = s;
    rt_queue_wake_locked(tq, 0x40u);
    pthread_mutex_unlock(&g_q_mu);
    uint64_t deadline = timeout_ms == 0xFFFFFFFFu ? UINT64_MAX : rt_monotonic_ns() + (uint64_t)timeout_ms * 1000000ULL;
    for (;;) {
        /* SMTO_BLOCK: messages sent to this thread wait until the send is over */
        if (!block) rt_queue_deliver_sent(me);
        pthread_mutex_lock(&g_q_mu);
        if (s->done) { pthread_mutex_unlock(&g_q_mu); break; }
        if (rt_monotonic_ns() >= deadline) {
            /* Timed out: as on Windows, the receiver still delivers it later (and frees it). */
            s->notify = true; s->from = NULL;
            pthread_mutex_unlock(&g_q_mu);
            if (timed_out) *timed_out = true;
            g_last_error = 1460; /* ERROR_TIMEOUT */
            return 0;
        }
        if (block || (!me->sent_h && !me->done_h)) {
            if (me->is_main) { pthread_mutex_unlock(&g_q_mu); rt_nsapp_ensure(); pthread_mutex_lock(&g_q_mu); }
            if (me->is_main && rt_platform_active()) {
                /* The main thread keeps AppKit's queue moving: worker threads may be waiting
                   on blocks queued with dispatch_sync. */
                me->waiting = true;
                pthread_mutex_unlock(&g_q_mu);
                rt_platform_pump(rt_monotonic_ns() + 5000000ULL);
                pthread_mutex_lock(&g_q_mu);
                me->waiting = false;
            } else {
                rt_cond_wait_until(&me->cv, &g_q_mu, RT_MIN(deadline, rt_monotonic_ns() + 50000000ULL));
            }
        }
        pthread_mutex_unlock(&g_q_mu);
    }
    uint64_t r = s->result;
    free(s);
    return r;
}

static uint64_t rt_msg_send(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, bool unicode) {
    return rt_msg_send_ex(hwnd, msg, wp, lp, unicode, 0xFFFFFFFFu, NULL, false);
}

/* System messages (below WM_USER) whose wParam or lParam points at the caller's memory. The
   asynchronous calls (PostMessage, PostThreadMessage, and SendNotifyMessage or
   SendMessageCallback to another thread's window) return before the receiver reads it, so, as
   on Windows, they refuse these with ERROR_MESSAGE_SYNC_ONLY. Returns true when `msg` is one.
   shortcut: the general window messages only; the string and rectangle messages of edit, list
   box and combo box controls still go through. Add them when a program posts one. */
static bool rt_msg_sync_only(uint32_t msg) {
    switch (msg) {
    case 0x0001: case 0x0081:            /* WM_CREATE, WM_NCCREATE */
    case 0x000C: case 0x000D:            /* WM_SETTEXT, WM_GETTEXT */
    case 0x0024: case 0x0083:            /* WM_GETMINMAXINFO, WM_NCCALCSIZE */
    case 0x002B: case 0x002C: case 0x002D: case 0x0039: /* WM_DRAWITEM, WM_MEASUREITEM, WM_DELETEITEM, WM_COMPAREITEM */
    case 0x0046: case 0x0047:            /* WM_WINDOWPOSCHANGING, WM_WINDOWPOSCHANGED */
    case 0x004A: case 0x004E: case 0x0053: /* WM_COPYDATA, WM_NOTIFY, WM_HELP */
    case 0x007C: case 0x007D:            /* WM_STYLECHANGING, WM_STYLECHANGED */
    case 0x0214: case 0x0216: case 0x0220: /* WM_SIZING, WM_MOVING, WM_MDICREATE */
        g_last_error = 1159; /* ERROR_MESSAGE_SYNC_ONLY */
        return true;
    default: return false;
    }
}

/* SendNotifyMessage / SendMessageCallback: no waiting for another thread's window. */
static bool rt_msg_send_notify(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, bool unicode, uint64_t cb, uint64_t data) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) { g_last_error = 1400; return false; }
    RtQueue *me = rt_myq();
    if (w->tid == me->tid) {
        uint64_t r = rt_wnd_deliver(hwnd, msg, wp, lp, unicode);
        if (cb) rt_gui_call4(cb, hwnd, msg, data, r);
        return true;
    }
    /* the runtime's own notifications are private messages, above WM_USER */
    if (rt_msg_sync_only(msg)) return false;
    RtQueue *tq = rt_queue_of(w->tid, true);
    RtSentMsg *s = (RtSentMsg *)rt_gui_xalloc(sizeof(RtSentMsg));
    s->hwnd = hwnd; s->msg = msg; s->wp = wp; s->lp = lp; s->unicode = unicode; s->notify = true;
    s->callback = cb; s->cb_data = data;
    if (cb) s->from = me; /* the completion runs on this thread */
    pthread_mutex_lock(&g_q_mu);
    if (tq->sent_t) tq->sent_t->next = s; else tq->sent_h = s;
    tq->sent_t = s;
    rt_queue_wake_locked(tq, 0x40u);
    pthread_mutex_unlock(&g_q_mu);
    return true;
}

/* ---- timers ---- */
typedef struct {
    bool used; uint64_t hwnd; uint64_t id; uint32_t tid; uint64_t proc;
    uint64_t interval_ns, due_ns; bool system;
} RtTimer;
#define RT_MAX_TIMERS 512
static RtTimer g_timers[RT_MAX_TIMERS];
static pthread_mutex_t g_timer_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_next_timer_id = 0x7F01;

static uint64_t rt_timer_set(uint64_t hwnd, uint64_t id, uint32_t ms, uint64_t proc, bool system) {
    if (hwnd && !rt_wnd(hwnd)) { g_last_error = 1400; return 0; }
    if (ms < 10) ms = 10;          /* USER_TIMER_MINIMUM */
    if (ms > 0x7FFFFFFF) ms = 0x7FFFFFFF;
    uint32_t tid = hwnd ? rt_wnd(hwnd)->tid : (uint32_t)rt_thread_id();
    uint64_t now = rt_monotonic_ns(), r = 0;
    pthread_mutex_lock(&g_timer_mu);
    for (int i = 0; i < RT_MAX_TIMERS && !r; i++) {
        RtTimer *t = &g_timers[i];
        /* a window's timer matches by ID; a windowless one by ID on the same thread */
        if (t->used && t->hwnd == hwnd && t->id == id && t->system == system && (hwnd || (id && t->tid == tid))) {
            t->interval_ns = (uint64_t)ms * 1000000ULL; t->due_ns = now + t->interval_ns; t->proc = proc;
            r = id;
        }
    }
    for (int i = 0; i < RT_MAX_TIMERS && !r; i++) {
        RtTimer *t = &g_timers[i];
        if (t->used) continue;
        t->used = true; t->hwnd = hwnd; t->tid = tid; t->proc = proc; t->system = system;
        /* With no window, Windows picks an ID of its own, unique among the windowless timers. */
        if (hwnd) t->id = id;
        else {
            bool taken;
            do {
                t->id = g_next_timer_id++;
                if (g_next_timer_id > 0xFFFFu) g_next_timer_id = 0x7F01;
                taken = false;
                for (int k = 0; k < RT_MAX_TIMERS; k++)
                    if (&g_timers[k] != t && g_timers[k].used && !g_timers[k].hwnd && g_timers[k].id == t->id) taken = true;
            } while (taken);
        }
        t->interval_ns = (uint64_t)ms * 1000000ULL; t->due_ns = now + t->interval_ns;
        r = t->id ? t->id : 1;
    }
    pthread_mutex_unlock(&g_timer_mu);
    if (!r) g_last_error = 1188;
    RtQueue *q = rt_queue_of(tid, true);
    pthread_mutex_lock(&g_q_mu); rt_queue_wake_locked(q, 0); pthread_mutex_unlock(&g_q_mu);
    return r;
}
static bool rt_timer_kill(uint64_t hwnd, uint64_t id, bool system) {
    bool r = false;
    pthread_mutex_lock(&g_timer_mu);
    for (int i = 0; i < RT_MAX_TIMERS; i++) {
        RtTimer *t = &g_timers[i];
        if (t->used && t->hwnd == hwnd && t->id == id && t->system == system) { t->used = false; r = true; }
    }
    pthread_mutex_unlock(&g_timer_mu);
    if (!r) g_last_error = 1402; /* ERROR_INVALID_TIMER_HANDLE */
    return r;
}
static void rt_timers_window_gone(uint64_t hwnd) {
    pthread_mutex_lock(&g_timer_mu);
    for (int i = 0; i < RT_MAX_TIMERS; i++) if (g_timers[i].used && g_timers[i].hwnd == hwnd) g_timers[i].used = false;
    pthread_mutex_unlock(&g_timer_mu);
}
/* Earliest timer due for this thread, or UINT64_MAX. */
static uint64_t rt_timer_next_due(uint32_t tid) {
    uint64_t d = UINT64_MAX;
    pthread_mutex_lock(&g_timer_mu);
    for (int i = 0; i < RT_MAX_TIMERS; i++) if (g_timers[i].used && g_timers[i].tid == tid && g_timers[i].due_ns < d) d = g_timers[i].due_ns;
    pthread_mutex_unlock(&g_timer_mu);
    return d;
}
static bool rt_timer_any(uint32_t tid) { return rt_timer_next_due(tid) != UINT64_MAX; }

/* ---- the caret ---- */
typedef struct { uint64_t hwnd; int x, y, w, h; int hide; bool on; uint64_t bitmap; uint64_t next_ns; uint32_t blink_ms; } RtCaret;
static RtCaret g_caret = { 0, 0, 0, 0, 0, 1, false, 0, 0, 530 };
static void rt_caret_toggle(void);
static void rt_caret_off(void) { if (g_caret.on) rt_caret_toggle(); }

/* ---- painting ---- */
static void rt_wnd_invalidate(RtWnd *w, const RtRect *rc, bool erase, bool children) {
    if (!w) return;
    RtRect client = rt_rect(0, 0, w->cr.r - w->cr.l, w->cr.b - w->cr.t);
    RtRect r = rc ? rt_rect_isect(*rc, client) : client;
    rt_wnd_lock();
    if (!rt_rect_empty(r)) {
        rt_rgn_add_rect(&w->upd, r);
        if (erase) w->upd_erase = true;
    }
    if (!rc || (rc && !rt_rect_empty(r))) w->upd_frame = w->upd_frame || !rc;
    if (children || !(w->style & WS_CLIPCHILDREN)) {
        for (int c = w->first_child; c >= 0; c = g_wnds[c].next_sibling) {
            RtWnd *ch = &g_wnds[c];
            if (!(ch->style & WS_VISIBLE)) continue;
            RtRect hit = rt_rect_isect(r, ch->wr);
            if (rt_rect_empty(hit)) continue;
            /* the part over the child's client area, in the child's client coordinates */
            RtRect local = rt_rect_offset(hit, -ch->cr.l, -ch->cr.t);
            rt_wnd_invalidate(ch, &local, erase, children);
            /* and its frame when the area reaches the non-client part */
            RtRect inner = rt_rect_isect(hit, ch->cr);
            if (inner.l != hit.l || inner.t != hit.t || inner.r != hit.r || inner.b != hit.b) ch->upd_frame = true;
        }
    }
    uint32_t tid = w->tid;
    rt_wnd_unlock();
    RtQueue *q = rt_queue_of(tid, true);
    pthread_mutex_lock(&g_q_mu); rt_queue_wake_locked(q, 0x20u); pthread_mutex_unlock(&g_q_mu);
}
static void rt_wnd_validate(RtWnd *w, const RtRect *rc) {
    rt_wnd_lock();
    if (rc) rt_rgn_sub_rect(&w->upd, *rc);
    else { w->upd.n = 0; w->upd_erase = false; }
    rt_wnd_unlock();
}

/* Visible region of `w` for drawing, in its client coordinates (or window coordinates). */
static void rt_wnd_vis_region(RtWnd *w, bool whole_window, RtRgn *out) {
    out->n = 0;
    if (!rt_wnd_visible(w)) return;
    RtRect area = whole_window ? rt_rect(0, 0, w->wr.r - w->wr.l, w->wr.b - w->wr.t)
                               : rt_rect(0, 0, w->cr.r - w->cr.l, w->cr.b - w->cr.t);
    rt_rgn_set_rect(out, area);
    /* this window's origin relative to its client (for whole_window) */
    int ox = whole_window ? (w->cr.l - w->wr.l) : 0, oy = whole_window ? (w->cr.t - w->wr.t) : 0;
    rt_wnd_lock();
    /* clip to every ancestor's client area */
    int ax = whole_window ? -(w->wr.l) : -(w->cr.l), ay = whole_window ? -(w->wr.t) : -(w->cr.t);
    RtWnd *c = w;
    int guard = 0;
    while (rt_wnd_is_child(c) && guard++ < 64) {
        RtWnd *p = rt_wnd(c->parent);
        if (!p) break;
        /* p's client area in w's coordinates: (0,0,pw,ph) shifted by ax, ay */
        RtRect pc = rt_rect(ax, ay, ax + (p->cr.r - p->cr.l), ay + (p->cr.b - p->cr.t));
        rt_rgn_and_rect(out, pc);
        /* siblings above c with WS_CLIPSIBLINGS on c */
        if (c->style & WS_CLIPSIBLINGS) {
            for (int s = c->prev_sibling; s >= 0; s = g_wnds[s].prev_sibling) {
                RtWnd *sw = &g_wnds[s];
                if (sw->style & WS_VISIBLE) rt_rgn_sub_rect(out, rt_rect_offset(sw->wr, ax, ay));
            }
        }
        ax -= p->cr.l; ay -= p->cr.t;
        c = p;
    }
    /* children, when this window clips them */
    if (w->style & WS_CLIPCHILDREN) {
        for (int ch = w->first_child; ch >= 0; ch = g_wnds[ch].next_sibling) {
            RtWnd *cw = &g_wnds[ch];
            if (cw->style & WS_VISIBLE) rt_rgn_sub_rect(out, rt_rect_offset(cw->wr, ox, oy));
        }
    }
    rt_wnd_unlock();
}

static void rt_screen_rect(RtRect *r); /* cocoa.c */

/* Window DCs: GetDC, GetWindowDC, BeginPaint. */
static uint64_t rt_wnd_get_dc(uint64_t hwnd, bool whole, const RtRgn *extra_clip, bool paint) {
    if (!hwnd || hwnd == g_desktop_hwnd) {
        /* The screen DC, which the desktop window's DC also is: drawing on it has nowhere to
           go, but reading metrics works. WindowFromDC gives the desktop window for both, and
           its visible region is the screen, in screen coordinates. */
        RtRect scr; rt_screen_rect(&scr);
        rt_gdi_lock();
        RtDC *dc; uint64_t h = rt_dc_new(RT_DC_INFO, &dc);
        if (dc) { dc->hwnd = g_desktop_hwnd; dc->dev_w = 1920; dc->dev_h = 1080; rt_rgn_set_rect(&dc->vis, scr); }
        rt_gdi_unlock();
        return h;
    }
    RtWnd *w = rt_wnd(hwnd);
    if (!w) { g_last_error = 1400; return 0; }
    RtWnd *top = rt_wnd_top(w);
    rt_gdi_lock();
    RtDC *dc;
    uint64_t h = rt_dc_new(RT_DC_WINDOW, &dc);
    if (!dc) { rt_gdi_unlock(); return 0; }
    dc->hwnd = hwnd;
    dc->whole_window = whole;
    dc->paint = paint;
    dc->surf = top ? top->surf : NULL;
    int ox, oy;
    if (whole) rt_wnd_window_origin_in_top(w, &ox, &oy);
    else rt_wnd_client_origin_in_top(w, &ox, &oy);
    dc->org_x = ox; dc->org_y = oy;
    dc->dev_w = whole ? w->wr.r - w->wr.l : w->cr.r - w->cr.l;
    dc->dev_h = whole ? w->wr.b - w->wr.t : w->cr.b - w->cr.t;
    rt_wnd_vis_region(w, whole, &dc->vis);
    if (extra_clip) rt_rgn_and(&dc->vis, extra_clip);
    if (w->font && rt_gdi_get(w->font, RT_GO_FONT)) { /* controls draw with their WM_SETFONT font */ }
    rt_gdi_unlock();
    return h;
}
static int rt_wnd_release_dc(uint64_t hwnd, uint64_t hdc) {
    (void)hwnd;
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    if (!dc || dc->kind != RT_DC_WINDOW) { rt_gdi_unlock(); return dc && dc->kind == RT_DC_INFO ? (rt_dc_free(hdc), 1) : 0; }
    rt_dc_free(hdc);
    rt_gdi_unlock();
    return 1;
}

/* PAINTSTRUCT: hdc 0, fErase 8, rcPaint 12, fRestore 28, fIncUpdate 32, rgbReserved 36 (72) */
static uint64_t rt_wnd_begin_paint(uint64_t hwnd, uint8_t *ps) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w || !ps) { g_last_error = w ? 87 : 1400; return 0; }
    if (g_caret.hwnd == hwnd) { rt_caret_off(); g_caret.hide++; }
    if (w->upd_frame) {
        w->upd_frame = false;
        rt_msg_send(hwnd, WM_NCPAINT, 1, 0, true);
        w = rt_wnd(hwnd);
        if (!w) return 0;
    }
    rt_wnd_lock();
    RtRgn upd; rt_rgn_init(&upd);
    rt_rgn_copy(&upd, &w->upd);
    bool erase = w->upd_erase;
    w->upd.n = 0; w->upd_erase = false; w->internal_paint = false;
    rt_wnd_unlock();
    RtRect bounds = rt_rgn_bounds(&upd);
    uint64_t hdc = rt_wnd_get_dc(hwnd, false, &upd, true);
    if (!hdc) {
        /* No DC (the GDI table is full): the window still needs this paint, together with
           anything invalidated meanwhile. */
        rt_wnd_lock();
        if ((w = rt_wnd(hwnd)) != NULL) { rt_rgn_add(&w->upd, &upd); w->upd_erase |= erase; }
        rt_wnd_unlock();
        rt_rgn_free(&upd);
        if (g_caret.hwnd == hwnd && g_caret.hide > 0) g_caret.hide--;
        memset(ps, 0, 72); /* EndPaint, which programs call anyway, then has nothing to undo */
        return 0;
    }
    rt_rgn_free(&upd);
    if (erase) erase = rt_msg_send(hwnd, WM_ERASEBKGND, hdc, 0, true) == 0;
    memset(ps, 0, 72);
    memcpy(ps, &hdc, 8);
    uint32_t fe = erase ? 1 : 0;
    memcpy(ps + 8, &fe, 4);
    rt_rect_write(ps + 12, bounds);
    return hdc;
}
static void rt_wnd_end_paint(uint64_t hwnd, const uint8_t *ps) {
    uint64_t hdc = 0;
    if (ps) { memcpy(&hdc, ps, 8); rt_wnd_release_dc(hwnd, hdc); }
    /* a failed BeginPaint left no DC and already showed the caret again */
    if (ps && !hdc) return;
    if (g_caret.hwnd == hwnd && g_caret.hide > 0) g_caret.hide--;
}

/* DefWindowProc's WM_ERASEBKGND: fill the update area with the class brush. */
static uint64_t rt_gui_default_erase(uint64_t hwnd, uint64_t hdc) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w) return 0;
    uint64_t br = rt_class_brush(w);
    if (!br) return 0;
    RtRect r = rt_rect(0, 0, w->cr.r - w->cr.l, w->cr.b - w->cr.t);
    rt_gdi_fill_rect(hdc, r, br);
    return 1;
}

/* The next window of this thread that needs WM_PAINT: parents before children. */
static uint64_t rt_find_paint_rec(int idx, uint32_t tid, uint64_t filter) {
    for (int i = idx; i >= 0; i = g_wnds[i].next_sibling) {
        RtWnd *w = &g_wnds[i];
        if (!(w->style & WS_VISIBLE)) continue;
        bool match = !filter || w->hwnd == filter || rt_wnd_is_descendant(w->hwnd, filter);
        if (w->minimized) {
            /* A minimized child (an MDI document's icon) still draws its title bar; nothing
               inside it paints, and a minimized top-level window has no frame to draw. */
            if (rt_wnd_is_child(w) && w->tid == tid && match && w->upd_frame && !w->redraw_off) return w->hwnd;
            continue;
        }
        if (w->tid == tid && match && (w->upd.n || w->internal_paint || w->upd_frame) && !w->redraw_off) return w->hwnd;
        uint64_t c = rt_find_paint_rec(w->first_child, tid, filter);
        if (c) return c;
    }
    return 0;
}
static uint64_t rt_find_paint(uint32_t tid, uint64_t filter) {
    rt_wnd_lock();
    uint64_t r = g_wnds ? rt_find_paint_rec(g_first_top, tid, filter) : 0;
    rt_wnd_unlock();
    return r;
}

/* ---- hooks ---- */
static uint64_t g_next_hook = 0x03000000ULL;
static uint64_t rt_hook_set(int type, uint64_t proc, uint64_t hmod, uint32_t tid, bool unicode) {
    if (type < -1 || type > 14 || !proc) { g_last_error = 1426; return 0; } /* ERROR_INVALID_HOOK_FILTER */
    RtHook *h = (RtHook *)rt_gui_xalloc(sizeof(RtHook));
    h->type = type; h->proc = proc; h->hmod = hmod; h->tid = tid ? tid : (uint32_t)rt_thread_id(); h->unicode = unicode;
    /* Low-level hooks (13, 14) are global and run on the installing thread. */
    pthread_mutex_lock(&g_q_mu);
    h->handle = ++g_next_hook;
    h->next = g_hooks;
    g_hooks = h;
    pthread_mutex_unlock(&g_q_mu);
    return h->handle;
}
static bool rt_hook_unset(uint64_t handle) {
    bool r = false;
    pthread_mutex_lock(&g_q_mu);
    for (RtHook *h = g_hooks; h; h = h->next) if (h->handle == handle && !h->dead) { h->dead = true; r = true; }
    pthread_mutex_unlock(&g_q_mu);
    if (!r) g_last_error = 1404; /* ERROR_INVALID_HOOK_HANDLE */
    return r;
}
/* The first live hook of `type` for this thread after `after` (NULL: the first). */
static RtHook *rt_hook_next(int type, RtHook *after) {
    uint32_t tid = (uint32_t)rt_thread_id();
    pthread_mutex_lock(&g_q_mu);
    RtHook *h = after ? after->next : g_hooks;
    /* Low-level hooks (13, 14) and WH_SYSMSGFILTER (6) are global: every thread runs them. */
    while (h && (h->dead || h->type != type || (type != 13 && type != 14 && type != 6 && h->tid != tid))) h = h->next;
    pthread_mutex_unlock(&g_q_mu);
    return h;
}
static _Thread_local int g_hook_depth = 0;
/* The hook procedure running on this thread, for CallNextHookEx, which Win32 lets name the
   hook with NULL. For an x86 procedure it also records the guest copy of lParam's structure
   (gui/x86.c), so the next hook gets the procedure's edits and the procedure gets the next
   hook's. */
typedef struct RtHookCtx {
    struct RtHookCtx *prev;
    RtHook *hook;
    uint64_t native_lp;
    const char *desc; /* x86: the structure's layout, NULL when lParam isn't converted */
    uint8_t *guest, *guest_orig;
    uint32_t guest_va;
} RtHookCtx;
static _Thread_local RtHookCtx *g_hook_ctx = NULL;
static uint64_t rt_hook_call(int type, int code, uint64_t wp, uint64_t lp, RtHook *after, bool *called) {
    RtHook *h = rt_hook_next(type, after);
    if (called) *called = h != NULL;
    if (!h || g_hook_depth > 8) return 0;
    RtHookCtx ctx = { g_hook_ctx, h, lp, NULL, NULL, NULL, 0 };
    g_hook_ctx = &ctx;
    g_hook_depth++;
#ifdef RT_ARCH_X86
    uint64_t r = rt_x86_call_hook(h->proc, type, code, wp, lp);
#else
    uint64_t r = rt_gui_call4(h->proc, (uint64_t)(int64_t)code, wp, lp, 0);
#endif
    g_hook_depth--;
    g_hook_ctx = ctx.prev;
    return r;
}
static bool rt_hook_any(int type) { return rt_hook_next(type, NULL) != NULL; }
static uint64_t rt_hook_cbt(int code, uint64_t wp, uint64_t lp) {
    if (!rt_hook_any(5)) return 0;
    return rt_hook_call(5, code, wp, lp, NULL, NULL);
}
static void rt_hook_callwndproc(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, bool unicode) {
    (void)unicode;
    if (!rt_hook_any(4)) return;
    uint64_t cwp[4] = { lp, wp, msg, hwnd }; /* CWPSTRUCT: lParam, wParam, message, hwnd */
    rt_hook_call(4, 0, 0, (uint64_t)(uintptr_t)cwp, NULL, NULL);
}
static void rt_hook_callwndprocret(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, uint64_t res, bool unicode) {
    (void)unicode;
    if (!rt_hook_any(12)) return;
    uint64_t cwpr[5] = { res, lp, wp, msg, hwnd }; /* CWPRETSTRUCT */
    rt_hook_call(12, 0, 0, (uint64_t)(uintptr_t)cwpr, NULL, NULL);
}

/* ---- focus, activation, capture ---- */
static uint64_t g_focus = 0, g_active = 0, g_capture = 0, g_foreground = 0;
static bool g_app_active = false;
static void rt_platform_make_key(RtWnd *w); /* cocoa.c */

static void rt_wnd_set_focus(uint64_t hwnd);

static void rt_wnd_activate(uint64_t hwnd, bool mouse) {
    RtWnd *w = rt_wnd(hwnd);
    if (w) { w = rt_wnd_top(w); hwnd = w->hwnd; }
    if (hwnd == g_active) return;
    if (w && (w->style & WS_DISABLED)) return;
    if (rt_hook_cbt(5, hwnd, 0)) return; /* HCBT_ACTIVATE */
    uint64_t old = g_active;
    if (old && rt_wnd(old)) {
        rt_msg_send(old, WM_NCACTIVATE, 0, 0, true);
        rt_msg_send(old, WM_ACTIVATE, 0, hwnd, true); /* WA_INACTIVE */
    }
    g_active = hwnd;
    g_foreground = hwnd;
    if (!g_app_active && hwnd) {
        g_app_active = true;
        uint64_t tops[512]; int n = rt_wnd_toplevels(tops, 512);
        for (int i = 0; i < n; i++) rt_msg_send(tops[i], WM_ACTIVATEAPP, 1, 0, true);
    }
    if (!hwnd) return;
    w = rt_wnd(hwnd);
    if (!w) return;
    rt_msg_send(hwnd, WM_NCACTIVATE, 1, 0, true);
    rt_msg_send(hwnd, WM_ACTIVATE, mouse ? 2 : 1, old, true);
    w = rt_wnd(hwnd);
    if (w) {
        rt_platform_make_key(w);
        /* DefWindowProc's WM_ACTIVATE puts the focus on the window, unless it already holds
           it or a child does (a dialog restores its focus control itself). */
        if (!g_focus || !rt_wnd_is_descendant(g_focus, hwnd)) {
            if (!w->minimized && !w->is_dialog) rt_wnd_set_focus(hwnd);
        }
    }
}

static void rt_wnd_set_focus(uint64_t hwnd) {
    if (hwnd == g_focus) return;
    RtWnd *w = rt_wnd(hwnd);
    if (hwnd && !w) return;
    if (w && (w->style & WS_DISABLED)) return;
    if (rt_hook_cbt(9, hwnd, g_focus)) return; /* HCBT_SETFOCUS */
    if (w) {
        RtWnd *top = rt_wnd_top(w);
        if (top && top->hwnd != g_active) rt_wnd_activate(top->hwnd, false);
    }
    uint64_t old = g_focus;
    g_focus = hwnd;
    if (old && rt_wnd(old)) rt_msg_send(old, WM_KILLFOCUS, hwnd, 0, true);
    if (hwnd && rt_wnd(hwnd) && g_focus == hwnd) rt_msg_send(hwnd, WM_SETFOCUS, old, 0, true);
}

static void rt_wnd_set_capture(uint64_t hwnd) {
    uint64_t old = g_capture;
    g_capture = hwnd;
    if (old && old != hwnd && rt_wnd(old)) rt_msg_send(old, WM_CAPTURECHANGED, 0, hwnd, true);
}

/* Focus and capture leave a window that goes away. */
static void rt_input_window_gone(uint64_t hwnd) {
    if (g_capture && rt_wnd_is_descendant(g_capture, hwnd)) g_capture = 0;
    if (g_focus && rt_wnd_is_descendant(g_focus, hwnd)) {
        RtWnd *w = rt_wnd(hwnd);
        g_focus = (w && rt_wnd_is_child(w)) ? w->parent : 0;
    }
    if (g_active == hwnd) {
        RtWnd *w = rt_wnd(hwnd);
        uint64_t owner = w ? w->owner : 0;
        g_active = 0;
        if (owner && rt_wnd(owner)) rt_wnd_activate(owner, false);
    }
    if (g_caret.hwnd == hwnd) g_caret.hwnd = 0;
}
static void rt_wnd_focus_after_hide(RtWnd *w) {
    if (!w) return;
    if (g_focus && rt_wnd_is_descendant(g_focus, w->hwnd)) {
        if (rt_wnd_is_child(w)) rt_wnd_set_focus(w->parent);
        else g_focus = 0;
    }
    if (!rt_wnd_is_child(w) && g_active == w->hwnd) {
        g_active = 0;
        if (w->owner && rt_wnd(w->owner) && rt_wnd_visible(rt_wnd(w->owner))) rt_wnd_activate(w->owner, false);
    }
}

/* ---- keyboard state ----
   g_keys_async follows the keyboard as AppKit reports it (GetAsyncKeyState); g_keys follows
   the input messages the thread has retrieved (GetKeyState, GetKeyboardState), as on Windows. */
static uint8_t g_keys_async[256];
static uint8_t g_keys[256];
static void rt_key_set_in(uint8_t *k, uint32_t vk, bool down) {
    vk &= 0xFF;
    if (down) { if (!(k[vk] & 0x80)) k[vk] ^= 0x01; k[vk] |= 0x80; }
    else k[vk] &= (uint8_t)~0x80;
    /* left/right variants feed the generic keys */
    if (vk == 0xA0 || vk == 0xA1) k[0x10] = (uint8_t)((k[0x10] & 1) | ((k[0xA0] | k[0xA1]) & 0x80));
    if (vk == 0xA2 || vk == 0xA3) k[0x11] = (uint8_t)((k[0x11] & 1) | ((k[0xA2] | k[0xA3]) & 0x80));
    if (vk == 0xA4 || vk == 0xA5) k[0x12] = (uint8_t)((k[0x12] & 1) | ((k[0xA4] | k[0xA5]) & 0x80));
}
static void rt_key_set(uint32_t vk, bool down) { rt_key_set_in(g_keys_async, vk, down); }
static int16_t rt_key_state(int vk) {
    uint8_t s = g_keys[vk & 0xFF];
    return (int16_t)(((s & 0x80) ? 0x8000 : 0) | (s & 1));
}
/* A retrieved input message updates the thread's key state. */
static void rt_input_key_update(uint32_t msg, uint64_t wp) {
    switch (msg) {
    case WM_KEYDOWN: case WM_SYSKEYDOWN: rt_key_set_in(g_keys, (uint32_t)wp, true); break;
    case WM_KEYUP: case WM_SYSKEYUP: rt_key_set_in(g_keys, (uint32_t)wp, false); break;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: rt_key_set_in(g_keys, 1, true); break;
    case WM_LBUTTONUP: rt_key_set_in(g_keys, 1, false); break;
    case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK: rt_key_set_in(g_keys, 2, true); break;
    case WM_RBUTTONUP: rt_key_set_in(g_keys, 2, false); break;
    case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: rt_key_set_in(g_keys, 4, true); break;
    case WM_MBUTTONUP: rt_key_set_in(g_keys, 4, false); break;
    default: break;
    }
}
static uint32_t rt_mouse_key_flags(void) {
    uint32_t f = 0;
    const uint8_t *k = g_keys_async;
    if (k[1] & 0x80) f |= 0x1;   /* MK_LBUTTON */
    if (k[2] & 0x80) f |= 0x2;   /* MK_RBUTTON */
    if (k[0x10] & 0x80) f |= 0x4;/* MK_SHIFT */
    if (k[0x11] & 0x80) f |= 0x8;/* MK_CONTROL */
    if (k[4] & 0x80) f |= 0x10;  /* MK_MBUTTON */
    return f;
}

/* Characters typed with a WM_KEYDOWN, for TranslateMessage (from AppKit's text input). */
typedef struct { uint32_t vk; uint64_t lp; uint16_t chars[8]; int n; bool sys; bool dead; } RtKeyChars;
static RtKeyChars g_keychars[32];
static int g_keychars_n = 0;
static pthread_mutex_t g_keychars_mu = PTHREAD_MUTEX_INITIALIZER;
static void rt_keychars_push(uint32_t vk, uint64_t lp, const uint16_t *chars, int n, bool sys, bool dead) {
    pthread_mutex_lock(&g_keychars_mu);
    if (g_keychars_n == 32) { memmove(g_keychars, g_keychars + 1, sizeof(RtKeyChars) * 31); g_keychars_n--; }
    RtKeyChars *k = &g_keychars[g_keychars_n++];
    k->vk = vk; k->lp = lp; k->n = RT_MIN(n, 8); k->sys = sys; k->dead = dead;
    memcpy(k->chars, chars, sizeof(uint16_t) * (size_t)k->n);
    pthread_mutex_unlock(&g_keychars_mu);
}
static bool rt_keychars_take(uint32_t vk, uint64_t lp, RtKeyChars *out) {
    bool r = false;
    pthread_mutex_lock(&g_keychars_mu);
    for (int i = 0; i < g_keychars_n; i++) {
        if (g_keychars[i].vk == vk && g_keychars[i].lp == lp) {
            *out = g_keychars[i];
            memmove(g_keychars + i, g_keychars + i + 1, sizeof(RtKeyChars) * (size_t)(g_keychars_n - i - 1));
            g_keychars_n--;
            r = true;
            break;
        }
    }
    pthread_mutex_unlock(&g_keychars_mu);
    return r;
}
static int rt_vk_to_unicode(uint32_t vk, uint32_t scan, const uint8_t *state, uint16_t *out, int cap, bool *dead); /* cocoa.c / sys.c */

/* TranslateMessage. */
static bool rt_translate_message(const uint8_t *m) {
    uint64_t hwnd, wp, lp; uint32_t msg;
    memcpy(&hwnd, m, 8); memcpy(&msg, m + 8, 4); memcpy(&wp, m + 16, 8); memcpy(&lp, m + 24, 8);
    if (msg != WM_KEYDOWN && msg != WM_SYSKEYDOWN) return false;
    bool sys = msg == WM_SYSKEYDOWN;
    RtKeyChars kc;
    uint16_t chars[8]; int n = 0; bool dead = false;
    if (rt_keychars_take((uint32_t)wp, lp, &kc)) { n = kc.n; memcpy(chars, kc.chars, sizeof(uint16_t) * (size_t)n); dead = kc.dead; }
    else n = rt_vk_to_unicode((uint32_t)wp, (uint32_t)((lp >> 16) & 0x1FF), g_keys, chars, 8, &dead);
    for (int i = 0; i < n; i++) {
        uint32_t cm = dead ? (sys ? WM_SYSDEADCHAR : WM_DEADCHAR) : (sys ? WM_SYSCHAR : WM_CHAR);
        RtWnd *w = rt_wnd(hwnd);
        if (w) rt_msg_post_to(rt_queue_of(w->tid, true), hwnd, cm, chars[i], lp, false);
    }
    return n > 0;
}

/* ---- retrieving messages ---- */
#define RT_PM_REMOVE 0x1u
#define RT_PM_NOYIELD 0x2u

/* Whether a queued message for `hwnd` matches a GetMessage/PeekMessage window filter. */
static bool rt_filter_hwnd(uint64_t filter, uint64_t hwnd) {
    if (!filter) return true;
    if (filter == (uint64_t)-1) return hwnd == 0;
    return hwnd == filter || rt_wnd_is_descendant(hwnd, filter);
}
static bool rt_filter_msg(uint32_t lo, uint32_t hi, uint32_t msg) {
    if (lo == 0 && hi == 0) return true;
    if (lo <= hi) return msg >= lo && msg <= hi;
    return msg >= lo || msg <= hi; /* a reversed range matches outside it */
}

static void rt_write_msg(uint8_t *out, uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp, uint32_t time, int32_t x, int32_t y) {
    /* MSG: hwnd 0, message 8, wParam 16, lParam 24, time 32, pt 36 (48 bytes with lPrivate) */
    memset(out, 0, 48);
    memcpy(out, &hwnd, 8); memcpy(out + 8, &msg, 4); memcpy(out + 16, &wp, 8); memcpy(out + 24, &lp, 8);
    memcpy(out + 32, &time, 4); memcpy(out + 36, &x, 4); memcpy(out + 40, &y, 4);
}

static RtQMsg *rt_take_from(RtQMsg **h, RtQMsg **t, uint64_t fh, uint32_t lo, uint32_t hi, bool remove) {
    RtQMsg *prev = NULL;
    for (RtQMsg *m = *h; m; prev = m, m = m->next) {
        if (!rt_filter_hwnd(fh, m->hwnd) || !rt_filter_msg(lo, hi, m->msg)) continue;
        if (remove) {
            if (prev) prev->next = m->next; else *h = m->next;
            if (*t == m) *t = prev;
            m->next = NULL;
        }
        return m;
    }
    return NULL;
}

static void rt_caret_tick(void);
static bool rt_gui_headless(void);

/* One pass of PeekMessage: true when *out holds a message. */
static bool rt_peek_once(RtQueue *q, uint8_t *out, uint64_t fh, uint32_t lo, uint32_t hi, uint32_t flags) {
    bool remove = (flags & RT_PM_REMOVE) != 0;
    uint32_t qs = flags >> 16; /* PM_QS_* */
    rt_queue_deliver_sent(q);
    pthread_mutex_lock(&g_q_mu);
    /* What is queued now is no longer new (GetQueueStatus, MsgWaitForMultipleObjects); only a
       read without filters clears QS_ALLPOSTMESSAGE. */
    q->qs_new &= (fh || lo || hi) ? 0x100u : 0u;
    RtQMsg *m = NULL;
    if (!qs || (qs & 0x8u)) m = rt_take_from(&q->post_h, &q->post_t, fh, lo, hi, remove);
    /* WM_QUIT comes back whatever range and window the call filters on */
    if (!m && q->quit && (!qs || (qs & 0x8u))) {
        if (remove) q->quit = false;
        rt_write_msg(out, 0, WM_QUIT, (uint64_t)(int64_t)q->quit_code, 0, rt_msg_now(), g_cursor_x, g_cursor_y);
        pthread_mutex_unlock(&g_q_mu);
        return true;
    }
    if (!m && (!qs || (qs & 0x7u))) m = rt_take_from(&q->in_h, &q->in_t, fh, lo, hi, remove);
    if (m) {
        rt_write_msg(out, m->hwnd, m->msg, m->wp, m->lp, m->time, m->x, m->y);
        q->msg_time = m->time; q->msg_x = m->x; q->msg_y = m->y;
        if (remove) free(m);
        pthread_mutex_unlock(&g_q_mu);
        return true;
    }
    pthread_mutex_unlock(&g_q_mu);
    if ((!qs || (qs & 0x20u)) && rt_filter_msg(lo, hi, WM_PAINT)) {
        uint64_t ph = rt_find_paint(q->tid, (fh == (uint64_t)-1) ? (uint64_t)-1 : fh);
        if (ph && fh != (uint64_t)-1) {
            rt_write_msg(out, ph, WM_PAINT, 0, 0, rt_msg_now(), g_cursor_x, g_cursor_y);
            return true;
        }
    }
    if ((!qs || (qs & 0x10u)) && (rt_filter_msg(lo, hi, WM_TIMER) || rt_filter_msg(lo, hi, 0x118u))) {
        uint64_t now = rt_monotonic_ns();
        pthread_mutex_lock(&g_timer_mu);
        RtTimer *best = NULL;
        for (int i = 0; i < RT_MAX_TIMERS; i++) {
            RtTimer *t = &g_timers[i];
            if (!t->used || t->tid != q->tid || t->due_ns > now || !rt_filter_hwnd(fh, t->hwnd)) continue;
            if (!best || t->due_ns < best->due_ns) best = t;
        }
        if (best) {
            uint64_t hw = best->hwnd, id = best->id, proc = best->proc;
            uint32_t m2 = best->system ? 0x118u : WM_TIMER; /* WM_SYSTIMER */
            if (remove) best->due_ns = now + best->interval_ns;
            pthread_mutex_unlock(&g_timer_mu);
            rt_write_msg(out, hw, m2, id, proc, rt_msg_now(), g_cursor_x, g_cursor_y);
            return true;
        }
        pthread_mutex_unlock(&g_timer_mu);
    }
    return false;
}

/* Whether the queue holds something a GetMessage with these filters takes (g_q_mu held): sent
   messages and completions always count, posted and input messages only when they match. */
static bool rt_queue_ready_locked(RtQueue *q, uint64_t fh, uint32_t lo, uint32_t hi) {
    if (q->sent_h || q->done_h || q->quit) return true;
    return rt_take_from(&q->post_h, &q->post_t, fh, lo, hi, false) || rt_take_from(&q->in_h, &q->in_t, fh, lo, hi, false);
}

/* Wait until something may be ready for this thread, or until `deadline`. Messages the filters
   leave out don't end the wait, so the main thread keeps reading AppKit events for the ones they
   take. */
static void rt_queue_wait(RtQueue *q, uint64_t deadline, uint64_t fh, uint32_t lo, uint32_t hi) {
    uint64_t t = rt_timer_next_due(q->tid);
    /* the caret's next blink, when it shows and this thread blinks it (rt_caret_tick) */
    if (g_caret.hwnd && !g_caret.hide && g_caret.next_ns && g_caret.next_ns < t) {
        RtWnd *cw = rt_wnd(g_caret.hwnd);
        if (cw && cw->tid == q->tid) t = g_caret.next_ns;
    }
    if (t < deadline) deadline = t;
    /* AppKit starts when the main thread first waits: a worker creating the first window waits
       for the main thread to run AppKit's queue */
    if (q->is_main) rt_nsapp_ensure();
    if (q->is_main && rt_platform_active()) {
        pthread_mutex_lock(&g_q_mu);
        bool pending = rt_queue_ready_locked(q, fh, lo, hi);
        q->waiting = !pending;
        pthread_mutex_unlock(&g_q_mu);
        if (!pending) rt_platform_pump(deadline);
        pthread_mutex_lock(&g_q_mu); q->waiting = false; pthread_mutex_unlock(&g_q_mu);
        return;
    }
    pthread_mutex_lock(&g_q_mu);
    if (!rt_queue_ready_locked(q, fh, lo, hi)) {
        q->waiting = true;
        rt_cond_wait_until(&q->cv, &g_q_mu, deadline == UINT64_MAX ? rt_monotonic_ns() + 1000000000ULL : deadline);
        q->waiting = false;
    }
    pthread_mutex_unlock(&g_q_mu);
}

/* Headless runs (CI, ROSETTOST_HEADLESS_GUI): with nothing left to do and no timer that will
   wake the thread, ask the top-level windows to close, so the app ends through its own code. */
static bool rt_headless_idle_close(RtQueue *q) {
    if (rt_timer_any(q->tid)) return false;
    uint64_t tops[512]; int n = rt_wnd_toplevels(tops, 512);
    static uint64_t asked[64]; static int nasked = 0;
    for (int i = 0; i < n; i++) {
        RtWnd *w = rt_wnd(tops[i]);
        if (!w || w->tid != q->tid) continue;
        bool done = false;
        for (int k = 0; k < nasked; k++) if (asked[k] == tops[i]) done = true;
        if (done) continue;
        if (nasked < 64) asked[nasked++] = tops[i];
        rt_msg_post(tops[i], WM_CLOSE, 0, 0);
        return true;
    }
    return false;
}

static bool rt_get_message(uint8_t *out, uint64_t fh, uint32_t lo, uint32_t hi) {
    RtQueue *q = rt_myq();
    int idle_rounds = 0;
    for (;;) {
        rt_caret_tick();
        if (rt_peek_once(q, out, fh, lo, hi, RT_PM_REMOVE)) {
            uint32_t m; memcpy(&m, out + 8, 4);
            uint64_t wp; memcpy(&wp, out + 16, 8);
            rt_input_key_update(m, wp);
            if (rt_hook_any(3)) rt_hook_call(3, 0, 1, (uint64_t)(uintptr_t)out, NULL, NULL); /* WH_GETMESSAGE, PM_REMOVE */
            memcpy(&m, out + 8, 4);
            return m != WM_QUIT;
        }
        if (rt_gui_headless() || !(q->is_main && rt_platform_active())) {
            if (rt_gui_headless() && q->is_main) {
                /* shortcut: "idle" is one second with nothing queued for this thread, which a
                   worker that takes longer to post its result would cut short; give headless
                   runs an explicit end signal if an app needs longer. */
                if (++idle_rounds > 50 && !rt_headless_idle_close(q)) {
                    uint64_t tops[512]; int n = rt_wnd_toplevels(tops, 512), mine = 0;
                    for (int i = 0; i < n; i++) { RtWnd *w = rt_wnd(tops[i]); if (w && w->tid == q->tid) mine++; }
                    if (!mine && !rt_timer_any(q->tid)) { rt_write_msg(out, 0, WM_QUIT, 0, 0, rt_msg_now(), 0, 0); return false; }
                }
            }
        }
        rt_queue_wait(q, rt_gui_headless() && q->is_main ? rt_monotonic_ns() + 20000000ULL : UINT64_MAX, fh, lo, hi);
    }
}

static bool rt_peek_message(uint8_t *out, uint64_t fh, uint32_t lo, uint32_t hi, uint32_t flags) {
    RtQueue *q = rt_myq();
    rt_caret_tick();
    if (q->is_main) rt_nsapp_ensure();
    if (q->is_main && rt_platform_active()) rt_platform_pump(0);
    if (rt_peek_once(q, out, fh, lo, hi, flags)) {
        uint32_t m; memcpy(&m, out + 8, 4);
        uint64_t wp; memcpy(&wp, out + 16, 8);
        if (flags & RT_PM_REMOVE) rt_input_key_update(m, wp);
        if (rt_hook_any(3)) rt_hook_call(3, 0, flags & RT_PM_REMOVE, (uint64_t)(uintptr_t)out, NULL, NULL);
        return true;
    }
    return false;
}

/* WaitMessage: until a message is there, or one another thread sent (a non-queued message) has
   been delivered. rt_queue_wait also returns without either (its fallback deadline, a caret
   blink, a wake for another reason), so it loops.
   shortcut: a message PeekMessage(PM_NOREMOVE) already saw ends the wait at once, where Windows
   waits for a new one. Upgrade with a wait on the queue's new-input bits (qs_new). */
static void rt_wait_message(void) {
    RtQueue *q = rt_myq();
    uint8_t tmp[48];
    for (;;) {
        rt_caret_tick();
        /* rt_peek_once delivers sent messages first, which its result doesn't report */
        uint64_t runs = q->sent_runs;
        if (rt_peek_once(q, tmp, 0, 0, 0, 0) || q->sent_runs != runs) return;
        rt_queue_wait(q, UINT64_MAX, 0, 0, 0);
    }
}

/* GetQueueStatus / GetInputState. `clear`: the "new" bits it reports stop being new. */
static uint32_t rt_queue_status_ex(uint32_t flags, bool clear) {
    RtQueue *q = rt_myq();
    rt_queue_deliver_sent(q);
    pthread_mutex_lock(&g_q_mu);
    uint32_t cur = 0;
    if (q->post_h) cur |= 0x8u | 0x100u;
    for (RtQMsg *m = q->in_h; m; m = m->next) {
        if (m->msg >= WM_KEYDOWN && m->msg <= WM_UNICHAR) cur |= 0x1u;
        else if (m->msg == WM_MOUSEMOVE) cur |= 0x2u;
        else cur |= 0x4u;
    }
    if (q->sent_h) cur |= 0x40u;
    uint32_t nw = q->qs_new;
    if (clear) q->qs_new &= ~flags;
    pthread_mutex_unlock(&g_q_mu);
    if (rt_find_paint(q->tid, 0)) cur |= 0x20u;
    if (rt_timer_next_due(q->tid) <= rt_monotonic_ns()) cur |= 0x10u;
    return ((cur & flags) << 16) | (nw & flags); /* high word: in the queue; low word: new since the last call */
}
static uint32_t rt_queue_status(uint32_t flags) { return rt_queue_status_ex(flags, true); }

/* ROSETTOST_GUI_DUMP=<dir>: after each WM_PAINT, write the top-level window's surface to
   <dir>/<hwnd>.ppm, a debugging aid that also works headless. */
static void rt_gui_dump_surface(uint64_t hwnd) {
    static const char *dir = (const char *)1;
    if (dir == (const char *)1) dir = getenv("ROSETTOST_GUI_DUMP");
    if (!dir || !*dir) return;
    RtWnd *w = rt_wnd(hwnd);
    RtWnd *top = w ? rt_wnd_top(w) : NULL;
    if (!top || !top->surf) return;
    char path[1024];
    snprintf(path, sizeof(path), "%s/%llx.ppm", dir, (unsigned long long)top->hwnd);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    RtSurf *s = top->surf;
    pthread_mutex_lock(&s->mu);
    fprintf(f, "P6\n%d %d\n255\n", s->w, s->h);
    for (int y = 0; y < s->h; y++) {
        const uint32_t *row = rt_surf_row(s, y);
        for (int x = 0; x < s->w; x++) { uint8_t px[3] = { (uint8_t)(row[x] >> 16), (uint8_t)(row[x] >> 8), (uint8_t)row[x] }; fwrite(px, 1, 3, f); }
    }
    pthread_mutex_unlock(&s->mu);
    fclose(f);
}

/* DispatchMessage */
static uint64_t rt_dispatch_message(const uint8_t *m, bool unicode) {
    uint64_t hwnd, wp, lp; uint32_t msg;
    memcpy(&hwnd, m, 8); memcpy(&msg, m + 8, 4); memcpy(&wp, m + 16, 8); memcpy(&lp, m + 24, 8);
    if ((msg == WM_TIMER || msg == 0x118u) && lp) return rt_gui_call4(lp, hwnd, msg, wp, rt_msg_now());
    RtWnd *w = rt_wnd(hwnd);
    if (!w) { if (hwnd) g_last_error = 1400; return 0; }
    if (msg == WM_PAINT) {
        RT_GUI_TRACE("WM_PAINT hwnd=%llx upd=%d rects bounds=(%d,%d,%d,%d)", (unsigned long long)hwnd, w->upd.n, rt_rgn_bounds(&w->upd).l, rt_rgn_bounds(&w->upd).t, rt_rgn_bounds(&w->upd).r, rt_rgn_bounds(&w->upd).b);
        /* As on Windows, WM_PAINT repeats until the handler validates the update region (with
           BeginPaint, ValidateRect or DefWindowProc); an invalidation that arrives while the
           handler runs stays for the next WM_PAINT. */
        if (w->internal_paint && !w->upd.n) w->internal_paint = false;
        uint64_t r = rt_wnd_deliver(hwnd, msg, wp, lp, unicode);
        w = rt_wnd(hwnd);
        if (w && w->upd_frame) { w->upd_frame = false; rt_msg_send(hwnd, WM_NCPAINT, 1, 0, true); }
        rt_gui_dump_surface(hwnd);
        return r;
    }
    return rt_wnd_deliver(hwnd, msg, wp, lp, unicode);
}

/* UpdateWindow / RedrawWindow(RDW_UPDATENOW): paint now. */
#define RT_WM_UPDATE_NOW 0x7FFE0010u /* private: UpdateWindow for another thread's window */
static void rt_wnd_update_now(uint64_t hwnd, bool children) {
    RtWnd *w = rt_wnd(hwnd);
    if (!w || !rt_wnd_visible(w)) return;
    /* the window procedure paints on the window's own thread, which the caller waits for */
    if (w->tid != (uint32_t)rt_thread_id()) { rt_msg_send(hwnd, RT_WM_UPDATE_NOW, children, 0, true); return; }
    if (w->upd_frame && !w->upd.n) { w->upd_frame = false; rt_msg_send(hwnd, WM_NCPAINT, 1, 0, true); }
    w = rt_wnd(hwnd);
    if (w && (w->upd.n || w->internal_paint)) {
        uint8_t m[48];
        rt_write_msg(m, hwnd, WM_PAINT, 0, 0, rt_msg_now(), 0, 0);
        rt_dispatch_message(m, true);
    }
    if (!children) return;
    uint64_t kids[1024];
    int n = rt_wnd_children(hwnd, kids, 1024, false);
    for (int i = 0; i < n; i++) rt_wnd_update_now(kids[i], true);
}

/* ---- default handlers used by DefWindowProc ---- */
static uint64_t rt_def_nc_hittest(RtWnd *w, int x, int y) {
    /* x, y are screen coordinates */
    int sx = 0, sy = 0;
    rt_wnd_client_to_screen(w, &sx, &sy);
    int cx = x - sx, cy = y - sy;
    int cw = w->cr.r - w->cr.l, ch = w->cr.b - w->cr.t;
    if (cx >= 0 && cy >= 0 && cx < cw && cy < ch) return 1; /* HTCLIENT */
    /* window rectangle in client coordinates */
    int wl = w->wr.l - w->cr.l, wt = w->wr.t - w->cr.t, wr = w->wr.r - w->cr.l, wb = w->wr.b - w->cr.t;
    if (cx < wl || cy < wt || cx >= wr || cy >= wb) return 0; /* HTNOWHERE */
    if (rt_wnd_is_child(w)) {
        /* a child's own title bar and sizing border */
        int h = rt_wnd_child_nc_hit(w, cx - wl, cy - wt);
        if (h) return (uint64_t)h;
    }
    if ((w->style & WS_VSCROLL) && cx >= cw && cy < ch) return 7;  /* HTVSCROLL */
    if ((w->style & WS_HSCROLL) && cy >= ch && cx < cw) return 6;  /* HTHSCROLL */
    if ((w->style & WS_VSCROLL) && (w->style & WS_HSCROLL) && cx >= cw && cy >= ch) return 4; /* HTSIZE (the corner) */
    if (cy < 0 && !rt_wnd_is_child(w) && w->caption_h) return 2; /* HTCAPTION */
    return 18; /* HTBORDER */
}

static void rt_platform_set_cursor(uint64_t hcur); /* cocoa.c */
static uint64_t g_cursor_cur = 0;
static int g_cursor_show = 0;
static uint64_t rt_def_set_cursor(RtWnd *w, uint64_t lp) {
    uint16_t hit = RT_LOWORD(lp);
    if (rt_wnd_is_child(w)) {
        if (rt_msg_send(w->parent, WM_SETCURSOR, w->hwnd, lp, true)) return 1;
    }
    if (hit == 1) {
        uint64_t cur = g_classes[w->cls].cursor;
        if (cur) { g_cursor_cur = cur; rt_platform_set_cursor(cur); }
        return 0;
    }
    /* outside the client area: the arrow, or the sizing arrows over a sizing border
       (HTLEFT ... HTBOTTOMRIGHT: IDC_SIZEWE, IDC_SIZENS, IDC_SIZENWSE, IDC_SIZENESW) */
    static const uint16_t sizing[8] = { 32644, 32644, 32645, 32642, 32643, 32645, 32643, 32642 };
    uint64_t arrow = 0x05000000ULL | (hit >= 10 && hit <= 17 ? sizing[hit - 10] : 32512u);
    g_cursor_cur = arrow; rt_platform_set_cursor(arrow);
    return 0;
}

static void rt_child_frame_track(RtWnd *w, int how, int x0, int y0); /* controls.c */
static uint64_t rt_def_sys_command(RtWnd *w, uint64_t wp, uint64_t lp) {
    switch (wp & 0xFFF0u) {
    case 0xF060: rt_msg_post(w->hwnd, WM_CLOSE, 0, 0); return 0;   /* SC_CLOSE (posted, as from the frame) */
    case 0xF020: rt_wnd_show(w, 6); return 0;                      /* SC_MINIMIZE */
    case 0xF030: rt_wnd_show(w, 3); return 0;                      /* SC_MAXIMIZE */
    case 0xF120: rt_wnd_show(w, 9); return 0;                      /* SC_RESTORE */
    /* SC_MOVE from the title bar (HTCAPTION in the low bits) and SC_SIZE from a border
       (WMSZ_LEFT ... WMSZ_BOTTOMRIGHT) drag a child window; a top-level one AppKit drags.
       shortcut: the system menu's keyboard Move and Size do nothing; add the arrow-key loop
       when an app's documents are moved from the keyboard. */
    case 0xF010:                                                    /* SC_MOVE */
        if ((wp & 0xFu) == 2 && rt_wnd_is_child(w) && !w->maximized) rt_child_frame_track(w, 0, RT_GET_X_LPARAM(lp), RT_GET_Y_LPARAM(lp));
        return 0;
    case 0xF000:                                                    /* SC_SIZE */
        if ((wp & 0xFu) >= 1 && (wp & 0xFu) <= 8 && rt_wnd_is_child(w) && !w->maximized && !w->minimized)
            rt_child_frame_track(w, (int)(wp & 0xFu), RT_GET_X_LPARAM(lp), RT_GET_Y_LPARAM(lp));
        return 0;
    default: return 0;
    }
}

static uint64_t rt_def_key(RtWnd *w, uint32_t msg, uint64_t wp, uint64_t lp) {
    (void)lp;
    if (msg == WM_SYSKEYDOWN && wp == 0x73 && (lp & (1u << 29))) { /* Alt+F4 */
        RtWnd *top = rt_wnd_top(w);
        if (top) rt_msg_send(top->hwnd, WM_SYSCOMMAND, 0xF060, 0, true);
    }
    return 0;
}

/* ---- the caret ---- */
static void rt_caret_toggle(void) {
    RtWnd *w = rt_wnd(g_caret.hwnd);
    if (!w || !rt_wnd_visible(w)) { g_caret.on = false; return; }
    uint64_t hdc = rt_wnd_get_dc(g_caret.hwnd, false, NULL, false);
    if (!hdc) return;
    /* A bitmap caret is XORed onto the window (SRCINVERT): its black pixels change nothing. */
    uint64_t mem = 0;
    if (g_caret.bitmap > 1) {
        mem = rt_gdi_create_compatible_dc(hdc);
        if (mem && !rt_gdi_select(mem, g_caret.bitmap)) { rt_gdi_lock(); rt_dc_free(mem); rt_gdi_unlock(); mem = 0; }
    }
    rt_gdi_lock();
    RtDC *dc = rt_dc_get(hdc);
    if (dc) {
        RtRect r = rt_rect(g_caret.x, g_caret.y, g_caret.x + RT_MAX(1, g_caret.w), g_caret.y + RT_MAX(1, g_caret.h));
        RtDC *src = mem ? rt_dc_get(mem) : NULL;
        if (src) {
            rt_gdi_stretch_blt(dc, r.l, r.t, r.r - r.l, r.b - r.t, src, 0, 0, r.r - r.l, r.b - r.t, 0x00660046u);
        } else if (g_caret.bitmap == 1) {
            /* a gray caret: invert every other pixel */
            for (int y = r.t; y < r.b; y++) for (int x = r.l; x < r.r; x++) if (((x + y) & 1) == 0) {
                RtRect p = rt_rect(x, y, x + 1, y + 1);
                RtDC *d = dc; RtPaint pt; memset(&pt, 0, sizeof(pt)); pt.kind = 1; pt.color = 0xFFFFFFu; pt.scale = 1;
                rt_fill_px(d, rt_dc_dev_to_px(d, p), &pt, 7);
            }
        } else {
            RtPaint pt; memset(&pt, 0, sizeof(pt)); pt.kind = 1; pt.color = 0xFFFFFFu; pt.scale = 1;
            rt_fill_px(dc, rt_dc_dev_to_px(dc, r), &pt, 7); /* R2_XORPEN with white inverts */
        }
    }
    if (mem) rt_dc_free(mem);
    rt_gdi_unlock();
    rt_wnd_release_dc(g_caret.hwnd, hdc);
    g_caret.on = !g_caret.on;
}
static void rt_caret_tick(void) {
    if (!g_caret.hwnd) return;
    RtWnd *w = rt_wnd(g_caret.hwnd);
    if (!w || w->tid != (uint32_t)rt_thread_id()) return;
    uint64_t now = rt_monotonic_ns();
    if (g_caret.hide > 0) { if (g_caret.on) rt_caret_toggle(); return; }
    if (!g_caret.next_ns || now >= g_caret.next_ns) {
        rt_caret_toggle();
        g_caret.next_ns = now + (uint64_t)g_caret.blink_ms * 1000000ULL;
    }
}
static bool rt_caret_create(uint64_t hwnd, uint64_t bmp, int w, int h) {
    if (!rt_wnd(hwnd)) { g_last_error = 1400; return false; }
    if (g_caret.hwnd) { rt_caret_off(); }
    g_caret.hwnd = hwnd; g_caret.bitmap = bmp; g_caret.w = w ? w : 1; g_caret.h = h ? h : 16;
    if (bmp > 1) {
        /* a bitmap caret has the bitmap's size; the width and height arguments are ignored */
        rt_gdi_lock();
        RtBitmap *b = rt_bmp_get(bmp);
        if (b) { g_caret.w = b->w; g_caret.h = b->h; }
        rt_gdi_unlock();
    }
    g_caret.x = g_caret.y = 0; g_caret.hide = 1; g_caret.on = false; g_caret.next_ns = 0;
    return true;
}
static bool rt_caret_destroy(void) {
    if (!g_caret.hwnd) { g_last_error = 1425; return false; }
    rt_caret_off();
    g_caret.hwnd = 0;
    return true;
}
static bool rt_caret_set_pos(int x, int y) {
    if (!g_caret.hwnd) { g_last_error = 1425; return false; }
    bool was = g_caret.on;
    if (was) rt_caret_toggle();
    g_caret.x = x; g_caret.y = y;
    if (was) rt_caret_toggle();
    g_caret.next_ns = rt_monotonic_ns() + (uint64_t)g_caret.blink_ms * 1000000ULL;
    return true;
}
static bool rt_caret_show(uint64_t hwnd, bool show) {
    if (!g_caret.hwnd || (hwnd && hwnd != g_caret.hwnd)) { g_last_error = 1425; return false; }
    if (show) { if (g_caret.hide > 0) g_caret.hide--; if (!g_caret.hide) g_caret.next_ns = 0; }
    else { g_caret.hide++; rt_caret_off(); }
    return true;
}

/* ---- MsgWaitForMultipleObjects ----
   Whether input that `wake_mask` selects arrived since the thread last read its queue, or, with
   `available` (MWMO_INPUTAVAILABLE), whether any is queued at all.
   shortcut: a due timer and a window that needs painting count for as long as they last, not
   only when they are new. Upgrade by setting QS_TIMER in qs_new when a timer comes due. */
static bool rt_gui_queue_has_input(uint32_t wake_mask, bool available) {
    uint32_t st = rt_queue_status_ex(wake_mask, false);
    uint32_t queued = st >> 16, fresh = st & 0xFFFFu;
    return (available ? queued : (fresh | (queued & 0x30u))) != 0; /* QS_TIMER | QS_PAINT */
}
