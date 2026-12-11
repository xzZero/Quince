"use strict";
// A2-6: keyboard and accessibility check of the Manager markup and styles, for both styles
// (fluent = option A, orchard = option B). Static: index.html and styles.css as shipped.
// - keyboard order is the DOM order (no positive tabindex in the markup or app.js);
// - every focusable control has an accessible name and a valid role (switches carry aria-checked,
//   menu items sit in a menu, page sections are labelled, decorative glyphs are aria-hidden);
// - both styles draw a visible focus ring and nothing removes it;
// - the Orchard leftovers (number steppers, sub-page chevrons, library window dots) exist, are
//   drawn by CSS only in tested ink tokens, and every Orchard rule is scoped so Fluent is unchanged.
// The live tab walk and accessibility tree in headless Edge are in the A2-6 harness; Narrator is
// the owner's script (docs/roadmap/reports/A2-6-narrator-script.md).
// Usage: node a11y_test.js <src/wsm-manager/styles.css>
const fs = require("fs"), path = require("path");
const { check, done } = require("./fake_dom");
const cssFile = process.argv[2];
const dir = path.dirname(cssFile);
const css = fs.readFileSync(cssFile, "utf8");
const html = fs.readFileSync(path.join(dir, "index.html"), "utf8");
const appJs = fs.readFileSync(path.join(dir, "app.js"), "utf8");

