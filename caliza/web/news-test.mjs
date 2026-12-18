// Exercise the shipped route and automatic checks without contacting GitHub.
import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { runInNewContext } from "node:vm";

const script = await readFile(new URL("app.js", import.meta.url), "utf8");
const store = new Map(), requests = [];
const tick = () => new Promise(resolve => setImmediate(resolve));
let tag = "v0.7.0-test.2", offline = false;
async function open(hash = "#/library") {
  const badge = {};
  const button = { dataset: { action: "release-checks" }, addEventListener(_, fn) { this.click = fn; } };
  const main = {
    querySelector() { return null; },
    querySelectorAll(selector) {
      return selector === "[data-action]" && this.innerHTML.includes('data-action="release-checks"') ? [button] : [];
    },
  };
  const location = { hash };
  const window = { addEventListener(name, fn) { this[name] = fn; } };
  runInNewContext(script, {
    window, location, AbortController, setTimeout, clearTimeout, setInterval() {}, clearInterval() {},
    requestAnimationFrame() {},
    document: {
      documentElement: { style: {}, dataset: {} }, addEventListener() {}, querySelectorAll() { return []; },
      getElementById(id) { return ({ main, "news-badge": badge })[id]; },
    },
    localStorage: { getItem: key => store.get(key), setItem: (key, value) => store.set(key, value) },
    async fetch(url, opts) {
      if (url.startsWith("/api/")) return { ok: true, text: async () => url === "/api/games" ? "[]" : "{}" };
      requests.push({ url, opts });
      if (offline) throw Error("offline");
      return { ok: true, json: async () => [
        { tag_name: 'v1"><script>', published_at: "2030-01-01" },
        { tag_name: "v9", draft: true, published_at: "2030-01-01" },
        { tag_name: tag, prerelease: true, published_at: "2026-12-18", html_url: "https://invalid.example/" },
      ] };
    },
  });
  await tick();
  return {
    main, badge,
    news() { location.hash = "#/news"; window.hashchange(); },
    async toggle() { button.click({ preventDefault() {} }); await tick(); },
  };
}

let page = await open();
assert.equal(page.badge.hidden, false);
page.news();
assert.equal(page.badge.hidden, true);
assert.equal(requests.length, 0);
await page.toggle();
assert.equal(requests.length, 1);
assert.equal(requests[0].url, "https://api.github.com/repos/felipebasurto/caliza/releases?per_page=5");
assert.equal(requests[0].opts.credentials, "omit");
assert.equal(requests[0].opts.referrerPolicy, "no-referrer");
assert.equal(requests[0].opts.body, undefined);
assert.ok(page.main.innerHTML.includes("github.com/felipebasurto/caliza/releases/tag/" + tag));
assert.doesNotMatch(page.main.innerHTML, /invalid\.example|<script>|v9/);
assert.equal((await open()).badge.hidden, true);
tag = "v0.7.0-test.3";
page = await open();
assert.equal(page.badge.hidden, false);
page.news();
assert.equal(page.badge.hidden, true);
offline = true;
page = await open("#/news");
assert.match(page.main.innerHTML, /Could not check GitHub/);
assert.match(page.main.innerHTML, /Nine games tested on PS4/);
assert.ok(page.main.innerHTML.includes("https://github.com/felipebasurto/caliza/releases/tag/v0.7.0"));
offline = false;
assert.equal((await open()).badge.hidden, true);
await page.toggle();
const count = requests.length;
await open();
assert.equal(requests.length, count);
console.log("News, opt-in and offline release checks passed");
