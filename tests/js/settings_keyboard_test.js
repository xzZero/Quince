"use strict";
// KB-2 Settings > Keyboard: the preset picker, the per-key overrides, the two switches and the
// "press a key" test field, all on [keyboard] in .wsmacconfig (applied at once by wsmacd).
// Usage: node settings_keyboard_test.js <app.js>
const fs = require("fs"), path = require("path");
const { load, settle, reply, check, done, fire } = require("./fake_dom");
const file = process.argv[2];
process.on("unhandledRejection", (e) => { if (!/at renderApps /.test(String(e && e.stack || e))) { console.error(e); process.exit(1); } });

const PRESET = {
  "pc-style": { leftCtrl: "command", rightCtrl: "command", leftSuper: "control", rightSuper: "control", leftAlt: "option", rightAlt: "option", capsLock: "capsLock" },
  "mac-style": { leftCtrl: "control", rightCtrl: "control", leftSuper: "command", rightSuper: "command", leftAlt: "option", rightAlt: "option", capsLock: "capsLock" },
};
const KEYS = Object.keys(PRESET["pc-style"]);

function world() {
  const s = { values: { "keyboard.preset": "pc-style", "keyboard.translateShortcuts": false, "keyboard.captureSystemKeys": false,
    "input.scrollDirection": "traditional" }, posts: [], refuse: null };
  for (const k of KEYS) s.values["keyboard." + k] = "default";
  const map = () => {
    const m = { ...PRESET[s.values["keyboard.preset"]] };
    for (const k of KEYS) if (s.values["keyboard." + k] !== "default") m[k] = s.values["keyboard." + k];
    return m;
  };
  s.fetch = async (url, init = {}) => {
    const p = url.replace(/^https?:\/\/[^/]+/, "");
    const body = init.body ? JSON.parse(init.body) : null;
    if (p === "/api/settings/wsmacconfig" && init.method === "POST") {
      s.posts.push(body);
      if (s.refuse) return reply({ ok: false, error: s.refuse }, 400);
      // L-603: wsmacd turns Capture on with a switch to mac-style.
      const turnOn = body.key === "keyboard.preset" && body.value === "mac-style" && s.values["keyboard.preset"] !== "mac-style" &&
        !s.values["keyboard.captureSystemKeys"];
      s.values[body.key] = body.value;
      if (turnOn) s.values["keyboard.captureSystemKeys"] = true;
      return reply(turnOn ? { ok: true, applies: "now", capture_turned_on: true } : { ok: true, applies: "now" });
    }
    if (p === "/api/settings/wsmacconfig") {
      const applies = {};
      for (const k of Object.keys(s.values)) applies[k] = "now";
      return reply({ path: "x", values: { ...s.values, "proxy.mode": "auto" }, interop_allow: [], warnings: s.warnings || [], applies, keyboard_map: map() });
    }
    if (p === "/api/apps") return reply([]);
    if (p === "/api/vm/status") return reply({ state: "ready" });
    return reply({});
  };
  return s;
}

