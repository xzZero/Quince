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
async function wizard({ begin, storage = { ok: true }, plan = {} }) {
  const calls = { begin: 0, storage: 0 };
  const fetch = async (url, init = {}) => {
    const path = url.replace(/^https?:\/\/[^/]+/, "");
    if (path === "/api/setup/progress") return reply({ state: "idle" });
    if (path === "/api/setup/plan") return reply({ free_bytes: 500e9, disk_needed_bytes: 40e9, storage_path: calls.storage ? "H:\\New\\Quince-Runtime" : "", ...plan });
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

const GENERIC = "Quince couldn't start setup. Try again, or save a diagnostic report in Settings.";

(async () => {
  {   // final review I4: plan strings (a USB label in the mount point) are shown as text, never parsed as markup
    const bad = "<img src=x onerror=alert(1)>";
    const w = await wizard({ begin: () => reply({ ok: true }), plan: { macos_name: bad, drive: "/media/u/" + bad } });
    check(!w.pane.innerHTML.includes("<img src=x"), "no plan string in the markup");
    check(w.document.getElementById("fact-runtime").textContent === bad, "runtime name as text");
    check(w.document.getElementById("fact-space").textContent.includes(" on /media/u/" + bad + " during setup"), "drive as text: " + w.document.getElementById("fact-space").textContent);
  }
  {   // no drive in the plan: no made-up drive letter
    const w = await wizard({ begin: () => reply({ ok: true }) });
    check(!w.document.getElementById("fact-space").textContent.includes("F:"), "no F: fallback: " + w.document.getElementById("fact-space").textContent);
  }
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
  {   // P6 U4: a failed setup shows its error with Try again, Save diagnostic report and Cancel.
    const posts = [];
    let progress = { state: "idle" }, begin = () => reply({ ok: true }), show = () => reply({ ok: true });
    const fetch = async (url, init = {}) => {
      const path = url.replace(/^https?:\/\/[^/]+/, "");
      if (init.method === "POST") posts.push({ path, body: init.body ? JSON.parse(init.body) : null });
      if (path === "/api/setup/progress") return reply(progress);
      if (path === "/api/setup/begin") return begin();
      if (path === "/api/diagnostics/export") return reply({ ok: true, job: 9 }, 202);
      if (path === "/api/jobs?id=9") return reply({ id: 9, state: "done", result: { ok: true, path: "D:/Reports/WSMac-diagnostics-2.txt" } });
      if (path === "/api/diagnostics/show") return show();
      return reply({});
    };
    const w = load(file, { fetch, expose: ["S", "go"], before: (doc) => {
      for (const s of ["welcome", "runtime", "review", "install"]) { const li = doc.createElement("li"); li.dataset.step = s; doc.getElementById("steps").appendChild(li); }
    } });
    await settle();
    progress = { state: "failed", error: "macOS couldn't be downloaded." };
    await w.exposed.go("install"); await settle();
    const pane = w.document.getElementById("pane"), err = w.document.getElementById("err");
    const labels = () => pane.querySelectorAll("button").map((b) => b.textContent).join("|");
    const button = (label) => pane.querySelectorAll("button").find((b) => b.textContent === label);
    check(err.textContent.startsWith("macOS couldn't be downloaded."), "failed view shows the error: " + err.textContent);
    check(labels() === "Try again|Save diagnostic report|Cancel", "failed view buttons: " + labels());

    await button("Save diagnostic report").click(); await settle();
    check(err.textContent.includes("Saved to D:/Reports/WSMac-diagnostics-2.txt"), "saved path shown: " + err.textContent);
    const showBtn = err.querySelectorAll("button").find((b) => b.textContent === "Show in folder");
    check(!!showBtn, "Show in folder offered after saving");
    if (showBtn) { await showBtn.click(); await settle(); }
    check(posts.some((p) => p.path === "/api/diagnostics/show"), "Show in folder asks wsmacd");
    show = () => reply({ ok: false, error: "Save a diagnostic report first." }, 404);
    if (showBtn) { await showBtn.click(); await settle(); }
    check(err.textContent.includes("Save a diagnostic report first."), "show error shown: " + err.textContent);

    // try_again_refused_keeps_failed_view (P6 notes: a refused begin used to be ignored)
    begin = () => reply({ ok: false, error: "Setup is already running." }, 409);
    await button("Try again").click(); await settle();
    check(err.textContent.startsWith("Setup is already running."), "refused retry shows the server's error: " + err.textContent);
    check(labels() === "Try again|Save diagnostic report|Cancel", "refused retry keeps the failed view's buttons: " + labels());
    begin = () => { throw new TypeError("Failed to fetch"); };
    await button("Try again").click(); await settle();
    check(err.textContent.startsWith(GENERIC), "rejected retry: generic error, got " + err.textContent);

    begin = () => reply({ ok: true });
    progress = { state: "installing", percent: 40 };
    await button("Try again").click(); await settle();
    check(posts.filter((p) => p.path === "/api/setup/begin").at(-1).body.retry === true, "Try again sends retry");
    check(labels() === "Cancel" && err.textContent === "", "accepted retry: progress again with Cancel, got " + labels());

    progress = { state: "failed", error: "Stopped." };
    await button("Cancel").click(); await settle();   // stops setup; the next poll shows the failed view
    await button("Cancel").click(); await settle();   // the failed view's Cancel leaves the wizard
    check(w.ctx.location.href === "/", "Cancel goes back to WSMac: " + w.ctx.location.href);
  }
  check(unhandled.length === 0, "no unhandled rejection: " + unhandled.join("|"));
  done("setup_install_test");
})().catch((e) => { console.error("setup_install_test: " + (e && e.stack || e)); process.exit(1); });
