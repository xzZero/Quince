"use strict";
// Auto-update (0.3.0): the library's update bar and the General rows. updateBarState(status, dismissed) is pure:
// hidden | available | unsigned | staged. "Later" keeps the dismissed version in localStorage; the bar comes back
// only for another version. Update runs POST /api/update/install as a job.
// Usage: node update_bar_test.js <src/wsm-manager/app.js>
const { load, settle, reply, check, done } = require("./fake_dom");
const fs = require("fs");
const path = require("path");
const file = process.argv[2];
process.on("unhandledRejection", (e) => { if (!/at renderApps /.test(String(e && e.stack || e))) { console.error(e); process.exit(1); } });

const base = { current: "0.3.0", latest: "", available: false, is_signed: false, page_url: "", error: null, staged: false };
const newer = { ...base, latest: "0.4.0", available: true, is_signed: true, page_url: "https://github.com/xzZero/Quince/releases/tag/v0.4.0" };

(async () => {
  let status = newer;
  let installResult = { ok: true, version: "0.4.0", staged: false };
  let healthVersion = "0.3.0";
  const posts = [];
  const store = new Map();
  const localStorage = { getItem: (k) => (store.has(k) ? store.get(k) : null), setItem: (k, v) => store.set(k, String(v)) };
  const fetch = async (url, init = {}) => {
    const p = url.replace(/^https?:\/\/[^/]+/, "");
    if (init.method === "POST") posts.push([p, init.body ? JSON.parse(init.body) : null]);
    if (p === "/api/update/status") return reply(status);
    if (p === "/api/update/install") return reply({ ok: true, job: 41 }, 202);
    if (p === "/api/jobs?id=41") return installResult ? reply({ id: 41, state: "done", result: installResult }) : reply({ error: "Unknown job." }, 404);
    if (p === "/api/settings/wsmacconfig" && init.method === "POST") return reply({ ok: true, applies: "now" });
    if (p === "/api/settings/wsmacconfig") return reply({ values: { "update.check": "daily", "update.channel": "stable" }, applies: {} });
    if (p === "/api/health") return reply({ version: healthVersion });
    if (p === "/api/apps" || p === "/api/windows" || p === "/api/apps/quit-unconfirmed") return reply([]);
    return reply({});
  };
  const w = load(file, { fetch, extra: { localStorage } });
  await settle();
  const S = w.ctx.updateBarState;

  // update_bar_state: pure
  check(S(base) === "hidden", "nothing newer: hidden");
  check(S(newer) === "available", "newer and signed: available");
  check(S({ ...newer, is_signed: false }) === "unsigned", "newer, unsigned: unsigned");
  check(S({ ...base, staged: true }) === "staged" && S({ ...newer, staged: true }, "0.4.0") === "staged", "staged wins, even when dismissed");
  check(S(newer, "0.4.0") === "hidden", "dismissed version: hidden");
  check(S(newer, "0.3.5") === "available", "another version than the dismissed one: shown");
  check(S(null) === "hidden" && S({}) === "hidden" && S({ available: "yes" }) === "hidden", "junk: hidden");

  const bar = w.document.getElementById("update-bar");
  const text = () => w.document.getElementById("update-text").textContent;
  const refresh = async () => { await w.ctx.refreshUpdate(); await settle(); };
  await refresh();
  check(!bar.hidden && text() === "Quince 0.4.0 is available.", "available bar: " + text());
  check(w.document.getElementById("update-notes").getAttribute("href") === newer.page_url, "What's new links the release page");
  check(!w.document.getElementById("update-now").hidden && !w.document.getElementById("update-later").hidden, "Update and Later shown");

  // later_hides_until_newer
  await w.document.getElementById("update-later").click(); await settle();
  check(bar.hidden && store.get("quince-update-dismissed") === "0.4.0", "Later hides and remembers 0.4.0");
  await refresh();
  check(bar.hidden, "the same version stays hidden");
  status = { ...newer, latest: "0.4.1", page_url: "https://github.com/xzZero/Quince/releases/tag/v0.4.1" };
  await refresh();
  check(!bar.hidden && text() === "Quince 0.4.1 is available.", "a newer version comes back: " + text());

  // unsigned: no Update button, the release page instead
  status = { ...status, is_signed: false };
  await refresh();
  check(!bar.hidden && text() === "Quince 0.4.1 is available. It isn't signed, so Quince won't install it: download it from the release page.", "unsigned text: " + text());
  check(w.document.getElementById("update-now").hidden, "unsigned: no Update button");

  // update_runs_the_job; staged afterwards
  status = { ...newer };
  store.clear();
  await refresh();
  installResult = { ok: true, version: "0.4.0", staged: true };
  posts.length = 0;
  await w.document.getElementById("update-now").click(); await settle();
  check(posts.some(([p]) => p === "/api/update/install"), "Update posts /api/update/install");
  check(text() === "Quince 0.4.0 is ready. Applies when macOS next shuts down.", "staged after the job: " + text());
  status = { ...newer, staged: true };
  await refresh();
  check(!bar.hidden && text() === "Quince 0.4.0 is ready. Applies when macOS next shuts down." && w.document.getElementById("update-now").hidden, "staged bar: " + text());
  installResult = { ok: false, error: "Quince 0.4.0 wasn't installed: the download or its check failed. Nothing was changed." };
  status = { ...newer };
  await refresh();
  await w.document.getElementById("update-now").click(); await settle();
  check(w.document.getElementById("toast").textContent === installResult.error, "a failed install is shown: " + w.document.getElementById("toast").textContent);
  check(!w.document.getElementById("update-now").disabled, "Update can be pressed again after a failure");
  // update_lost_result: the apply restarts quinced, so the job's answer is lost; the new service's version tells.
  installResult = null; healthVersion = "0.4.0";
  w.document.getElementById("toast").textContent = "";
  await w.document.getElementById("update-now").click(); await settle(200);
  check(text() === "Quince 0.4.0 is installed. Quince restarts with it." && w.document.getElementById("toast").textContent === "", "lost result, new version running: " + text());
  // ... and when the old version still answers, the failure is shown
  healthVersion = "0.3.0"; await refresh();
  await w.document.getElementById("update-now").click(); await settle(2000);
  check(w.document.getElementById("toast").textContent !== "" && !/installed/.test(text()), "lost result, old version: an error: " + text());
  installResult = { ok: true, version: "0.4.0", staged: false };

  // settings_rows: Check for updates and Include pre-releases save update.check and update.channel
  await w.ctx.refreshWsmacConfig(); await settle();
  const chk = w.document.getElementById("cfg-update-check"), pre = w.document.getElementById("cfg-update-prerelease");
  check(chk.getAttribute("aria-checked") === "true" && pre.getAttribute("aria-checked") === "false", "rows follow the file");
  posts.length = 0;
  await chk.click(); await settle();
  await pre.click(); await settle();
  const saved = posts.filter(([p]) => p === "/api/settings/wsmacconfig").map(([, b]) => b);
  check(JSON.stringify(saved) === JSON.stringify([{ key: "update.check", value: "off" }, { key: "update.channel", value: "prerelease" }]), "saved: " + JSON.stringify(saved));

  // index.html: the bar on the library page, the General rows, the About text
  const html = fs.readFileSync(path.join(path.dirname(file), "index.html"), "utf8");
  check(/id="update-bar"[^>]*hidden/.test(html) && html.indexOf('id="update-bar"') < html.indexOf('id="shelf"'), "index.html: the bar above the shelf, hidden");
  check(/id="update-now"[^>]*>Update</.test(html) && /id="update-later"[^>]*>Later</.test(html) && /id="update-notes"[^>]*>What's new</.test(html), "index.html: Update, Later, What's new");
  const general = html.slice(html.indexOf('id="page-general"'), html.indexOf("</section>", html.indexOf('id="page-general"')));
  check(general.includes("Check for updates") && general.includes("Include pre-releases"), "General has both rows");
  check(html.includes("Quince checks for updates daily (Settings › General)") && !html.includes("no updater"), "About text");
  done("update_bar_test");
})();