(async () => {
  const s = world();
  const w = load(file, { fetch: s.fetch });
  await settle();
  const $ = (id) => w.document.getElementById(id);
  w.ctx.location.hash = "#settings/keyboard"; fire(w.ctx, "hashchange"); await settle();
  check($("page-keyboard").hidden === false && $("nav-keyboard").getAttribute("aria-current") === "page", "Keyboard page opens");

  // Values from the file.
  check($("kb-preset").value === "pc-style", "preset shown: " + $("kb-preset").value);
  check(KEYS.every((k) => $("kb-" + k).value === "default"), "every key follows the preset");
  check($("kb-leftCtrl-now").textContent === "Sends Command" && $("kb-leftSuper-now").textContent === "Sends Control", "what each key sends: " + $("kb-leftCtrl-now").textContent);
  check($("cfg-kb-translate").getAttribute("aria-checked") === "false" && $("cfg-kb-capture").getAttribute("aria-checked") === "false", "both switches off by default");

  // Preset picker: saved at once, the keys' "Sends" text follows.
  $("restart-banner").hidden = true;   // as index.html has it
  $("kb-preset").value = "mac-style"; await $("kb-preset").onchange(); await settle();
  check(s.posts.some((b) => b.key === "keyboard.preset" && b.value === "mac-style"), "preset saved");
  check($("kb-leftCtrl-now").textContent === "Sends Control" && $("kb-leftSuper-now").textContent === "Sends Command", "mac-style shown: " + $("kb-leftCtrl-now").textContent);
  check($("restart-banner").hidden === true, "no restart banner: it applies at once");
  // L-603: the switch to mac-style turned Capture on; the page says so and shows the switch on.
  check($("toast").textContent === "Send desktop shortcuts to macOS was turned on for the Mac layout." && $("toast").dataset.tone !== "bad",
    "capture note: " + $("toast").textContent);
  check($("cfg-kb-capture").getAttribute("aria-checked") === "true", "capture shown on after mac-style");

  // An override.
  $("kb-capsLock").value = "escape"; await $("kb-capsLock").onchange(); await settle();
  check(s.posts.some((b) => b.key === "keyboard.capsLock" && b.value === "escape"), "override saved");
  check($("kb-capsLock-now").textContent === "Sends Escape", "override shown: " + $("kb-capsLock-now").textContent);

  // A refused change (no Command key left): the error shows and the control goes back to the file's value.
  s.refuse = "keyboard.rightSuper: this mapping leaves no Command key";
  $("kb-rightSuper").value = "none"; await $("kb-rightSuper").onchange(); await settle();
  check($("toast").textContent === s.refuse && $("toast").dataset.tone === "bad", "refusal shown: " + $("toast").textContent);
  check($("kb-rightSuper").value === "default", "control back to the file's value: " + $("kb-rightSuper").value);
  s.refuse = null;

  // The two switches.
  await $("cfg-kb-translate").click(); await settle();
  check(s.posts.some((b) => b.key === "keyboard.translateShortcuts" && b.value === true) && $("cfg-kb-translate").getAttribute("aria-checked") === "true", "translate on");
  // Capture was turned on by mac-style; the user can still turn it off.
  await $("cfg-kb-capture").click(); await settle();
  check(s.posts.some((b) => b.key === "keyboard.captureSystemKeys" && b.value === false) && $("cfg-kb-capture").getAttribute("aria-checked") === "false", "capture off");

  // The "press a key" test field: what macOS receives, now with mac-style, Caps Lock as Escape, translation on.
  const key = (type, code, extra = {}) => fire($("kb-test"), type, { code, key: extra.key || code, ...extra });
  key("keydown", "ControlLeft"); key("keydown", "KeyB");
  check($("kb-test-result").textContent === "macOS gets: Control + B", "Ctrl+B: " + $("kb-test-result").textContent);
  key("keyup", "KeyB"); key("keydown", "KeyC");
  check($("kb-test-result").textContent === "macOS gets: Command + C", "Ctrl+C translated: " + $("kb-test-result").textContent);
  key("keyup", "KeyC"); key("keyup", "ControlLeft");
  key("keydown", "MetaLeft"); key("keydown", "KeyV");
  check($("kb-test-result").textContent === "macOS gets: Command + V", "Win+V: " + $("kb-test-result").textContent);
  key("keyup", "KeyV"); key("keyup", "MetaLeft");
  key("keydown", "CapsLock");
  check($("kb-test-result").textContent === "macOS gets: Escape", "Caps Lock: " + $("kb-test-result").textContent);
  key("keyup", "CapsLock");
  key("keydown", "AltLeft"); key("keydown", "ShiftLeft"); key("keydown", "Digit2");
  check($("kb-test-result").textContent === "macOS gets: Option + Shift + 2", "Alt+Shift+2: " + $("kb-test-result").textContent);
  key("keyup", "Digit2"); key("keyup", "ShiftLeft"); key("keyup", "AltLeft");
  // AltGr (a fake Left Ctrl plus Right Alt) is never a shortcut.
  key("keydown", "ControlLeft"); key("keydown", "AltRight"); key("keydown", "KeyQ");
  check($("kb-test-result").textContent === "macOS gets: Control + Option + Q", "AltGr+Q: " + $("kb-test-result").textContent);
  for (const c of ["KeyQ", "AltRight", "ControlLeft"]) key("keyup", c);
  // The field keeps keys from the page (no Ctrl+F search, no Escape leaving Settings) but never Tab,
  // so it can be left with the keyboard.
  const press = (code, k, extra = {}) => {
    const e = { type: "keydown", code, key: k, target: $("kb-test"), currentTarget: $("kb-test"), prevented: false, stopped: false,
      preventDefault() { e.prevented = true; }, stopPropagation() { e.stopped = true; }, ...extra };
    $("kb-test").listeners.keydown.forEach((fn) => fn(e));
    return e;
  };
  const esc = press("Escape", "Escape");
  check(esc.prevented && esc.stopped && $("kb-test-result").textContent === "macOS gets: Escape", "Escape stays in the field: " + $("kb-test-result").textContent);
  key("keyup", "Escape");
  const find = press("KeyF", "f", { ctrlKey: true });
  check(find.prevented && find.stopped, "Ctrl+F stays in the field");
  key("keyup", "KeyF");
  const tab = press("Tab", "Tab");
  check(!tab.prevented && !tab.stopped, "Tab leaves the field");
  fire($("kb-test"), "blur");
  check($("kb-test-result").textContent === "Press a key or a shortcut in the box.", "blur clears: " + $("kb-test-result").textContent);

  // WSMac B-6 scroll direction ([input] scrollDirection): traditional by default, saved and applied at once.
  check($("scroll-direction").value === "traditional", "scroll direction shown: " + $("scroll-direction").value);
  $("scroll-direction").value = "natural"; await $("scroll-direction").onchange(); await settle();
  check(s.posts.some((b) => b.key === "input.scrollDirection" && b.value === "natural"), "scroll direction saved");
  check($("scroll-direction").value === "natural", "natural shown");
  s.refuse = "input.scrollDirection: 'x' is not traditional or natural";
  $("scroll-direction").value = "traditional"; await $("scroll-direction").onchange(); await settle();
  check($("toast").textContent === s.refuse && $("scroll-direction").value === "natural", "refused: back to the file's value");
  s.refuse = null;
  s.warnings = ["input.scrollDirection: 'up' is not traditional or natural; default kept"];
  await w.ctx.refreshWsmacConfig(); await settle();
  check(/scrollDirection/.test($("cfg-warnings-keyboard").textContent), "[input] warning on the page: " + $("cfg-warnings-keyboard").textContent);

  // A file warning for [keyboard] shows on this page.
  s.warnings = ["keyboard: this mapping leaves no Command key; the preset is used"];
  await w.ctx.refreshWsmacConfig(); await settle();
  check(/no Command key/.test($("cfg-warnings-keyboard").textContent), "warning on the page: " + $("cfg-warnings-keyboard").textContent);

  // P6 UI-9: on the Instances page every enabled Make default button is in the Tab order (DOM order, named); a disabled one is skipped.
  {
    const list = [{ name: "a", state: "stopped", ready: true }, { name: "b", state: "stopped", ready: true }, { name: "c", state: "stopped", ready: true }];
    const f = async (url, init) => { const p = url.replace(/^https?:\/\/[^/]+/, ""); return p === "/api/instances" ? reply({ default: "a", instances: list }) : p === "/api/vm/status" ? reply({ state: "stopped" }) : s.fetch(url, init); };
    const w2 = load(file, { fetch: f, hash: "#settings/instances" });
    await settle(); await w2.ctx.refreshInstances(); await settle();
    const tabbable = (root) => root._all().filter((e) => (e.tagName === "BUTTON" && !e.disabled) || (e.getAttribute("tabindex") !== null && Number(e.getAttribute("tabindex")) >= 0));
    const ids = tabbable(w2.document.getElementById("instances-list")).map((e) => e.id);
    check(JSON.stringify(ids) === JSON.stringify(["make-default-b", "make-default-c"]), "instances_rows_reachable_by_tab: " + ids.join(","));
    check(tabbable(w2.document.getElementById("instances-list")).every((e) => /^Make \w+ the default instance$/.test(e.getAttribute("aria-label"))), "each Make default button is named");
  }

  // Markup: labelled controls, the status region for Narrator, the switches as switches.
  const html = fs.readFileSync(path.join(path.dirname(file), "index.html"), "utf8");
  check(/<select id="kb-preset"[^>]*aria-labelledby="t-kb-preset"/.test(html), "preset picker labelled");
  for (const k of KEYS) check(new RegExp(`<label[^>]*for="kb-${k}"`).test(html) && new RegExp(`<select id="kb-${k}"[^>]*aria-describedby="kb-${k}-now"`).test(html), "override labelled: " + k);
  check(/<input id="kb-test"[^>]*aria-describedby="d-kb-test kb-test-result"/.test(html), "test field described by its result");
  check(/id="kb-test-result"[^>]*role="status"[^>]*aria-live="polite"/.test(html), "result read by Narrator");
  check(/id="cfg-kb-translate"[^>]*role="switch"/.test(html) && /id="cfg-kb-capture"[^>]*role="switch"/.test(html), "switches");
  check(/may keep some keys/.test(html), "the page says the desktop may keep some keys");
  check(/<select id="scroll-direction"[^>]*aria-labelledby="t-scroll-direction"[^>]*aria-describedby="d-scroll-direction"/.test(html),
    "scroll picker labelled and described");
  check(/<option value="traditional">Traditional<\/option>/.test(html) && /<option value="natural">Natural \(macOS\)<\/option>/.test(html), "scroll options");
  done("settings_keyboard_test");
})();
