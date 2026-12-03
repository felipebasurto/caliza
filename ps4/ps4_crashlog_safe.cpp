// SPDX-License-Identifier: MPL-2.0
// Crash diagnostics for Caliza PS4 builds.
//
// Modified copy of ps4-kit runtime/ps4_crashlog.cpp (Mozilla Public License 2.0). Caliza keeps this
// copy because open() diagnostics must never read past a shallow worker thread's stack, stack scans
// must filter for true CALL return addresses via pipe-probed readability checks, and all diagnostic
// paths stay strictly inside /data/caliza without legacy root migration here.

#define PS4_KIT_DIAG_INTERNAL
#include "ps4_kit_diag.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cxxabi.h>
#include <exception>
#include <typeinfo>

extern "C" __attribute__((weak)) const char ps4_diag_config_data_dir[] = "/data/caliza";
extern "C" __attribute__((weak)) void ps4_crash_guest_info();
extern "C" __attribute__((weak)) void ps4_crash_guest_regs(int fd);
extern "C" __attribute__((weak)) void ps4_crash_jit_info(int fd, uint64_t rip, int brief);
extern "C" __attribute__((weak)) void ps4_crash_note();
extern "C" __attribute__((weak)) void ps4_crash_restart();
extern "C" __attribute__((weak)) int ps4_lazy_stack_fault(uint64_t address);

[[noreturn]] static void endAfterCrash(int status) {
    if (ps4_crash_restart)
        ps4_crash_restart();
    _exit(status);
}

struct BsdSignalStack {
    void* sp;
    size_t size;
    int flags;
};
extern "C" int ps4_sigaltstack(const BsdSignalStack* stack, BsdSignalStack* old) __asm__("sigaltstack");

extern "C" void ps4_install_signal_stack() {
    constexpr size_t kSignalStackSize = 64 * 1024;
    void* stack = malloc(kSignalStackSize);
    if (!stack)
        return;
    const BsdSignalStack signalStack{stack, kSignalStackSize, 0};
    if (ps4_sigaltstack(&signalStack, nullptr) != 0)
        free(stack);
}

extern "C" int __real_pthread_create(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*);

