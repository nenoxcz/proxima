// Stage 69 (Throw Hop): C++ exceptions and structured exception handling for
// Windows programs: _CxxThrowException, the language handlers that Visual C++
// and clang tables name (__CxxFrameHandler3, __CxxFrameHandler4,
// __C_specific_handler and the /GS ones that pass on to them), catch-block
// calls, and what std::exception_ptr needs. Written for Proxima from the
// documented x64 conventions and the table layouts these compilers emit
// (FuncInfo, UnwindMapEntry, TryBlockMapEntry, HandlerType, IPtoStateMap,
// ThrowInfo, CatchableType; the compressed __CxxFrameHandler4 forms).
// Included by msvcrt.c. kernel32 (unwind.c) walks the stack.
//
// A catch block runs above the frames of the throw, as on Windows, so the
// thrown object (often in the thrower's frame) stays where it is until the
// catch ends. px_call_catch calls it; a walk that comes back to its return
// address goes on in the caller of the function the catch belongs to, as the
// frames between are dead.

#include "pxeh.h"

#define CXX_EXC 0xE06D7363u
#define HT_CONST 1
#define HT_VOLATILE 2
#define HT_REFERENCE 8
#define CT_SIMPLE 1
#define CT_BYREF 2
#define CT_VIRTBASE 4
#define TI_CONST 1
#define TI_VOLATILE 2

typedef struct { int32_t mdisp, pdisp, vdisp; } pmd_t;
typedef struct { uint32_t props; int32_t type; pmd_t disp; int32_t size; int32_t copy; } ct_t;
typedef struct { uint32_t attr; int32_t unwind; int32_t fwd; int32_t cta; } ti_t;

// --- Per thread ---------------------------------------------------------------------
typedef struct px_catch {
    struct px_catch* next;
    uint64_t funclet;          // the catch block's start
    uint64_t thunk_rsp;        // the stack pointer at its call (in px_call_catch)
    uint64_t parent_frame;     // the establisher frame it works on
    px_ctx_t parent_ctx;       // the function it belongs to (registers inside it)
    px_ctx_t parent_caller;    // and that function's caller
    px_erec_t rec;             // the exception it handles
    int heap;                  // the object is a copy we made (exception_ptr): free it after
    int body_lo, body_hi;      // the states of its body (a try inside it has states in this range)
} px_catch_t;
typedef struct {
    px_catch_t* top;           // the innermost running catch block
    void* prop_obj;            // the object of the exception being passed on now
    int uncaught;              // thrown and not yet caught
    int throw_heap;            // the next throw's object is ours to free
    px_erec_t* cur_rec;        // __current_exception()
    px_ctx_t* cur_ctx;
} eh_t;
static eh_t eh0;
static eh_t* eh(void) {
    tdata_t* t = td();
    if (t == &tdata0) return &eh0;
    if (!t->ehp) t->ehp = PxHeapAlloc(sizeof(eh_t), 1);
    return t->ehp ? (eh_t*)t->ehp : &eh0;
}
void terminate(void) __attribute__((noreturn));

static int is_cxx(const px_erec_t* r) {
    if (r->ExceptionCode != CXX_EXC || r->NumberParameters < 3) return 0;
    ULONG_PTR m = r->ExceptionInformation[0];
    return m >= 0x19930520 && m <= 0x19930522;
}
static uint64_t throw_base(const px_erec_t* r) {
    if (r->NumberParameters >= 4 && r->ExceptionInformation[3]) return r->ExceptionInformation[3];
    const pxwin_mod_t* m = PxModuleOf(r->ExceptionInformation[2]);
    return m ? m->base : 0;
}

static __attribute__((noreturn)) void eh_terminate(const char* why) {
    fputs("\n[Proxima] C++: ", &_iob[2]);
    fputs(why, &_iob[2]);
    fputs("\n", &_iob[2]);
    terminate();
}

