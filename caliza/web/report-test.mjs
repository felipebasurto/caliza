import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { runInNewContext } from "node:vm";

const html = await readFile(new URL("report.html", import.meta.url), "utf8");
const parser = html.match(/<script id="parser">([\s\S]*?)<\/script>/)[1];
const { gameSessions, summary } = runInNewContext(parser + "\n({gameSessions, summary})");
const start = [
  "[boot] build=caliza-abcdef123",
  "[boot] game: /mnt/usb0/private/Do not share.ISO",
  "[boot] game settings: /data/caliza/settings/SLUS-00001.ini (found)",
  "[boot] renderer: hardware (Caliza/Renderer=Hardware, EmuCore/GS/Renderer=-1)",
  "[boot] runtime perf: EECycleRate=-1 EECycleSkip=0 vuThread=1 vu1Instant=1",
  "[dbg] merge[101]: res=640,448 fs=1920,1344 mult=3.00",
  "[boot] note: 10.1.2.3 PRIVATE",
  "[cdvd] sectors=10 retries=2 failures=1 past_end=0 last_failure_lsn=3",
  "[cdvd] sectors=5 retries=0 failures=0 past_end=1 last_failure_lsn=9"
].join("\n");
const tick = (time, cycle, state = 2) =>
  `[boot] t+${time}s state=${state} eepc=00000000 eecy=${cycle} ioppc=00000000`;
const ticks = Array.from({length: 6}, (_, i) => tick(i + 1, i * 147456000));
const first = [start, ...ticks, tick(7, 900000000, 3), tick(8, 999999999),
  tick(9, 0), tick(50, 10000000), tick(51, 9999999999)].join("\n");
assert.equal(summary(gameSessions(first)[0]), [
  "Build: caliza-abcdef123",
  "Disc ID: SLUS-00001",
  "Source: ISO / USB",
  "Renderer: hardware",
  "Last logged render scale: 3×",
  "EE rate -1, skip 0, MTVU on",
  "Estimated emulation speed (EE): 50.0% over 5 running intervals (~1 s each, may include startup and menus).",
  "Disc samples: 2, retries 2, failures 1, past end 1"
].join("\n"));
const second = [
  "[boot] build=caliza-abcdef123/private",
  "[boot] game: /data/caliza/games/Private.chd",
  "[boot] game settings: /data/caliza/settings/Private.ini (none)",
  "[boot] renderer: software (Caliza/Renderer=Software)",
  "[boot] renderer: PRIVATE",
  tick(1, 0)
].join("\n");
const report = [
  "Caliza logs report", "Build: caliza-00000000", "Now: PRIVATE",
  "===== logs/settings.log (the timeline): 1 KB =====", start,
  "===== logs/boot.log (this session): 1 KB =====", second,
  "===== end of logs/boot.log =====", start,
  "===== logs/boot.1.log (the session before): 1 KB =====", first,
  "===== end of logs/boot.1.log =====",
  "===== logs/boot.2.log (two sessions back): not there =====",
  "===== logs/emulog.2.txt (two sessions back): 1 KB =====", start
].join("\n").replaceAll("\n", "\r\n");
const games = gameSessions(report);
assert.equal(games.length, 2);
assert.equal(games[0].section, "Latest boot");
assert.equal(summary(games[0]), "Source: CHD / Internal\nRenderer: software");
assert.equal(games[1].section, "Previous boot");
assert.equal(summary(games[1]), summary(gameSessions(first)[0]));
assert.equal(gameSessions("unrelated log").length, 0);
assert.equal(gameSessions("Caliza logs report\n" + start).length, 0);
assert.equal(gameSessions(first + "\n" + second).length, 2);
assert.equal(gameSessions(first + "\n[boot] game: /data/private.chd")[1].ticks, 0);


const scene = "[scene] ms=1000 vsync=25 csc=8 ee=990 gpu=-1";
const samples = [start, tick(1, 0), scene, tick(2, 1),
  "[scene] ms=1500 vsync=90 csc=0 ee=500 gpu=700", tick(3, 2),
  scene, tick(4, 3, 3), scene, tick(5, 4), scene + " PRIVATE", tick(6, 5),
  scene, tick(8, 6), tick(9, 7)].join("\n");
const output = summary(gameSessions(samples)[0]);
assert.match(output, /With IPU CSC: 25.0 VSync\/s over 1.0 s, EE 99%\n/);
assert.match(output, /Without IPU CSC: 60.0 VSync\/s over 1.5 s, EE 50%, GPU 70%/);
assert.doesNotMatch(output, /PRIVATE|Estimated emulation speed/);
const pgs = summary(gameSessions(start + "\n[boot] renderer: paraLLEl-GS (test)\n" +
  "[pgs] super sampling X4 (upscale_multiplier=2.0, pgsSuperSampling=2)")[0]);
assert.match(pgs, /paraLLEl-GS sampling: X4/);
assert.doesNotMatch(pgs, /render scale/);
console.log("Caliza game summary tests passed");
