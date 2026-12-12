"use strict";
// C0 (L-314): after setup, the wizard asks once for file access for the wsmac command line. It
// can be skipped; its button only opens the pane in macOS; Check moves on once the state is on;
// an install where it is on already goes straight to the end. Usage:
// node setup_access_test.js <src/wsm-manager/setup.js>
const { load, settle, reply, check, done } = require("./fake_dom");
const file = process.argv[2];

const unhandled = [];
process.on("unhandledRejection", (e) => unhandled.push(String(e && e.stack || e)));

async function wizard(state) {
  const calls = { open: 0, probe: 0 };
  const w = { state };
  const fetch = async (url, init = {}) => {
    const path = url.replace(/^https?:\/\/[^/]+/, "");
    if (path === "/api/setup/progress") return reply({ state: "idle" });
    if (path === "/api/settings/file-access") { calls.probe++; return reply({ state: w.state }); }
    if (path === "/api/settings/file-access/open") { calls.open++; return reply({ ok: true, steps: "In macOS, turn on the switch." }); }
    return reply({});
  };
  const loaded = load(file, {
    fetch, expose: ["S", "go"],
    before: (doc) => {
      const steps = doc.getElementById("steps");
      for (const s of ["welcome", "runtime", "review", "install"]) { const li = doc.createElement("li"); li.dataset.step = s; steps.appendChild(li); }
    },
  });
  await settle();
  await loaded.exposed.go("access");
  await settle();
  const pane = loaded.document.getElementById("pane");
  const button = (label) => pane.querySelectorAll("button").find((b) => b.textContent === label);
  const status = () => loaded.document.getElementById("access-state").textContent;
  return Object.assign(w, loaded, { pane, button, status, calls });
}

(async () => {
  {   // access_asked_after_setup: shown with the risk, three choices, nothing opened yet
    const w = await wizard("off");
    check(w.exposed.S.step === "access", "the access step shows");
    check(w.pane.innerHTML.includes("<h2>Allow file access for Quince's command line</h2>"), "title");
    check(w.pane.innerHTML.includes("read all of its files"), "the risk is stated");
    check(["Skip", "Check", "Open Mac settings"].every((l) => w.button(l)), "Skip, Check and Open Mac settings");
    check(w.calls.open === 0, "nothing opened before the user asks");
    // open_then_check
    await w.button("Open Mac settings").click(); await settle();
    check(w.calls.open === 1 && w.status() === "In macOS, turn on the switch. Then select Check.", "steps after open: " + w.status());
    await w.button("Check").click(); await settle();
    check(w.exposed.S.step === "access" && w.status() === "File access is still off.", "still off stays: " + w.status());
    w.state = "on";
    await w.button("Check").click(); await settle();
    check(w.exposed.S.step === "done", "on moves to the end");
  }
  {   // skip_goes_on
    const w = await wizard("off");
    await w.button("Skip").click(); await settle();
    check(w.exposed.S.step === "done" && w.calls.open === 0, "Skip ends setup without opening anything");
  }
  {   // already_on_skips_the_step (a repaired install keeps the macOS setting)
    const w = await wizard("on");
    check(w.exposed.S.step === "done", "on already: straight to the end");
  }
  {   // unknown_says_why
    const w = await wizard("unknown");
    await w.button("Check").click(); await settle();
    check(w.exposed.S.step === "access" && w.status().startsWith("Quince can't check this right now"), "unknown: " + w.status());
  }
  {   // the wizard honours the Manager's style: data-style for the four, none for Orchard or an unknown name
    for (const [style, want] of [["evergreen", "evergreen"], ["orchard", undefined], ["fluent", undefined]]) {
      const w = load(file, { fetch: async (url) => reply(url.endsWith("/api/settings/theme") ? { theme: "light", accent: "system", accent_system: "#3584e4", style } : {}),
        before: (doc) => { for (const st of ["welcome", "runtime", "review", "install"]) { const li = doc.createElement("li"); li.dataset.step = st; doc.getElementById("steps").appendChild(li); } } });
      await settle();
      const root = w.document.documentElement;
      check(root.dataset.style === want && root.dataset.theme === "light", `setup style ${style}: ${root.dataset.style}`);
      check((root.style._props["--accent"] === undefined) === (want !== undefined), `setup style ${style}: a style keeps its accent, Orchard takes GNOME's: ${root.style._props["--accent"]}`);
    }
  }
  const src = require("fs").readFileSync(file, "utf8");
  check(/s\.state === "ready"\) \{ setTimeout\(\(\) => go\("access"\)/.test(src), "a finished setup goes to the access step");
  check(unhandled.length === 0, "no unhandled rejection: " + unhandled.join("|"));
  done("setup_access_test");
})().catch((e) => { console.error("setup_access_test: " + (e && e.stack || e)); process.exit(1); });
