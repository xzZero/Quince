"use strict";
// First-time setup. The user picks a runtime, presses Install (which is also the acceptance of
// Apple's license, stated right above the button) and watches progress.
// Every technical step (download, disks, installer, macOS first boot) happens out of sight.
const API = location.origin;
const pane = document.getElementById("pane");
const steps = ["welcome", "runtime", "review", "install"];
const S = { step: "welcome", runtime: "full", accepted: false, env: null, timer: null, shown: 0 };
const reduceMotion = matchMedia("(prefers-reduced-motion: reduce)").matches;

// The Manager's theme (UI-2, UI-B): light or dark, the style and the accent, as app.js applyTheme sets them.
(async () => {
  let t; try { t = await (await fetch(API + "/api/settings/theme")).json(); } catch { return; }
  const root = document.documentElement;
  const dark = t.theme === "dark" || (t.theme !== "light" && matchMedia("(prefers-color-scheme: dark)").matches);
  root.dataset.theme = dark ? "dark" : "light";
  const styled = ["pear", "graphite", "evergreen", "high-contrast"].includes(t.style);
  if (styled) root.dataset.style = t.style;
  const accent = t.accent !== "system" ? t.accent : styled ? "" : t.accent_system;   // a style keeps its own accent, as in app.js
  if (!/^#[0-9a-f]{6}$/i.test(accent || "")) return;
  const lum = [1, 3, 5].map((i) => parseInt(accent.slice(i, i + 2), 16) / 255).map((v) => (v <= 0.03928 ? v / 12.92 : ((v + 0.055) / 1.055) ** 2.4))
    .reduce((sum, v, i) => sum + v * [0.2126, 0.7152, 0.0722][i], 0);
  root.style.setProperty("--accent", accent);
  root.style.setProperty("--on-accent", 1.05 / (lum + 0.05) >= 4.5 ? "#ffffff" : "#000000");   // as app.js onAccent
})();

// POST bodies are JSON objects (opts.json, {} when omitted); the WebView host adds the API token.
async function api(path, opts = {}) {
  const init = { method: opts.method || "GET" };
  if (init.method === "POST") { init.headers = { "Content-Type": "application/json" }; init.body = JSON.stringify(opts.json || {}); }
  const r = await fetch(API + path, init);
  try { return await r.json(); } catch { return {}; }
}

// Long operations answer 202 {"job":id} at once; this polls /api/jobs until the job ends and
// returns its result, or {ok:false,error} when it failed. A reply that is not a job is returned as is.
async function apiJob(path, json) {
  const r = await api(path, { method: "POST", json });
  if (!r || !r.job) return r;
  for (;;) {
    await new Promise((done) => setTimeout(done, 300));
    const s = await api("/api/jobs?id=" + r.job);
    if (s.state === "done") return s.result || {};
    if (s.state === "failed" || s.ok === false) return { ok: false, error: s.error || "The operation failed." };
  }
}
const gb = (b) => (b / 1e9).toFixed(1).replace(/\.0$/, "") + " GB";
const CHECK = `<svg viewBox="0 0 12 12"><path d="M2.5 6.5l2.2 2.2 4.8-5"/></svg>`;

// Fills the line down the step list up to the current step.
function syncRail(step) {
  const list = document.getElementById("steps");
  const finished = step === "done" || step === "access";   // access: the one step after setup
  const cur = finished ? steps.length : steps.indexOf(step);
  list.querySelectorAll("li").forEach((li) => {
    const i = steps.indexOf(li.dataset.step);
    li.classList.toggle("done", i < cur || finished);
    if (i === cur) li.setAttribute("aria-current", "step"); else li.removeAttribute("aria-current");
  });
  const items = list.querySelectorAll("li");
  const target = items[Math.min(Math.max(cur, 0), items.length - 1)];
  const fill = finished ? list.offsetHeight - 44 : target.offsetTop + target.offsetHeight / 2 - 22;
  list.style.setProperty("--fill", `${Math.max(0, fill)}px`);
}

// Steps slide out to the left and the next slides in from the right.
async function go(step) {
  if (pane.children.length && !reduceMotion) {
    pane.classList.remove("in"); pane.classList.add("out");
    await new Promise((r) => setTimeout(r, 200));
  }
  pane.classList.remove("out");
  S.step = step;
  syncRail(step);
  await VIEWS[step]();
  pane.classList.remove("in"); void pane.offsetWidth; pane.classList.add("in");
  const h = pane.querySelector("h2"); if (h) { h.tabIndex = -1; h.focus({ preventScroll: true }); }
}

function foot(...buttons) {
  const f = document.createElement("div"); f.className = "foot";
  for (const [label, fn, primary, disabled] of buttons) {
    const b = document.createElement("button"); b.className = "btn" + (primary ? " primary" : " quiet");
    b.textContent = label; b.onclick = fn; b.disabled = !!disabled; f.appendChild(b);
  }
  pane.appendChild(f); return f;
}

const ICON = {
  window: `<svg viewBox="0 0 20 20"><rect x="2.5" y="4" width="15" height="12" rx="2.5"/><path d="M2.5 7.5h15M5 5.8h.01M7 5.8h.01"/></svg>`,
  start: `<svg viewBox="0 0 20 20"><rect x="3" y="3" width="6" height="6" rx="1.5"/><rect x="11" y="3" width="6" height="6" rx="1.5"/><rect x="3" y="11" width="6" height="6" rx="1.5"/><rect x="11" y="11" width="6" height="6" rx="1.5"/></svg>`,
  moon: `<svg viewBox="0 0 20 20"><path d="M16 12.5A6.5 6.5 0 0 1 7.5 4a6.5 6.5 0 1 0 8.5 8.5z"/></svg>`,
};

const VIEWS = {
  welcome() {
    pane.innerHTML = `
      <div class="hero" aria-hidden="true">
        <span class="glow"></span>
        <span class="orbit"><i></i></span>
        <span class="orbit two"><i></i></span>
        <img src="/ui/quince.png" alt="" />
      </div>
      <h2>Mac apps, at home on Linux</h2>
      <p class="lede">Quince quietly adds a macOS runtime to this computer. Install a Mac app once and it opens like any Linux app.</p>
      <div class="features">
        <div class="feature"><div class="fi">${ICON.window}</div><b>Its own window</b><span>Each app on your desktop, never a Mac screen.</span></div>
        <div class="feature"><div class="fi">${ICON.start}</div><b>App grid and dash</b><span>App grid entries, and pin to the dash.</span></div>
        <div class="feature"><div class="fi">${ICON.moon}</div><b>Rests when idle</b><span>Sleeps when you're done, wakes in seconds.</span></div>
      </div>`;
    foot(["Get started", () => go("runtime"), true]);
  },

  runtime() {
    pane.innerHTML = `
      <h2>Choose a runtime</h2>
      <p class="lede">You can change this later in Settings.</p>
      <div class="choices" role="radiogroup" aria-label="Runtime">
        <button class="choice" role="radio" data-v="full"><span class="dot"></span><span><b>Full compatibility <em class="tag">Recommended</em></b><span>Every macOS framework and service. Runs the widest range of apps. Uses about 5 GB of memory while Mac apps are open.</span></span></button>
        <button class="choice" role="radio" data-v="light" disabled><span class="dot"></span><span><b>Lightweight <em class="tag">Later</em></b><span>Starts faster and uses less memory, for apps that need less of macOS.</span></span></button>
      </div>`;
    const sync = () => pane.querySelectorAll(".choice").forEach((c) => c.setAttribute("aria-checked", String(c.dataset.v === S.runtime)));
    pane.querySelectorAll(".choice").forEach((c) => (c.onclick = () => { S.runtime = c.dataset.v; sync(); }));
    sync();
    foot(["Continue", () => go("review"), true], ["Back", () => go("welcome")]);
  },

  async review() {
    S.env = S.env || await api("/api/setup/plan");
    const e = S.env || {};
    const reuse = e.reuse_installer;
    const lowSpace = typeof e.free_bytes === "number" && e.free_bytes < (e.disk_needed_bytes || 40e9);
    const kvmUnavailable = e.kvm_ready === false;
    const pathTooLong = e.socket_path_ok === false;
    const DRIVE_KIND = { nvme: "NVMe SSD (fast)", ssd: "SSD (fast)", hdd: "Hard disk (slow)", usb: "USB drive (slow)" };
    pane.innerHTML = `
      <h2>Ready when you are</h2>
      <p class="lede">${reuse
        ? "Everything needed is already on this computer, so nothing will be downloaded."
        : "The runtime is downloaded directly from Apple."}</p>
      <dl class="facts">
        <div class="fact"><dt>Runtime</dt><dd id="fact-runtime"></dd></div>
        <div class="fact"><dt>Download</dt><dd>${reuse ? "Nothing" : gb(e.download_bytes || 0)}</dd></div>
        <div class="fact"><dt>Space needed</dt><dd id="fact-space"></dd></div>
        <div class="fact"><dt>Free space</dt><dd>${e.free_bytes ? gb(e.free_bytes) : "—"}</dd></div>
        ${DRIVE_KIND[e.drive_kind] ? `<div class="fact"><dt>Drive</dt><dd>${DRIVE_KIND[e.drive_kind]}</dd></div>` : ""}
      </dl>
      <div id="drive-speed"></div>
      <p class="fine" id="storage-path"></p>
      <button class="btn quiet" id="choose-storage" type="button">Choose storage location…</button>
      <p class="lede">Takes about ${Number(e.minutes) || 45} minutes. Keep using your computer meanwhile; keep it plugged in and awake.</p>
      <p class="fine">By selecting Install you agree to Apple's
        <a href="https://www.apple.com/legal/sla/" target="_blank" rel="noopener">macOS Software License Agreement</a>.
        Quince downloads macOS directly from Apple and never redistributes it.</p>`;
    // Final review I4: the plan's strings (a mount point can hold a USB label) go in as text, never markup.
    document.getElementById("fact-runtime").textContent = e.macos_name || "macOS Tahoe";
    document.getElementById("fact-space").textContent =
      `About ${gb(e.disk_needed_bytes || 40e9)}${e.drive ? ` on ${e.drive}` : ""} during setup, about 20 GB afterwards`;
    document.getElementById("storage-path").textContent = `Runtime storage: ${e.storage_path || e.drive || "Default location"}`;
    if (e.drive_kind === "hdd" || e.drive_kind === "usb") {
      // macOS installs and runs from many small reads and writes: on a hard disk or USB drive
      // setup takes about twice as long and apps open far slower afterwards.
      const box = document.createElement("div"); box.className = "warn";
      const what = e.drive_kind === "usb" ? "a USB drive" : "a hard disk";
      box.textContent = `${e.drive || "This drive"} is ${what}. Setup takes about twice as long on it, and Mac apps open noticeably slower afterwards.` +
        (e.fast_drive ? ` ${e.fast_drive} is ${e.fast_drive_kind === "nvme" ? "an NVMe SSD" : "an SSD"} with ${gb(e.fast_drive_free)} free: choose a folder there with "Choose storage location…" for the fastest setup.`
                      : " An SSD with enough free space makes setup and macOS much faster.");
      document.getElementById("drive-speed").appendChild(box);
    }
    document.getElementById("choose-storage").onclick = async (event) => {
      const button = event.currentTarget;   // null once the handler awaits
      button.disabled = true;
      let result;
      try { result = await apiJob("/api/setup/storage"); } catch { result = { ok: false, error: "Quince couldn't open the folder picker. Try again." }; }
      if (result && result.ok) { S.env = null; await go("review"); }
      else {
        button.disabled = false;
        if (result && result.error) {
          let error = document.getElementById("storage-error");
          if (!error) { error = document.createElement("p"); error.id = "storage-error"; error.className = "err"; pane.appendChild(error); }
          error.textContent = result.error;
        }
      }
    };
    if (e.emulated) {
      const note = document.createElement("div"); note.className = "warn";
      note.textContent = "This computer has an ARM processor. Linux can't run Intel macOS directly on it, so Quince emulates the processor: setup takes several hours and apps run several times slower than on an Intel or AMD computer.";
      pane.appendChild(note);
    }
    if (kvmUnavailable) {
      const warning = document.createElement("div"); warning.className = "err";
      warning.textContent = e.kvm_problem || "KVM is not available. Check that virtualization is on in BIOS/UEFI and that your user can open /dev/kvm.";
      pane.appendChild(warning);
    }
    if (lowSpace) {
      const warning = document.createElement("div"); warning.className = "err";
      warning.textContent = `There isn't enough free space on ${e.drive || "this drive"}: setup needs about ${gb(e.disk_needed_bytes || 40e9)} and ${gb(e.free_bytes || 0)} is free. Free some space or choose another storage location.`;
      pane.appendChild(warning);
    }
    if (pathTooLong) {
      const warning = document.createElement("div"); warning.className = "err";
      warning.textContent = e.socket_problem || "The Quince data folder path is too long for the runtime's control socket. Choose a shorter folder with \"Choose storage location…\".";
      pane.appendChild(warning);
    }
    foot(["Install", (event) => { S.accepted = true; startInstall(event.currentTarget); }, true, lowSpace || kvmUnavailable || pathTooLong],
         ...(kvmUnavailable ? [["Check again", async () => { S.env = null; await go("review"); }]] : []),
         ["Back", () => go("runtime")]);
  },

  install() {
    pane.innerHTML = `
      <h2>Installing the macOS runtime</h2>
      <p class="lede">You can close this window. Installation carries on in the background.</p>
      <div class="install">
        <div class="big-ring">
          <svg viewBox="0 0 184 184"><circle class="track" cx="92" cy="92" r="85"/><circle class="fill" id="ring" cx="92" cy="92" r="85"/></svg>
          <div class="num"><div><b id="pct">0%</b><small id="eta">Starting</small></div></div>
        </div>
        <ol class="phases" id="phases">
          ${PHASES.map((p) => `<li data-at="${p.at}"><span class="pi">${CHECK}</span>${p.name}</li>`).join("")}
        </ol>
      </div>
      <div class="detail" id="detail"></div>
      <div id="err"></div>`;
    S.shown = 0;
    addCancel();
    poll();
  },

  // C0 (L-314): file access for the wsmac command line, asked once after setup. WSMac only opens
  // the pane in macOS; the user turns the switch on there, or skips this.
  async access() {
    pane.innerHTML = `
      <h2>Allow file access for Quince's command line</h2>
      <p class="lede">The wsmac command runs Mac tools on files in your shared folders. macOS lets it read them only after you give remote logins Full Disk Access, in System Settings &gt; Privacy &amp; Security &gt; Full Disk Access.</p>
      <p class="lede">This lets any SSH login to the Mac read all of its files. Only this computer can log in, with Quince's key. You can change it later in Settings.</p>
      <p class="lede" id="access-state" role="status" aria-live="polite"></p>`;
    foot(["Skip", () => go("done")], ["Check", () => checkAccess(true)], ["Open Mac settings", openAccess, true]);
    await checkAccess(false);
  },

  done() {
    const colors = ["var(--accent)", "var(--ok)", "var(--warn)", "var(--link)", "var(--ink-3)"];
    const bits = Array.from({ length: 14 }, (_, i) =>
      `<i style="--a:${(i * 360) / 14}deg;--c:${colors[i % colors.length]};animation-delay:${300 + (i % 3) * 40}ms"></i>`).join("");
    pane.innerHTML = `
      <div class="done-mark" aria-hidden="true">
        <span class="disc"></span>
        <svg viewBox="0 0 120 120"><path d="M36 62l16 16 34-36"/></svg>
        <span class="burst">${bits}</span>
      </div>
      <h2>You're all set</h2>
      <p class="lede">The macOS runtime is ready. Open any .dmg, .pkg or .zip, or drop it on Quince, and it installs with an icon in the app grid.</p>`;
    foot(["Open Quince", () => (location.href = "/"), true]);
  },
};

async function openAccess(ev) {
  const b = ev && ev.currentTarget; if (b) b.disabled = true;
  let r; try { r = await api("/api/settings/file-access/open", { method: "POST" }); } catch { r = null; }
  if (b) b.disabled = false;
  document.getElementById("access-state").textContent = r && r.ok
    ? r.steps + " Then select Check."
    : (r && r.error) || "Couldn't open System Settings in macOS. Try again.";
}

// On already (a repair keeps the macOS setting): straight on to the end. report: say why not.
async function checkAccess(report) {
  let r; try { r = await api("/api/settings/file-access"); } catch { r = null; }
  const state = (r && r.state) || "unknown";
  if (state === "on") { go("done"); return; }
  if (report) document.getElementById("access-state").textContent = state === "off"
    ? "File access is still off."
    : "Quince can't check this right now. Wait for macOS to finish starting, then select Check.";
}

// The checklist the ring walks through; "at" is the overall percent where each phase starts.
const PHASES = [
  { name: "Preparing this computer", at: 0 },
  { name: "Getting macOS", at: 8 },
  { name: "Installing macOS", at: 30 },
  { name: "First start", at: 75 },
  { name: "Finishing touches", at: 92 },
];

const START_FAILED = "Quince couldn't start setup. Try again, or save a diagnostic report in Settings.";

// Goes to the install view only when setup really started (TD-51): a refusal, a reply that is
// not JSON or a failed request shows an error, and Install can be pressed again.
async function startInstall(button) {
  button.disabled = true;
  let r;
  try { r = await api("/api/setup/begin", { method: "POST", json: { runtime: S.runtime, license_accepted: S.accepted } }); } catch { r = null; }
  if (r && r.ok === true) { go("install"); return; }
  button.disabled = false;
  pane.querySelector(".install-error")?.remove();
  const box = document.createElement("div"); box.className = "err install-error"; box.setAttribute("role", "alert");
  box.textContent = (r && typeof r.error === "string" && r.error) || START_FAILED;
  pane.appendChild(box);
}

// Counts the number up smoothly instead of jumping.
function animatePercent(to) {
  const el = document.getElementById("pct"); if (!el) return;
  const from = S.shown;
  const t0 = performance.now(), dur = reduceMotion ? 0 : 900;
  const step = (t) => {
    if (document.getElementById("ring")?.classList.contains("indeterminate")) return;
    const k = dur ? Math.min(1, (t - t0) / dur) : 1;
    const v = Math.round(from + (to - from) * (1 - Math.pow(1 - k, 3)));
    el.textContent = v + "%";
    if (k < 1) requestAnimationFrame(step);
  };
  requestAnimationFrame(step);
  S.shown = to;
}

// Cancel stops setup at its next step; the download and disk are kept. Polling shows the result.
function addCancel() {
  const f = foot(["Cancel", async () => {
    f.querySelector("button").disabled = true;
    await api("/api/setup/cancel", { method: "POST" });
    poll();
  }]);
  S.cancelFoot = f;
}

// A failed setup (P6 U4): its error, then Try again, Save diagnostic report and Cancel. Try again
// goes back to progress only when wsmacd accepted it; a refusal shows its error here instead.
function showFailed(text) {
  const err = document.getElementById("err");
  err.innerHTML = "";
  const box = document.createElement("div"); box.className = "err"; box.setAttribute("role", "alert"); box.textContent = text;
  const report = document.createElement("div"); report.className = "detail"; report.setAttribute("role", "status");
  err.append(box, report);
  const f = foot(
    ["Try again", async () => {
      f.querySelectorAll("button").forEach((b) => (b.disabled = true));
      let r;
      try { r = await api("/api/setup/begin", { method: "POST", json: { runtime: S.runtime, license_accepted: true, retry: true } }); } catch { r = null; }
      f.remove();
      if (r && r.ok === true) { err.innerHTML = ""; addCancel(); poll(); return; }
      showFailed((r && typeof r.error === "string" && r.error) || START_FAILED);
    }, true],
    ["Save diagnostic report", () => saveReport(report)],
    ["Cancel", () => (location.href = "/")]);
}

// Saves the diagnostic report, then offers to show it in Files. wsmacd shows the file it
// saved last; no path goes back to it.
async function saveReport(target) {
  let r; try { r = await apiJob("/api/diagnostics/export"); } catch { r = null; }
  if (!r || !r.ok) { target.textContent = (r && r.error) || "Couldn't save the report."; return; }
  target.textContent = "Saved to " + r.path + " ";
  const show = document.createElement("button"); show.type = "button"; show.className = "btn quiet"; show.textContent = "Show in folder";
  show.onclick = async () => {
    let s; try { s = await api("/api/diagnostics/show", { method: "POST" }); } catch { s = null; }
    if (!s || !s.ok) target.replaceChildren("Saved to " + r.path + ". " + ((s && s.error) || "Couldn't open Files."), " ", show);
  };
  target.append(show);
}

async function poll() {
  clearTimeout(S.timer);
  const s = await api("/api/setup/progress");
  const ring = document.getElementById("ring"); if (!ring) return;
  const pct = Math.max(1, Math.min(100, Math.round(s.percent || 0)));
  // Download progress belongs to individual files; copy progress is estimated from time.
  // Neither is a truthful percentage of the whole installation.
  const indeterminate = s.state === "downloading" || s.state === "copying";
  ring.classList.toggle("indeterminate", indeterminate);
  ring.style.strokeDashoffset = indeterminate ? "390" : String(534 * (1 - pct / 100));
  if (indeterminate) document.getElementById("pct").textContent = "…";
  else animatePercent(pct);
  document.getElementById("eta").textContent = s.title || "Working";
  document.getElementById("detail").textContent = s.detail || "";
  // Recovery and first-run choices are handled automatically by the runtime.
  const phasePct = s.state === "downloading" ? 8 : s.state === "installing" ? 58 : s.state === "first_boot" ? 93 : s.state === "finishing" ? 97 : pct;
  document.querySelectorAll("#phases li").forEach((li, i, all) => {
    const at = +li.dataset.at, next = i + 1 < all.length ? +all[i + 1].dataset.at : 101;
    li.classList.toggle("done", phasePct >= next || s.state === "ready");
    li.classList.toggle("now", phasePct >= at && phasePct < next && s.state !== "ready");
  });
  if (s.state === "failed" || s.state === "ready") { S.cancelFoot?.remove(); S.cancelFoot = null; }
  if (s.state === "failed") { showFailed(s.error || "Setup stopped."); return; }
  if (s.state === "ready") { setTimeout(() => go("access"), 700); return; }
  S.timer = setTimeout(poll, 2000);
}

(async () => {
  const s = await api("/api/setup/progress");
  if (s.state && s.state !== "idle" && s.state !== "failed" && s.state !== "ready") { S.accepted = true; go("install"); }
  else go(location.hash === "#done" ? "done" : "welcome");
})();