namespace {

constexpr int kSigIll = 4, kSigAbrt = 6, kSigFpe = 8, kSigBus = 10, kSigSegv = 11;
constexpr int kSaSiginfo = 0x40, kSaOnstack = 0x1;
constexpr const char* kRegNames[] = {"rdi", "rsi", "rdx", "rcx", "r8",  "r9",  "rax", "rbx",
                                     "rbp", "r10", "r11", "r12", "r13", "r14", "r15"};

int g_traceFd = -1;
int g_probePipe[2] = {-1, -1};
std::atomic_flag g_probePipeLock = ATOMIC_FLAG_INIT;
std::atomic<bool> g_crash_log_on{true};
std::atomic<bool> g_boot_trace_on{true};
std::atomic<bool> g_open_track_on{true};

const char* dataDir() {
    if (ps4_diag_config_data_dir && ps4_diag_config_data_dir[0])
        return ps4_diag_config_data_dir;
    return "/data/caliza";
}

const char* crashLogPath() {
    static char s_path[192];
    if (!s_path[0])
        snprintf(s_path, sizeof(s_path), "%s/crash.log", dataDir());
    return s_path;
}

int traceFd() {
    if (!g_boot_trace_on.load(std::memory_order_relaxed))
        return -1;
    if (g_traceFd < 0) {
        const char* dir = dataDir();
        mkdir(dir, 0777);
        char cur[192], prevGame[192], prevLauncher[192], stopFlag[192];
        snprintf(cur, sizeof(cur), "%s/boot-trace.log", dir);
        snprintf(prevGame, sizeof(prevGame), "%s/boot-trace-game.log", dir);
        snprintf(prevLauncher, sizeof(prevLauncher), "%s/boot-trace-launcher.log", dir);
        snprintf(stopFlag, sizeof(stopFlag), "%s/last-stop.txt", dir);

        struct stat st;
        static char head[2048];
        bool gameRun = false;
        const int previous = open(cur, O_RDONLY);
        if (previous >= 0) {
            const ssize_t n = read(previous, head, sizeof(head) - 1);
            close(previous);
            head[n > 0 ? n : 0] = 0;
            gameRun = strstr(head, "] game: ") != nullptr;
        }
        if (gameRun || stat(stopFlag, &st) == 0)
            rename(cur, prevGame);
        else if (previous >= 0)
            rename(cur, prevLauncher);
        g_traceFd = open(cur, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    }
    return g_traceFd;
}

void writeAll(int fd, const char* text) {
    size_t length = strlen(text);
    while (length > 0) {
        ssize_t written = write(fd, text, length);
        if (written <= 0)
            return;
        text += written;
        length -= static_cast<size_t>(written);
    }
}

__attribute__((format(printf, 2, 3))) void writeFormat(int fd, const char* fmt, ...) {
    char line[256];
    va_list args;
    va_start(args, fmt);
    vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    writeAll(fd, line);
}

// Non-faulting readability probe: kernel copies 8 bytes into g_probePipe and returns EFAULT if unmapped.
// Non-crash callers serialize on g_probePipeLock; crashHandler bypasses it to avoid deadlocking on a fault.
bool readable(const void* address, bool inCrash = false) {
    if (g_probePipe[0] < 0 || reinterpret_cast<uintptr_t>(address) < 0x10000)
        return false;
    if (!inCrash && g_probePipeLock.test_and_set(std::memory_order_acquire))
        return false;
    bool ok = false;
    if (write(g_probePipe[1], address, 8) == 8) {
        char drain[8];
        read(g_probePipe[0], drain, sizeof(drain));
        ok = true;
    }
    if (!inCrash)
        g_probePipeLock.clear(std::memory_order_release);
    return ok;
}

// Reads stack words from `start` while mapped: probes word 0 and every 4 KiB page boundary.
template <typename Visit>
void scanStack(const uint64_t* start, int maxWords, Visit visit, bool inCrash = false) {
    for (int i = 0; i < maxWords; i++) {
        const uint64_t* p = start + i;
        if ((i == 0 || (reinterpret_cast<uintptr_t>(p) & 0xfff) == 0) && !readable(p, inCrash))
            return;
        if (!visit(i, *p))
            return;
    }
}

void setHandler(int sig, void (*handler)(int, siginfo_t*, void*), int flags) {
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    memcpy(&action, &handler, sizeof(handler));
    action.sa_flags = flags;
    sigemptyset(&action.sa_mask);
    sigaction(sig, &action, nullptr);
}

void crashHandler(int sig, siginfo_t* info, void* context) {
    const auto* regs = ps4diag::regsOf(context);
    const uint64_t address = *reinterpret_cast<const uint64_t*>(reinterpret_cast<char*>(info) + 24);
    if ((sig == kSigSegv || sig == kSigBus) && ps4_lazy_stack_fault && ps4_lazy_stack_fault(address))
        return;

    static volatile int s_depth = 0;
    {
        const uint64_t rip = regs[ps4diag::kRipIndex];
        static char early[200];
        if (g_traceFd >= 0) {
            const int n = snprintf(early, sizeof(early),
                                   "fatal signal %d (depth %d): rip 0x%llx%s elf 0x%llx, address 0x%llx\n",
                                   sig, s_depth, static_cast<unsigned long long>(rip),
                                   ps4diag::isCode(rip) ? "" : " (not eboot code)",
                                   static_cast<unsigned long long>(ps4diag::toElf(rip)),
                                   static_cast<unsigned long long>(address));
            if (n > 0)
                write(g_traceFd, early, static_cast<size_t>(n));
        }
    }
    const int depth = s_depth;
    s_depth = depth + 1;
    if (depth > 0)
        _exit(128 + sig);

    int fd = g_crash_log_on.load(std::memory_order_relaxed)
                 ? open(crashLogPath(), O_WRONLY | O_CREAT | O_APPEND, 0666)
                 : -1;
    const bool ownFile = fd >= 0;
    if (!ownFile && traceFd() >= 0) {
        writeFormat(traceFd(), "signal %d: crash.log cannot be opened (errno %d), the report follows here\n", sig,
                    errno);
        fd = traceFd();
    }
    if (fd >= 0) {
        const uint64_t rip = regs[ps4diag::kRipIndex];
        const uint64_t rsp = regs[ps4diag::kRspIndex];
        struct timespec mono{};
        clock_gettime(CLOCK_MONOTONIC, &mono);
        writeFormat(fd, "\n=== signal %d (code %d), pid %d, mono_s %llu, fault address 0x%llx\n", sig,
                    *reinterpret_cast<const int*>(reinterpret_cast<char*>(info) + 8),
                    static_cast<int>(getpid()), static_cast<unsigned long long>(mono.tv_sec),
                    static_cast<unsigned long long>(address));
        writeFormat(fd, "rip 0x%llx%s elf 0x%llx, rsp 0x%llx, text at %p\n",
                    static_cast<unsigned long long>(rip), ps4diag::isCode(rip) ? "" : " (not eboot code)",
                    static_cast<unsigned long long>(ps4diag::toElf(rip)), static_cast<unsigned long long>(rsp),
                    reinterpret_cast<const void*>(ps4diag::textStart()));
        for (int i = 0; i < 15; i++)
            writeFormat(fd, "%s 0x%llx%s", kRegNames[i], static_cast<unsigned long long>(regs[1 + i]),
                        i % 4 == 3 ? "\n" : "  ");
        const bool overflow = address < rsp && rsp - address < 0x10000;
        if (overflow)
            writeAll(fd, "\nthe fault is just below the stack pointer: this thread ran out of stack\n");
        if (ps4_crash_guest_regs) {
            writeAll(fd, "\n");
            ps4_crash_guest_regs(fd);
        }
        if (ps4_crash_jit_info && !ps4diag::isCode(rip))
            ps4_crash_jit_info(fd, rip, 0);

        // Return addresses only (CALL rel32 / FF /2 / REX+FF /2 before the address) via pipe-probed stack reads.
        writeAll(fd, "\ncode addresses on the stack (elf):\n");
        uintptr_t scanFrom = rsp & ~7ull;
        if (overflow && !readable(reinterpret_cast<const uint64_t*>(scanFrom), true))
            scanFrom = (scanFrom + 0xfff) & ~uintptr_t(0xfff);
        int found = 0;
        scanStack(reinterpret_cast<const uint64_t*>(scanFrom), 2048, [&](int i, uint64_t value) {
            if (ps4diag::isReturnAddress(value)) {
                writeFormat(fd, "  [rsp+0x%llx] 0x%llx\n",
                            static_cast<unsigned long long>(scanFrom - rsp + static_cast<uintptr_t>(i) * 8),
                            static_cast<unsigned long long>(ps4diag::toElf(value)));
                found++;
            }
            return found < 48;
        }, true);
        if (overflow) {
            constexpr int kKeep = 32;
            uint64_t last[kKeep]{};
            uint64_t where[kKeep]{};
            int count = 0;
            scanStack(reinterpret_cast<const uint64_t*>(scanFrom), 4 << 20, [&](int i, uint64_t value) {
                if (ps4diag::isReturnAddress(value)) {
                    last[count % kKeep] = value;
                    where[count % kKeep] = scanFrom - rsp + static_cast<uintptr_t>(i) * 8;
                    count++;
                }
                return true;
            }, true);
            writeFormat(fd, "\noutermost code addresses (%d found in all):\n", count);
            for (int k = count > kKeep ? count - kKeep : 0; k < count; k++)
                writeFormat(fd, "  [rsp+0x%llx] 0x%llx\n", static_cast<unsigned long long>(where[k % kKeep]),
                            static_cast<unsigned long long>(ps4diag::toElf(last[k % kKeep])));
        }
        if (ownFile)
            close(fd);
    }
    if (traceFd() >= 0)
        writeAll(traceFd(), ownFile ? "crashed (see crash.log)\n" : "crashed\n");
    if (ps4_crash_note)
        ps4_crash_note();

    pthread_t timer;
    __real_pthread_create(&timer, nullptr, [](void*) -> void* {
        sleep(15);
        endAfterCrash(126);
    }, nullptr);
    ps4_dump_thread_stacks(crashLogPath(), "every thread at the crash");
    if (ps4_crash_guest_info) {
        ps4_crash_guest_info();
        if (traceFd() >= 0)
            writeAll(traceFd(), "guest state written to log.txt\n");
    }

    endAfterCrash(128 + sig);
}

[[noreturn]] void terminateHandler() {
    char message[512] = "std::terminate called";
    if (const std::type_info* type = abi::__cxa_current_exception_type()) {
        int status = 0;
        char* name = abi::__cxa_demangle(type->name(), nullptr, nullptr, &status);
        const char* what = "";
        try {
            if (std::exception_ptr current = std::current_exception())
                std::rethrow_exception(current);
        } catch (const std::exception& e) {
            what = e.what();
        } catch (...) {
        }
        snprintf(message, sizeof(message), "uncaught exception %s: %s", name ? name : type->name(), what);
    }
    if (traceFd() >= 0)
        writeFormat(traceFd(), "%s\n", message);
    const int fd = open(crashLogPath(), O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd < 0 && traceFd() >= 0)
        writeFormat(traceFd(), "crash.log cannot be opened (errno %d)\n", errno);
    if (fd >= 0) {
        writeFormat(fd, "\n=== %s\n", message);
        close(fd);
    }
    abort();
}

__attribute__((constructor(101))) void earlyInit() {
    if (traceFd() >= 0)
        writeFormat(traceFd(), "static init (text at %p)\n", reinterpret_cast<const void*>(ps4diag::textStart()));
    std::set_terminate(terminateHandler);
    if (pipe(g_probePipe) == 0) {
        fcntl(g_probePipe[0], F_SETFL, O_NONBLOCK);
        fcntl(g_probePipe[1], F_SETFL, O_NONBLOCK);
    }
    ps4_install_signal_stack();
    const int signals[] = {kSigIll, kSigAbrt, kSigFpe, kSigBus, kSigSegv};
    for (int sig : signals)
        setHandler(sig, crashHandler, kSaSiginfo | kSaOnstack);
}

}  // namespace

extern "C" const char* ps4_diag_data_dir(void) { return dataDir(); }
extern "C" const char* ps4_diag_crash_log_path(void) { return crashLogPath(); }
extern "C" void ps4_diag_set_crash_log(int on) { g_crash_log_on.store(on != 0); }
extern "C" int ps4_diag_crash_log_enabled(void) { return g_crash_log_on.load() ? 1 : 0; }
extern "C" void ps4_diag_set_boot_trace(int on) { g_boot_trace_on.store(on != 0); }
extern "C" int ps4_diag_boot_trace_enabled(void) { return g_boot_trace_on.load() ? 1 : 0; }
extern "C" void ps4_diag_set_open_tracking(int on) { g_open_track_on.store(on != 0); }

extern "C" __attribute__((noinline)) void ps4_trace_callers(const char* what) {
    const uint64_t* stack;
    asm volatile("mov %%rsp, %0" : "=r"(stack));
    char line[320];
    int len = snprintf(line, sizeof(line), "%s: callers", what);
    int found = 0;
    scanStack(stack, 512, [&](int, uint64_t value) {
        if (ps4diag::isReturnAddress(value)) {
            len += snprintf(line + len, sizeof(line) - len, " 0x%llx",
                            static_cast<unsigned long long>(ps4diag::toElf(value)));
            found++;
        }
        return found < 10 && len < 280;
    });
    ps4_boot_trace(line);
}

extern "C" void ps4_boot_trace(const char* stage) {
    const int fd = traceFd();
    if (fd < 0 || !stage)
        return;
    static timespec s_start;
    static bool s_started = false;
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (!s_started) {
        s_start = now;
        s_started = true;
    }
    const double seconds = static_cast<double>(now.tv_sec - s_start.tv_sec) +
                           static_cast<double>(now.tv_nsec - s_start.tv_nsec) / 1e9;
    char line[2048];
    const size_t length = strlen(stage);
    const bool newline = length == 0 || stage[length - 1] != '\n';
    const int written =
        snprintf(line, sizeof(line), "[%8.3f] %s%s", seconds, stage, newline ? "\n" : "");
    if (written >= static_cast<int>(sizeof(line)))
        line[sizeof(line) - 2] = '\n';
    writeAll(fd, line);
}

extern "C" void ps4_boot_tracef(const char* fmt, ...) {
    if (!g_boot_trace_on.load(std::memory_order_relaxed) || !fmt)
        return;
    char msg[1536];
    va_list args;
    va_start(args, fmt);
    vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);
    ps4_boot_trace(msg);
}

