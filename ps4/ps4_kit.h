// Caliza PS4 diagnostics & kernel-thread state interface (adapted from ps4-kit, MPL-2.0).
#ifndef CALIZA_PS4_KIT_H
#define CALIZA_PS4_KIT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void ps4_boot_trace(const char* stage);
void ps4_install_signal_stack(void);
void ps4_watch_thread(const char* name);

#ifdef __cplusplus
}
#endif

#endif
