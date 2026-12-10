"use strict";
// UI-9, UI-B: WCAG 2 contrast of the theme tokens in styles.css, light and dark, for both styles
// (fluent = option A, orchard = option B).
// Text pairs need 4.5:1, control edges and the focus ring 3:1. A failure means: fix the token,
// not this test. Usage: node contrast_test.js <src/wsm-manager/styles.css>
const fs = require("fs");
const { check, done } = require("./fake_dom");
const css = fs.readFileSync(process.argv[2], "utf8");

// The first block of each selector holds the token set (": root" is light, then dark overrides it).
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
// Orchard overrides the fluent tokens; its dark block overrides its light one.
const orchard = { ...light, ...tokens(':root[data-style="orchard"]') };
const orchardDark = { ...dark, ...tokens(':root[data-style="orchard"]'), ...tokens(':root[data-style="orchard"][data-theme="dark"]') };

const lum = (hex) => [1, 3, 5].map((i) => parseInt(hex.slice(i, i + 2), 16) / 255)
  .map((v) => (v <= 0.03928 ? v / 12.92 : ((v + 0.055) / 1.055) ** 2.4))
  .reduce((s, v, i) => s + v * [0.2126, 0.7152, 0.0722][i], 0);
const ratio = (a, b) => { const x = lum(a), y = lum(b); return (Math.max(x, y) + 0.05) / (Math.min(x, y) + 0.05); };

const surfaces = ["--bg", "--layer", "--card", "--card-hover"];
const text = ["--ink", "--ink-2", "--ink-3", "--link", "--ok", "--warn", "--bad"];
const sets = [["light", light], ["dark", dark], ["orchard light", orchard], ["orchard dark", orchardDark]];
for (const [name, t] of sets) {
  for (const s of surfaces) {
    for (const f of text) {
      const r = ratio(t[f], t[s]);
      check(r >= 4.5, `${name}: ${f} ${t[f]} on ${s} ${t[s]} is ${r.toFixed(2)}:1, needs 4.5`);
    }
    for (const f of ["--control-stroke", "--focus-outer"]) {
      const r = ratio(t[f], t[s]);
      check(r >= 3, `${name}: ${f} ${t[f]} on ${s} ${t[s]} is ${r.toFixed(2)}:1, needs 3`);
    }
  }
  const r = ratio(t["--on-accent"], t["--accent"]);
  check(r >= 4.5, `${name}: --on-accent on the default --accent is ${r.toFixed(2)}:1, needs 4.5`);
  // Fluent draws a two-tone ring; Orchard one solid 3 px ring (checked on the surfaces above).
  if (!name.startsWith("orchard")) check(ratio(t["--focus-outer"], t["--focus-inner"]) >= 3, `${name}: the two focus tones differ`);
}
// Every preset accent in index.html gets a text colour (app.js onAccent) that reaches 4.5:1.
const html = fs.readFileSync(require("path").join(require("path").dirname(process.argv[2]), "index.html"), "utf8");
for (const m of html.matchAll(/<option value="(#[0-9a-f]{6})"/g)) {
  const best = Math.max(ratio("#ffffff", m[1]), ratio("#000000", m[1]));
  check(best >= 4.5, `accent ${m[1]}: best text contrast ${best.toFixed(2)}:1`);
}
done("contrast_test");