// The thrown object: is another running catch block still using it?
static int obj_in_use(void* obj, px_catch_t* except) {
    for (px_catch_t* c = eh()->top; c; c = c->next)
        if (c != except && is_cxx(&c->rec) && (void*)c->rec.ExceptionInformation[1] == obj) return 1;
    return 0;
}
static void destroy_obj(px_erec_t* r, int heap) {
    if (!is_cxx(r)) return;
    void* obj = (void*)r->ExceptionInformation[1];
    const ti_t* ti = (const ti_t*)r->ExceptionInformation[2];
    uint64_t tb = throw_base(r);
    if (obj && ti && ti->unwind) ((void (*)(void*))(tb + (uint32_t)ti->unwind))(obj);
    if (heap && obj) free(obj);
}
// A catch block is over (ended or left by an exception): forget it, and destroy its
// object unless another catch block or the exception now passed on still has it
static void catch_done(px_catch_t* c, int leaving) {
    eh_t* t = eh();
    px_catch_t** pp = &t->top;
    while (*pp && *pp != c) pp = &(*pp)->next;
    if (*pp) *pp = c->next;
    void* obj = is_cxx(&c->rec) ? (void*)c->rec.ExceptionInformation[1] : NULL;
    if (obj && !obj_in_use(obj, NULL) && !(leaving && obj == t->prop_obj)) destroy_obj(&c->rec, c->heap);
    t->cur_rec = t->top ? &t->top->rec : NULL;
    t->cur_ctx = t->top ? &t->top->parent_ctx : NULL;
}

// The catch block call: rcx = its address, rdx = the frame, r8 = where the stack
// pointer of the call goes. It returns where to go on (or an index, FH4).
uint64_t px_call_catch(uint64_t funclet, uint64_t frame, uint64_t* rsp_out);
__asm__(".text\n.globl px_call_catch\npx_call_catch:\n"
        "subq $40, %rsp\n"
        "movq %rsp, (%r8)\n"
        "movq %rcx, %rax\n movq %rdx, %rcx\n"
        "call *%rax\n"
        ".globl px_catch_ret\npx_catch_ret:\n"
        "addq $40, %rsp\n ret\n");
extern char px_catch_ret[];

// kernel32's walk came back to px_catch_ret: go on in the catch's function's caller
static px_catch_t* catch_at_rsp(uint64_t rsp) {
    for (px_catch_t* c = eh()->top; c; c = c->next) if (c->thunk_rsp == rsp) return c;
    return NULL;
}
static int eh_hook(int phase, px_ctx_t* ctx) {
    px_catch_t* c = catch_at_rsp(ctx->CX_RSP);
    if (!c) return 0;
    px_ctx_t next = c->parent_caller;
    if (phase == 2) catch_done(c, 1);
    *ctx = next;
    return 1;
}
// Which running catch block a frame (in a catch block's code) belongs to
static px_catch_t* catch_of_frame(px_dc_t* dc) {
    uint64_t start = dc->ImageBase + dc->FunctionEntry->Begin;
    px_catch_t* best = NULL;
    for (px_catch_t* c = eh()->top; c; c = c->next)
        if (c->funclet == start && c->thunk_rsp >= dc->EstablisherFrame && (!best || c->thunk_rsp < best->thunk_rsp)) best = c;
    return best;
}

// --- The tables, both formats read into one form -----------------------------------
typedef struct { int to; int type; uint64_t action; uint32_t objoff; } uw_t;   // type: 0 none, 1 dtor(obj), 2 dtor(*ptr), 3 funclet
typedef struct { uint32_t adj; uint64_t type; uint32_t catchobj; uint64_t funclet; int ncont; uint64_t cont[2]; } hnd_t;
typedef struct { int low, high, chigh, nh; hnd_t* h; } try_t;
typedef struct { int nuw, ntry, state, ehs, noexcept_; uw_t* uw; try_t* tb; } fi_t;

static void fi_free(fi_t* f) {
    for (int i = 0; i < f->ntry; i++) free(f->tb[i].h);
    free(f->tb);
    free(f->uw);
}

