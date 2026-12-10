"use strict";
// P6 U1 (TD-51, L-04): the setup wizard after "Choose storage location…". Install goes to the
// install view only when setup really started; every other outcome shows an error and leaves
// Install usable. Usage: node setup_install_test.js <src/wsm-manager/setup.js>
const { load, settle, reply, check, done } = require("./fake_dom");
const file = process.argv[2];

const unhandled = [];
process.on("unhandledRejection", (e) => unhandled.push(String(e && e.stack || e)));

// Loads the wizard at the review step. begin(n) answers the n-th POST /api/setup/begin (a
// promise, a reply, or a thrown error for a refused connection); storage is the storage job's result.
async function wizard({ begin, storage = { ok: true } }) {
  const calls = { begin: 0, storage: 0 };
  const fetch = async (url, init = {}) => {
    const path = url.replace(/^https?:\/\/[^/]+/, "");
    if (path === "/api/setup/progress") return reply({ state: "idle" });
    if (path === "/api/setup/plan") return reply({ free_bytes: 500e9, disk_needed_bytes: 40e9, storage_path: calls.storage ? "H:\\New\\WSMac-Runtime" : "" });
    if (path === "/api/setup/storage") { calls.storage++; return reply({ ok: true, job: 7 }, 202); }
    if (path === "/api/jobs?id=7") return reply({ id: 7, state: "done", result: storage });
    if (path === "/api/setup/begin") { calls.begin++; return begin(calls.begin, JSON.parse(init.body)); }
    return reply({});
  };
  const w = load(file, {
    fetch, expose: ["S", "go"],
    before: (doc) => {   // the step rail of setup.html
      const steps = doc.getElementById("steps");
      for (const s of ["welcome", "runtime", "review", "install"]) { const li = doc.createElement("li"); li.dataset.step = s; steps.appendChild(li); }
    },
  });
  await settle();
  await w.exposed.go("review");
  await settle();
  const pane = w.document.getElementById("pane");
  const button = (label) => pane.querySelectorAll("button").find((b) => b.textContent === label);
  const errors = () => pane.querySelectorAll(".err").map((e) => e.textContent);
  return { ...w, pane, button, errors, calls };
}

// Chooses a new storage folder the way the DOM delivers the click: currentTarget is null once
// the handler's synchronous part has returned.
async function chooseStorage(w) {
  const chooser = w.document.getElementById("choose-storage");
  const ev = { currentTarget: chooser, target: chooser, preventDefault() {} };
  const p = chooser.onclick(ev);
  ev.currentTarget = null;
  await p; await settle();
  return chooser;
}

const GENERIC = "WSMac couldn't start setup. Try again, or save a diagnostic report in Settings.";

(async () => {
  {   // storage_then_install_starts_setup
    const w = await wizard({ begin: () => reply({ ok: true }) });
    await chooseStorage(w);
    check(w.calls.storage === 1, "the storage job ran");
    check(w.exposed.S.step === "review", "back on review after choosing storage");
    await w.button("Install").click(); await settle();
    check(w.calls.begin === 1 && w.exposed.S.step === "install", "Install after a new storage folder starts setup");
  }
  {   // install_refused_shows_server_error (409 while the picker job still runs, L-106 lane)
    const w = await wizard({ begin: () => reply({ ok: false, error: "Busy, try again." }, 409) });
    await w.button("Install").click(); await settle();
    check(w.exposed.S.step === "review", "a refused begin stays on review");
    check(w.errors().join("|") === "Busy, try again.", "the server's error is shown: " + w.errors().join("|"));
    check(!w.button("Install").disabled, "Install can be pressed again");
    await w.button("Install").click(); await settle();
    check(w.errors().length === 1, "a second refusal replaces the error, it does not stack");
  }
  {   // install_without_error_text_shows_generic_error
    const w = await wizard({ begin: () => reply({ ok: false }, 400) });
    await w.button("Install").click(); await settle();
    check(w.exposed.S.step === "review" && w.errors().join("|") === GENERIC, "ok:false without error: generic error, got " + w.errors().join("|"));
  }
  {   // install_non_json_reply_shows_error
    const w = await wizard({ begin: () => reply("<html>502</html>", 502) });
    await w.button("Install").click(); await settle();
    check(w.exposed.S.step === "review" && w.errors().join("|") === GENERIC, "non-JSON reply: generic error, got " + w.errors().join("|"));
  }
  {   // install_rejected_fetch_shows_error (wsmacd gone, connection reset)
    const w = await wizard({ begin: () => { throw new TypeError("Failed to fetch"); } });
    await w.button("Install").click(); await settle();
    check(w.exposed.S.step === "review" && w.errors().join("|") === GENERIC, "rejected fetch: generic error, got " + w.errors().join("|"));
  }
  {   // install_pressed_twice_is_one_request
    let release;
    const w = await wizard({ begin: () => new Promise((r) => { release = () => r(reply({ ok: true })); }) });
    w.button("Install").click(); await settle();
    check(w.button("Install").disabled, "Install is disabled while the request runs");
    w.button("Install").click(); await settle();
    release(); await settle();
    check(w.calls.begin === 1 && w.exposed.S.step === "install", "one begin request for two presses");
  }
  {   // storage_error_is_shown (an occupied folder): the error appears and the button comes back
    const w = await wizard({ begin: () => reply({ ok: true }), storage: { ok: false, error: "Choose an empty folder for the new runtime." } });
    const chooser = await chooseStorage(w);
    check(w.document.getElementById("storage-error").textContent === "Choose an empty folder for the new runtime.", "storage error shown");
    check(!chooser.disabled, "Choose storage location… can be pressed again");
  }
  check(unhandled.length === 0, "no unhandled rejection: " + unhandled.join("|"));
  done("setup_install_test");
})().catch((e) => { console.error("setup_install_test: " + (e && e.stack || e)); process.exit(1); });
