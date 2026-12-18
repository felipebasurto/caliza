# Caliza Lab on PS4

Lab ships inside Caliza. Play normally without pairing, or use the [agent quick start](AGENT-QUICKSTART.md) for automatic library checks and reviewed GitHub comments. Lab routes reject requests without a valid paired key. Existing keys remain active. Use `CALIZA_LAB=0` for a build without these routes. The application ID stays `ZERU00001`. The client never uninstalls an app or deletes a game to make an update succeed.

## Command line

Run `ps4/tools/calizactl.py` directly or symlink it into a directory on PATH. The following commands assume the project root and a free command name.

```sh
mkdir -p "$HOME/.local/bin"
ln -s "$PWD/ps4/tools/calizactl.py" "$HOME/.local/bin/calizactl"
```

For a physical PS4, complete the setup below first. With the paired Lab build running, connect once, list the console catalog and launch a game without navigating the library.

```sh
calizactl connect "$PS4_HOST"
calizactl ps4 list
calizactl ps4 launch SLES-50120
calizactl ps4 logs
calizactl ps4 logs --fps
```

Use `logs --fps` in a second terminal for one JSON object per complete PS4 timing window. Add `--once` to read the available samples and exit. The first interval includes library activity and is discarded. `present_fps` counts WSI presentations per second, which can include repeated images. Check captures and controller response to verify gameplay. `ee_busy_ms` and `gpu_busy_ms` are normalized to one second. Wait and throttle times cover the reported `window_ms`. Missing counters are null.

Use the serial or exact ID from the console list. `launch` leaves the game running and prints a JSON object with its `run` ID. Use that ID as `$RUN` to capture a frame, save a scene in an unused Lab slot and return to the library. Later, restore that scene on launch to bypass the game's menus.

```sh
calizactl ps4 frame --run-id "$RUN"
calizactl ps4 save --run-id "$RUN" --slot 2
calizactl ps4 return --run-id "$RUN"
calizactl ps4 launch SLES-50120 --load-slot 2
```

Slots 2–9 require a compatible checkpoint for that game. The CLI waits for the restore to finish and rechecks session ownership. If the restore fails the game may still be open. The CLI remembers the IP after a successful Lab status probe. `PS4_HOST` overrides it. For an installed Lab build without a key, `connect "$PS4_HOST" --pair` can set one over FTP. Restart Lab to read the new key and repeat `connect` if needed.

On Hit & Run PAL (`73E68475`), `--load-slot` waits for 520 emulated VSyncs on either renderer. An earlier restore showed only sky on both backends. Underground 2 PAL (`0197EBD0`) waits for 180 VSyncs after an early Vulkan restore produced no image. Rumble Racing PAL (`A9908033`) waits for 1,000 VSyncs. On both renderers, early restores advanced the race clock while the track disappeared. These per-executable waits count against the boot timeout. An explicit `load` during gameplay remains immediate.

If the renderer has no image on the first post-load request, Lab retries at the next scheduled capture after checking ownership. A recovered first failure is recorded as `initial_scanout_error`. Persistent failures remain `image_error`.

### Reviewing games for the compatibility tracker

