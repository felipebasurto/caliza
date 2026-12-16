# Caliza Lab on PS4

Lab is an opt-in PS4 build for private testing. The normal build omits the control routes. It uses the same installed title ID as Caliza (`ZERU00001`), so installing it replaces the app. Keep a known good normal PKG. The tool never uninstalls an app or deletes a game to make an update succeed. Reinstall a normal build to remove the lab API.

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

Each batch creates a private directory in `~/ps4-build-work/caliza-lab-runs/` with a summary and per-game samples, optional PNGs and a diagnostic report when available. `boot_progress` means continuous counter progress under one launch and ELF. It cannot certify playability, actual displayed FPS, sound or a completed route. Dark or identical samples merit inspection. GS readbacks perturb timing, so leave `--capture` off for performance runs. The paraLLEl-GS path currently returns no image. A failed return or lost ownership stops the batch. A new process session with advancing library presentations is required before another game.

## Building

From a clean source checkout on Apple Silicon with the PS4 toolchain and a compatible paraLLEl-GS tree including Granite dependencies, run the following. Choose a package version for each deployment. Keep the generated `.pkg.lab.json` beside its PKG.

```sh
CALIZA_LAB=1 CALIZA_PS4_VERSION=00.08 PGS_SRC=/path/to/parallel-gs bash ps4/build-ps4-mac-arm64.sh package
```

The build uses a separate Lab volume and output directory by default. Run `bash tests/caliza/run-all.sh` for the HTTP and launch-handoff tests and `bash ps4/tools/run-host-tests.sh /tmp/caliza-lab-port` for runner and package checks. These tests use host fixtures. Firmware 14.00 still needs real tests for installation over an existing build, launch by title ID, captures, return through LoadExec, input without a physical controller and a two-game batch.