// __CxxFrameHandler3: FuncInfo with plain arrays
typedef struct { uint32_t magic; int32_t max; int32_t uw; uint32_t ntry; int32_t tb; uint32_t nip; int32_t ip; int32_t help; int32_t es; int32_t flags; } fi3_t;
static int load_fh3(px_dc_t* dc, uint64_t pc, fi_t* f) {
    uint64_t b = dc->ImageBase;
    const fi3_t* fi = (const fi3_t*)(b + *(const uint32_t*)dc->HandlerData);
    uint32_t mg = fi->magic & 0x1FFFFFFF;
    if (mg < 0x19930520 || mg > 0x19930522) return 0;
    memset(f, 0, sizeof *f);
    f->ehs = mg >= 0x19930522 && (fi->flags & 1);
    f->noexcept_ = mg >= 0x19930522 && (fi->flags & 4);
    f->nuw = fi->max;
    if (f->nuw > 0) {
        f->uw = (uw_t*)malloc(sizeof(uw_t) * f->nuw);
        const int32_t* u = (const int32_t*)(b + fi->uw);
        for (int i = 0; i < f->nuw; i++) {
            f->uw[i].to = u[2 * i];
            f->uw[i].action = u[2 * i + 1] ? b + (uint32_t)u[2 * i + 1] : 0;
            f->uw[i].type = u[2 * i + 1] ? 3 : 0;
        }
    }
    f->ntry = (int)fi->ntry;
    if (f->ntry) {
        f->tb = (try_t*)calloc(f->ntry, sizeof(try_t));
        const int32_t* t = (const int32_t*)(b + fi->tb);
        for (int i = 0; i < f->ntry; i++, t += 5) {
            try_t* x = &f->tb[i];
            x->low = t[0]; x->high = t[1]; x->chigh = t[2]; x->nh = t[3];
            x->h = (hnd_t*)calloc(x->nh ? x->nh : 1, sizeof(hnd_t));
            const int32_t* h = (const int32_t*)(b + t[4]);
            for (int j = 0; j < x->nh; j++, h += 5) {
                x->h[j].adj = (uint32_t)h[0];
                x->h[j].type = h[1] ? b + (uint32_t)h[1] : 0;
                x->h[j].catchobj = (uint32_t)h[2];
                x->h[j].funclet = b + (uint32_t)h[3];
            }
        }
    }
    int st = -1;
    const int32_t* ip = (const int32_t*)(b + fi->ip);
    uint32_t rva = (uint32_t)(pc - b);
    for (uint32_t i = 0; i < fi->nip; i++) {
        if ((uint32_t)ip[2 * i] > rva) break;
        st = ip[2 * i + 1];
    }
    f->state = st;
    return 1;
}

