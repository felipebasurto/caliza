// SPDX-License-Identifier: MPL-2.0
// Caliza PS4 kernel-thread state inspector (adapted from ps4-kit runtime/ps4_kstate.c).
// Reads sysctl kern.proc.all without signals, stdio, or heap allocations to report
// running vs ready-starved vs sleeping (umtxn/ucond/nanslp/...) vs kernel-lock threads.

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>

#include "ps4_kit.h"
#include "ps4_kit_diag.h"

int sceKernelMapFlexibleMemory(void** addr, size_t len, int prot, int flags);
int pthread_getthreadid_np(void);
int ps4ks_scePthreadRename(void* thread, const char* name) __asm__("scePthreadRename");
void* ps4ks_scePthreadSelf(void) __asm__("scePthreadSelf");
int ps4ks_scePthreadGetprio(void* thread, int* prio) __asm__("scePthreadGetprio");
int ps4ks_scePthreadSetprio(void* thread, int prio) __asm__("scePthreadSetprio");

typedef struct {
    char text[640];
    int len;
} ks_line;

static void ks_str(ks_line* l, const char* s) {
    while (s && *s && l->len < (int)sizeof(l->text) - 1) l->text[l->len++] = *s++;
}
static void ks_name(ks_line* l, const char* s, int max) {
    for (int i = 0; i < max && s[i]; i++)
        if (l->len < (int)sizeof(l->text) - 1) l->text[l->len++] = s[i] >= 0x20 && s[i] < 0x7f ? s[i] : '?';
}
static void ks_num(ks_line* l, long long v) {
    char d[24];
    unsigned long long u = v < 0 ? 0ull - (unsigned long long)v : (unsigned long long)v;
    int n = 0;
    if (v < 0) ks_str(l, "-");
    do d[n++] = (char)('0' + u % 10); while ((u /= 10) && n < (int)sizeof(d));
    while (n && l->len < (int)sizeof(l->text) - 1) l->text[l->len++] = d[--n];
}
static void ks_ms(ks_line* l, unsigned long long us) {
    ks_num(l, (long long)(us / 1000));
    ks_str(l, ".");
    ks_num(l, (long long)(us / 100 % 10));
}
static void ks_put(int fd, ks_line* l) {
    if (fd >= 0 && l->len > 0) (void)!write(fd, l->text, (size_t)l->len);
    l->len = 0;
}