`calizactl tracker` reads completed Lab batches and Gym runs offline. It prints a CSV draft matching the [public game tracker](https://github.com/felipebasurto/caliza/tree/game-tests#readme). Use `--root` to select one batch. Manual launches without a result file need a separate note.

The export keeps each attempt separate and leaves playability, picture quality, audio and preferred settings for review. The VSync counter can advance on repeated images. Check the actual scene, audio and controller response. Compare the same route on the same release before recommending settings. Review game titles for private filenames and add only approved rows to the public CSV. Never upload the evidence directory.

After matching the screenshots to a scene, use `calizactl tracker --root /path/to/one/run --window 14 22` to replace the counter rate with presented FPS for inclusive log ticks 14 through 22. The calculation uses total presentations divided by measured time. The first tick includes library activity. Missing, paused and duplicate ticks invalidate the selected window. Keep the image, the timing range and the scene label together.

### Measuring an individual PS4 launch

Lab 00.12 supports `--profile-ee` on a single-game `launch`, `run` or `cycle`. For example, to profile a slow scene with an existing Lab checkpoint, use the following command.

```sh
calizactl ps4 launch SLES-52568 --profile-ee --load-slot 2
```

The request applies to that launch only and creates no permanent flag. The status field `profile_ee_requested` acknowledges the request. Verify the writer and sampler both started successfully in the `[eeprof] start` line and check that sample counts advance. The existing `prof` flag prevents simultaneous EE profiling. Retrieve the named `eeprof-*.bin` from the console logs over FTP after the run. Keep profiles private and use `ps4/tools/eeprof.py` with the matching unstripped ELF. Profiling adds overhead.

For the PAL executable with CRC `73E68475`, Lab also writes `[lab-wait]` every 47 VSyncs on the VM thread. The two SIF triples show EE busy, IOP busy and FIFO words. The IRQ pairs count EE and IOP completions for that channel since process start. Compare consecutive samples with the corresponding disc and renderer counters. A waiting receiver is normal between packets. A snapshot alone cannot establish that a transfer is stuck.

### Local shadPS4 tests

Build the guest and renderer as described below. Register local file paths once. Profiles under `~/.config/calizactl/games` are private to the Mac. They are separate from the PS4 catalog.

```sh
calizactl add rumble --bios "$BIOS" --disc "$DISC" --renderer pgs
calizactl list
calizactl launch rumble --race
calizactl launch rumble --race --no-video
```

Local launches run a bounded test and exit. The default is 600 presentations. `--race` is the Rumble Racing PAL input sequence, equivalent to `--rumble`. Use `--renderer sw` for a software comparison. The first output line names the directory with logs, captures and the final report.

## First use

Use a trusted private LAN. Both the HTTP panel and FTP use plaintext. Anyone with FTP access could read or replace the lab key. Keep both services off public networks, disable FTP outside test windows and keep the evidence directory private. A report can contain settings and paths.

1. With homebrew already active, sign in locally, start Lodestar and enable the FTP service. Close any regular Caliza session. Keep the console awake during the batch. Default ports are 8780 for Lodestar, 2121 for FTP and 8844 for Caliza. Override with `--lodestar`, `PS4_FTP_PORT` and `--port` respectively. Use `LODESTAR_PIN` in the environment if the panel requires it.
2. Run the following from the project root on the Mac. Set PS4_HOST to the console's private IPv4 address. The default package and adjacent manifest are in `~/ps4-build-work/caliza-lab-out/`.

```sh
python3 ps4/tools/caliza_lab.py "$PS4_HOST" deploy
```

The runner validates the content ID, declared size, SHA-256 and Lodestar's parsed package metadata. It pairs using a random 256-bit key stored in `~/.config/caliza-lab/<IP>.key` and `/data/caliza/lab/key`. Use `--key` to reuse the original file if the IP changes. Pairing never replaces a different key. Keys are read on application start. To revoke access close the app and remove the console key.

For an update the runner requests an exit only from an idle Lab library. Lodestar receives the raw package via `/api/upload?install=1` and hands it to the system installer. Receipt alone only confirms transfer. The runner reads back `/user/app/ZERU00001/app.pkg` over FTP and compares the SHA-256. A match skips future uploads. An inaccessible internal path, an install prompt, a duplicate task or an interrupted connection can leave an install unconfirmed. Check notifications before retrying. Do not remove the previous installation as an automatic fallback.

3. Open Caliza Lab once on the PS4, or use `start` with an already paired [ps4-waker](https://github.com/dhleong/ps4-waker) client. Check the actual catalog on the Mac.

```sh
python3 ps4/tools/caliza_lab.py "$PS4_HOST" list
python3 ps4/tools/caliza_lab.py "$PS4_HOST" run --game "$SERIAL" --duration 60 --capture 10
```

Use a serial from the list, or the exact catalog ID for duplicate releases. An optional `--crc 1234ABCD` pins the active ELF. The launcher uses the native console backend and starts fresh. Lab-controlled games use separate memory cards and save states inside `/data/caliza/lab/`. BIOS, NVRAM, game settings, account services, statistics and caches can still be shared. The remote pad and return command only operate on the exact game launch requested by Lab.

## Repeatable batches

```sh
python3 ps4/tools/caliza_lab.py "$PS4_HOST" run --all --duration 60
python3 ps4/tools/caliza_lab.py "$PS4_HOST" run --game "$SERIAL" --script /path/to/route.json --duration 75
python3 ps4/tools/caliza_lab.py "$PS4_HOST" cycle --game "$SERIAL" --duration 60
```

`cycle` deploys, requests a title launch and verifies a rendering library on the expected build before testing. It leaves other active titles open. It requires a working, paired ps4-waker 1.10.1 on PATH or in `~/ps4-build-work/caliza-lab-tools/node_modules/.bin/`. Pairing for console control is separate from the Lab key. The optional `wake` and `standby` commands are explicit. Standby requires a rendering menu. A cold boot, activation of homebrew and recovery from a system freeze are outside this tool. Test rest mode on the exact firmware before relying on it.

Example route for a single title, in seconds since the first active ELF sample. Button names are lowercase. Sticks are LX, LY, RX, RY in the range 0–255. A new press replaces the previous one. Holds expire on the console after at most ten seconds. These are wall-clock actions, subject to network and readback delays.

```json
[
  {"at": 5, "buttons": ["start"], "ms": 120},
  {"at": 9, "buttons": ["cross"], "ms": 100},
  {"at": 15, "buttons": ["cross"], "sticks": [160, 128, 128, 128], "ms": 1500}
]
```

Each batch creates a private directory in `~/ps4-build-work/caliza-lab-runs/` with a summary and per-game samples, optional PNGs and a diagnostic report when available. `boot_progress` means continuous counter progress under one launch and ELF. It cannot certify playability, actual displayed FPS, sound or a completed route. Dark or identical samples merit inspection. GS readbacks perturb timing, so leave `--capture` off for performance runs. A failed return or lost ownership stops the batch. A new process session with advancing library presentations is required before another game.

## Live inspection and agent control

Lab 00.09 adds on-demand paraLLEl-GS readback. The renderer samples the current game image into a 640×480 sRGB target, preserving aspect ratio with black bars. It checks the GPU fence on later vsyncs, including duplicate frames. This captures game output before the Caliza overlays and display filters. A missing scanout or timeout is an image error. Verify colors, orientation, aspect, duplicate frames and overhead on hardware.

Every batch also copies the current session's boot.log, stderr.log and emulog.txt to each game's directory as bytes become available. Add `--live` for terminal output. The client polls every 350 ms when caught up. Each request reads at most 32 KiB so the same server can accept pad commands. Buffered lines can arrive later. A crash can lose the tail. Log errors are reported separately and fail the command. Use `logs` on its own to follow the current process or `logs --once` to print the available logs. Reattach after a process restart.

For adaptive testing, `launch` leaves the game running. Use the returned `run` value for every action. If interrupted, `status` shows the active run. Commands check the build, ownership and launch ID. An agent can read an image, decide on the next input, check another image and save when the desired scene is visible.

```sh
lab() { python3 ps4/tools/caliza_lab.py "$PS4_HOST" "$@"; }
RUN=$(lab launch --game "$SERIAL" | python3 -c 'import json,sys; print(json.load(sys.stdin)["run"])')
lab frame --run-id "$RUN"
lab pad --run-id "$RUN" --buttons start --ms 120
lab frame --run-id "$RUN"
lab logs --once
# At the target scene, choose a free slot.
lab save --run-id "$RUN" --slot 2
lab pad --run-id "$RUN" --sticks 200 128 128 128 --ms 500
lab load --run-id "$RUN" --slot 2
lab return --run-id "$RUN"
```

## Starting in the action

Lab checkpoints are PCSX2 VM states under `/data/caliza/lab/states`, keyed by disc serial, disc CRC and slot. Slots 2–9 are available. Slot 1 is reserved for the pad shortcut. A save refuses occupied slots. Load only trusted states with a compatible core and renderer. A VM state does not roll back memory card writes. Use the same card seed for repeatability. Hardcore mode can block loads, and card activity can temporarily block both operations. The CPU thread reports completion or an error. On a timeout, check the current status and logs before retrying.

For a scripted route, save at the end of one test and then load before timing, inputs or captures in subsequent tests. These options require a single game. Check that the first screenshot really is the intended scene. For multi-ELF games, prepare the scene interactively if the title changes executable during navigation.

```sh
lab run --game "$SERIAL" --script /path/to/route.json --duration 75 --save-slot 2 --live
lab cycle --game "$SERIAL" --load-slot 2 --duration 60 --capture 5 --live
```

## Editing a copy of a PS2 save

For games with known save layouts, the optional [mymc-py](https://github.com/G4brym/mymc-py) tool reads a formatted 8 or 16 MiB ECC card, lists internal filenames and SHA-256 digests, and applies equal-length changes to a new card. Work outside the repository. The original card and existing output files are never overwritten.

```sh
# At the idle Lab library after returning from a game
lab pull-card
# Use the private path printed above as CARD
uv run ps4/tools/caliza_lab_card.py "$CARD"
uv run ps4/tools/caliza_lab_card.py "$CARD" --recipe "$RECIPE" --out "$NEW_CARD"
lab run --game "$SERIAL" --card "$NEW_CARD" --duration 60 --capture 5 --live
```

The example below is synthetic. Use the exact internal filename and digest from the listing. Offsets are decimal **within the save file**. Supply sorted, non-overlapping edits with expected and replacement bytes in hex. Game-specific checksums, encryption and progress flags require a recipe for that game and region. Card filesystem and ECC checks cannot establish whether the game accepts a modification.

```json
{
  "file": "/TEST/progress",
  "sha256": "<digest from listing>",
  "edits": [{"offset": 1023, "before": "6162", "after": "6364"}]
}
```

`--card` works with a single game on `launch`, `run` or `cycle`. It uploads and reads back a fresh copy over FTP before launch. The copy stays in `/data/caliza/lab/cards/<run>.ps2` and is used in slot 1 for that launch. Each seeded run consumes another card's worth of disk space. Use `pull-card --run-id "$RUN"` after returning to retrieve it. Plain `pull-card` reads only the default Lab card. Neither command accesses personal cards. Keep cards, reports and session logs private.

## Unattended sessions with Caliza Gym

Lab 00.10 and later support a supervised launch. The Mac must stay on the same trusted LAN, connected to power with the lid open. Gym holds a macOS idle sleep assertion for its lifetime. Keep the console awake. Physical setup, a working homebrew session, firmware-specific dialogs and recovering from a total system lockup still need a person.

Run the local check with the console off. With the console on, use the IP to also check that the expected Lab build is rendering and a game catalog is available. The local pairing indicator only checks for the credentials file. Test a real title launch before relying on recovery.

```sh
python3 ps4/tools/caliza_gym.py --check
python3 ps4/tools/caliza_gym.py "$PS4_HOST" --check
```

For the first console test, run the earlier deploy command, open Lab and test two different games under supervision. Manual mode does not require paired title control. It stops if the application has closed and needs to be reopened.

```sh
python3 ps4/tools/caliza_gym.py "$PS4_HOST" --manual --game "$SERIAL_A" --game "$SERIAL_B" --duration 30 --live
```

For unattended relaunch, complete [ps4-waker pairing](https://github.com/dhleong/ps4-waker#readme) once while present. Keep the pairing code on the local device. Before leaving, verify that Caliza can return to the library twice, that the captures show the intended game, that a saved scene restores and that the paired Mac can start an idle Caliza from the system menu. A LAN installation request can still result in a system confirmation dialog. Keep the controller available during this first visit.

```sh
# Test the whole library, with one optional Start press on static screens
python3 ps4/tools/caliza_gym.py "$PS4_HOST" --deploy --probe-start --live --minutes 120
```

Without a selection, Gym uses every launchable catalog entry. It records a private session directory and updates `summary.json` after each attempt. By default each game runs for 60 seconds with PNGs every 5 seconds. The time budget stops new tests and builds, allowing an active test to return. Add `--standby` to request rest after completion only when the library renders and the active title is still Caliza. Test this separately before relying on rest mode.

If interrupted, pass `--resume /path/to/gym-directory` instead of `--deploy` and the game selection, keeping the same baseline package, capture, duration and control options. The supervisor uses the saved queue and skips completed games. It can repeat an incomplete case. It never uses an unverified replacement for a changed seed card. A local lock excludes another Gym on the same Mac for that IP.

During supervised play, losing the Mac's status polling for two minutes triggers an orderly return request. If the running VM has not consumed that request or an explicit return for 60 seconds with no frame progress, the watchdog can ask PS4 to reload the Lab executable. It defers during Lab checkpoints and memory card activity. An emergency reload can lose unsaved progress. Manual launches and ordinary Lab commands have no watchdog. When the application disappears the Mac checks the installed package before trying to start it again. The session allows three such attempts in total. A different game, unverified package, unreachable system or unhandled prompt can stop the queue. No forced power cycling or automatic acceptance of system dialogs is used.

### Routes and automatic trials

A catalog sweep tests boot and counter progress. Without a script, `--probe-start` tries Start once after at least ten seconds and three identical non-black images. It does not navigate confirmations. Use `--plan /path/to/plan.json` to exercise gameplay from known scenes. The game identifier may be an exact catalog ID or unique serial. Paths refer to private files on the Mac. Use a seed from the same point in the game as the checkpoint.

```json
[
  {
    "game": "TEST-12345",
    "crc": "1234ABCD",
    "slot": 2,
    "card": "/private/path/to/slot1.ps2",
    "steps": [
      {"at": 1, "sticks": [200, 128, 128, 128], "ms": 750},
      {"at": 4, "buttons": ["cross"], "ms": 120}
    ]
  }
]
```

Replace the example data with actual scene identifiers. The first run uses normal settings. A failed case gets a bounded retry. For suspicious paraLLEl-GS output Gym can retry with 1× sampling, synchronized readbacks, blend demotion off and backbuffer promotion off. This is a per-launch diagnostic tradeoff that may change quality and performance. It leaves saved settings alone. The comparison pairs samples within one second and reports RGB changes on a 16×12 grid. A large change merits inspection. A static menu, a fade, camera motion or a loading screen can all trigger a finding. The counter rate measures emulation vsyncs during capture.

Two optional build workflows use a paired console and the Apple Silicon build environment. Both install an experimental Lab package with an incremented version and leave it installed for inspection. Keep the baseline PKG and manifest. They never push code, merge changes or uninstall titles.

* `--auto-fix --plan /path/to/plan.json` requires a unique game serial, pinned ELF CRC, checkpoint and verified card copy for every case. Only black output reproduced twice with two clean compatibility replays can generate a per-serial Lab rule. The input sequence must match and timings for inputs and the last three captures must align within one second. The builder edits one C++ header in a disposable local clone and saves the patch and Git bundle. The candidate must select the rule on its own when the original queue runs again. This deliberately covers one known class of rendering problems. Other findings need diagnosis.
* `--candidate FULL_LOCAL_COMMIT` builds an existing trusted Caliza commit and compares it against the baseline. This runs code from that commit on the Mac and console. Use only a reviewed local revision that includes the supervised protocol.

The builder verifies the pinned paraLLEl-GS and Granite source snapshot under `~/ps4-build-work/caliza-lab-tools/pgs-6673f9e`, runs the host suites, packages from a clean checkout, then uses Lodestar and FTP to verify the installed artifact. A different machine needs the same snapshot and PS4 toolchain. Candidate folders retain build logs. Use the resulting PKG with `--pkg` for direct Lab inspection.

Exit status 0 means the queue completed without automated findings. Status 1 calls for review, including when a retry recovered or the compared images differ substantially. Inspect the summary, individual results and PNGs. An interrupted run may also produce `interruption.json`. Hardware playability and visual correctness still require review.

## Building

From a clean source checkout on Apple Silicon with the PS4 toolchain and a compatible paraLLEl-GS tree including Granite dependencies, run the following. Choose a package version for each deployment. Keep the generated `.pkg.lab.json` beside its PKG.

```sh
CALIZA_LAB=1 CALIZA_PS4_VERSION=00.10 PGS_SRC=/path/to/parallel-gs bash ps4/build-ps4-mac-arm64.sh package
```

The build uses a separate Lab volume and output directory by default. Run `bash tests/caliza/run-all.sh` for the HTTP and launch-handoff tests and `bash ps4/tools/run-host-tests.sh /tmp/caliza-lab-port` for runner and package checks. These tests use host fixtures. Firmware 14.00 still needs real tests for installation over an existing build, launch by title ID, paraLLEl-GS captures, logs, state restoration, seeded cards, return through LoadExec, input without a physical controller and a two-game batch.

## Testing the PS2 interpreter inside shadPS4

The separate `shad-test` build runs a fixed PS2 program with Caliza's PS4 executable format, runtime, ELF reader, virtual memory and EE interpreter. Use it for interpreter correctness and controlled comparisons, without a BIOS, saves, a disc or network access to a console.

On the Apple Silicon build Mac, the following commands use the existing pinned renderer and the [official shadPS4 0.21.0 macOS SDL release](https://github.com/shadps4-emu/shadPS4/releases/tag/v.0.21.0). On another machine extract the official archive with its Vulkan libraries and pass the executable path via `--shad`. The macOS executable runs through Rosetta. Expect a temporary window per process.

```sh
export PGS_SRC="$HOME/ps4-build-work/caliza-lab-tools/pgs-6673f9e"
export CALIZA_PGS_COMMIT=6673f9efd27698f9dcc91bab8fe81c7a2f56f551
bash ps4/build-ps4-mac-arm64.sh shad-test
python3 ps4/tools/shad_ee.py
```

This mode links a dedicated entry point and outputs only a test eboot. It uses its own build volume by default and cannot install or upload a package. The runner creates a private portable user profile and a fresh data mount for each execution. Supply only trusted test builds. The profile isolates save data. It does not sandbox arbitrary code.

The runner generates a small MIPS ELF containing a straight-line program that writes a 64×64 XOR pattern into EE memory. The guest checks the ELF, executes 45,058 instructions per pass, checks the PC and register state, validates pixel values and exports the final buffer. The host checks the process exit, guest markers, instruction counts, timings and all 16,384 bytes independently. The output is memory written by the EE. It does not involve a GS scanout, the JIT, audio, the IOP scheduler or BIOS boot.

To compare commits, save a copy of the first test eboot before building the second. Run the following with the first file as BEFORE. Each run alternates which build starts first. Keep other CPU-intensive work idle. The summary records both binary hashes, the ELF hash, individual samples and medians. Startup and the first sample in each process are excluded from the timing statistic.

```sh
python3 ps4/tools/shad_ee.py --before "$BEFORE" --runs 5
```

### Scope of the December 16 experiment

With shadPS4 `11557f2` on macOS, both the 00.10 and 00.11 console stages were recognized as Caliza Lab. Both stopped with signal 4 at the start of the bundled libSceFios2 module. Loading the OpenOrbis ELF from 00.10 produced the same result. An isolated copy with only the executable, metadata and resources reached Caliza's own boot trace, then signalled in the PS4 thread diagnostics at `ps4_kstate_init`. Keep the original module set for console packages. The [shadPS4 module loader](https://github.com/shadps4-emu/shadPS4/blob/11557f2eb60b3b00712c8887c30852de7615d6df/src/core/module.cpp#L102-L106) and [time implementation](https://github.com/shadps4-emu/shadPS4/blob/11557f2eb60b3b00712c8887c30852de7615d6df/src/core/libraries/kernel/time.cpp#L40-L43) help interpret these traces. This test does not establish that the normal app, commercial games or firmware services work in shadPS4.

The final ELF comparison used `612b0fd` and `131665c`. With 1,441,856 instructions per sample, the median of five process medians was 18,575 µs before and 13,519 µs after restricting the stdout flush to the BIOS trace. All ten buffers had SHA-256 `c56326175a2f292ab3515cc08eb059450c61b34b18dbcfc2763b91e9e2caec5a`. An earlier in-memory prototype produced noisy timings during concurrent video work. Repeat measurements on a quiet machine. Neither the absolute time nor the percentage predicts PS4 game FPS.

Lab 00.11 also transfers frame ownership to the web worker before RGB packing. A full-size capture test checks every channel against the original byte representation. GPU readback, end-to-end latency and frame pacing still need a console.

## Booting a PS2 disc inside shadPS4

Use `shad-game` for full VM tests. It links Caliza with a separate PS4 entry point, starts the EE, IOP, VUs, CDVD, pad, SPU2 and software GS, and submits linear 640×480 VideoOut buffers. The host captures the GS output at its original resolution before display scaling. The interpreter build uses writable scratch memory for startup and skips the executable-memory probe. It bypasses the console shell, system diagnostics and bundled startup modules. Nothing is installed on a console.

On the build Mac use the same PGS_SRC and CALIZA_PGS_COMMIT exports as above. Set BIOS and DISC to your own local files. The runner uses Python 3 and the official shadPS4 executable described above.

```sh
bash ps4/build-ps4-mac-arm64.sh shad-game
python3 ps4/tools/shad_game.py --bios "$BIOS" --disc "$DISC"
```

The default run stops at 600 GS presentations or 600 seconds. Adjust with `--frames` and `--timeout`. The inputs are a standalone CHD, ISO or single-track BIN and a 4 or 8 MiB BIOS dump. Only the CHD and raw BIN paths have been exercised with Rumble Racing. Use `--press 180:191:cross --press 270:281:start` for inclusive intervals in presentation order. Intervals can overlap. Use `--no-video` to skip VideoOut updates while retaining captures. shadPS4 can still open a window.

To replay the one-player race test with Rumble Racing PAL (SLES-50120, CRC A9908033), run the following command. The script presses Cross and Start through the menus and holds Cross from presentation 1960 through 2680. Input timing can vary with loading and game version.

```sh
python3 ps4/tools/shad_game.py --bios "$BIOS" --disc "$DISC" --rumble
```

Each launch creates a disposable portable profile, copies the eboot and resources, and uses private copies of the disc and BIOS. The runner tries a copy-on-write clone on macOS, checks for room before a full copy and keeps a 512 MiB reserve. Memory cards and settings are discarded on exit. Use trusted executable builds only. The runner prints the private output directory under `~/ps4-build-work/caliza-shad-game/runs`. It streams guest markers and writes `shad.log`, the input schedule, a boot trace, PNGs every 30 presentations and a final JSON report. Use `--every` for a different interval. Keep the output private.

Boot verification requires a clean exit, complete guest markers, a nonzero disc CRC matching the executing ELF, at least one non-uniform RGB image and all requested captures. It checks VSync progress between samples and confirmed flips when video is enabled. Inspect the images for gameplay. A menu can satisfy the boot check. The first successful race reached the countdown, accelerated from rest and passed another car. This exercises the CPU renderer. It does not measure native PS4 performance, validate paraLLEl-GS or certify other games.

### Host-assisted paraLLEl-GS on Apple Silicon

Use the same PGS_SRC and CALIZA_PGS_COMMIT exports as for the PS4 guest. Build the two executables together after a protocol change. The helper requires CMake, Ninja, a C++17 compiler and the Granite submodule in PGS_SRC. It targets x86_64 to load the Vulkan and KosmicKrisp libraries beside the official macOS shadPS4 0.21 executable.

```sh
bash ps4/build-ps4-mac-arm64.sh shad-game
bash ps4/build-shad-pgs.sh
python3 ps4/tools/shad_game.py --bios "$BIOS" --disc "$DISC" --renderer pgs --rumble
```

The PS2 VM still runs in the Caliza eboot under shadPS4. The PS4 package normally uses a statically linked RADV driver and console-specific GPU submission. For this test the guest uses a null graphics device and redirects raw GIF transfers, GS register snapshots, resets and synchronous FIFO reads to a local helper. The helper runs paraLLEl-GS at 1× via Vulkan on the Mac GPU. The guest receives RGBA scanouts for the same VideoOut and capture path as the software test. This setup exercises the GS workload independently of the console driver, shader cache, presentation filters and PS4 memory configuration.

The runner creates a private, single-client connection on 127.0.0.1 with a per-run handshake. The helper inherits the listener, exits after the requested VSync count and is terminated if the run aborts. It never needs a BIOS or disc path. Only run trusted builds. Use `--pgs-host` to specify another matching helper. Software stays the default. A failed PGS run returns an error without retrying on software.

The PGS schedule counts every PS2 VSync. The Rumble Racing sequence requests 3,000 VSyncs and holds Cross from 2,200 onward. For unattended tests add `--no-video` to read back only capture frames. The GPU still processes game commands. Repeated scanouts can reuse the previous pixels when the GS reports that scanout may be skipped. The guest still advances its pad schedule on every VSync.

Check `pgs.log` for the GPU, GIF quadwords, render passes, readbacks, reuse and bytes returned. The JSON report records those counters and the helper hash. Verification requires both processes to finish, the guest to select the bridge, the renderer to consume work and the final VSync count to match. Neither a successful boot nor the number of GPU passes alone proves correct gameplay. Inspect the PNGs and retain a software run for comparison.

On an Apple M4 with shadPS4 0.21, the SLES-50120 test reached a race and accelerated past another car. The script only holds the accelerator after the menus and eventually leaves the track. A run with `--race --no-video` took 348 seconds for 3,000 VSyncs and produced 100 captures. In two separate 300-VSync boot runs with and without video, all ten PNGs matched byte for byte. Both processed 149,085 GIF quadwords and 151 render passes. RGBA data returned to the guest fell from 333,250,560 to 11,304,960 bytes. This measures transfer volume only. Repeat timing on an idle Mac before comparing throughput.

### Renderer switch regression check

Use a private Lab checkpoint. On Lab 00.12, loading a paraLLEl-GS v8 graphics record on Vulkan could fail before the first gameplay frame and leave the VM in state 4 (reset pending). The loader now checks the stored layout before changing VM state. The PS4 execution loop completes deferred resets after the JIT returns.

1. Save a moving scene with paraLLEl-GS. Switch the per-game renderer to Vulkan and reload the same slot. Check the boot log for the hardware renderer and a successful state load. Confirm moving geometry, HUD and controller response after the first few frames.
2. Repeat in reverse using a new Vulkan slot. Check for texture corruption, including after camera movement. Keep the two original files unchanged.
3. Restart from the pause menu. Check that the VM leaves state 4, the frame count advances and a return to the library opens a fresh session.
4. For timing, use the same build, checkpoint, resolution, input script and frame range. Record VSync progress alongside display presentations. Reject runs with missing captures or failed restores.

Both switch directions and deferred reset recovery require validation on a physical PS4.