// ---------- a small HTML tree (index.html is well formed; comments and <template> kept as nodes) ----------
const VOID = new Set(["meta", "link", "img", "input", "br", "hr", "use", "path", "circle", "ellipse", "rect"]);
function parse(src) {
  const root = { tag: "#root", attrs: {}, kids: [], parent: null };
  let at = root;
  const re = /<!--[\s\S]*?-->|<(\/?)([a-zA-Z][\w-]*)((?:\s+[\w:-]+(?:="[^"]*")?)*)\s*(\/?)>|([^<]+)/g;
  for (const m of src.matchAll(re)) {
    if (m[0].startsWith("<!--")) continue;
    if (m[5] !== undefined) { at.kids.push({ text: m[5] }); continue; }
    const tag = m[2].toLowerCase();
    if (m[1]) { while (at !== root && at.tag !== tag) at = at.parent; if (at !== root) at = at.parent; continue; }
    const attrs = {};
    for (const a of m[3].matchAll(/([\w:-]+)(?:="([^"]*)")?/g)) attrs[a[1].toLowerCase()] = a[2] ?? "";
    const node = { tag, attrs, kids: [], parent: at };
    at.kids.push(node);
    if (!VOID.has(tag) && !m[4]) at = node;
  }
  return root;
}
const all = (n) => (n.kids || []).flatMap((k) => (k.tag ? [k, ...all(k)] : []));
const text = (n) => (n.text !== undefined ? n.text : n.attrs["aria-hidden"] === "true" || n.tag === "svg" ? "" : n.kids.map(text).join(""));
const clean = (s) => s.replace(/&[a-z]+;/g, " ").replace(/\s+/g, " ").trim();
const tree = parse(html);
const nodes = all(tree);
const byId = new Map(nodes.filter((n) => n.attrs.id).map((n) => [n.attrs.id, n]));
const ancestors = (n) => { const out = []; for (let p = n.parent; p; p = p.parent) out.push(p); return out; };

const focusable = (n) => {
  // A control hidden at load (status-action) gets its text from app.js when shown; the Edge walk checks it then.
  if ("disabled" in n.attrs || "hidden" in n.attrs || ancestors(n).some((a) => a.tag === "template")) return false;
  if (["button", "select", "textarea"].includes(n.tag)) return true;
  if (n.tag === "input") return n.attrs.type !== "hidden";
  if (n.tag === "a") return "href" in n.attrs;
  return "tabindex" in n.attrs && Number(n.attrs.tabindex) >= 0;
};
function accName(n) {
  if (n.attrs["aria-labelledby"]) return n.attrs["aria-labelledby"].split(/\s+/).map((id) => (byId.has(id) ? clean(text(byId.get(id))) : "")).join(" ").trim();
  if (n.attrs["aria-label"]) return n.attrs["aria-label"].trim();
  if (n.attrs.id) { const l = nodes.find((x) => x.tag === "label" && x.attrs.for === n.attrs.id); if (l) return clean(text(l)); }
  const wrap = ancestors(n).find((a) => a.tag === "label"); if (wrap) return clean(text(wrap));
  if (["button", "a"].includes(n.tag)) return clean(text(n));
  return "";
}

// Keyboard order: no positive tabindex anywhere.
for (const n of nodes) if ("tabindex" in n.attrs) check(Number(n.attrs.tabindex) <= 0, `tabindex ${n.attrs.tabindex} on #${n.attrs.id || n.tag} changes the keyboard order`);
check(!/tabIndex\s*=\s*[1-9]|tabindex["']?\s*,\s*["']?[1-9]/.test(appJs), "app.js sets a positive tabindex");

// Names and roles.
const ROLES = new Set(["switch", "menu", "menuitem", "status", "region", "button", "dialog", "list", "listitem", "alert", "group", "img", "presentation", "none"]);
const controls = nodes.filter(focusable);
check(controls.length > 40, `found ${controls.length} focusable controls; the parser lost the markup`);
for (const n of controls) check(accName(n) !== "", `no accessible name: <${n.tag}${n.attrs.id ? " id=" + n.attrs.id : ""}>`);
for (const n of nodes.filter((x) => x.attrs.role)) {
  check(ROLES.has(n.attrs.role), `unknown role "${n.attrs.role}" on #${n.attrs.id || n.tag}`);
  if (n.attrs.role === "switch") check(n.tag === "button" && ["true", "false"].includes(n.attrs["aria-checked"]), `switch #${n.attrs.id} needs a button with aria-checked`);
  if (n.attrs.role === "menuitem") check(n.parent.attrs.role === "menu", "a menu item outside a menu");
}
for (const id of nodes.flatMap((n) => ["aria-labelledby", "aria-describedby"].flatMap((a) => (n.attrs[a] || "").split(/\s+/).filter(Boolean))))
  check(byId.has(id), `aria reference to a missing id "${id}"`);
for (const n of nodes.filter((x) => x.tag === "section" && x.attrs.class === "page"))
  check(byId.has(n.attrs["aria-labelledby"] || ""), `settings page #${n.attrs.id} has no heading label`);
for (const n of nodes.filter((x) => x.tag === "img")) check("alt" in n.attrs, `img without alt in #${n.parent.attrs.id || n.parent.tag}`);
for (const n of nodes.filter((x) => x.tag === "svg" && ancestors(x).some((a) => ["button", "a"].includes(a.tag))))
  check(n.attrs["aria-hidden"] === "true" || ancestors(n).some((a) => a.attrs.role === "menu"), "an icon inside a control is not aria-hidden");
// App tiles are named by their label: the icon area (fallback initials, folder previews) is
// hidden, or Narrator reads "E Editor" (found by the A2-6 Edge walk).
const iconAreas = [...html.matchAll(/<span class="tile-icon"[^>]*>/g), ...appJs.matchAll(/<span class="tile-icon"[^>]*>/g)].map((m) => m[0]);
check(iconAreas.length >= 3, "tile icon areas found in the template and app.js");
for (const t of iconAreas) check(/aria-hidden="true"/.test(t), "a tile icon area is not aria-hidden: " + t);

// ---------- styles ----------
const rules = [...css.matchAll(/([^{}]+)\{([^{}]*)\}/g)].map((m) => ({ sel: m[1].replace(/\/\*[\s\S]*?\*\//g, "").trim(), body: m[2], at: m.index }));
const ruleFor = (sel) => rules.find((r) => r.sel === sel);
// Focus: both styles draw a ring of at least 2 px; no rule takes the outline away.
const base = ruleFor(":focus-visible"), orchardFocus = ruleFor('[data-style="orchard"] :focus-visible');
check(base && /outline:\s*[2-9]px solid var\(--focus-outer\)/.test(base.body), "fluent :focus-visible draws a 2 px ring");
check(orchardFocus && /outline:\s*[3-9]px solid var\(--focus-outer\)/.test(orchardFocus.body), "orchard :focus-visible draws a 3 px ring");
for (const r of rules) check(!/outline(-width)?:\s*(none|0)\b/.test(r.body), `"${r.sel}" removes the focus outline`);

// Orchard leftovers (option B "Controls"): drawn with CSS only, in the ink tokens that
// contrast_test.js holds at 4.5:1 on every surface, and scoped to the orchard style.
const marker = css.indexOf("/* ---------- style \"orchard\"");
check(marker > 0, "the orchard rules section exists");
const orchardRules = rules.filter((r) => r.at > marker && !r.sel.startsWith("@"));
const topLevel = (sel) => { let d = 0, cur = "", out = []; for (const c of sel) { d += c === "(" ? 1 : c === ")" ? -1 : 0; if (c === "," && !d) { out.push(cur); cur = ""; } else cur += c; } return [...out, cur]; };
const unscoped = orchardRules.filter((r) => !topLevel(r.sel).every((s) => /\[data-style="orchard"\]/.test(s) || /^\s*(\.nav-ico|#nav-[a-z]+)\s*$/.test(s)));
check(unscoped.length === 0, "orchard section has rules that also change fluent: " + unscoped.map((r) => r.sel).join(" | "));
const find = (re) => orchardRules.find((r) => re.test(r.sel));
const stepper = find(/\[data-style="orchard"\][^,]*input\[type="number"\]::-webkit-inner-spin-button/);
check(stepper && /opacity:\s*1/.test(stepper.body) && /background(-color)?:\s*var\(--ink-2\)/.test(stepper.body) && /mask/.test(stepper.body),
  "orchard number fields show a stepper drawn in --ink-2 (always visible)");
const chevron = find(/\[data-style="orchard"\][^,]*\.row a\.btn\[href\]::after/);
check(chevron && /background(-color)?:\s*currentColor/.test(chevron.body) && /mask/.test(chevron.body) && /content:\s*""/.test(chevron.body),
  "orchard draws a chevron on row links to another page, in the button's text colour");
const dots = find(/\[data-style="orchard"\][^,]*\.lib-head \.brand::before/);
check(dots && /content:\s*""/.test(dots.body) && /var\(--ink-2\)/.test(dots.body) && !/#[0-9a-f]{3,6}\b/i.test(dots.body),
  "orchard draws three neutral window dots on the library, in --ink-2");
// The sub-page chevron needs a link to point at: Developer > Repair opens the setup page.
check(nodes.some((n) => n.tag === "a" && n.attrs.class === "btn" && n.attrs.href === "/setup" && ancestors(n).some((a) => a.attrs.class === "row")),
  "a row link to another page exists (Developer > Repair)");
// No Apple assets: glyphs are inline paths, never an image file or a system symbol font.
for (const r of orchardRules) check(!/url\((?!"data:image\/svg\+xml)/.test(r.body) && !/SF Pro|SF Symbols|-apple-system/.test(r.body), `"${r.sel}" uses an outside asset or Apple font`);

done("a11y_test");