static unsigned long long ks_now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000000ull + (unsigned long long)ts.tv_nsec / 1000u;
}
static void ks_sleep_ms(int ms) {
    struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

static int ks_get_own_prio(void) {
    int p = -1;
    return ps4ks_scePthreadGetprio(ps4ks_scePthreadSelf(), &p) == 0 ? p : -1;
}
static void ks_set_own_prio(int p) {
    if (p >= 256 && p <= 767)
        (void)ps4ks_scePthreadSetprio(ps4ks_scePthreadSelf(), p);
}

static long ks_sysctl(int* mib, unsigned int len, void* old, size_t* oldlen) {
    register long r10 __asm__("r10") = (long)oldlen;
    register long r8 __asm__("r8") = 0;
    register long r9 __asm__("r9") = 0;
    long rax = 202 /* SYS___sysctl */, rdx = (long)old, rdi = (long)mib, rsi = (long)len;
    unsigned char failed;
    __asm__ volatile("syscall\n\tsetc %1"
                     : "+a"(rax), "=qm"(failed), "+d"(rdx), "+r"(r10), "+r"(r8), "+r"(r9), "+D"(rdi), "+S"(rsi)
                     :
                     : "rcx", "r11", "memory", "cc");
    return failed ? -rax : 0;
}

struct ks_rtprio {
    unsigned short type, prio;
};
#define KS_RTP_LOOKUP 0
#define KS_RTP_SET 1
static long ks_rtprio_thread(int function, int lwpid, struct ks_rtprio* rtp) {
    register long r10 __asm__("r10") = 0;
    register long r8 __asm__("r8") = 0;
    register long r9 __asm__("r9") = 0;
    long rax = 466 /* SYS_rtprio_thread */, rdx = (long)rtp, rdi = function, rsi = lwpid;
    unsigned char failed;
    __asm__ volatile("syscall\n\tsetc %1"
                     : "+a"(rax), "=qm"(failed), "+d"(rdx), "+r"(r10), "+r"(r8), "+r"(r9), "+D"(rdi), "+S"(rsi)
                     :
                     : "rcx", "r11", "memory", "cc");
    return failed ? -rax : 0;
}
static int s_rtp_ok;
static int s_rtp_off;

static struct {
    int size, pid, tid, tdname, wmesg, lockname, stat, oncpu, lastcpu, kiflag, slptime, runtime;
} kl = {1096, 72, 600, 394, 411, 438, 388, 392, 393, 376, 316, 328};
#define KI_LOCKBLOCK 0x4
#define KS_BUFFER (2u << 20)

static unsigned char* s_buf;
static size_t s_buf_size;
static int s_ready;
static int s_pri_field = -1;
static int s_pri_raw256, s_pri_raw700;
static volatile int s_buf_lock;
static pthread_mutex_t s_init_lock = PTHREAD_MUTEX_INITIALIZER;
static char s_calibration[400];

static int rec_int(const unsigned char* e, int off) {
    int v;
    memcpy(&v, e + off, sizeof v);
    return v;
}
static unsigned short rec_pri(const unsigned char* e, int i) {
    unsigned short v = 0;
    if (kl.tid + 4 + 2 * i + 2 <= kl.size) memcpy(&v, e + kl.tid + 4 + 2 * i, sizeof v);
    return v;
}

static int buf_lock(int wait_ms) {
    for (int i = 0; __atomic_exchange_n(&s_buf_lock, 1, __ATOMIC_ACQUIRE); i++) {
        if (i >= wait_ms) return 0;
        ks_sleep_ms(1);
    }
    return 1;
}
static void buf_unlock(void) { __atomic_store_n(&s_buf_lock, 0, __ATOMIC_RELEASE); }

static int read_all(void) {
    int mib[3] = {1 /* CTL_KERN */, 14 /* KERN_PROC */, 0 /* KERN_PROC_ALL */};
    size_t len = s_buf_size;
    const long err = ks_sysctl(mib, 3, s_buf, &len);
    if ((err && err != -ENOMEM) || !kl.size) return 0;
    return (int)(len / (size_t)kl.size);
}

static const unsigned char* find_own(int n, const char* own) {
    const int pid = getpid(), tid = pthread_getthreadid_np(), name_len = (int)strlen(own);
    for (int i = 0; i < n; i++) {
        const unsigned char* e = s_buf + (size_t)i * kl.size;
        if (rec_int(e, kl.pid) == pid && rec_int(e, kl.tid) == tid && !memcmp(e + kl.tdname, own, (size_t)name_len + 1))
            return e;
    }
    return NULL;
}

static void ks_calibrate(const char* restore_name) {
    static const char own[] = "kstate calib";
    ks_line l = {.len = 0};
    int mib[3] = {1, 14, 0};
    size_t len = s_buf_size;
    long err = ks_sysctl(mib, 3, s_buf, &len);
    int size = 0;
    ks_str(&l, "kernel view: kern.proc.all ");
    if (err && err != -ENOMEM) {
        ks_str(&l, "error ");
        ks_num(&l, -err);
        ks_str(&l, ": no kernel view");
        s_ready = -1;
        goto done;
    }
    if (len >= sizeof size) memcpy(&size, s_buf, sizeof size);
    if (size < 1024 || size > 4096) {
        ks_str(&l, "records of ");
        ks_num(&l, size);
        ks_str(&l, " bytes: not kinfo_proc, no kernel view");
        s_ready = -1;
        goto done;
    }
    kl.size = size;
    ks_num(&l, (long long)(len / (size_t)size));
    ks_str(&l, " records of ");
    ks_num(&l, size);
    ks_str(&l, " bytes");

    ps4ks_scePthreadRename(ps4ks_scePthreadSelf(), own);
    int n = read_all();
    const unsigned char* e = find_own(n, own);
    if (!e) {
        const int pid = getpid(), tid = pthread_getthreadid_np();
        for (int i = 0; i < n && !e; i++) {
            const unsigned char* r = s_buf + (size_t)i * kl.size;
            for (int off = 300; off + (int)sizeof own < kl.size && off < 800; off++)
                if (!memcmp(r + off, own, sizeof own)) {
                    const int shift = off - 394;
                    int pid_at = -1, tid_at = -1;
                    for (int o = 40; o < 160 && pid_at < 0; o += 4)
                        if (rec_int(r, o) == pid) pid_at = o;
                    for (int o = 520; o + 4 <= kl.size && tid_at < 0; o += 4)
                        if (rec_int(r, o) == tid) tid_at = o;
                    if (pid_at < 0 || tid_at < 0) continue;
                    kl.pid = pid_at;
                    kl.tid = tid_at;
                    kl.tdname = off;
                    kl.wmesg = 411 + shift;
                    kl.lockname = 438 + shift;
                    kl.stat = 388 + shift;
                    kl.oncpu = 392 + shift;
                    kl.lastcpu = 393 + shift;
                    kl.kiflag = 376 + shift;
                    kl.slptime = 316 + shift;
                    kl.runtime = 328 + shift;
                    e = r;
                    break;
                }
        }
    }
    if (!e) {
        ks_str(&l, "; own record not found: FreeBSD 9 layout kept");
    } else {
        ks_str(&l, "; pid at ");
        ks_num(&l, kl.pid);
        ks_str(&l, ", tid at ");
        ks_num(&l, kl.tid);
        ks_str(&l, ", name at ");
        ks_num(&l, kl.tdname);
        ks_str(&l, ", state ");
        ks_num(&l, e[kl.stat]);
        unsigned short at700[4], at256[4];
        struct ks_rtprio r700 = {0, 0}, r256 = {0, 0};
        const int was = ks_get_own_prio();
        ks_set_own_prio(700);
        const long e700 = ks_rtprio_thread(KS_RTP_LOOKUP, 0, &r700);
        n = read_all();
        e = find_own(n, own);
        for (int i = 0; i < 4; i++) at700[i] = e ? rec_pri(e, i) : 0;
        ks_set_own_prio(256);
        const long e256 = ks_rtprio_thread(KS_RTP_LOOKUP, 0, &r256);
        n = read_all();
        e = find_own(n, own);
        for (int i = 0; i < 4; i++) at256[i] = e ? rec_pri(e, i) : 0;
        for (int i = 0; i < 4 && s_pri_field < 0; i++)
            if (at700[i] != at256[i]) {
                s_pri_field = i;
                s_pri_raw256 = at256[i];
                s_pri_raw700 = at700[i];
            }
        int seen257 = -1;
        if (!e700 && !e256 && r700.type == r256.type && (int)r700.prio - (int)r256.prio == 700 - 256 &&
            s_pri_field >= 0) {
            const int off = 700 - (int)r700.prio;
            struct ks_rtprio t = {r256.type, (unsigned short)(257 - off)}, back = {0, 0};
            const long e257 = ks_rtprio_thread(KS_RTP_SET, 0, &t);
            if (!e257 && !ks_rtprio_thread(KS_RTP_LOOKUP, 0, &back) && back.prio == t.prio) {
                n = read_all();
                e = find_own(n, own);
                const int raw = e ? rec_pri(e, s_pri_field) : -1;
                if (raw >= 0 && s_pri_raw700 != s_pri_raw256)
                    seen257 = 256 + (raw - s_pri_raw256) * (700 - 256) / (s_pri_raw700 - s_pri_raw256);
                if (seen257 == 257) {
                    s_rtp_off = off;
                    s_rtp_ok = 1;
                }
            }
        }
        if (was > 0) ks_set_own_prio(was);
        if (s_pri_field >= 0) {
            ks_str(&l, "; pri_field=");
            ks_num(&l, s_pri_field);
        }
    }
    {
        char k[17];
        size_t rn = restore_name ? strlen(restore_name) : 0;
        if (rn > 16) rn = 16;
        memcpy(k, restore_name ? restore_name : "", rn);
        k[rn] = 0;
        ps4ks_scePthreadRename(ps4ks_scePthreadSelf(), rn ? k : "(unnamed)");
    }
    s_ready = 1;
done:
    l.text[l.len] = 0;
    memcpy(s_calibration, l.text, (size_t)l.len + 1 < sizeof s_calibration ? (size_t)l.len + 1 : sizeof s_calibration);
    s_calibration[sizeof s_calibration - 1] = 0;
}

int ps4_kstate_init(const char* own_name) {
    pthread_mutex_lock(&s_init_lock);
    if (!s_ready) {
        void* buffer = NULL;
        if (sceKernelMapFlexibleMemory(&buffer, KS_BUFFER, PROT_READ | PROT_WRITE, 0) == 0) {
            s_buf = (unsigned char*)buffer;
            s_buf_size = KS_BUFFER;
            memset(s_buf, 0, s_buf_size);
            ks_calibrate(own_name);
        } else {
            s_ready = -1;
            memcpy(s_calibration, "kernel view: no memory for buffer", 34);
        }
    }
    pthread_mutex_unlock(&s_init_lock);
    return s_ready > 0 ? 0 : -1;
}

const char* ps4_kstate_calibration(void) { return s_calibration; }

static int decode_priority(const unsigned char* e) {
    if (s_pri_field < 0 || s_pri_raw700 == s_pri_raw256) return -1;
    const int raw = rec_pri(e, s_pri_field);
    return 256 + (raw - s_pri_raw256) * (700 - 256) / (s_pri_raw700 - s_pri_raw256);
}

static void fill(ps4_kstate_thread_t* t, const unsigned char* e) {
    memset(t, 0, sizeof *t);
    t->tid = rec_int(e, kl.tid);
    memcpy(t->name, e + kl.tdname, 16);
    t->name[16] = 0;
    t->stat = e[kl.stat];
    t->oncpu = e[kl.oncpu];
    t->lastcpu = e[kl.lastcpu];
    memcpy(t->wmesg, e + kl.wmesg, 8);
    t->wmesg[8] = 0;
    memcpy(t->lockname, e + kl.lockname, 8);
    t->lockname[8] = 0;
    long kiflag;
    memcpy(&kiflag, e + kl.kiflag, sizeof kiflag);
    t->on_lock = t->stat == 7 || (kiflag & KI_LOCKBLOCK);
    t->slptime = (unsigned)rec_int(e, kl.slptime);
    memcpy(&t->runtime_us, e + kl.runtime, sizeof t->runtime_us);
    for (int i = 0; i < 4; i++) t->pri_raw[i] = rec_pri(e, i);
    t->priority = decode_priority(e);
}

static int read_own(ps4_kstate_thread_t* out, int max, int wait_ms) {
    if (s_ready <= 0 || !buf_lock(wait_ms)) return -1;
    const int n = read_all(), pid = getpid();
    int count = 0;
    for (int i = 0; i < n && count < max; i++) {
        const unsigned char* e = s_buf + (size_t)i * kl.size;
        if (rec_int(e, kl.pid) == pid) fill(&out[count++], e);
    }
    buf_unlock();
    return n ? count : -1;
}

int ps4_kstate_read(ps4_kstate_thread_t* out, int max) { return read_own(out, max, 1000); }

#define KS_MAX 256

int ps4_kstate_counts(int* out_running, int* out_ready_starved, int* out_sleep_umtx, int* out_sleep_other,
                      int* out_on_lock) {
    ps4_kstate_thread_t cur[KS_MAX];
    const int n = read_own(cur, KS_MAX, 5);
    if (n < 0) return -1;
    int run = 0, rdy = 0, umtx = 0, slp = 0, lock = 0;
    for (int i = 0; i < n; i++) {
        const ps4_kstate_thread_t* t = &cur[i];
        if (t->on_lock) lock++;
        else if (t->stat == 3) {
            if (!strncmp(t->wmesg, "umtx", 4) || !strncmp(t->wmesg, "ucond", 5))
                umtx++;
            else
                slp++;
        } else if (t->stat == 2 && t->oncpu != 0xff) {
            run++;
        } else if (t->stat == 2) {
            rdy++;
        }
    }
    if (out_running) *out_running = run;
    if (out_ready_starved) *out_ready_starved = rdy;
    if (out_sleep_umtx) *out_sleep_umtx = umtx;
    if (out_sleep_other) *out_sleep_other = slp;
    if (out_on_lock) *out_on_lock = lock;
    return n;
}

static void put_thread_name(ks_line* l, const ps4_kstate_thread_t* t) {
    char watched[32];
    if (t->name[0] && strcmp(t->name, "(unnamed)")) {
        ks_name(l, t->name, 16);
    } else if (ps4_watched_name(t->tid, watched, sizeof watched) == 0 && watched[0] && strcmp(watched, "(unnamed)")) {
        ks_name(l, watched, 31);
    } else {
        ks_str(l, "thread ");
        ks_num(l, t->tid);
    }
}

static void put_state(ks_line* l, const ps4_kstate_thread_t* t) {
    if (t->on_lock) {
        ks_str(l, "on kernel lock '");
        ks_name(l, t->lockname, 8);
        ks_str(l, "'");
    } else if (t->stat == 3) {
        ks_str(l, "asleep in ");
        ks_name(l, t->wmesg, 8);
        ks_str(l, " ");
        ks_num(l, t->slptime);
        ks_str(l, " s");
    } else if (t->stat == 2) {
        if (t->oncpu != 0xff) {
            ks_str(l, "running on core ");
            ks_num(l, t->oncpu);
        } else {
            ks_str(l, "READY, no core (last core ");
            ks_num(l, t->lastcpu);
            ks_str(l, ")");
        }
    } else {
        ks_str(l, t->stat == 4 ? "stopped" : t->stat == 5 ? "ended" : t->stat == 6 ? "waiting" : "state ");
        if (t->stat < 4 || t->stat > 6) ks_num(l, t->stat);
    }
}

void ps4_kstate_report(int fd, const char* title, int interval_ms) {
    static ps4_kstate_thread_t a[KS_MAX], b[KS_MAX];
    ks_line l = {.len = 0};
    ks_str(&l, "==== ");
    ks_str(&l, title);
    ks_str(&l, ": kernel thread view (");
    ks_num(&l, interval_ms);
    ks_str(&l, " ms)\n");
    ks_put(fd, &l);
    if (s_calibration[0]) {
        ks_str(&l, s_calibration);
        ks_str(&l, "\n");
        ks_put(fd, &l);
    }
    const int na = read_own(a, KS_MAX, 200);
    int nb = na;
    if (interval_ms > 0) {
        ks_sleep_ms(interval_ms);
        nb = read_own(b, KS_MAX, 200);
    } else if (na > 0) {
        memcpy(b, a, (size_t)na * sizeof(a[0]));
    }
    if (na < 0 || nb < 0) {
        ks_str(&l, "(kernel thread view unavailable)\n");
        ks_put(fd, &l);
        return;
    }
    int running = 0, ready = 0, asleep = 0, lock = 0;
    for (int i = 0; i < nb; i++) {
        const ps4_kstate_thread_t* t = &b[i];
        const ps4_kstate_thread_t* was = NULL;
        if (interval_ms > 0) {
            for (int j = 0; j < na && !was; j++)
                if (a[j].tid == t->tid) was = &a[j];
        }
        if (t->on_lock) lock++;
        else if (t->stat == 3) asleep++;
        else if (t->stat == 2 && t->oncpu != 0xff) running++;
        else if (t->stat == 2) ready++;
        ks_str(&l, "-- ");
        put_thread_name(&l, t);
        ks_str(&l, " (tid ");
        ks_num(&l, t->tid);
        ks_str(&l, ", prio ");
        if (t->priority > 0) ks_num(&l, t->priority);
        else ks_num(&l, t->pri_raw[0]);
        ks_str(&l, "): ");
        if (was) {
            put_state(&l, was);
            ks_str(&l, " -> ");
        }
        put_state(&l, t);
        ks_str(&l, "; CPU ");
        ks_ms(&l, t->runtime_us);
        ks_str(&l, " ms");
        if (was) {
            ks_str(&l, was->runtime_us != t->runtime_us ? " (+" : " (none");
            if (was->runtime_us != t->runtime_us) {
                ks_ms(&l, t->runtime_us - was->runtime_us);
                ks_str(&l, " ms");
            }
            ks_str(&l, ")");
            if (was->stat == 2 && was->oncpu == 0xff && t->stat == 2 && t->oncpu == 0xff &&
                was->runtime_us == t->runtime_us)
                ks_str(&l, " STARVED");
        }
        ks_str(&l, "\n");
        ks_put(fd, &l);
    }
    ks_str(&l, "== ");
    ks_num(&l, nb);
    ks_str(&l, " threads: ");
    ks_num(&l, running);
    ks_str(&l, " running, ");
    ks_num(&l, ready);
    ks_str(&l, " ready without core, ");
    ks_num(&l, asleep);
    ks_str(&l, " asleep, ");
    ks_num(&l, lock);
    ks_str(&l, " on kernel locks\n");
    ks_put(fd, &l);
}

typedef struct {
    int tid;
    unsigned long long runtime;
    unsigned char ready;
    int ready_ms;
    unsigned on_core, passes_seen, starved, boosts;
    unsigned boosts_all;
    unsigned char told;
    char name[32];
} guard_entry;

static guard_entry s_g[KS_MAX];
static int s_gn;
static volatile int s_g_lock;
static struct {
    int period_ms, starve_ms, boost, log_fd;
    unsigned long long passes, report_passes, boosts, read_us, read_us_max;
    int self_tid;
    volatile int on;
} s_guard;

static void g_lock(void) {
    while (__atomic_exchange_n(&s_g_lock, 1, __ATOMIC_ACQUIRE)) ks_sleep_ms(1);
}
static void g_unlock(void) { __atomic_store_n(&s_g_lock, 0, __ATOMIC_RELEASE); }

static guard_entry* g_find(int tid, int add) {
    for (int i = 0; i < s_gn; i++)
        if (s_g[i].tid == tid) return &s_g[i];
    if (!add) return NULL;
    if (s_gn < KS_MAX) {
        guard_entry* e = &s_g[s_gn++];
        memset(e, 0, sizeof *e);
        e->tid = tid;
        return e;
    }
    for (int i = 0; i < s_gn; i++)
        if (!s_g[i].passes_seen && !s_g[i].boosts_all) {
            memset(&s_g[i], 0, sizeof s_g[i]);
            s_g[i].tid = tid;
            return &s_g[i];
        }
    return NULL;
}

static void entry_name(guard_entry* e, const ps4_kstate_thread_t* t) {
    char watched[32];
    if (t->name[0] && strcmp(t->name, "(unnamed)")) {
        memcpy(e->name, t->name, 17);
    } else if (ps4_watched_name(t->tid, watched, sizeof watched) == 0 && watched[0] && strcmp(watched, "(unnamed)")) {
        memcpy(e->name, watched, sizeof e->name);
        e->name[sizeof e->name - 1] = 0;
    } else {
        ks_line l = {.len = 0};
        ks_str(&l, "tid ");
        ks_num(&l, t->tid);
        l.text[l.len] = 0;
        memcpy(e->name, l.text, (size_t)l.len + 1);
    }
}

static int g_raise(int tid, int boost, int* old, struct ks_rtprio* old_rtp) {
    *old = -1;
    if (s_rtp_ok) {
        if (ks_rtprio_thread(KS_RTP_LOOKUP, tid, old_rtp)) return -1;
        *old = (int)old_rtp->prio + s_rtp_off;
        if (*old > 0 && *old <= boost) return 1;
        struct ks_rtprio b = {old_rtp->type, (unsigned short)(boost - s_rtp_off)};
        return ks_rtprio_thread(KS_RTP_SET, tid, &b) ? -1 : 0;
    }
    return ps4_watched_set_priority(tid, boost, old, 1);
}
static void g_undo(int tid, int boost, int old, const struct ks_rtprio* old_rtp) {
    if (s_rtp_ok) {
        struct ks_rtprio now;
        if (!ks_rtprio_thread(KS_RTP_LOOKUP, tid, &now) && (int)now.prio + s_rtp_off == boost) {
            struct ks_rtprio back = *old_rtp;
            ks_rtprio_thread(KS_RTP_SET, tid, &back);
        }
        return;
    }
    ps4_watched_set_priority(tid, old, NULL, 0);
}

static void* guard_thread(void* arg) {
    (void)arg;
    static ps4_kstate_thread_t cur[KS_MAX];
    static struct {
        int tid, old;
        struct ks_rtprio old_rtp;
    } boosted[KS_MAX];
    int nboosted = 0;
    ps4_kit_name_thread("ps4 guard");
    ps4_kstate_init("ps4 guard");
    ks_set_own_prio(256);
    s_guard.self_tid = pthread_getthreadid_np();
    if (s_ready <= 0) return NULL;
    for (;;) {
        ks_sleep_ms(s_guard.period_ms);
        for (int i = 0; i < nboosted; i++) g_undo(boosted[i].tid, s_guard.boost, boosted[i].old, &boosted[i].old_rtp);
        nboosted = 0;
        if (!s_guard.on) continue;
        const unsigned long long t0 = ks_now_us();
        const int n = read_own(cur, KS_MAX, 50);
        const unsigned long long cost = ks_now_us() - t0;
        if (n < 0) continue;
        s_guard.passes++;
        s_guard.read_us += cost;
        if (cost > s_guard.read_us_max) s_guard.read_us_max = cost;
        g_lock();
        s_guard.report_passes++;
        for (int i = 0; i < s_gn; i++) s_g[i].ready = 0;
        for (int i = 0; i < n; i++) {
            const ps4_kstate_thread_t* t = &cur[i];
            if (t->tid == s_guard.self_tid) continue;
            guard_entry* e = g_find(t->tid, 1);
            if (!e) continue;
            if (!e->name[0] || e->passes_seen == 0) entry_name(e, t);
            e->passes_seen++;
            if (t->stat == 2 && t->oncpu != 0xff) e->on_core++;
            const unsigned char ready_now = t->stat == 2 && t->oncpu == 0xff;
            if (!ready_now || t->runtime_us != e->runtime) {
                e->runtime = t->runtime_us;
                e->ready_ms = 0;
                e->ready = ready_now;
                continue;
            }
            e->ready = 1;
            e->ready_ms += s_guard.period_ms;
            if (e->ready_ms >= s_guard.starve_ms) {
                e->starved++;
                int old = -1;
                struct ks_rtprio old_rtp = {0, 0};
                const int set = nboosted < KS_MAX ? g_raise(t->tid, s_guard.boost, &old, &old_rtp) : -2;
                if (set == 0) {
                    boosted[nboosted].tid = t->tid;
                    boosted[nboosted].old = old;
                    boosted[nboosted].old_rtp = old_rtp;
                    nboosted++;
                    e->boosts++;
                    e->boosts_all++;
                    s_guard.boosts++;
                }
                e->ready_ms = 0;
            }
        }
        g_unlock();
    }
    return NULL;
}

void ps4_kit_start_starvation_guard(int period_ms, int starve_ms, int boost_priority, int log_fd) {
    if (s_guard.period_ms) return;
    s_guard.period_ms = period_ms > 10 ? period_ms : 10;
    s_guard.starve_ms = starve_ms > s_guard.period_ms ? starve_ms : s_guard.period_ms;
    s_guard.boost = boost_priority >= 256 && boost_priority <= 767 ? boost_priority : 500;
    s_guard.log_fd = log_fd;
    s_guard.on = 1;
    pthread_t t;
    if (pthread_create(&t, NULL, guard_thread, NULL) == 0) pthread_detach(t);
}

void ps4_guard_set_enabled(int on) { s_guard.on = on != 0; }

void ps4_guard_report(char* out, size_t size, int top) {
    if (!out || !size) return;
    out[0] = 0;
    if (!s_guard.period_ms || s_ready <= 0) return;
    ks_line l = {.len = 0};
    g_lock();
    const unsigned long long passes = s_guard.report_passes;
    int order[KS_MAX], m = 0;
    for (int i = 0; i < s_gn; i++)
        if (s_g[i].on_core) order[m++] = i;
    for (int i = 0; i < m; i++)
        for (int j = i + 1; j < m; j++)
            if (s_g[order[j]].on_core > s_g[order[i]].on_core) {
                const int x = order[i];
                order[i] = order[j];
                order[j] = x;
            }
    ks_str(&l, "cores (");
    ks_num(&l, (long long)passes);
    ks_str(&l, " looks):");
    for (int i = 0; i < m && i < top; i++) {
        const guard_entry* e = &s_g[order[i]];
        ks_str(&l, i ? ", " : " ");
        ks_name(&l, e->name, 31);
        ks_str(&l, " ");
        ks_num(&l, passes ? (long long)(e->on_core * 100ull / passes) : 0);
        ks_str(&l, "%");
    }
    unsigned long long boosts = 0;
    for (int i = 0; i < s_gn; i++) boosts += s_g[i].boosts;
    ks_str(&l, "; starved=");
    ks_num(&l, (long long)boosts);
    for (int i = 0; i < s_gn; i++) {
        s_g[i].on_core = 0;
        s_g[i].boosts = 0;
        s_g[i].starved = 0;
        s_g[i].passes_seen = 0;
    }
    s_guard.report_passes = 0;
    g_unlock();
    l.text[l.len] = 0;
    const size_t n = (size_t)l.len < size - 1 ? (size_t)l.len : size - 1;
    memcpy(out, l.text, n);
    out[n] = 0;
}

void ps4_kit_name_thread(const char* name) {
    if (!name) return;
    char k[17];
    size_t n = strlen(name);
    if (n > 16) n = 16;
    memcpy(k, name, n);
    k[n] = 0;
    ps4ks_scePthreadRename(ps4ks_scePthreadSelf(), k);
    ps4_watch_thread(name);
}
