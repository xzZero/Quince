"use strict";
// UI-9: WCAG 2 contrast of the Quince theme tokens in styles.css, light and dark.
// Text pairs need 4.5:1; control edges, the accent and the focus ring 3:1. A failure means: fix the
// token, not this test. Usage: node contrast_test.js <src/wsm-manager/styles.css>
const fs = require("fs");
const { check, done, load, reply } = require("./fake_dom");
process.on("unhandledRejection", (e) => { if (!/at renderApps /.test(String(e && e.stack || e))) throw e; });   // loading app.js renders into the fake DOM
const css = fs.readFileSync(process.argv[2], "utf8");

// The first block of each selector holds the token set (":root" is light, the dark block overrides it).
function tokens(selector) {
  const at = css.indexOf(selector + " {");
  if (at < 0) throw new Error("no block " + selector);
  const body = css.slice(at, css.indexOf("\n}", at));
  const out = {};
  for (const m of body.matchAll(/(--[\w-]+):\s*(#[0-9a-fA-F]{6})\b/g)) out[m[1]] = m[2].toLowerCase();
  return out;
}
const light = tokens(":root");
const dark = { ...light, ...tokens(':root[data-theme="dark"]') };

const lum = (hex) => [1, 3, 5].map((i) => parseInt(hex.slice(i, i + 2), 16) / 255)
  .map((v) => (v <= 0.03928 ? v / 12.92 : ((v + 0.055) / 1.055) ** 2.4))
  .reduce((s, v, i) => s + v * [0.2126, 0.7152, 0.0722][i], 0);
const ratio = (a, b) => { const x = lum(a), y = lum(b); return (Math.max(x, y) + 0.05) / (Math.min(x, y) + 0.05); };

const surfaces = ["--bg", "--layer", "--card", "--card-hover"];
const text = ["--ink", "--ink-2", "--ink-3", "--link", "--ok", "--warn", "--bad"];
for (const [name, t] of [["light", light], ["dark", dark]]) {
  for (const s of surfaces) {
    for (const f of text) {
      const r = ratio(t[f], t[s]);
      check(r >= 4.5, `${name}: ${f} ${t[f]} on ${s} ${t[s]} is ${r.toFixed(2)}:1, needs 4.5`);
    }
    // the focus ring is the accent (--focus-outer: var(--accent))
    for (const f of ["--control-stroke", "--accent"]) {
      const r = ratio(t[f], t[s]);
      check(r >= 3, `${name}: ${f} ${t[f]} on ${s} ${t[s]} is ${r.toFixed(2)}:1, needs 3`);
    }
  }
  const r = ratio(t["--on-accent"], t["--accent"]);
  check(r >= 4.5, `${name}: --on-accent on the default --accent is ${r.toFixed(2)}:1, needs 4.5`);
}
check(/--focus-outer:\s*var\(--accent\)/.test(css), "the focus ring is the accent");
check(light["--accent"] === "#005fb8" && light["--brand"] === "#e8c547" && light["--on-accent"] === "#ffffff", "light brand tokens");
check(dark["--on-accent"] === "#0b1726", "dark on-accent");
// Each of the nine GNOME accents in index.html gets a text colour (app.js onAccent: white, else
// #0b1726, else black) that reaches 4.5:1.
const html = fs.readFileSync(require("path").join(require("path").dirname(process.argv[2]), "index.html"), "utf8");
const page = load(require("path").join(require("path").dirname(process.argv[2]), "app.js"), { fetch: async () => reply([]), expose: ["onAccent", "uiAccent", "SURFACES"] }).exposed;
const onAccent = page.onAccent;
const accents = [...html.matchAll(/<option value="(#[0-9a-f]{6})"/g)].map((m) => m[1]);
check(accents.length === 9, "nine GNOME accent presets: " + accents.length);
// The page lightens (dark) or darkens (light) each accent until it reaches 3:1 on every surface, and picks the text colour
// from the adjusted accent. The surface colours it uses are the tokens above.
for (const [name, t] of [["light", light], ["dark", dark]])
  check(JSON.stringify(page.SURFACES[name]) === JSON.stringify(surfaces.map((s) => t[s])), `${name}: the page's SURFACES equal the CSS tokens`);
for (const a of [...accents, light["--accent"]]) {
  for (const [name, t] of [["light", light], ["dark", dark]]) {
    const ui = page.uiAccent(a, name === "dark");
    for (const s of surfaces) {
      const r = ratio(ui, t[s]);
      check(r >= 3, `${name}: accent ${a} as ${ui} on ${s} ${t[s]} is ${r.toFixed(2)}:1, needs 3`);
    }
    const tr = ratio(onAccent(ui), ui);
    check(tr >= 4.5, `${name}: text on accent ${ui} is ${tr.toFixed(2)}:1, needs 4.5`);
  }
}
done("contrast_test");
