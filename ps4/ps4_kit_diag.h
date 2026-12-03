// Caliza PS4 diagnostics interface (adapted from ps4-kit runtime/ps4_kit_diag.h).
#pragma once

#include <stddef.h>
#include <stdint.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

#ifdef __cplusplus
#define PS4_DIAG_CONFIG_ extern "C" __attribute__((used))
#else
#define PS4_DIAG_CONFIG_ __attribute__((used))
#endif
#define PS4_DIAG_DATA_DIR(path) PS4_DIAG_CONFIG_ const char ps4_diag_config_data_dir[] = path

const char* ps4_diag_data_dir(void);
const char* ps4_diag_crash_log_path(void);

void ps4_diag_set_crash_log(int on);
int ps4_diag_crash_log_enabled(void);

void ps4_diag_set_boot_trace(int on);
int ps4_diag_boot_trace_enabled(void);
void ps4_boot_trace(const char* stage);
void ps4_boot_tracef(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void ps4_trace_callers(const char* what);

void ps4_install_signal_stack(void);
void ps4_diag_set_open_tracking(int on);
void ps4_open_calls_report(const unsigned char* skip);

void ps4_watch_thread(const char* name);
void ps4_dump_thread_stacks(const char* path, const char* reason);
void ps4_diag_set_thread_dumps(int on);
int ps4_diag_thread_dumps_enabled(void);
int ps4_watched_set_priority(int tid, int priority, int* old_priority, int only_raise);
int ps4_watched_name(int tid, char* out, size_t size);

typedef struct {
    int tid;
    char name[17];
    unsigned char stat;             // 2 running or ready, 3 asleep, 7 on a kernel lock
    unsigned char oncpu;            // running core; 0xff = ready/not running
    unsigned char lastcpu;
    unsigned char on_lock;
    char wmesg[9];                  // umtxn, ucond, nanslp, sbwait, ...
    char lockname[9];
    unsigned int slptime;
    unsigned long long runtime_us;
    int priority;                   // 256..767, -1 unknown
    unsigned short pri_raw[4];
} ps4_kstate_thread_t;

int ps4_kstate_init(const char* own_name);
const char* ps4_kstate_calibration(void);
int ps4_kstate_read(ps4_kstate_thread_t* out, int max);
void ps4_kstate_report(int fd, const char* title, int interval_ms);
int ps4_kstate_counts(int* out_running, int* out_ready_starved, int* out_sleep_umtx, int* out_sleep_other,
                      int* out_on_lock);
void ps4_kit_start_starvation_guard(int period_ms, int starve_ms, int boost_priority, int log_fd);
void ps4_guard_set_enabled(int on);
void ps4_guard_report(char* out, size_t size, int top);
void ps4_kit_name_thread(const char* name);

void ps4_thread_cpu_tick(void);
void ps4_thread_busy_report(char* out, size_t size, int min_percent);
void ps4_thread_cpu_sample(int slot);
double ps4_thread_cpu_seconds(int slot);
void ps4_wait_add(int slot, long long ns);
long long ps4_wait_total(int slot);

// All profiling/dumping starts OFF by default; guest RAM dumps are permanently disabled.
void ps4_sampler_register_thread(const char* name);
void ps4_sampler_set_enabled(int on);
int ps4_sampler_enabled(void);
void ps4_sampler_start(void);
void ps4_sampler_set_guest_ram(void* base, uint32_t size);
void ps4_sampler_set_code_dumps(int on);

void ps4_hot_profiler_set_enabled(int on);
int ps4_hot_profiler_enabled(void);

#ifdef __cplusplus
}
#endif

#ifdef PS4_KIT_DIAG_INTERNAL
extern "C" char __orbis_text_start[];
extern "C" char __orbis_text_end[];

namespace ps4diag {

constexpr int kMcontextOffset = 0x40;
constexpr int kRdiIndex = 1, kRsiIndex = 2, kRdxIndex = 3, kR10Index = 10, kRbpIndex = 9;
constexpr int kRipIndex = 20, kRspIndex = 23;
// On PS4, system SPRXs live at 0x800000000..0x880000000; PCSX2's 106 MiB JIT arena is mapped at 0xff0000000.
// Capping kSystemEnd at 0x900000000 prevents JIT RIPs from being misclassified as system library calls.
constexpr uint64_t kSystemLibs = 0x800000000ULL, kSystemEnd = 0x900000000ULL;

inline const uint64_t* regsOf(void* context) {
    return reinterpret_cast<const uint64_t*>(static_cast<char*>(context) + kMcontextOffset);
}
inline uintptr_t textStart() { return reinterpret_cast<uintptr_t>(__orbis_text_start); }
inline uintptr_t textEnd() {
    const uintptr_t end = reinterpret_cast<uintptr_t>(__orbis_text_end);
    return end > textStart() ? end : textStart() + 0x4000000u;
}
inline bool isCode(uint64_t a) { return a >= textStart() && a < textEnd(); }
inline uint64_t toElf(uint64_t a) { return a - textStart(); }
inline bool isSystem(uint64_t a) { return a >= kSystemLibs && a < kSystemEnd; }

inline int indirectCallLength(uint8_t modrm, uint8_t sib) {
    const int mod = modrm >> 6, rm = modrm & 7;
    if (mod == 3)
        return 2;
    int length = 2;
    if (rm == 4)
        length += 1 + ((mod == 0 && (sib & 7) == 5) ? 4 : 0);
    else if (mod == 0 && rm == 5)
        length += 4;
    return length + (mod == 1 ? 1 : mod == 2 ? 4 : 0);
}

inline bool isReturnAddress(uint64_t a) {
    if (a < textStart() + 8 || a >= textEnd())
        return false;
    const auto* r = reinterpret_cast<const uint8_t*>(a);
    if (r[-5] == 0xE8)
        return true;
    for (int length = 2; length <= 7; length++) {
        const uint8_t* p = r - length;
        if (p[0] == 0xFF && ((p[1] >> 3) & 7) == 2 && indirectCallLength(p[1], p[2]) == length)
            return true;
        if (length >= 3 && (p[0] & 0xF0) == 0x40 && p[1] == 0xFF && ((p[2] >> 3) & 7) == 2 &&
            indirectCallLength(p[2], p[3]) == length - 1)
            return true;
    }
    if (r[-8] >= 0x40 && r[-8] <= 0x4F && r[-7] == 0xFF && ((r[-6] >> 3) & 7) == 2 &&
        indirectCallLength(r[-6], r[-5]) == 7)
        return true;
    return false;
}

inline bool inSyscall(uint64_t rip) {
    if (!isSystem(rip))
        return false;
    const auto* code = reinterpret_cast<const uint8_t*>(rip);
    if ((rip & 0xFFF) >= 2 && code[-2] == 0x0F && code[-1] == 0x05)
        return true;
    return (rip & 0xFFF) <= 0xFFE && code[0] == 0x0F && code[1] == 0x05;
}

}  // namespace ps4diag
#endif  // PS4_KIT_DIAG_INTERNAL
