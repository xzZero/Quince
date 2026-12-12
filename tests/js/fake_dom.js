"use strict";
// A small fake DOM for loading the Manager's plain scripts in node (no npm packages). innerHTML
// is not parsed: it clears the children, and getElementById creates any unknown id on first use,
// so a script can render and the test can still reach its controls. Selectors: "#id", ".class",
// "tag" and "#id tag" (descendants by tag).
const fs = require("fs");
const vm = require("vm");

class FakeElement {
  constructor(doc, tag) {
    this.ownerDocument = doc; this.tagName = String(tag).toUpperCase();
    this.children = []; this.parentNode = null; this._text = ""; this._id = "";
    this.dataset = {}; this.attributes = {};
    this.style = { _props: {}, setProperty(k, v) { this._props[k] = String(v); }, removeProperty(k) { delete this._props[k]; } };   // records CSS variables (UI-2)
    this.disabled = false; this.hidden = false; this.onclick = null; this.listeners = {};
    const classes = new Set();
    this.classList = {
      add: (...c) => c.forEach((x) => classes.add(x)), remove: (...c) => c.forEach((x) => classes.delete(x)),
      contains: (c) => classes.has(c),
      toggle: (c, on) => { const v = on === undefined ? !classes.has(c) : !!on; if (v) classes.add(c); else classes.delete(c); return v; },
    };
    this._classes = classes;
  }
  get id() { return this._id; }
  set id(v) { this._id = v; this.ownerDocument._ids.set(v, this); }
  get className() { return [...this._classes].join(" "); }
  set className(v) { this._classes.clear(); String(v).split(/\s+/).filter(Boolean).forEach((c) => this._classes.add(c)); }
  get textContent() { return this._text + this.children.map((c) => c.textContent).join(""); }
  set textContent(v) { this.children = []; this._text = String(v); }
  set innerHTML(v) { this.children.forEach((c) => (c.parentNode = null)); this.children = []; this._text = ""; this._html = String(v); }
  get innerHTML() { return this._html || ""; }
  get offsetWidth() { return 0; } get offsetHeight() { return 0; } get offsetTop() { return 0; }
  appendChild(c) { c.remove(); c.parentNode = this; this.children.push(c); return c; }
  append(...cs) { cs.forEach((c) => this.appendChild(typeof c === "string" ? Object.assign(new FakeElement(this.ownerDocument, "#text"), { _text: c }) : c)); }
  replaceChildren(...cs) { this.children.forEach((c) => (c.parentNode = null)); this.children = []; this._text = ""; this.append(...cs); }
  remove() { if (this.parentNode) this.parentNode.children = this.parentNode.children.filter((c) => c !== this); this.parentNode = null; }
  closest(sel) { for (let e = this; e; e = e.parentNode) if (e._matches(sel)) return e; return null; }
  contains(e) { for (; e; e = e.parentNode) if (e === this) return true; return false; }
  setAttribute(k, v) { this.attributes[k] = String(v); if (k === "id") this.id = v; }
  getAttribute(k) { return k in this.attributes ? this.attributes[k] : null; }
  removeAttribute(k) { delete this.attributes[k]; }
  addEventListener(type, fn) { (this.listeners[type] = this.listeners[type] || []).push(fn); }
  removeEventListener() {}
  focus() { this.ownerDocument.activeElement = this; }
  scrollIntoView() {}
  get isConnected() { let e = this; while (e.parentNode) e = e.parentNode; return e === this.ownerDocument.body || this.ownerDocument._ids.get(this._id) === this; }
  _all() { return this.children.flatMap((c) => [c, ...c._all()]); }
  _matches(sel) {
    if (sel.startsWith("#")) return this._id === sel.slice(1);
    if (sel.startsWith(".")) return this._classes.has(sel.slice(1));
    return this.tagName === sel.toUpperCase();
  }
  querySelectorAll(sel) {
    const parts = sel.trim().split(/\s+/);
    if (parts.length === 2 && parts[0].startsWith("#")) {
      const base = this.ownerDocument.getElementById(parts[0].slice(1));
      return base._all().filter((e) => e._matches(parts[1]));
    }
    return this._all().filter((e) => e._matches(sel));
  }
  querySelector(sel) { return this.querySelectorAll(sel)[0] || null; }
  // Clicks like a browser: nothing on a disabled control. Returns the handler's value (a
  // promise for async handlers) so a test can wait for it.
  click(ev = {}) { if (this.disabled) return undefined; const e = { currentTarget: this, target: this, preventDefault() {}, stopPropagation() {}, ...ev }; return this.onclick && this.onclick(e); }
}

