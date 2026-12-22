// Rabbit Hop: whole-file page cache (Zero-copy Hop), second form
//
// Every cached file is counted: the table holds one reference, and so does
// each open file, each mapping and each program whose read-only pages are
// the cache's own pages. A file leaves the table when the cache needs room
// (the least recently used file that nobody else holds goes first) or when
// its clusters are freed; its pages go back when the last holder lets go.
// So the cache keeps taking files over a long run, and a program that has
// the old copy of a file open keeps reading that copy after the file is
// replaced.
//
// A file is known by its first cluster, its size and that cluster's
// generation (fat32.c counts how often each cluster was freed). A cluster
// freed and reused for another file has a new generation, so nobody who
// looked the file up before can get the new file's pages by mistake.
//
// Files just written go in too (fcache_put_written), so reading back a file
// a program saved costs no disk reads, as on other systems.
//
// One spinlock guards the table. It is taken once per open file (the open
// file keeps its reference), so it is far from any hot path; nothing slow
// happens under it.
#include <stdint.h>
#include <stddef.h>
#include "fcache.h"
#include "fat32.h"
#include "fcrypt.h"
#include "mm.h"
#include "kstring.h"
#include "sched.h"
#include "smp.h"
#include "spinlock.h"

#define FC_SLOTS   256

typedef struct {
    fcache_file_t* f;        // NULL while it is being filled
    uint32_t cluster, size;
    uint8_t gen;
    uint8_t used;            // slot taken (filled or being filled)
    uint8_t sleepy;          // its filler may sleep on the disk
    uint16_t next;           // next slot in its hash chain, plus one (0: end)
    uint64_t last;           // fc_clock at the last lookup, for eviction
} fc_slot_t;

// Lookups go through a small hash of chains, so an open costs a few
// compares and not a walk over every slot
#define FC_BUCKETS 64
static fc_slot_t fc_slot[FC_SLOTS];
static uint16_t fc_bucket[FC_BUCKETS];   // first slot of each chain, plus one
static spinlock_t fc_lock = SPINLOCK_INIT;
static uint32_t fc_pages;            // pages of every live file, in the table or not
static uint32_t fc_limit;            // a quarter of memory, set on first use
static uint64_t fc_clock, fc_hits, fc_evicted, fc_written;
static uint32_t fc_files;            // files in the table
static fcache_file_t fc_empty = { 0, 0, 0, 1 };

static void file_free(fcache_file_t* f) {
    for (uint32_t i = 0; i < f->npages; i++) pmm_free_page((void*)f->phys[i]);
    __atomic_sub_fetch(&fc_pages, f->npages, __ATOMIC_RELAXED);
    kfree(f);
}

void fcache_put(const fcache_file_t* cf) {
    fcache_file_t* f = (fcache_file_t*)cf;
    if (!f || f == &fc_empty) return;
    if (__atomic_sub_fetch(&f->refs, 1, __ATOMIC_ACQ_REL) == 0) file_free(f);
}

void fcache_hold(const fcache_file_t* cf) {
    fcache_file_t* f = (fcache_file_t*)cf;
    if (f && f != &fc_empty) __atomic_add_fetch(&f->refs, 1, __ATOMIC_RELAXED);
}

// Files dropped from the table are let go after the lock is released
// (freeing pages takes time)
#define FC_VICTIMS 8
typedef struct { fcache_file_t* f[FC_VICTIMS]; int n; } victims_t;

static uint32_t bucket_of(uint32_t cluster, uint32_t size) {
    return (uint32_t)(((((uint64_t)size << 32) | cluster) * 0x9E3779B97F4A7C15ull) >> 58) & (FC_BUCKETS - 1);
}

static void unlink_slot(fc_slot_t* s) {
    uint16_t me = (uint16_t)(s - fc_slot + 1);
    uint16_t* link = &fc_bucket[bucket_of(s->cluster, s->size)];
    while (*link && *link != me) link = &fc_slot[*link - 1].next;
    if (*link) *link = s->next;
    s->next = 0;
}

static void drop_slot(fc_slot_t* s, victims_t* v) {
    unlink_slot(s);
    if (s->f) {
        v->f[v->n++] = s->f;
        fc_files--;
    }
    s->f = NULL;
    s->used = 0;
}

static void let_go(victims_t* v) {
    for (int i = 0; i < v->n; i++) fcache_put(v->f[i]);
    v->n = 0;
}

