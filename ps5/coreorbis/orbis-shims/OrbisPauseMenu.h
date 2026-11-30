// Caliza in-game pause menu: the platform glue between the pad thread, the CPU thread that owns
// the VM and the GS thread's present path. The menu model itself (caliza/core/pause_menu.cpp) is
// host-tested; this file only moves input, commands, events, status and pixels between threads.
//
// Threads:
//   - OrbisPauseMenuPadTick runs on the pad thread (main-boot.cpp orbis_pad_thread): it owns the
//     menu model, evaluates the configured pause trigger, translates the controller into
//     caliza::Input and answers whether the game's input must be neutralised this iteration.
//   - OrbisPauseMenuPumpCpu runs on the CPU/main thread, both from StubHost's vsync pump while
//     the VM executes and from main()'s paused loop: every VMManager call stays on the thread
//     that owns the VM.
//   - OrbisPauseMenuDraw runs on the GS thread inside the present pass (GSRenderer EndPresentFrame,
//     which the idle re-presents while paused also reach). It recomposes the panel's pixels only
//     when the published view's revision changes.
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "OrbisPadMap.h"

#include <cstdint>

struct OrbisPausePadState
{
	uint32_t buttons = 0; // ScePad bits (never uses Share/Create bit 0x1 to avoid GoldHEN clash)
	uint8_t l2 = 0, r2 = 0;
	uint8_t lx = 128, ly = 128, rx = 128, ry = 128;
	int touch = 0; // 0 none/middle, 1 touchpad left third, 2 touchpad right third
};

// Pad thread. True when this iteration's input must not reach the game (the overlay is open, or
// the buttons that closed it are still held). Evaluates cfg.pause_trigger (default L3 + R3 on
// release). When non-null:
// - out_suppress_bits receives any pause-trigger button bits that must be stripped from game input
//   (e.g. Touchpad/Select, Options/Start while holding, or L1 on L3+R3+L1).
// - out_inject_bits receives any short-tap release pulse (PS2 Select for Hold Touchpad, PS2 Start
//   for Hold Options).
bool OrbisPauseMenuPadTick(const OrbisPausePadState& pad, const orbis_padmap::Config& cfg, long long now_ms, double dt,
	uint32_t* out_suppress_bits = nullptr, uint32_t* out_inject_bits = nullptr);

// CPU thread. Executes the queued runtime commands in post order and publishes the VM status.
void OrbisPauseMenuPumpCpu();

// GS thread, outside the swapchain render pass (with OrbisPreparePanels in the vsync path and at
// the start of the idle re-present): recomposes the panel's pixels when the view changed and
// uploads the textures. Never draw inside the pass from here.
void OrbisPauseMenuPrepare();

// GS thread, inside the swapchain render pass of a present. Draws the dim layer and the panel
// over the frame when the overlay is visible; a no-op otherwise.
void OrbisPauseMenuDraw();

// GS thread, for a renderer without a GSDevice (paraLLEl-GS), which uploads and draws the panel
// itself. False when the overlay is hidden. Otherwise recomposes the panel for a display `height`
// pixels tall when the view changed and returns its RGBA8 pixels (row-major, valid until the next
// call), the dim layer's colour and a revision that changes whenever the pixels do.
bool OrbisPauseMenuPanelPixels(int height, const uint32_t** px, int* w, int* h, uint32_t* dim, uint64_t* revision);

// Session boundaries (main-boot.cpp): the menu state belongs to one VM run.
void OrbisPauseMenuReset();