class FakeDocument {
  constructor() {
    this._ids = new Map(); this.activeElement = null; this.listeners = {};
    this.body = new FakeElement(this, "body");
    this.documentElement = new FakeElement(this, "html");
  }
  createElement(tag) { return new FakeElement(this, tag); }
  getElementById(id) {
    if (!this._ids.has(id)) { const e = new FakeElement(this, "div"); e.id = id; }
    return this._ids.get(id);
  }
  querySelectorAll(sel) { return [...new Set([...this.body.querySelectorAll(sel), ...[...this._ids.values()].flatMap((e) => (e._matches(sel) ? [e] : []))])]; }
  querySelector(sel) { return this.querySelectorAll(sel)[0] || null; }
  addEventListener(type, fn) { (this.listeners[type] = this.listeners[type] || []).push(fn); }
}

// Runs src in a fresh context with the fake DOM (`before` fills it first); `expose` names top-level bindings to return
// (const and let bindings are not on the global object, so they are copied out explicitly).
function load(file, { fetch, expose = [], hash = "", extra = {}, before } = {}) {
  const document = new FakeDocument();
  if (before) before(document);
  const timers = [];
  const ctx = {
    document, console, fetch, performance, JSON, Promise, Math, Set, Map, Array, Object, String, Number, Date,
    location: { origin: "http://127.0.0.1:17521", port: "17521", hash, href: "" },
    matchMedia: () => ({ matches: true, addEventListener() {} }),   // reduced motion: no waits
    requestAnimationFrame: () => 0, CSS: { escape: (v) => String(v) }, sessionStorage: { getItem: () => null, setItem() {} },
    // Short waits (job polling, animations) run at once; long ones (2 s polls, intervals) never.
    setTimeout: (fn, ms) => { if ((ms || 0) < 1000) timers.push(setImmediate(fn)); return 0; },
    clearTimeout() {}, setInterval: () => 0, clearInterval() {},
    confirm: () => true, listeners: {},
    addEventListener(type, fn) { (ctx.listeners[type] = ctx.listeners[type] || []).push(fn); }, removeEventListener() {},
    ...extra,
  };
  ctx.window = ctx; ctx.globalThis = ctx;
  vm.createContext(ctx);
  const src = fs.readFileSync(file, "utf8") + `\n;globalThis.__exposed = { ${expose.join(", ")} };`;
  vm.runInContext(src, ctx, { filename: file });
  return { ctx, document, exposed: ctx.__exposed };
}

// Calls the listeners an element, the document or the window (w.ctx) registered for an event type.
function fire(target, type, ev = {}) {
  const e = { type, target, currentTarget: target, preventDefault() { e.defaultPrevented = true; }, stopPropagation() {}, ...ev };
  return (target.listeners[type] || []).map((fn) => fn(e));
}

// Lets pending promise callbacks and setImmediate work run.
async function settle(rounds = 30) { for (let i = 0; i < rounds; i++) await new Promise((r) => setImmediate(r)); }

// A JSON reply as fetch returns it; status 200 unless given.
function reply(body, status = 200) {
  const text = typeof body === "string" ? body : JSON.stringify(body);
  return { ok: status >= 200 && status < 300, status, json: async () => JSON.parse(text), text: async () => text };
}

let failures = 0;
function check(cond, what) {
  if (cond) return;
  failures++;
  console.error("CHECK FAILED: " + what);
}
function done(name) {
  if (failures) { console.error(`${name}: ${failures} check(s) failed`); process.exit(1); }
  console.log(`${name} passed`);
}

module.exports = { load, settle, reply, check, done, fire };