// Make room for np more pages and one slot by dropping files that only the
// table holds, least recently used first. Returns a free slot, or NULL.
// Called with fc_lock held.
static fc_slot_t* make_room(uint32_t np, victims_t* v) {
    if (!fc_limit) {
        fc_limit = (uint32_t)(pmm_total_page_count() / 4);
        if (fc_limit < 4096) fc_limit = 4096;
    }
    if (np > fc_limit / 2) return NULL;   // too big to be worth keeping
    for (;;) {
        fc_slot_t* free = NULL;
        for (int i = 0; i < FC_SLOTS && !free; i++) if (!fc_slot[i].used) free = &fc_slot[i];
        // pages the files dropped so far give back once let go
        uint32_t coming = 0;
        for (int i = 0; i < v->n; i++)
            if (__atomic_load_n(&v->f[i]->refs, __ATOMIC_RELAXED) == 1) coming += v->f[i]->npages;
        uint32_t live = __atomic_load_n(&fc_pages, __ATOMIC_RELAXED);
        if (free && live - coming + np <= fc_limit) return free;
        if (v->n == FC_VICTIMS) return NULL;
        fc_slot_t* old = NULL;
        for (int i = 0; i < FC_SLOTS; i++) {
            fc_slot_t* s = &fc_slot[i];
            if (!s->used || !s->f) continue;
            if (__atomic_load_n(&s->f->refs, __ATOMIC_RELAXED) != 1) continue;   // in use
            if (!old || s->last < old->last) old = s;
        }
        if (!old) return NULL;
        drop_slot(old, v);
        fc_evicted++;
    }
}

static fcache_file_t* new_file(uint32_t cluster, uint32_t size) {
    uint32_t np = (size + 4095) / 4096;
    fcache_file_t* f = (fcache_file_t*)kmalloc(sizeof(fcache_file_t) + np * sizeof(uint64_t));
    if (!f) return NULL;
    f->cluster = cluster;
    f->size = size;
    f->npages = np;
    f->refs = 0;
    for (uint32_t i = 0; i < np; i++) {
        void* p = pmm_alloc_page();
        if (!p) {
            while (i--) pmm_free_page((void*)f->phys[i]);
            kfree(f);
            return NULL;
        }
        f->phys[i] = (uint64_t)p;
    }
    return f;
}

// Claim a slot for (cluster, size, gen) and reserve its pages. NULL when the
// cache has no room. Called with fc_lock held.
static fc_slot_t* claim(uint32_t cluster, uint32_t size, uint8_t gen, int sleepy, victims_t* v) {
    uint32_t np = (size + 4095) / 4096;
    fc_slot_t* s = make_room(np, v);
    if (!s) return NULL;
    s->used = 1;
    s->f = NULL;
    s->cluster = cluster;
    s->size = size;
    s->gen = gen;
    s->sleepy = (uint8_t)sleepy;
    s->last = ++fc_clock;
    uint16_t* head = &fc_bucket[bucket_of(cluster, size)];
    s->next = *head;
    *head = (uint16_t)(s - fc_slot + 1);
    __atomic_add_fetch(&fc_pages, np, __ATOMIC_RELAXED);   // reserved until filled
    return s;
}

// Finish a claimed slot with f (its references already set, the table's
// among them), or give the slot up. Called without the lock.
static void publish(fc_slot_t* s, fcache_file_t* f, uint32_t size) {
    uint32_t np = (size + 4095) / 4096;
    uint64_t fl = spin_lock_irqsave(&fc_lock);
    if (f) {
        s->f = f;          // the reserved pages are now f's
        fc_files++;
    } else {
        __atomic_sub_fetch(&fc_pages, np, __ATOMIC_RELAXED);
        unlink_slot(s);
        s->used = 0;
    }
    spin_unlock_irqrestore(&fc_lock, fl);
}

static fc_slot_t* find(uint32_t cluster, uint32_t size, uint8_t gen) {
    for (uint16_t i = fc_bucket[bucket_of(cluster, size)]; i; i = fc_slot[i - 1].next) {
        fc_slot_t* s = &fc_slot[i - 1];
        if (s->cluster == cluster && s->size == size && s->gen == gen) return s;
    }
    return NULL;
}

// may_sleep: the caller is a program in a system call that holds no lock.
// Then its disk reads sleep (Disk Hop, ahci.c) while the core runs others,
// and it sleeps while another program fills the same file. A caller that
// may not sleep never spins on a filler that sleeps: it gets NULL and reads
// the file itself, like when the cache is full.
const fcache_file_t* fcache_get_wait(uint32_t cluster, uint32_t size, uint8_t gen, int may_sleep) {
    if (size == 0) return &fc_empty;
    // The file's first cluster was freed since the caller looked it up: its
    // clusters may hold something else now (the caller reads the disk)
    if (fat32_cluster_gen(cluster) != gen) return NULL;
    process_t* me = (may_sleep && smp_percpu_ready) ? current_process : NULL;
    victims_t v = { {0}, 0 };
    for (;;) {
        uint64_t fl = spin_lock_irqsave(&fc_lock);
        fc_slot_t* s = find(cluster, size, gen);
        if (s && s->f) {
            fcache_file_t* f = s->f;
            __atomic_add_fetch(&f->refs, 1, __ATOMIC_RELAXED);
            s->last = ++fc_clock;
            fc_hits++;
            spin_unlock_irqrestore(&fc_lock, fl);
            return f;
        }
        if (s) {   // another program is filling it
            int sleepy = s->sleepy;
            spin_unlock_irqrestore(&fc_lock, fl);
            if (sleepy) {
                if (!me) return NULL;
                sched_wait(1);
            } else {
                __asm__ volatile("pause");
            }
            continue;
        }
        s = claim(cluster, size, gen, me != NULL, &v);
        spin_unlock_irqrestore(&fc_lock, fl);
        let_go(&v);
        if (!s) return NULL;
        if (me) {
            me->kill_hold++;
            me->disk_sleep = 1;
        }
        fcache_file_t* f = new_file(cluster, size);
        if (f && !fcrypt_read_pages(cluster, size, f->phys)) {   // decrypted if it is a home's (stage 54)
            for (uint32_t i = 0; i < f->npages; i++) pmm_free_page((void*)f->phys[i]);
            kfree(f);
            f = NULL;
        }
        if (f && fat32_cluster_gen(cluster) != gen) {
            // freed while it was read: this caller's copy only. Its pages
            // stay counted until the caller lets go.
            f->refs = 1;
            __atomic_add_fetch(&fc_pages, f->npages, __ATOMIC_RELAXED);
            publish(s, NULL, size);
        } else if (f) {
            f->refs = 2;   // the table and the caller
            publish(s, f, size);
        } else {
            publish(s, NULL, size);
        }
        if (me) {
            me->disk_sleep = 0;
            me->kill_hold--;
            sched_die_if_killed();   // killed while it read: leave now
        }
        return f;
    }
}

