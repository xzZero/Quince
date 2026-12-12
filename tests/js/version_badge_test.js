"use strict";
// P3 B1: the macOS version and GPU badge. The label comes from reims-ctl's own `graphics` value,
// never from the version name; an unknown value gets no GPU part.
// Usage: node version_badge_test.js <app.js>
const { load, settle, reply, check, done } = require("./fake_dom");
const file = process.argv[2];
process.on("unhandledRejection", (e) => { if (!/at renderApps /.test(String(e && e.stack || e))) { console.error(e); process.exit(1); } });

async function header(status) {
  const fetch = async (url) => {
    const path = url.replace(/^https?:\/\/[^/]+/, "");
    if (path === "/api/vm/status") return reply({ state: "stopped", ...status });
    if (path === "/api/health") return reply({ version: "1.2.3" });
    if (path === "/api/windows" || path === "/api/apps") return reply([]);
    return reply({});
  };
  const w = load(file, { fetch });
  await settle();
  await w.ctx.refreshRuntime().catch(() => {}); await settle();
  return w;
}

(async () => {
  let w = await header({ macos_name: "macOS Tahoe", macos_version: 26, graphics: "reims-vgpu" });
  check(w.document.getElementById("rt-version").textContent === "macOS Tahoe 26 · reims Metal", "tahoe: " + w.document.getElementById("rt-version").textContent);
  check(w.document.getElementById("empty-version").textContent === "macOS Tahoe 26 · reims Metal", "library empty state");
  await w.ctx.refreshAbout(); await settle();
  check(w.document.getElementById("about-macos").textContent === "macOS Tahoe 26 · reims Metal", "about: " + w.document.getElementById("about-macos").textContent);
  check(w.document.getElementById("about").textContent === "Quince 1.2.3", "about keeps the Quince version");

  w = await header({ macos_name: "macOS Sonoma", macos_version: 14, graphics: "vmware-svga" });
  check(w.document.getElementById("rt-version").textContent === "macOS Sonoma 14 · fallback display, no Metal", "sonoma: " + w.document.getElementById("rt-version").textContent);

  w = await header({ macos_name: "macOS Sonoma", macos_version: 14, graphics: "metal" });
  check(w.document.getElementById("rt-version").textContent === "macOS Sonoma 14", "other value: no GPU part: " + w.document.getElementById("rt-version").textContent);

  w = await header({ macos_name: "macOS (version unknown)", macos_version: 0, graphics: "vmware-svga" });
  check(w.document.getElementById("rt-version").textContent === "macOS (version unknown) · fallback display, no Metal", "unknown: " + w.document.getElementById("rt-version").textContent);

  const vb = w.ctx.versionBadge;
  check(vb("macOS Tahoe", 26) === "macOS Tahoe 26" && vb("", 0, "reims-vgpu") === "macOS · reims Metal", "absent graphics / name");

  done("version_badge_test");
})().catch((e) => { console.error(e); process.exit(1); });
