# SPDX-License-Identifier: GPL-3.0-or-later
"""Render reviewed compatibility records. Run from the game-tests branch."""
import csv
from pathlib import Path

root = Path(__file__).parent
with (root / "tests.csv").open(encoding="utf-8", newline="") as stream:
    rows = list(csv.DictReader(stream))
with (root / "timings.csv").open(encoding="utf-8", newline="") as stream:
    samples = list(csv.DictReader(stream))
lines = ["""# Caliza · PS2 games on PS4

[Search the full test log](tests.csv) · [Frame timings](timings.csv) · [Report a game](https://github.com/felipebasurto/caliza/issues/new?template=game-report.yml) · [Caliza source](https://github.com/felipebasurto/caliza)

"""]
with (root / "renderers.csv").open(newline="", encoding="utf-8") as stream:
    comparisons = list(csv.DictReader(stream))
lines.append("""
## Vulkan and paraLLEl-GS on PS4 · Lab 00.13

Each pair uses the same gameplay checkpoint, CPU settings and timed inputs on firmware 14.00. Click an FPS value for its original screenshot. The last two numbers measure emulation speed, with 50 VSync/s as the PAL target.

| Game | Vulkan FPS | paraLLEl-GS FPS | Vulkan VSync/s | paraLLEl-GS VSync/s | Scene and visual check |
|---|---:|---:|---:|---:|---|""")
for i in range(0, len(comparisons), 2):
    a, b = comparisons[i:i+2]
    if (a['Renderer'], b['Renderer']) != ('vk', 'pg') or any(a[k] != b[k] for k in ('Game','Serial','EE rate','EE skip','MTVU','Notes')):
        raise ValueError('Mismatched renderer pair')
    for r in (a, b):
        fps = int(r['Presents']) * 1000 / int(r['Window ms'])
        vs = 200 / (float(r['VSync 240 time']) - float(r['VSync 40 time']))
        if abs(fps - float(r['Presented FPS'])) > .0051 or abs(vs - float(r['VSync/s'])) > .0051 or not (root / r['Capture']).is_file():
            raise ValueError(r['Game'])
    lines.append(f"| {a['Game']} | [{a['Presented FPS']}]({a['Capture']}) | [{b['Presented FPS']}]({b['Capture']}) | {a['VSync/s']} | {b['VSync/s']} | {a['Notes']} |")
lines.append("""
[Renderer measurements](renderers.csv) · Display FPS covers 14–18 seconds after startup except for Rumble Racing, which uses 7 seconds on the starting straight before the car leaves the road. VSync/s uses emulated intervals 40–240 after restore, interpolated from counter samples. These short runs can diverge under timed input. Treat close results as ties. Audio and long sessions remain unchecked.

Lab 00.13 · `11a5775` · PKG SHA-256 `f1991d2afa613f6d828f7a345785e881185a311055a4f1d80852bfa0f608b1e2`
""")

lines.append("""## On the console · 16 December 2026

Physical PS4 · firmware 14.00 · Caliza Lab 00.12 (`384ebed`) · European CHD releases on USB · paraLLEl-GS 1×. Screenshots are original console captures. In-game text reflects the language saved by each game.

| Scene | Game and progress | Presented FPS | Picture and controls | Settings and next check |
|---|---|---:|---|---|""")
for row in rows:
    if None in row or any(v is None or '|' in v or '\n' in v for v in row.values()):
        raise ValueError(f"Check row {row}")
    if row["Source"] != "PS4 Lab":
        continue
    path = row["Evidence"]
    if not (root / path).is_file() or not path.startswith("screenshots/"):
        raise ValueError(path)
    scene = [v for v in samples if (v["Serial"], v["CRC"], v["Screenshot"]) ==
             (row["Serial"], row["CRC"], Path(path).name)]
    ticks = [int(v["Log second"]) for v in scene]
    if not ticks or ticks != list(range(ticks[0], ticks[-1] + 1)):
        raise ValueError(f"Missing or duplicate timing sample for {path}")
    duration = sum(int(v["Window ms"]) for v in scene)
    fps = sum(int(v["Presentations"]) for v in scene) * 1000 / duration
    if row["Performance"] != f"{fps:.2f}":
        raise ValueError(f"FPS mismatch for {path}")
    lines.append(('| [![{Game}]({Evidence})]({Evidence}) | **{Game}** <br>`{Serial}` <br>{Status} | '
                  '**{Performance}** | {Visuals} | {Settings} <br>{Recommendation} |').format_map(row))