namespace {

constexpr int kTrackedFds = 4096;
struct OpenRecord {
    char path[104];
    uint32_t callers[5];
    float seconds;
    bool used;
};
OpenRecord g_openRecords[kTrackedFds];
uint64_t g_trackStart = 0;

float secondsSinceStart() {
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    const uint64_t ns = static_cast<uint64_t>(now.tv_sec) * 1000000000ull + now.tv_nsec;
    if (g_trackStart == 0)
        g_trackStart = ns;
    return static_cast<float>((ns - g_trackStart) / 1e9);
}

}  // namespace

extern "C" int __real_open(const char* path, int flags, ...);
extern "C" int __real_close(int fd);
extern "C" int ps4_netfs_is_path(const char* path);
extern "C" int ps4_netfs_open(const char* path, int flags);
extern "C" int ps4_netfs_close(int fd);

extern "C" __attribute__((noinline)) int __wrap_open(const char* path, int flags, ...) {
    va_list args;
    va_start(args, flags);
    const int mode = va_arg(args, int);
    va_end(args);
    if (ps4_netfs_is_path(path))
        return ps4_netfs_open(path, flags);
    const int fd = __real_open(path, flags, mode);
    if (g_open_track_on.load(std::memory_order_relaxed) && fd >= 0 && fd < kTrackedFds) {
        OpenRecord& record = g_openRecords[fd];
        const size_t length = path ? strlen(path) : 0;
        const char* tail = length >= sizeof(record.path) ? path + length - (sizeof(record.path) - 1) : path;
        memset(record.callers, 0, sizeof(record.callers));
        int found = 0;
        scanStack(static_cast<const uint64_t*>(__builtin_frame_address(0)), 400, [&](int, uint64_t value) {
            if (ps4diag::isReturnAddress(value))
                record.callers[found++] = static_cast<uint32_t>(ps4diag::toElf(value));
            return found < 5;
        });
        if (found == 0) {
            const uint64_t caller = reinterpret_cast<uint64_t>(__builtin_return_address(0));
            if (ps4diag::isCode(caller))
                record.callers[0] = static_cast<uint32_t>(ps4diag::toElf(caller));
        }
        snprintf(record.path, sizeof(record.path), "%s", tail ? tail : "(null)");
        record.seconds = secondsSinceStart();
        record.used = true;
    }
    return fd;
}