// __CxxFrameHandler4: the same, with compressed numbers
static uint32_t rd_u(const uint8_t** pp) {
    const uint8_t* b = *pp;
    uint32_t v;
    if (!(b[0] & 1)) { v = b[0] >> 1; *pp += 1; }
    else if (!(b[0] & 2)) { v = (uint32_t)(b[0] | b[1] << 8) >> 2; *pp += 2; }
    else if (!(b[0] & 4)) { v = (uint32_t)(b[0] | b[1] << 8 | b[2] << 16) >> 3; *pp += 3; }
    else if (!(b[0] & 8)) { v = ((uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24) >> 4; *pp += 4; }
    else { v = (uint32_t)b[1] | (uint32_t)b[2] << 8 | (uint32_t)b[3] << 16 | (uint32_t)b[4] << 24; *pp += 5; }
    return v;
}
static int32_t rd_i(const uint8_t** pp) { int32_t v; memcpy(&v, *pp, 4); *pp += 4; return v; }

static int load_fh4(px_dc_t* dc, uint64_t pc, fi_t* f) {
    uint64_t b = dc->ImageBase, fstart = b + dc->FunctionEntry->Begin;
    const uint8_t* p = (const uint8_t*)(b + *(const uint32_t*)dc->HandlerData);
    memset(f, 0, sizeof *f);
    uint8_t hdr = *p++;
    if (hdr & 4) rd_u(&p);                                   // BBT flags
    int32_t uwr = (hdr & 8) ? rd_i(&p) : 0;
    int32_t tbr = (hdr & 0x10) ? rd_i(&p) : 0;
    int32_t ipr = rd_i(&p);
    f->ehs = (hdr & 0x20) != 0;
    f->noexcept_ = (hdr & 0x40) != 0;
    if (uwr) {
        const uint8_t* u = (const uint8_t*)(b + (uint32_t)uwr);
        int n = (int)rd_u(&u);
        f->nuw = n;
        f->uw = (uw_t*)calloc(n ? n : 1, sizeof(uw_t));
        const uint8_t** starts = (const uint8_t**)malloc(sizeof(void*) * (n ? n : 1));
        uint32_t* nexts = (uint32_t*)malloc(sizeof(uint32_t) * (n ? n : 1));
        for (int i = 0; i < n; i++) {
            starts[i] = u;
            uint32_t v = rd_u(&u);
            uw_t* e = &f->uw[i];
            e->type = v & 3;
            nexts[i] = v >> 2;
            if (e->type == 1 || e->type == 2) { e->action = b + (uint32_t)rd_i(&u); e->objoff = rd_u(&u); }
            else if (e->type == 3) e->action = b + (uint32_t)rd_i(&u);
        }
        for (int i = 0; i < n; i++) {
            f->uw[i].to = -1;
            if (!nexts[i]) continue;
            const uint8_t* want = starts[i] - nexts[i];
            for (int j = i - 1; j >= 0; j--) if (starts[j] == want) { f->uw[i].to = j; break; }
        }
        free(starts);
        free(nexts);
    }
    if (tbr) {
        const uint8_t* t = (const uint8_t*)(b + (uint32_t)tbr);
        f->ntry = (int)rd_u(&t);
        f->tb = (try_t*)calloc(f->ntry ? f->ntry : 1, sizeof(try_t));
        for (int i = 0; i < f->ntry; i++) {
            try_t* x = &f->tb[i];
            x->low = (int)rd_u(&t); x->high = (int)rd_u(&t); x->chigh = (int)rd_u(&t);
            const uint8_t* h = (const uint8_t*)(b + (uint32_t)rd_i(&t));
            x->nh = (int)rd_u(&h);
            x->h = (hnd_t*)calloc(x->nh ? x->nh : 1, sizeof(hnd_t));
            for (int j = 0; j < x->nh; j++) {
                hnd_t* y = &x->h[j];
                uint8_t hh = *h++;
                if (hh & 1) y->adj = rd_u(&h);
                if (hh & 2) y->type = b + (uint32_t)rd_i(&h);
                if (hh & 4) y->catchobj = rd_u(&h);
                y->funclet = b + (uint32_t)rd_i(&h);
                y->ncont = (hh >> 4) & 3;
                for (int k = 0; k < y->ncont; k++)
                    y->cont[k] = (hh & 8) ? b + (uint32_t)rd_i(&h) : fstart + rd_u(&h);
            }
        }
    }
    const uint8_t* ip = (const uint8_t*)(b + (uint32_t)ipr);
    if (hdr & 2) {                                           // separated code: one map per part
        uint32_t n = rd_u(&ip);
        const uint8_t* found = NULL;
        for (uint32_t i = 0; i < n; i++) {
            int32_t start = rd_i(&ip), map = rd_i(&ip);
            if ((uint32_t)start == dc->FunctionEntry->Begin) found = (const uint8_t*)(b + (uint32_t)map);
        }
        ip = found;
    }
    int st = -1;
    if (ip) {
        uint32_t n = rd_u(&ip), acc = 0;
        uint64_t off = pc - fstart;
        for (uint32_t i = 0; i < n; i++) {
            acc += rd_u(&ip);
            int s = (int)rd_u(&ip) - 1;
            if (acc > off) break;
            st = s;
        }
    }
    f->state = st;
    return 1;
}

// --- Unwinding a frame's states ----------------------------------------------------------
static void unwind_states(fi_t* f, uint64_t frame, int cur, int target) {
    while (cur > target && cur >= 0 && cur < f->nuw) {
        uw_t* u = &f->uw[cur];
        int next = u->to;
        switch (u->type) {
        case 1: ((void (*)(void*))u->action)((void*)(frame + u->objoff)); break;
        case 2: ((void (*)(void*))u->action)(*(void**)(frame + u->objoff)); break;
        case 3: ((uint64_t (*)(uint64_t, uint64_t))u->action)(frame, frame); break;
        }
        cur = next;
    }
}

// --- Matching a catch --------------------------------------------------------------------
static void* adjust(void* p, const pmd_t* d) {
    char* r = (char*)p + d->mdisp;
    if (d->pdisp >= 0) {
        const char* vbt = *(const char* const*)((char*)p + d->pdisp);
        r += *(const int32_t*)(vbt + d->vdisp) + d->pdisp;
    }
    return r;
}
static int type_match(const hnd_t* h, const ct_t* ct, uint64_t tb, const ti_t* ti) {
    if (!h->type) return 1;                                  // catch (...)
    const char* hn = (const char*)(h->type + 16);
    if (!hn[0]) return 1;
    uint64_t ctd = tb + (uint32_t)ct->type;
    if (ctd != h->type && strcmp(hn, (const char*)(ctd + 16))) return 0;
    if ((ct->props & CT_BYREF) && !(h->adj & HT_REFERENCE)) return 0;
    if ((ti->attr & TI_CONST) && !(h->adj & HT_CONST)) return 0;
    if ((ti->attr & TI_VOLATILE) && !(h->adj & HT_VOLATILE)) return 0;
    return 1;
}
static void build_catch_obj(const hnd_t* h, const ct_t* ct, uint64_t tb, void* obj, uint64_t frame) {
    if (!h->catchobj || !ct || !obj) return;
    void* dst = (void*)(frame + h->catchobj);
    if (h->adj & HT_REFERENCE) { *(void**)dst = adjust(obj, &ct->disp); return; }
    if (ct->props & CT_SIMPLE) {
        memcpy(dst, obj, (size_t)ct->size);
        if (ct->size == 8 && *(void**)dst) *(void**)dst = adjust(*(void**)dst, &ct->disp);
        return;
    }
    void* src = adjust(obj, &ct->disp);
    if (ct->copy) {
        if (ct->props & CT_VIRTBASE) ((void (*)(void*, void*, int))(tb + (uint32_t)ct->copy))(dst, src, 1);
        else ((void (*)(void*, void*))(tb + (uint32_t)ct->copy))(dst, src);
    } else memcpy(dst, src, (size_t)ct->size);
}

// Found the catch: unwind what lies between, run it, go on after it (no return)
static __attribute__((noreturn)) void catch_it(px_erec_t* rec, px_ctx_t* orig, px_dc_t* dc, fi_t* f,
                                               try_t* tb, hnd_t* hp, const ct_t* ct, px_catch_t* fun, uint64_t frame) {
    hnd_t h = *hp;
    int cur = f->state, low = tb->low;
    uint64_t tbase = is_cxx(rec) ? throw_base(rec) : 0;
    build_catch_obj(&h, ct, tbase, is_cxx(rec) ? (void*)rec->ExceptionInformation[1] : NULL, frame);
    // caught by a try inside the running catch block fun, or by one around it
    // (then that catch block is over now: its object goes before this catch runs)
    int inside = fun && low >= fun->body_lo && tb->high <= fun->body_hi;
    // the frames between the throw and this one
    px_erec_t r2 = *rec;
    px_ctx_t w = *orig;
    if (!PxUnwindWalk(&r2, dc->EstablisherFrame, 0, &w)) eh_terminate("lost the frame of a catch while unwinding");
    unwind_states(f, frame, cur, low);
    int body_lo = tb->high + 1, body_hi = tb->chigh;
    fi_free(f);
    eh_t* t = eh();
    px_catch_t c;
    memset(&c, 0, sizeof c);
    c.body_lo = body_lo;
    c.body_hi = body_hi;
    c.funclet = h.funclet;
    c.parent_frame = frame;
    c.parent_ctx = fun ? fun->parent_ctx : w;
    c.parent_caller = fun ? fun->parent_caller : *dc->ContextRecord;
    px_ctx_t target = (fun && !inside) ? fun->parent_ctx : w;
    if (fun && !inside) catch_done(fun, 1);
    c.rec = *rec;
    c.heap = t->throw_heap && is_cxx(rec) && (void*)rec->ExceptionInformation[1] == t->prop_obj;
    c.rec.ExceptionFlags &= ~(EXC_UNWINDING | EXC_TARGET_UNWIND | EXC_EXIT_UNWIND);
    c.next = t->top;
    t->top = &c;
    t->cur_rec = &c.rec;
    t->cur_ctx = &c.parent_ctx;
    if (t->uncaught > 0) t->uncaught--;
    (void)orig;
    t->prop_obj = NULL;
    t->throw_heap = 0;
    uint64_t r = px_call_catch(h.funclet, frame, &c.thunk_rsp);
    catch_done(&c, 0);
    uint64_t cont = r;
    if (h.ncont) cont = h.cont[r < (uint64_t)h.ncont ? r : 0];
    target.Rip = cont;
    RtlRestoreContext(&target, NULL);
}

typedef int (*loader_t)(px_dc_t*, uint64_t, fi_t*);
static int frame_handler(px_erec_t* rec, px_ctx_t* orig, px_dc_t* dc, fi_t* f, loader_t load) {
    px_catch_t* fun = catch_of_frame(dc);
    uint64_t frame = fun ? fun->parent_frame : dc->EstablisherFrame;
    if (rec->ExceptionFlags & (EXC_UNWINDING | EXC_EXIT_UNWIND)) {
        if (rec->ExceptionFlags & EXC_TARGET_UNWIND) {
            if (dc->TargetIp) {                              // an unwind from elsewhere landing here
                fi_t g;
                int ts = -1;
                if (load(dc, dc->TargetIp, &g)) { ts = g.state; fi_free(&g); }   // the state there
                unwind_states(f, frame, f->state, ts);
            }
        } else unwind_states(f, frame, f->state, -1);
        return 1;
    }
    if (is_cxx(rec)) {
        const ti_t* ti = (const ti_t*)rec->ExceptionInformation[2];
        if (!ti) eh_terminate("throw; with no exception being handled");
        uint64_t tb = throw_base(rec);
        const int32_t* cta = (const int32_t*)(tb + (uint32_t)ti->cta);
        for (int i = 0; i < f->ntry; i++) {
            try_t* x = &f->tb[i];
            if (f->state < x->low || f->state > x->high) continue;
            for (int j = 0; j < x->nh; j++)
                for (int k = 0; k < cta[0]; k++) {
                    const ct_t* ct = (const ct_t*)(tb + (uint32_t)cta[1 + k]);
                    if (type_match(&x->h[j], ct, tb, ti)) catch_it(rec, orig, dc, f, x, &x->h[j], ct, fun, frame);
                }
        }
    } else if (!f->ehs) {
        for (int i = 0; i < f->ntry; i++) {
            try_t* x = &f->tb[i];
            if (f->state < x->low || f->state > x->high) continue;
            for (int j = 0; j < x->nh; j++)
                if (!x->h[j].type) catch_it(rec, orig, dc, f, x, &x->h[j], NULL, fun, frame);
        }
    }
    if (f->noexcept_ && is_cxx(rec)) eh_terminate("an exception left a noexcept function");
    return 1;                                                // ExceptionContinueSearch
}

EXPORT int __CxxFrameHandler3(px_erec_t* rec, uint64_t frame, px_ctx_t* ctx, px_dc_t* dc) {
    (void)frame;
    fi_t f;
    if (!load_fh3(dc, dc->ControlPc, &f)) return 1;
    int r = frame_handler(rec, ctx, dc, &f, load_fh3);
    fi_free(&f);
    return r;
}
EXPORT int __CxxFrameHandler(px_erec_t* rec, uint64_t frame, px_ctx_t* ctx, px_dc_t* dc) { return __CxxFrameHandler3(rec, frame, ctx, dc); }
EXPORT int __CxxFrameHandler2(px_erec_t* rec, uint64_t frame, px_ctx_t* ctx, px_dc_t* dc) { return __CxxFrameHandler3(rec, frame, ctx, dc); }
EXPORT int __CxxFrameHandler4(px_erec_t* rec, uint64_t frame, px_ctx_t* ctx, px_dc_t* dc) {
    (void)frame;
    fi_t f;
    load_fh4(dc, dc->ControlPc, &f);
    int r = frame_handler(rec, ctx, dc, &f, load_fh4);
    fi_free(&f);
    return r;
}

// --- __try / __except / __finally ---------------------------------------------------------
typedef struct { DWORD Begin, End, Handler, Target; } scope_t;
EXPORT int __C_specific_handler(px_erec_t* rec, uint64_t frame, px_ctx_t* ctx, px_dc_t* dc) {
    const DWORD* tab = (const DWORD*)dc->HandlerData;
    DWORD n = tab[0];
    const scope_t* s = (const scope_t*)(tab + 1);
    uint64_t b = dc->ImageBase;
    uint32_t pc = (uint32_t)(dc->ControlPc - b);
    if (!(rec->ExceptionFlags & (EXC_UNWINDING | EXC_EXIT_UNWIND))) {
        for (DWORD i = dc->ScopeIndex; i < n; i++) {
            if (pc < s[i].Begin || pc >= s[i].End || !s[i].Target) continue;
            long r = 1;
            if (s[i].Handler != 1) {
                void* ep[2] = { rec, ctx };
                r = ((long (*)(void*, uint64_t))(b + s[i].Handler))(ep, frame);
            }
            if (r < 0) return 0;                             // EXCEPTION_CONTINUE_EXECUTION
            if (r > 0) {                                     // EXCEPTION_EXECUTE_HANDLER: there
                px_erec_t r2 = *rec;
                px_ctx_t w = *ctx;
                uint64_t ip = b + s[i].Target;
                if (!PxUnwindWalk(&r2, frame, ip, &w)) eh_terminate("lost the frame of an __except while unwinding");
                w.Rip = ip;
                w.CX_RAX = rec->ExceptionCode;
                RtlRestoreContext(&w, NULL);
            }
        }
        return 1;
    }
    uint32_t tip = dc->TargetIp ? (uint32_t)(dc->TargetIp - b) : 0;
    for (DWORD i = dc->ScopeIndex; i < n; i++) {
        if (pc < s[i].Begin || pc >= s[i].End) continue;
        if ((rec->ExceptionFlags & EXC_TARGET_UNWIND) && tip >= s[i].Begin && tip < s[i].End) break;
        if (s[i].Target) {
            if ((rec->ExceptionFlags & EXC_TARGET_UNWIND) && s[i].Target == tip) break;
            continue;
        }
        dc->ScopeIndex = i + 1;
        ((void (*)(int, uint64_t))(b + s[i].Handler))(1, frame);   // __finally, abnormal
    }
    return 1;
}
// The /GS handlers: the cookie check is the program's own (in its code); these pass on
EXPORT int __GSHandlerCheck(px_erec_t* rec, uint64_t frame, px_ctx_t* ctx, px_dc_t* dc) { (void)rec; (void)frame; (void)ctx; (void)dc; return 1; }
EXPORT int __GSHandlerCheck_SEH(px_erec_t* rec, uint64_t frame, px_ctx_t* ctx, px_dc_t* dc) { return __C_specific_handler(rec, frame, ctx, dc); }
EXPORT int __GSHandlerCheck_EH(px_erec_t* rec, uint64_t frame, px_ctx_t* ctx, px_dc_t* dc) { return __CxxFrameHandler3(rec, frame, ctx, dc); }
EXPORT int __GSHandlerCheck_EH4(px_erec_t* rec, uint64_t frame, px_ctx_t* ctx, px_dc_t* dc) { return __CxxFrameHandler4(rec, frame, ctx, dc); }

// --- Throwing -----------------------------------------------------------------------------
static __attribute__((noreturn)) void cxx_throw(px_ctx_t* c, void* obj, void* info, int heap) {
    eh_t* t = eh();
    px_erec_t rec;
    memset(&rec, 0, sizeof rec);
    if (!obj && !info) {                                      // throw; again
        if (!t->top) eh_terminate("throw; with no exception being handled");
        rec = t->top->rec;
        rec.ExceptionFlags = EXC_NONCONTINUABLE;
    } else {
        const pxwin_mod_t* m = PxModuleOf((uint64_t)info);
        rec.ExceptionCode = CXX_EXC;
        rec.ExceptionFlags = EXC_NONCONTINUABLE;
        rec.NumberParameters = 4;
        rec.ExceptionInformation[0] = 0x19930520;
        rec.ExceptionInformation[1] = (ULONG_PTR)obj;
        rec.ExceptionInformation[2] = (ULONG_PTR)info;
        rec.ExceptionInformation[3] = m ? m->base : 0;
    }
    rec.ExceptionAddress = (void*)c->Rip;
    t->prop_obj = (void*)rec.ExceptionInformation[1];
    t->throw_heap = heap;
    t->uncaught++;
    PxDispatchException(&rec, c);
}
PX_CALLER_ENTRY(_CxxThrowException);
EXPORT __attribute__((noreturn)) void _CxxThrowException(void* obj, void* info);
__attribute__((used, noreturn)) void _CxxThrowException_body(px_ctx_t* c) { cxx_throw(c, (void*)c->Gpr[1], (void*)c->Gpr[2], 0); }
// exception_ptr's rethrow: the object is a copy we own
PX_CALLER_ENTRY(PxCxxThrowCopy);
EXPORT __attribute__((noreturn)) void PxCxxThrowCopy(void* obj, void* info);
__attribute__((used, noreturn)) void PxCxxThrowCopy_body(px_ctx_t* c) { cxx_throw(c, (void*)c->Gpr[1], (void*)c->Gpr[2], 1); }

// Nothing caught it: what it was (on the way to terminate)
static void eh_say(px_erec_t* rec) {
    fputs("\nThis Windows program threw a C++ exception that nothing caught.\n", &_iob[2]);
    if (!is_cxx(rec)) return;
    void* obj = (void*)rec->ExceptionInformation[1];
    const ti_t* ti = (const ti_t*)rec->ExceptionInformation[2];
    uint64_t tb = throw_base(rec);
    if (!ti || !tb) return;
    const int32_t* cta = (const int32_t*)(tb + (uint32_t)ti->cta);
    int is_std = 0;
    const char* first = NULL;
    for (int i = 0; i < cta[0] && i < 32; i++) {
        const ct_t* ct = (const ct_t*)(tb + (uint32_t)cta[1 + i]);
        const char* name = (const char*)(tb + (uint32_t)ct->type + 16);
        if (!first) first = name;
        if (!strcmp(name, ".?AVexception@std@@")) is_std = 1;
    }
    if (first) { fputs("  type: ", &_iob[2]); fputs(first, &_iob[2]); fputs("\n", &_iob[2]); }
    if (is_std && obj) {
        typedef const char* (*what_t)(void*);
        void** vt = *(void***)obj;
        const char* w = ((what_t)vt[1])(obj);
        if (w) { fputs("  what: ", &_iob[2]); fputs(w, &_iob[2]); fputs("\n", &_iob[2]); }
    }
    fflush(&_iob[2]);
}

// --- The current exception -----------------------------------------------------------------
EXPORT void** __current_exception(void) { return (void**)&eh()->cur_rec; }
EXPORT void** __current_exception_context(void) { return (void**)&eh()->cur_ctx; }
EXPORT int __uncaught_exceptions(void) { return eh()->uncaught; }
EXPORT int __uncaught_exception(void) { return eh()->uncaught > 0; }
EXPORT int __processing_throw(void) { return eh()->uncaught; }

// For std::exception_ptr (msvcp140): a heap copy of a thrown object, and the record
// that throwing it again needs. *out_rec gets the record (code, object, type info, base).
EXPORT void* PxCxxCopyObject(const void* obj, const void* info, uint64_t base) {
    const ti_t* ti = (const ti_t*)info;
    if (!ti) return NULL;
    if (!base) { const pxwin_mod_t* m = PxModuleOf((uint64_t)info); base = m ? m->base : 0; }
    const int32_t* cta = (const int32_t*)(base + (uint32_t)ti->cta);
    const ct_t* ct = (const ct_t*)(base + (uint32_t)cta[1]);         // the exact type comes first
    void* p = malloc(ct->size > 0 ? (size_t)ct->size : 1);
    if (!p) return NULL;
    if ((ct->props & CT_SIMPLE) || !ct->copy) memcpy(p, obj, (size_t)ct->size);
    else if (ct->props & CT_VIRTBASE) ((void (*)(void*, const void*, int))(base + (uint32_t)ct->copy))(p, obj, 1);
    else ((void (*)(void*, const void*))(base + (uint32_t)ct->copy))(p, obj);
    return p;
}
EXPORT void PxCxxFreeObject(void* obj, const void* info, uint64_t base) {
    const ti_t* ti = (const ti_t*)info;
    if (!obj) return;
    if (!base && ti) { const pxwin_mod_t* m = PxModuleOf((uint64_t)info); base = m ? m->base : 0; }
    if (ti && ti->unwind) ((void (*)(void*))(base + (uint32_t)ti->unwind))(obj);
    free(obj);
}