lines.append("""
### Reading the results

FPS counts successful display presentations divided by measured wall time in the selected scene. A game can repeat images or skip duplicate frames. A PAL title can run at full speed while presenting 25 FPS. For exact windows, CRCs and test notes see [tests.csv](tests.csv).

**Gameplay** means a controllable scene was reached. **Menu**, **intro** and **loading** only describe the furthest verified screen. **Playable** requires sustained play, usable controls, acceptable pacing and verified audio. These short Lab checks did not assess sound. A setting that worked is a baseline until compared on the same route.

### Burnout 3 · Fast-forward check

The same race checkpoint and throttle input produced 34.45 FPS at the usual limit and 34.56 FPS with an 8× target. Both windows lasted 9.027 seconds with zero limiter wait. Both runs showed the same car at 128 km/h entering the bend. The later collision differed slightly, so this is a route comparison with no evidence of a meaningful gain. Loading the checkpoint skips the menus. Raising the speed target made little difference on this route.

### CPU settings · matched replays

On the same PS4 and build, each pair starts at the same checkpoint with the same timed controls, MTVU on and paraLLEl-GS at native resolution. The change is EE cycle rate 0 → −1 and cycle skip 0 → 1. [Measurements and frame counter times](tuning.csv).

| Game | Presented FPS · default → tuned | Emulated VSync/s · default → tuned | Review |
|---|---:|---:|---|
| The Simpsons: Hit & Run | [19.47](screenshots/SLES-51897/stock.png) → [35.56](screenshots/SLES-51897/tuned.png) | 19.36 → 34.11 | Homer ran farther and the camera reached the hedge. Promising, still below PAL speed. |
| Need for Speed: Underground 2 | [12.05](screenshots/SLES-52725/stock.png) → [15.65](screenshots/SLES-52725/tuned.png) | 12.00 → 16.51 | Car and HUD stayed visible. The race still runs slowly. |
| The Warriors | [19.82](screenshots/SLES-53443/stock.png) → [21.14](screenshots/SLES-53443/tuned.png) | 39.15 → 41.69 | Fight positions diverged. Keep defaults pending a repeat. |

The frame counter measures the same 200 emulated intervals from VSync 40 to 240 after the first post-load sample. Times are interpolated between Lab probes. Presentation rates use separate 15-second or 20-second windows aligned to the first capture. The captures show the same elapsed input time, so faster runs can show a different position. One trial per configuration. Audio and longer stability remain unchecked.

## Other evidence

| Game | Release | Result | Picture and sound | Performance | Setup | Source |
|---|---|---|---|---|---|---|""")
for row in rows:
    if row["Source"] != "PS4 Lab":
        lines.append(('| {Game} | {Region} {Serial} | {Status} | {Visuals} <br>Audio · {Audio} | '
                      '{Performance} | {Settings} | [{Source}]({Evidence}) <br>{Build} |').format_map(row))
lines.append("""
Community reports and historical records stay separate from the current console run. Conflicting results are retained. The loading issue on the European Hit & Run release remains open.

Tested Lab package SHA-256 · `9812fa26da9ca19ff1c3a0f3544ec4970cf1e8103c93111b562368e9e7e44190`

## Updating the tracker

Add a reviewed row to [tests.csv](tests.csv) and run `python3 generate.py` on this branch. For a PS4 Lab row, add its matching timing samples to [timings.csv](timings.csv). The generator verifies the FPS calculation and checks for gaps. Check that the selected scene matches the timing window. Keep private logs, game files, BIOS images, memory cards and save states off the public branch.
""")
(root / "README.md").write_text("\n".join(lines), encoding="utf-8")
