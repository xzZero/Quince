"use strict";
// The resolved custom-property map of styles.css, light and dark, must equal theme_tokens.snapshot.json.
// var() references between tokens are resolved. On a difference the test prints it and fails; update
// the snapshot on purpose only: QUINCE_UPDATE_SNAPSHOT=1 node theme_tokens_test.js <styles.css>
const fs = require("fs"), path = require("path");
const { check, done } = require("./fake_dom");
const css = fs.readFileSync(process.argv[2], "utf8");
const snapFile = path.join(__dirname, "theme_tokens.snapshot.json");

function block(selector) {
  const at = css.indexOf("\n" + selector + " {");
  if (at < 0) throw new Error("no block " + selector);
  const body = css.slice(at, css.indexOf("\n}", at + 1));
  const out = {};
  for (const m of body.matchAll(/(--[\w-]+):\s*([^;]+);/g)) out[m[1]] = m[2].trim();
  return out;
}
function resolve(map) {
  const get = (v, depth = 0) => (depth > 8 ? v : v.replace(/var\((--[\w-]+)\)/g, (_, k) => get(map[k] ?? "", depth + 1)));
  return Object.fromEntries(Object.entries(map).sort().map(([k, v]) => [k, get(v)]));
}
const lightRaw = block(":root");
const got = { light: resolve(lightRaw), dark: resolve({ ...lightRaw, ...block(':root[data-theme="dark"]') }) };

// The snapshot is Orchard (no data-style). The other styles are the four data-style blocks, nothing else (Fluent is gone).
const styleNames = [...css.matchAll(/data-style="([^"]*)"/g)].map((m) => m[1]);
check(styleNames.length > 0 && styleNames.every((n) => ["pear", "graphite", "evergreen", "high-contrast"].includes(n)), "only the four data-style names: " + [...new Set(styleNames)]);
check(!/fluent/i.test(css.split("\n").filter((l) => /^\s*--/.test(l)).join("\n")), "no Fluent tokens");
if (process.env.QUINCE_UPDATE_SNAPSHOT) fs.writeFileSync(snapFile, JSON.stringify(got, null, 2) + "\n");
check(fs.existsSync(snapFile), "theme_tokens.snapshot.json exists");
if (fs.existsSync(snapFile)) {
  const want = JSON.parse(fs.readFileSync(snapFile, "utf8"));
  for (const scheme of ["light", "dark"])
    for (const k of new Set([...Object.keys(want[scheme] || {}), ...Object.keys(got[scheme])]))
      check(want[scheme]?.[k] === got[scheme][k], `${scheme} ${k}: snapshot ${JSON.stringify(want[scheme]?.[k])}, styles.css ${JSON.stringify(got[scheme][k])}`);
}
// Every /ui/<file> the pages name is in the asset directory (the setup wizard once pointed at a deleted wsm.png).
for (const page of ["index.html", "setup.html", "setup.js", "app.js"])
  for (const m of fs.readFileSync(path.join(path.dirname(process.argv[2]), page), "utf8").matchAll(/\/ui\/([\w.-]+)/g))
    check(fs.existsSync(path.join(path.dirname(process.argv[2]), m[1])), `${page} names /ui/${m[1]}, which is missing`);
done("theme_tokens_test");