const fcache_file_t* fcache_get(uint32_t cluster, uint32_t size, uint8_t gen) {
    return fcache_get_wait(cluster, size, gen, 0);
}

// A file was just written to the disk at cluster (generation gen): keep a
// copy of its bytes, so reading it back needs no disk.
void fcache_put_written(uint32_t cluster, uint32_t size, uint8_t gen, const uint8_t* data) {
    if (size == 0 || fat32_cluster_gen(cluster) != gen) return;
    victims_t v = { {0}, 0 };
    uint64_t fl = spin_lock_irqsave(&fc_lock);
    fc_slot_t* s = find(cluster, size, gen) ? NULL : claim(cluster, size, gen, 0, &v);
    spin_unlock_irqrestore(&fc_lock, fl);
    let_go(&v);
    if (!s) return;
    fcache_file_t* f = new_file(cluster, size);
    if (f) {
        for (uint32_t i = 0; i < f->npages; i++) {
            uint32_t n = size - i * 4096 < 4096 ? size - i * 4096 : 4096;
            uint8_t* page = (uint8_t*)(f->phys[i] + HHDM_OFFSET);
            memcpy(page, data + (uint64_t)i * 4096, n);
            if (n < 4096) memset(page + n, 0, 4096 - n);   // a mapping sees zeros past the end
        }
        f->refs = 1;   // the table
        __atomic_add_fetch(&fc_written, 1, __ATOMIC_RELAXED);
    }
    publish(s, f, size);
}

// The chain starting at cluster was freed: its files leave the table
// (holders keep their copies until they let go)
void fcache_forget_cluster(uint32_t cluster) {
    victims_t v = { {0}, 0 };
    uint64_t fl = spin_lock_irqsave(&fc_lock);
    for (int i = 0; i < FC_SLOTS; i++) {
        fc_slot_t* s = &fc_slot[i];
        // (one being filled is caught by the generation check when it ends)
        if (!s->used || !s->f || s->cluster != cluster) continue;
        drop_slot(s, &v);
        if (v.n == FC_VICTIMS) {
            spin_unlock_irqrestore(&fc_lock, fl);
            let_go(&v);
            fl = spin_lock_irqsave(&fc_lock);
        }
    }
    spin_unlock_irqrestore(&fc_lock, fl);
    let_go(&v);
}

uint32_t fcache_copy(const fcache_file_t* f, uint32_t off, void* dst, uint32_t len) {
    if (off >= f->size) return 0;
    if (len > f->size - off) len = f->size - off;
    uint8_t* d = (uint8_t*)dst;
    uint32_t done = 0;
    while (done < len) {
        uint32_t o = off + done;
        uint32_t in_page = 4096 - (o & 4095);
        uint32_t n = len - done < in_page ? len - done : in_page;
        memcpy(d + done, (const uint8_t*)(f->phys[o / 4096] + HHDM_OFFSET) + (o & 4095), n);
        done += n;
    }
    return done;
}

void fcache_stats(uint64_t* files, uint64_t* pages, uint64_t* hits) {
    *files = __atomic_load_n(&fc_files, __ATOMIC_RELAXED);
    *pages = __atomic_load_n(&fc_pages, __ATOMIC_RELAXED);
    *hits = __atomic_load_n(&fc_hits, __ATOMIC_RELAXED);
}

void fcache_stats2(uint64_t* evicted, uint64_t* written, uint64_t* limit_pages) {
    *evicted = __atomic_load_n(&fc_evicted, __ATOMIC_RELAXED);
    *written = __atomic_load_n(&fc_written, __ATOMIC_RELAXED);
    *limit_pages = fc_limit;
}
