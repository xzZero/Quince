"use strict";
// UI-9: WCAG 2 contrast of the Quince theme tokens in styles.css, every style (Orchard and the four in data-style
// blocks), light and dark. Text pairs need 4.5:1 (High contrast 7:1 for ink and ink-2); control edges, the accent
// and the focus ring 3:1. A failure means: fix the token, not this test. Usage: node contrast_test.js <src/wsm-manager/styles.css>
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
// A style block holds #rrggbb colours only (and --bw): any other value would be skipped above and Orchard's checked instead.
const nonHex = (body) => [...body.matchAll(/(--[\w-]+):\s*([^;]+);/g)].filter((m) => m[1] !== "--bw" && !/^#[0-9a-fA-F]{6}$/.test(m[2].trim())).map((m) => m[1] + ": " + m[2]);
check(JSON.stringify(nonHex(":root[data-style=\"x\"] {\n  --ink: #ccc; --ink-2: grey; --bg: rgb(0, 0, 0); --card: #ffffff80; --bw: 2px; --layer: #ffffff;\n}")) ===
  JSON.stringify(["--ink: #ccc", "--ink-2: grey", "--bg: rgb(0, 0, 0)", "--card: #ffffff80"]), "nonHex finds every non-#rrggbb value");
const styleBlocks = [...css.matchAll(/\n(:root\[data-style="[^"]+"\][^{]*) \{([^}]*)\}/g)];
check(styleBlocks.length === 8, "eight style blocks (four styles, light and dark): " + styleBlocks.length);
for (const m of styleBlocks)
  check(nonHex(m[2]).length === 0, `${m[1]}: only #rrggbb values: ${nonHex(m[2])}`);
const STYLES = ["orchard", "pear", "graphite", "evergreen", "high-contrast"];
const root = tokens(":root"), rootDark = tokens(':root[data-theme="dark"]');
// The cascade: a style's light block has the dark block's specificity and comes after it, so its dark block must set
// every token its light block sets (checked below), else a light value would leak into dark.
const sets = {};
for (const st of STYLES) {
  const sl = st === "orchard" ? {} : tokens(`:root[data-style="${st}"]`);
  const sd = st === "orchard" ? {} : tokens(`:root[data-style="${st}"][data-theme="dark"]`);
  const missing = Object.keys(sl).filter((k) => !(k in sd));
  check(missing.length === 0, `${st}: the dark block sets every token of the light block, missing ${missing}`);
  sets[st] = { light: { ...root, ...sl }, dark: { ...root, ...rootDark, ...sl, ...sd } };
}
const light = sets.orchard.light, dark = sets.orchard.dark;

const lum = (hex) => [1, 3, 5].map((i) => parseInt(hex.slice(i, i + 2), 16) / 255)
  .map((v) => (v <= 0.03928 ? v / 12.92 : ((v + 0.055) / 1.055) ** 2.4))
  .reduce((s, v, i) => s + v * [0.2126, 0.7152, 0.0722][i], 0);
const ratio = (a, b) => { const x = lum(a), y = lum(b); return (Math.max(x, y) + 0.05) / (Math.min(x, y) + 0.05); };

const surfaces = ["--bg", "--layer", "--card", "--card-hover"];
const text = ["--ink", "--ink-2", "--ink-3", "--link", "--ok", "--warn", "--bad"];
const table = [];   // QUINCE_CONTRAST_TABLE=1 prints every pair (for the report)
for (const st of STYLES) for (const [scheme, t] of Object.entries(sets[st])) {
  const name = `${st} ${scheme}`;
  for (const s of surfaces) {
    for (const f of text) {
      const r = ratio(t[f], t[s]), need = st === "high-contrast" && ["--ink", "--ink-2"].includes(f) ? 7 : 4.5;
      table.push(`${name}\t${f}\t${s}\t${r.toFixed(2)}`);
      check(r >= need, `${name}: ${f} ${t[f]} on ${s} ${t[s]} is ${r.toFixed(2)}:1, needs ${need}`);
    }
    // the focus ring is the accent (--focus-outer: var(--accent))
    for (const f of ["--control-stroke", "--accent"]) {
      const r = ratio(t[f], t[s]);
      table.push(`${name}\t${f}\t${s}\t${r.toFixed(2)}`);
      check(r >= 3, `${name}: ${f} ${t[f]} on ${s} ${t[s]} is ${r.toFixed(2)}:1, needs 3`);
    }
  }
  const r = ratio(t["--on-accent"], t["--accent"]);
  table.push(`${name}\t--on-accent\t--accent\t${r.toFixed(2)}`);
  check(r >= 4.5, `${name}: --on-accent on the style's --accent is ${r.toFixed(2)}:1, needs 4.5`);
}
if (process.env.QUINCE_CONTRAST_TABLE) console.log(table.join("\n"));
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
// The page lightens (dark) or darkens (light) each accent until it reaches 3:1 on every surface of the style, and picks
// the text colour from the adjusted accent. The surface colours it uses are the tokens above.
for (const st of STYLES) for (const [scheme, t] of Object.entries(sets[st]))
  check(JSON.stringify(page.SURFACES[st]?.[scheme]) === JSON.stringify(surfaces.map((s) => t[s])), `${st} ${scheme}: the page's SURFACES equal the CSS tokens`);
for (const a of [...accents, light["--accent"]]) {
  for (const st of STYLES) for (const [scheme, t] of Object.entries(sets[st])) {
    const ui = page.uiAccent(a, scheme === "dark", st);
    for (const s of surfaces) {
      const r = ratio(ui, t[s]);
      check(r >= 3, `${st} ${scheme}: accent ${a} as ${ui} on ${s} ${t[s]} is ${r.toFixed(2)}:1, needs 3`);
    }
    const tr = ratio(onAccent(ui), ui);
    check(tr >= 4.5, `${st} ${scheme}: text on accent ${ui} is ${tr.toFixed(2)}:1, needs 4.5`);
  }
}
done("contrast_test");