extern "C" int __wrap_close(int fd) {
    if (ps4_netfs_close(fd))
        return 0;
    if (fd >= 0 && fd < kTrackedFds)
        g_openRecords[fd].used = false;
    return __real_close(fd);
}

extern "C" void ps4_open_calls_report(const unsigned char* skip) {
    struct Group {
        char folder[104];
        uint32_t caller;
        int count;
    };
    static Group groups[64];
    int groupCount = 0, total = 0;
    const float now = secondsSinceStart();
    for (int fd = 0; fd < kTrackedFds; fd++) {
        const OpenRecord& record = g_openRecords[fd];
        if (!record.used || (skip && skip[fd]))
            continue;
        total++;
        char folder[104];
        snprintf(folder, sizeof(folder), "%s", record.path);
        if (char* slash = strrchr(folder, '/'))
            *slash = 0;
        const uint32_t caller = record.callers[2] ? record.callers[2] : record.callers[0];
        int g = 0;
        while (g < groupCount && (groups[g].caller != caller || strcmp(groups[g].folder, folder) != 0))
            g++;
        if (g == groupCount) {
            if (groupCount == 64)
                continue;
            snprintf(groups[g].folder, sizeof(groups[g].folder), "%s", folder);
            groups[g].caller = caller;
            groups[g].count = 0;
            groupCount++;
        }
        groups[g].count++;
    }
    char line[300];
    snprintf(line, sizeof(line), "open() files still open (not file streams): %d in %d groups", total, groupCount);
    ps4_boot_trace(line);
    for (int shown = 0; shown < 12; shown++) {
        int best = -1;
        for (int g = 0; g < groupCount; g++)
            if (groups[g].count > 0 && (best < 0 || groups[g].count > groups[best].count))
                best = g;
        if (best < 0)
            break;
        snprintf(line, sizeof(line), "  %dx %s (opener elf 0x%x)", groups[best].count, groups[best].folder,
                 groups[best].caller);
        ps4_boot_trace(line);
        groups[best].count = -groups[best].count;
    }
    int newest[6] = {-1, -1, -1, -1, -1, -1};
    for (int fd = 0; fd < kTrackedFds; fd++) {
        const OpenRecord& record = g_openRecords[fd];
        if (!record.used || (skip && skip[fd]))
            continue;
        int oldest = 0;
        for (int i = 1; i < 6 && newest[oldest] >= 0; i++)
            if (newest[i] < 0 || g_openRecords[newest[i]].seconds < g_openRecords[newest[oldest]].seconds)
                oldest = i;
        if (newest[oldest] < 0 || g_openRecords[newest[oldest]].seconds < record.seconds)
            newest[oldest] = fd;
    }
    for (int i = 0; i < 6; i++) {
        if (newest[i] < 0)
            continue;
        const OpenRecord& record = g_openRecords[newest[i]];
        snprintf(line, sizeof(line), "  newest: fd %d at %.0f s (%.0f s ago) %s, callers elf 0x%x 0x%x 0x%x 0x%x 0x%x",
                 newest[i], record.seconds, now - record.seconds, record.path, record.callers[0], record.callers[1],
                 record.callers[2], record.callers[3], record.callers[4]);
        ps4_boot_trace(line);
    }
}
