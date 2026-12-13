"use strict";
// Quince library. Talks to quinced through the page origin: quince://app in quince-manager (its scheme handler adds the token), or quinced's own http://127.0.0.1:<port> in a browser. Never shows virtualization vocabulary to the user.
const API = location.origin;
const $ = (id) => document.getElementById(id);
const reduceMotion = matchMedia("(prefers-reduced-motion: reduce)").matches;
const SYSTEM_APPS = [
  { id: "com.apple.finder", name: "Finder", path: "/System/Library/CoreServices/Finder.app" },
  { id: "com.apple.systempreferences", name: "System Settings", path: "/System/Applications/System Settings.app" },
  { id: "com.apple.Console", name: "Console", path: "/System/Applications/Utilities/Console.app" },
  { id: "com.apple.DiskUtility", name: "Disk Utility", path: "/System/Applications/Utilities/Disk Utility.app" },
  { id: "com.apple.MobileSMS", name: "Messages", path: "/System/Applications/Messages.app" },
  { id: "com.apple.FaceTime", name: "FaceTime", path: "/System/Applications/FaceTime.app" },
  { id: "com.apple.Terminal", name: "Terminal", path: "/System/Applications/Utilities/Terminal.app" },
  { id: "com.apple.ActivityMonitor", name: "Activity Monitor", path: "/System/Applications/Utilities/Activity Monitor.app" },
  { id: "com.apple.calculator", name: "Calculator", path: "/System/Applications/Calculator.app" },
  { id: "com.apple.iCal", name: "Calendar", path: "/System/Applications/Calendar.app" },
  { id: "com.apple.Notes", name: "Notes", path: "/System/Applications/Notes.app" },
  { id: "com.apple.reminders", name: "Reminders", path: "/System/Applications/Reminders.app" },
  { id: "com.apple.Preview", name: "Preview", path: "/System/Applications/Preview.app" },
  { id: "com.apple.Photos", name: "Photos", path: "/System/Applications/Photos.app" },
  { id: "com.apple.Music", name: "Music", path: "/System/Applications/Music.app" },
  { id: "com.apple.mail", name: "Mail", path: "/System/Applications/Mail.app" },
  { id: "com.apple.Maps", name: "Maps", path: "/System/Applications/Maps.app" },
  { id: "com.apple.weather", name: "Weather", path: "/System/Applications/Weather.app" },
  { id: "com.apple.clock", name: "Clock", path: "/System/Applications/Clock.app" },
  { id: "com.apple.AddressBook", name: "Contacts", path: "/System/Applications/Contacts.app" },
  { id: "com.apple.QuickTimePlayerX", name: "QuickTime Player", path: "/System/Applications/QuickTime Player.app" },
  { id: "com.apple.shortcuts", name: "Shortcuts", path: "/System/Applications/Shortcuts.app" },
  { id: "com.apple.freeform", name: "Freeform", path: "/System/Applications/Freeform.app" },
  { id: "com.apple.Stickies", name: "Stickies", path: "/System/Applications/Stickies.app" },
  { id: "com.apple.FontBook", name: "Font Book", path: "/System/Applications/Font Book.app" },
  { id: "com.apple.ScriptEditor2", name: "Script Editor", path: "/System/Applications/Utilities/Script Editor.app" },
  { id: "com.apple.SystemProfiler", name: "System Information", path: "/System/Applications/Utilities/System Information.app" },
  { id: "com.apple.screenshot.launcher", name: "Screenshot", path: "/System/Applications/Utilities/Screenshot.app" },
  { id: "com.apple.Automator", name: "Automator", path: "/System/Applications/Automator.app" },
  { id: "com.apple.podcasts", name: "Podcasts", path: "/System/Applications/Podcasts.app" },
  { id: "com.apple.TV", name: "TV", path: "/System/Applications/TV.app" },
  { id: "com.apple.iBooksX", name: "Books", path: "/System/Applications/Books.app" },
  { id: "com.apple.Passwords", name: "Passwords", path: "/System/Applications/Passwords.app" },
  { id: "com.apple.PhotoBooth", name: "Photo Booth", path: "/System/Applications/Photo Booth.app" },
  { id: "com.apple.VoiceMemos", name: "Voice Memos", path: "/System/Applications/VoiceMemos.app" },
  { id: "com.apple.stocks", name: "Stocks", path: "/System/Applications/Stocks.app" },
  { id: "com.apple.Chess", name: "Chess", path: "/System/Applications/Chess.app" },
  { id: "com.apple.Dictionary", name: "Dictionary", path: "/System/Applications/Dictionary.app" },
];
const SYSTEM_APP_IDS = new Set(SYSTEM_APPS.map((app) => app.id));

const state = {
  apps: [], runtime: "unknown", instance: "", busy: new Set(), running: new Set(),
  menuFor: null, install: null, lastJobSeen: 0, justInstalled: new Set(),
};

// POST bodies are JSON objects: pass them as opts.json ({} when omitted). quinced rejects any
// other body type; the WebView host adds the API token to every request.
async function api(path, opts = {}) {
  const init = { method: opts.method || "GET" };
  if (init.method === "POST") {
    init.headers = { "Content-Type": "application/json" };
    init.body = JSON.stringify(opts.json || {});
  }
  const r = await fetch(API + path, init);
  const text = await r.text();
  let body; try { body = JSON.parse(text); } catch { body = { raw: text }; }
  if (!r.ok && body && body.ok === undefined) body.ok = false;
  return body;
}

// Long operations answer 202 {"job":id} at once; this polls /api/jobs until the job ends and
// returns its result, or {ok:false,error} when it failed. A reply that is not a job is returned as is.
async function apiJob(path, json, onProgress) {
  const r = await api(path, { method: "POST", json });
  if (!r || !r.job) return r;
  let id = r.job;
  for (;;) {
    await new Promise((done) => setTimeout(done, 300));
    const s = await api("/api/jobs?id=" + id);
    if (onProgress) onProgress(s, id);   // percent, stage and cancellable, when the job reports them
    // A picker job (storage move) answers with the job it started: follow that one.
    if (s.state === "done" && s.result && s.result.ok && typeof s.result.job === "number") { id = s.result.job; continue; }
    if (s.state === "done") return s.result || {};
    if (s.state === "failed" || s.ok === false) return { ok: false, error: s.error || "The operation failed." };
  }
}

// ---------- status pill ----------
const RUNTIME_COPY = {
  ready:             { tone: "ready", text: "Ready" },
  waiting_for_guest: { tone: "busy",  text: "Waking up…" },
  setup_attention:  { tone: "bad",   text: "macOS setup needs attention · save a diagnostic report in Settings" },
  booting:           { tone: "busy",  text: "Waking up…" },
  starting:          { tone: "busy",  text: "Waking up…" },
  stopping:          { tone: "busy",  text: "Going to sleep…" },
  paused:            { tone: "idle",  text: "Resting · apps open in a few seconds" },
  stopped:           { tone: "idle",  text: "Asleep · opening an app wakes it" },
  crashed:           { tone: "bad",   text: "The runtime stopped unexpectedly.", action: ["Restart", restartRuntime] },
  not_installed:     { tone: "bad",   text: "The macOS runtime isn't installed yet.", action: ["Set up now", () => (location.href = "/setup")] },
};

function renderStatus() {
  let s = RUNTIME_COPY[state.runtime] || { tone: "idle", text: "Checking the runtime…" };
  if (state.runtime === "ready" && state.running.size) s = { tone: "ready", text: `Ready · ${state.running.size} open` };
  const pill = $("status");
  pill.dataset.tone = s.tone;
  if ($("status-text").textContent !== s.text) $("status-text").textContent = s.text;
  const a = $("status-action");
  if (s.action) { a.hidden = false; a.textContent = s.action[0]; a.onclick = s.action[1]; } else a.hidden = true;

  $("rt-state").textContent = s.text;
  $("rt-toggle").textContent = AWAKE.includes(state.runtime) ? "Sleep" : "Wake";
}

// ---------- shelf ----------
function initials(name) { return (name || "?").trim().charAt(0).toUpperCase(); }

function makeTile(app, i, firstPaint) {
  const node = $("tile-tpl").content.firstElementChild.cloneNode(true);
  node.dataset.id = app.id;
  if (firstPaint) node.style.setProperty("--i", i); else node.style.animation = "none";
  node.querySelector(".tile-name").textContent = app.name;
  node.title = `${app.name} ${app.version || ""}`.trim();
  const img = node.querySelector("img");
  img.crossOrigin = "anonymous";
  img.src = `${API}/api/apps/icon?id=${encodeURIComponent(app.id)}`;
  img.onload = () => {
    img.hidden = false;
    node.querySelector(".fallback-icon")?.remove();
    delete node.dataset.iconRetry;
  };
  img.onerror = () => {
    if (node.querySelector(".fallback-icon")) return;
    const f = document.createElement("span");
    f.className = "fallback-icon"; f.textContent = initials(app.name);
    img.hidden = true; img.after(f);
    node.dataset.iconRetry = String(Date.now() + 30000);
  };
  if (state.justInstalled.has(app.id)) { node.classList.add("pop"); state.justInstalled.delete(app.id); }
  node.addEventListener("click", () => app.builtin ? addBuiltin(app) : openApp(app));
  node.addEventListener("contextmenu", (e) => { e.preventDefault(); if (!app.builtin) showMenu(e.clientX, e.clientY, app); });
  // P6 UI-9: the menu key and Shift+F10 open the menu at the tile, also where the browser sends no contextmenu for them.
  node.addEventListener("keydown", (e) => {
    if (app.builtin || !(e.key === "ContextMenu" || (e.key === "F10" && e.shiftKey))) return;
    e.preventDefault();
    const r = node.getBoundingClientRect();
    showMenu(r.left, r.bottom, app);
  });
  return node;
}

function syncTileState(node, app) {
  if (node.dataset.iconRetry && Date.now() >= Number(node.dataset.iconRetry)) {
    node.dataset.iconRetry = String(Date.now() + 30000);
    node.querySelector("img").src = `${API}/api/apps/icon?id=${encodeURIComponent(app.id)}&t=${Date.now()}`;
  }
  const busy = state.busy.has(app.id);
  const running = state.running.has(app.name);
  node.toggleAttribute("data-busy", busy);
  node.toggleAttribute("data-running", running && !busy);
  const note = busy ? "Opening…" : running ? "Open" : app.requires_arm64_translation ? "Apple silicon only" : "";
  const el = node.querySelector(".tile-note");
  if (el.textContent !== note) el.textContent = note;
}

function installTile(job) {
  let node = document.querySelector(".tile.installing");
  if (!node) {
    node = document.createElement("div");
    node.className = "tile installing";
    node.innerHTML = `<span class="tile-icon" aria-hidden="true"><span class="ring-box"><span class="ring"></span></span></span>
                      <span class="tile-name"></span><span class="tile-note"></span>`;
    $("shelf").appendChild(node);
  }
  node.style.setProperty("--p", job.percent || 0);
  node.querySelector(".tile-name").textContent = (job.file || "App").replace(/\.(dmg|pkg|mpkg|zip|tgz|tar|gz|app)$/i, "");
  node.querySelector(".tile-note").textContent = job.stage || "Installing…";
}

function renderApps() {
  const shelf = $("shelf");
  const installing = state.install && state.install.running;
  // The shelf also contains the built-in app suggestions and Add app on a fresh install.
  $("empty").hidden = true;
  shelf.hidden = false;
  $("count").hidden = state.apps.length === 0;
  $("count").textContent = state.apps.length;

  // Keyed update: tiles stay put (no re-entrance animation) when only their state changes.
  const firstPaint = !shelf.dataset.painted; shelf.dataset.painted = "1";
  const libraryApps = state.apps.filter((app) => !SYSTEM_APP_IDS.has(app.id));
  const keep = new Set(libraryApps.map((a) => a.id));
  shelf.querySelectorAll(".tile[data-id]").forEach((n) => { if (!keep.has(n.dataset.id)) n.remove(); });
  libraryApps.forEach((app, i) => {
    let node = shelf.querySelector(`.tile[data-id="${CSS.escape(app.id)}"]`);
    if (!node) {
      node = makeTile(app, i, firstPaint);
      const inst = shelf.querySelector(".tile.installing");
      shelf.insertBefore(node, inst);
    }
    syncTileState(node, app);
  });
  renderSystemApps(shelf);
  if (installing) installTile(state.install);
  else shelf.querySelector(".tile.installing")?.remove();

  // Apps that come with macOS, offered until they're in the library.
  for (const b of BUILTIN_APPS) {
    let s = shelf.querySelector(`.suggest-tile[data-builtin="${b.id}"]`);
    const show = !state.apps.some((a) => a.id === b.id) && !(installing && state.install.file === b.path.split("/").pop());
    if (!show) { s?.remove(); continue; }
    if (!s) {
      s = document.createElement("button");
      s.className = "tile suggest-tile";
      s.dataset.builtin = b.id;
      s.innerHTML = `<span class="tile-icon" aria-hidden="true">${b.icon}</span><span class="tile-name"></span><span class="tile-note">Built into macOS · Add</span>`;
      s.querySelector(".tile-name").textContent = b.name;
      s.title = `Add ${b.name} to your apps`;
      s.onclick = () => addBuiltin(b);
    }
    shelf.appendChild(s);
  }

  // A dashed "Add app" tile always closes the shelf.
  let add = shelf.querySelector(".add-tile");
  if (!add) {
    add = document.createElement("button");
    add.className = "tile add-tile";
    add.style.setProperty("--i", state.apps.length);
    add.innerHTML = `<span class="tile-icon" aria-hidden="true"><span class="add-box"><svg viewBox="0 0 24 24"><path d="M12 5v14M5 12h14"/></svg></span></span>
                     <span class="tile-name">Add app</span><span class="tile-note">or drop a file</span>`;
    add.onclick = addApp;
  }
  shelf.appendChild(add);
}

function renderSystemApps(shelf) {
  let folder = shelf.querySelector(".system-folder");
  if (!folder) {
    folder = document.createElement("button");
    folder.className = "tile system-folder";
    folder.setAttribute("aria-haspopup", "dialog");
    folder.innerHTML = `<span class="tile-icon" aria-hidden="true"><span class="folder-preview"></span></span><span class="tile-name">System Apps</span><span class="tile-note">${SYSTEM_APPS.length} apps</span>`;
    for (const app of SYSTEM_APPS.slice(0, 4)) {
      const mini = document.createElement("span");
      mini.className = "folder-mini";
      const img = document.createElement("img"), fallback = document.createElement("span");
      img.alt = ""; fallback.textContent = initials(app.name);
      img.onload = () => { img.hidden = false; fallback.hidden = true; };
      img.onerror = () => { img.hidden = true; fallback.hidden = false; };
      img.src = `${API}/api/apps/icon?id=${encodeURIComponent(app.id)}`;
      mini.dataset.id = app.id; mini.append(img, fallback);
      folder.querySelector(".folder-preview").appendChild(mini);
    }
    folder.onclick = () => $("system-apps").showModal();
    shelf.appendChild(folder);
  }
  for (const app of SYSTEM_APPS) {
    const registered = state.apps.find((entry) => entry.id === app.id);
    const visible = registered || { ...app, builtin: true };
    let tile = $("system-apps-grid").querySelector(`.tile[data-id="${app.id}"]`);
    // Replace the initial shortcut once its real icon and launch entry arrive.
    if (tile && tile.dataset.registered !== String(!!registered)) { tile.remove(); tile = null; }
    if (!tile) {
      tile = makeTile(visible, 0, false);
      tile.dataset.registered = String(!!registered);
      $("system-apps-grid").appendChild(tile);
    }
    syncTileState(tile, visible);
    const mini = folder.querySelector(`.folder-mini[data-id="${app.id}"]`);
    if (registered && mini && !mini.dataset.registered) {   // only the first four have a preview
      mini.dataset.registered = "1";
      mini.querySelector("img").src = `${API}/api/apps/icon?id=${encodeURIComponent(app.id)}&ready=1`;
    }
  }
}

async function openApp(app) {
  if (state.busy.has(app.id)) return;
  state.busy.add(app.id); renderApps();
  try {
    const r = await apiJob("/api/apps/launch", { id: app.id });
    state.launchFailed = r.ok === false; renderBanners();
    if (r.ok === false) toast(r.error || `${app.name} couldn't open.`, "bad");
    else if (r.hint) toast(r.hint);
  } catch { state.launchFailed = true; renderBanners(); toast("Quince's background service isn't responding. Close and reopen Quince.", "bad"); }
  // Keep bouncing until its window shows up (or give up after a while).
  const t0 = Date.now();
  let checked = false;
  const wait = setInterval(async () => {
    if (state.running.has(app.name)) { clearInterval(wait); state.busy.delete(app.id); renderApps(); return; }
    // No window after a while: ask macOS why instead of bouncing in silence (#155).
    if (!checked && Date.now() - t0 > 20000) {
      checked = true;
      try {
        const c = await api("/api/apps/check", { method: "POST", json: { id: app.id } });
        if (state.running.has(app.name)) return;
        if (c.ok && c.reason && c.reason !== "running") {
          clearInterval(wait); state.busy.delete(app.id); renderApps();
          toast(c.message || `${app.name} didn't open.`, "bad");
          return;
        }
        if (c.ok && c.message) toast(c.message);
      } catch {}
    }
    if (Date.now() - t0 > 45000) { clearInterval(wait); state.busy.delete(app.id); renderApps(); }
  }, 400);
}

// ---------- installing ----------
async function addApp() {
  const pick = await apiJob("/api/dialog/pick-app");
  if (!pick.ok) return;
  installFile(pick.path);
}

const BUILTIN_APPS = [
  {
    id: "com.apple.Safari", name: "Safari", path: "/Applications/Safari.app",
    icon: `<svg class="builtin-icon" viewBox="0 0 64 64" aria-hidden="true">
      <defs><linearGradient id="sf-g" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#1ec8ff"/><stop offset="1" stop-color="#1a6dff"/></linearGradient></defs>
      <rect x="4" y="4" width="56" height="56" rx="14" fill="#fff"/>
      <circle cx="32" cy="32" r="22" fill="url(#sf-g)"/>
      <path d="M44 20 L35 35 L29 29 Z" fill="#ff3b30"/><path d="M20 44 L29 29 L35 35 Z" fill="#fff"/>
    </svg>`,
  },
  {
    // Sign in with an Apple ID there; apps downloaded from it join this library by themselves.
    id: "com.apple.AppStore", name: "App Store", path: "/System/Applications/App Store.app",
    icon: `<svg class="builtin-icon" viewBox="0 0 64 64" aria-hidden="true">
      <defs><linearGradient id="as-g" x1="0" y1="0" x2="0" y2="1"><stop offset="0" stop-color="#1dc0fb"/><stop offset="1" stop-color="#1a74f0"/></linearGradient></defs>
      <rect x="4" y="4" width="56" height="56" rx="14" fill="url(#as-g)"/>
      <g stroke="#fff" stroke-width="4.5" stroke-linecap="round" fill="none">
        <path d="M27 17 L42 43"/><path d="M37 17 L22 43"/><path d="M17 38 H47"/>
      </g>
    </svg>`,
  },
];

async function addBuiltin(b) {
  if (state.install && state.install.running) { toast("Another app is being added. One moment."); return; }
  let r;
  try { r = await api("/api/apps/add-builtin", { method: "POST", json: { path: b.path } }); }
  catch { toast("Quince's background service isn't responding. Close and reopen Quince.", "bad"); return; }
  if (!r.ok) { toast(r.error || `Couldn't add ${b.name}.`, "bad"); return; }
  state.install = { running: true, job: r.job, percent: 5, stage: "Getting ready", file: b.path.split("/").pop() };
  renderApps();
  pollInstall();
}

async function installFile(path, chosen = false) {
  const name = path.split(/[\\/]/).pop();
  let r;
  try { r = await api("/api/apps/install", { method: "POST", json: chosen ? { path, chosen_by_user: true } : { path } }); }
  catch { toast("Quince's background service isn't responding. Close and reopen Quince.", "bad"); return; }
  if (!r.ok) { toast(r.error || `Couldn't install ${name}.`, "bad"); return; }
  state.install = { running: true, job: r.job, percent: 2, stage: "Getting ready", file: name };
  renderApps();
  pollInstall();
}

// Installs can also start from Files, so the library always watches for them.
let installTimer;
async function pollInstall() {
  clearTimeout(installTimer);
  let s;
  try { s = await api("/api/apps/install/status"); } catch { s = null; }
  if (s && s.job) {
    const wasRunning = state.install && state.install.running;
    if (s.running) { state.install = s; renderApps(); }
    else if (s.done && s.job !== state.lastJobSeen && (wasRunning || state.lastJobSeen)) {
      state.install = null;
      if (s.ok) {
        s.apps.forEach((a) => { state.justInstalled.add(a.id); });
        const names = s.apps.map((a) => a.name).join(", ");
        if (s.opens === false) {
          // Picked up by itself (an App Store download): it's in the library and the app grid now.
          toast(`${names} was added to your apps.`, "ok");
        } else {
          toast(`${names} is installed and opening.`, "ok");
          s.apps.forEach((a) => state.busy.add(a.id));
          setTimeout(() => s.apps.forEach((a) => { state.busy.delete(a.id); renderApps(); }), 8000);
        }
      } else toast(s.error || "Couldn't install the app.", "bad");
      await refreshApps();
    }
    if (s.done) state.lastJobSeen = s.job;
  } else if (s && !state.lastJobSeen) state.lastJobSeen = -1;
  installTimer = setTimeout(pollInstall, state.install && state.install.running ? 500 : 2000);
}

// Drop a Mac app anywhere on the window to install it. The overlay below is only the visual hint: the
// host takes the native drop and forwards the real path as {installPath} (the page can't see paths).
const host = window.quinceHost;   // the Linux page bridge (quince-manager); absent in a plain browser
host?.addEventListener("message", (e) => {
  if (e.data?.installPath) installFile(e.data.installPath, true);   // the host only forwards the dropped path
  if (e.data?.type !== "runtimePassword") return;
  const message = $("password-message");
  if (e.data.action === "capabilities") {
    $("macos-account-settings").hidden = !e.data.ok;
  } else if (e.data.action === "get") {
    if (!$("settings").classList.contains("open")) return;
    if (e.data.ok) {
      $("runtime-password").value = e.data.password;
      $("runtime-password").type = "text";
      $("show-runtime-password").textContent = "Hide";
      message.textContent = "";
    } else message.textContent = e.data.message || "Password is unavailable.";
  } else if (e.data.action === "set") {
    $("save-runtime-password").disabled = false;
    message.textContent = e.data.ok ? "Password updated." : (e.data.message || "Password could not be changed.");
    if (e.data.ok) {
      $("new-runtime-password").value = ""; $("confirm-runtime-password").value = "";
      $("password-change-form").hidden = true;
      $("runtime-password").value = ""; $("runtime-password").type = "password";
      $("show-runtime-password").textContent = "Show";
    }
  }
});
host?.postMessage("runtime-password:capabilities");
let dragDepth = 0;
document.addEventListener("dragenter", (e) => { e.preventDefault(); dragDepth++; document.body.classList.add("dropping"); });
document.addEventListener("dragover", (e) => e.preventDefault());
document.addEventListener("dragleave", () => { if (--dragDepth <= 0) { dragDepth = 0; document.body.classList.remove("dropping"); } });
document.addEventListener("drop", (e) => {
  e.preventDefault();
  dragDepth = 0;
  document.body.classList.remove("dropping");
});

// P6 UI-9: closing System Apps (Esc or its button) puts focus back on the folder tile.
$("system-apps").addEventListener("close", () => $("shelf").querySelector(".system-folder")?.focus());

// ---------- context menu ----------
function showMenu(x, y, app) {
  const m = $("menu");
  if (state.menuFor === app && !m.hidden) return;   // the key and a contextmenu event for the same press
  state.menuFor = app; state.menuFrom = document.activeElement;
  // P6 UI-9: a modal dialog makes the rest of the page inert, so the menu of a System Apps tile opens inside it.
  ($("system-apps").open ? $("system-apps") : document.body).appendChild(m);
  m.hidden = false;
  m.style.left = Math.min(x, innerWidth - m.offsetWidth - 8) + "px";
  m.style.top = Math.min(y, innerHeight - m.offsetHeight - 8) + "px";
  m.querySelector("button").focus();
}
// Esc (focus still in the menu) goes back to the tile; a click elsewhere keeps its own focus.
function hideMenu() {
  const back = $("menu").contains(document.activeElement) && state.menuFrom;
  $("menu").hidden = true; state.menuFor = null; state.menuFrom = null;
  if (back) back.focus();
}
// A role="menu": Up and Down move between the items and wrap (A2-6 keyboard walk).
$("menu").addEventListener("keydown", (e) => {
  if (e.key === "Tab") { hideMenu(); return; }   // P6 UI-9: Tab leaves the menu from its tile, closing it
  const step = { ArrowDown: 1, ArrowUp: -1 }[e.key];
  if (!step) return;
  e.preventDefault();
  const items = [...$("menu").querySelectorAll("button")];
  items[(items.indexOf(document.activeElement) + step + items.length) % items.length].focus();
});
$("menu").addEventListener("click", async (e) => {
  const act = e.target.closest("button")?.dataset.act, app = state.menuFor;
  hideMenu();
  if (!app) return;
  if (act === "open") openApp(app);
  if (act === "pin") {   // shortcut: pin only, no unpin; Unpin follows once the library knows the dash state
    let r; try { r = await api("/api/apps/pin", { method: "POST", json: { id: app.id, pinned: true } }); } catch { r = null; }
    toast(r && r.ok ? `${app.name} is pinned to the dash.` : (r && r.error) || `Couldn't pin ${app.name}.`, r && r.ok ? "ok" : "bad");
  }
  if (act === "remove") {
    const tile = document.querySelector(`.tile[data-id="${CSS.escape(app.id)}"]`);
    if (tile && !reduceMotion) {
      tile.animate([{ opacity: 1, transform: "scale(1)" }, { opacity: 0, transform: "scale(.6)", filter: "blur(4px)" }],
                   { duration: 320, easing: "cubic-bezier(.2,.8,.2,1)", fill: "forwards" });
      await new Promise((r) => setTimeout(r, 300));
    }
    await api("/api/apps/remove", { method: "POST", json: { id: app.id } });
    toast(`Removed ${app.name}.`);
    await refreshApps();
    // P6 UI-9: the removed tile had focus; give it to the first tile instead of the page.
    const a = document.activeElement;
    if (!a || a === document.body || !a.isConnected) ($("shelf").querySelector(".tile") || $("add-app")).focus();
  }
});
document.addEventListener("click", (e) => { if (!$("menu").contains(e.target)) hideMenu(); });

// ---------- settings: pages (UI-3) ----------
// One page per area, like WSL Settings. Each page lists the words search matches and what it
// reads when it opens; nothing else is fetched.
const PAGES = [
  { id: "general", title: "General", words: "runtime sleep shut down start at login startup clipboard idle free memory open dmg pkg file associations update updates check pre-release beta", refresh: () => [refreshAutoStart(), refreshClipboard(), refreshIdleShutdown(), refreshFileAssoc(), refreshWsmacConfig()] },
  { id: "appearance", title: "Appearance", words: "theme style dark light high contrast accent colour color mac app size scale scaling", refresh: () => [refreshTheme(), refreshUiScale()] },
  { id: "keyboard", title: "Keyboard", words: "keyboard keys layout mac windows style ctrl control command alt option win windows key caps lock shortcuts alt+tab test mouse wheel scroll direction natural traditional", refresh: () => [refreshWsmacConfig()] },
  { id: "network", title: "Network", words: "localhost forwarding ports not to forward exclude excludeports proxy server bypass wsmacconfig", refresh: () => [refreshWsmacConfig()] },
  { id: "ports", title: "Ports", words: "forwarded ports localhost listen server rules port forwarding tcp udp lan network devices", refresh: () => [refreshWsmacConfig().then(refreshPorts), refreshRules()] },
  { id: "storage", title: "Storage", words: "storage location move drive disk size grow capacity free up space shared folders shares drives automount hard links file access full disk", refresh: () => [refreshStorage(), refreshDisk(), refreshShareDrives(), refreshWsmacConfig(), refreshFileAccess()] },
  { id: "resources", title: "Resources", words: "memory ram cpu cores processor gpu graphics mode metal basic display", refresh: () => [refreshResources(), refreshGpu(), refreshWsmacConfig()] },
  { id: "ssh", title: "SSH", words: "ssh terminal quince-guest command port key fingerprint remote login host key", refresh: () => [refreshSsh()] },
  { id: "interop", title: "Interop", words: "command line interop linux apps code files path default user sudo password administrator", refresh: () => [refreshWsmacConfig()] },
  { id: "devices", title: "Devices", words: "usb iphone ipad bluetooth serial esp32 camera webcam audio smart card printer", refresh: () => [refreshUsbDevices()] },
  { id: "instances", title: "macOS instances", words: "instances default versions password account", refresh: () => [refreshInstances()] },
  { id: "developer", title: "Developer", words: "diagnostics diagnostic report logs repair wsmacconfig warnings troubleshooting", refresh: () => [refreshWsmacConfig()] },
  { id: "about", title: "About", words: "version about licence license update updater package", refresh: () => [refreshAbout()] },
];
const absent = new Set();   // pages quinced answered 404 for (probePages)
let noInstanceList = false;   // /api/instances answered 404: the Instances page keeps its versions and password only
let probed = false;
const LAST_PAGE = "wsmac-settings-page";
let currentPage = null;

function lastPage() { try { return sessionStorage.getItem(LAST_PAGE) || "general"; } catch { return "general"; } }

function showSettings(page) {
  if (!PAGES.some((p) => p.id === page) || absent.has(page)) page = "general";
  $("library").hidden = true;
  $("settings").hidden = false;
  $("settings").classList.add("open");
  for (const p of PAGES) {
    $("page-" + p.id).hidden = p.id !== page;
    if (p.id === page) $("nav-" + p.id).setAttribute("aria-current", "page"); else $("nav-" + p.id).removeAttribute("aria-current");
  }
  currentPage = page;
  try { sessionStorage.setItem(LAST_PAGE, page); } catch {}
  $("page-" + page + "-title").focus();
  PAGES.find((p) => p.id === page).refresh();
  probePages();
}

// Leaves Settings for the library. An unsaved field asks first; false when the user stays.
function leaveSettings() {
  if (dirty.size) {
    if (!confirm(`Discard the unsaved change to ${[...dirty.values()].join(", ")}?`)) return false;
    for (const id of [...dirty.keys()]) { markDirty(id, false); fieldError(id, ""); }
  }
  currentPage = null;
  $("settings").hidden = true;
  $("settings").classList.remove("open");
  $("library").hidden = false;
  if ((location.hash || "").startsWith("#settings")) location.hash = "";
  $("runtime-password").value = ""; $("runtime-password").type = "password";
  $("show-runtime-password").textContent = "Show";
  $("new-runtime-password").value = ""; $("confirm-runtime-password").value = "";
  $("password-change-form").hidden = true; $("password-message").textContent = "";
  $("open-settings").focus();
  return true;
}
function setSettings(open) { return open ? showSettings(lastPage()) : leaveSettings(); }

function route() {
  const m = /^#settings(?:\/([a-z]+))?$/.exec(location.hash || "");
  if (m) showSettings(m[1] || lastPage());
  else if (!$("settings").hidden) leaveSettings();
}
addEventListener("hashchange", route);
// Back in this window after editing .wsmacconfig by hand: read the open page again.
addEventListener("focus", () => { if (currentPage) PAGES.find((p) => p.id === currentPage).refresh(); });

$("open-settings").onclick = () => setSettings(true);
$("close-settings").onclick = () => setSettings(false);
document.addEventListener("keydown", (e) => {
  const open = !$("settings").hidden;
  if (e.key === "Escape") { if (state.menuFor) { e.preventDefault(); hideMenu(); return; } if (open) leaveSettings(); return; }   // with the menu open, Esc closes it only (not the dialog under it)
  if (!open) return;
  if (e.key === "ArrowLeft" && e.altKey) { e.preventDefault(); leaveSettings(); }
  else if ((e.key === "f" || e.key === "F") && e.ctrlKey) { e.preventDefault(); $("settings-search").focus(); }
});
// Arrow keys move between the visible nav links; Enter follows the link.
$("settings-nav").addEventListener("keydown", (e) => {
  const links = PAGES.map((p) => $("nav-" + p.id)).filter((a) => !a.hidden);
  const at = links.indexOf(document.activeElement);
  const to = { ArrowDown: at + 1, ArrowUp: at - 1, Home: 0, End: links.length - 1 }[e.key];
  if (to === undefined || (at < 0 && e.key.startsWith("Arrow"))) return;
  e.preventDefault();
  links[Math.max(0, Math.min(links.length - 1, to))]?.focus();
});
function filterNav() {
  const words = $("settings-search").value.toLowerCase().split(/\s+/).filter(Boolean);
  let shown = 0;
  for (const p of PAGES) {
    const text = (p.title + " " + p.words).toLowerCase();
    const hit = words.every((w) => text.includes(w));
    $("nav-" + p.id).hidden = !hit || absent.has(p.id);
    if (hit && !absent.has(p.id)) shown++;   // final review I3: a hidden page is no result
  }
  $("search-empty").hidden = shown > 0;
}
$("settings-search").addEventListener("input", filterNav);
$("settings-search").addEventListener("keydown", (e) => {
  // P6 UI-9: Esc in a filled search field clears it; Esc again leaves Settings.
  if (e.key === "Escape" && $("settings-search").value) { e.preventDefault(); e.stopPropagation(); $("settings-search").value = ""; filterNav(); return; }
  if (e.key !== "Enter") return;
  const first = PAGES.find((p) => !$("nav-" + p.id).hidden);
  if (first) location.hash = "#settings/" + first.id;
});

// ---------- settings: shared behaviour (UI-4, UI-5) ----------
const isOn = (el) => el.getAttribute("aria-checked") === "true";
function setSwitch(el, on) { el.setAttribute("aria-checked", String(!!on)); el.textContent = on ? "On" : "Off"; }

const APPLIES_TEXT = { now: "Applies now", "next-start": "Next start", job: "Runs in the background" };
// L-322: the proxy fields share one fixed badge and have none of their own, so a missing badge is skipped.
function setBadge(id, applies) { const b = $(id); if (!b || !APPLIES_TEXT[applies]) return; b.dataset.applies = applies; b.textContent = APPLIES_TEXT[applies]; }

// A field error under its control; "" clears it.
function fieldError(id, msg) {
  const e = $(id + "-error");
  e.replaceChildren(); e.textContent = msg;
  $(id).setAttribute("aria-invalid", msg ? "true" : "false");
}

// Fields with an edit that is not saved yet (id -> label). Their page's nav link gets a dot.
const FIELD_PAGE = { "cfg-exclude-ports": "network", "cfg-proxy-server": "network", "cfg-proxy-bypass": "network", "cfg-user-default": "interop",
  "res-memory": "resources", "res-cpus": "resources", "disk-size": "storage", "disk-max": "storage" };
const FIELD_LABEL = { "cfg-exclude-ports": "Ports not to forward", "cfg-proxy-server": "Proxy server", "cfg-proxy-bypass": "No proxy for these hosts",
  "cfg-user-default": "Default macOS user", "res-memory": "Memory", "res-cpus": "CPU cores", "disk-size": "Disk size", "disk-max": "Largest disk size" };
const dirty = new Map();
function markDirty(id, on) {
  if (on) dirty.set(id, FIELD_LABEL[id]); else dirty.delete(id);
  const page = FIELD_PAGE[id];
  $("nav-" + page).classList.toggle("dirty", [...dirty.keys()].some((k) => FIELD_PAGE[k] === page));
}

// macOS states: AWAKE runs apps; macosRunning also counts a paused macOS, which a next-start change waits for.
const AWAKE = ["ready", "waiting_for_guest", "setup_attention", "booting", "starting"];
const macosRunning = () => AWAKE.includes(state.runtime) || state.runtime === "paused" || state.runtime === "stopping";

// The restart banner: after a next-start change while macOS runs, until macOS stops or restarts.
let restartPending = false;
function noteRestart() {
  if (!macosRunning()) return;
  restartPending = true;
  $("restart-banner").hidden = false;
}
function clearRestart() { restartPending = false; $("restart-banner").hidden = true; }
async function restartMacos() {
  if (!confirm("Restart macOS now? Open Mac apps will close. Save your work in them first.")) return false;
  const s = await apiJob("/api/vm/stop");
  if (s && s.ok === false) { toast(s.error || "macOS didn't shut down. Save your work and try again.", "bad"); return false; }
  clearRestart();
  await apiJob("/api/vm/start");
  toast("macOS is restarting.");
  refreshRuntime();
  return true;
}
$("restart-now").onclick = () => restartMacos();
$("restart-later").onclick = () => { $("restart-banner").hidden = true; };
$("gpu-lost-restart").onclick = () => restartMacos();

async function restartRuntime() {
  await apiJob("/api/vm/start");
  refreshRuntime();
}
$("rt-toggle").onclick = async () => {
  await apiJob(AWAKE.includes(state.runtime) ? "/api/vm/sleep" : "/api/vm/start");
  refreshRuntime();
};
$("rt-stop").onclick = async () => {
  if (!confirm("Shut down macOS? Open Mac apps will close.")) return;
  const r = await apiJob("/api/vm/stop");
  if (!r.ok) toast(r.error || "Couldn't shut down the runtime.", "bad");
  refreshRuntime();
};

// A switch that saves on click: busy while saving; on failure the reason, then the saved value again.
function bindSwitch(id, read, write, failText) {
  $(id).onclick = async () => {
    const b = $(id), on = !isOn(b);
    b.disabled = true;
    let r; try { r = await write(on); } catch { r = null; }
    if (!r || !r.ok) toast((r && r.error) || failText, "bad");
    b.disabled = false;
    await read();
  };
}

// ---------- theme (UI-1, UI-2) ----------
// data-theme picks the token set in styles.css ("system" follows prefers-color-scheme, live); data-style the colour
// style (none for Orchard, the default).
// The accent fills switches and main buttons; its text is white, else #0b1726, else black: the first that reaches 4.5:1.
let themeState = { theme: "system", accent: "system", accent_system: "", style: "orchard" };
const darkQuery = matchMedia("(prefers-color-scheme: dark)");
function luminance(hex) {
  const c = [1, 3, 5].map((i) => parseInt(hex.slice(i, i + 2), 16) / 255).map((v) => (v <= 0.03928 ? v / 12.92 : ((v + 0.055) / 1.055) ** 2.4));
  return 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2];
}
const onAccent = (hex) => ["#ffffff", "#0b1726", "#000000"].find((c) => (Math.max(luminance(hex), luminance(c)) + 0.05) / (Math.min(luminance(hex), luminance(c)) + 0.05) >= 4.5) || "#000000";
// The accent draws the focus ring and switches, so it needs 3:1 on every surface (WCAG 1.4.11): lightened toward white
// on dark surfaces, darkened toward black on light ones, until it does. SURFACES are the --bg, --layer, --card and
// --card-hover tokens of styles.css per style (contrast_test checks they match).
const SURFACES = {
  orchard: { light: ["#ebebed", "#f6f5f4", "#ffffff", "#f6f5f4"], dark: ["#2a2a2d", "#1e1e20", "#2c2c2f", "#313134"] },
  pear: { light: ["#f1eee2", "#f7f4ea", "#fffdf6", "#f7f4ea"], dark: ["#24221a", "#1c1a13", "#2e2b20", "#353226"] },
  graphite: { light: ["#e9eaec", "#f3f4f5", "#ffffff", "#f3f4f5"], dark: ["#1d1f23", "#17191c", "#26292e", "#2d3036"] },
  evergreen: { light: ["#e6eee8", "#f1f6f2", "#fbfdfb", "#f1f6f2"], dark: ["#16201a", "#111a15", "#1d2a22", "#233329"] },
  "high-contrast": { light: ["#ffffff", "#ffffff", "#ffffff", "#ebebeb"], dark: ["#000000", "#000000", "#0a0a0a", "#1f1f1f"] },
};
function uiAccent(hex, dark, style = "orchard") {
  const ratio = (a, b) => (Math.max(luminance(a), luminance(b)) + 0.05) / (Math.min(luminance(a), luminance(b)) + 0.05);
  const ok = (c) => SURFACES[Object.hasOwn(SURFACES, style) ? style : "orchard"][dark ? "dark" : "light"].every((s) => ratio(c, s) >= 3);
  const mix = (t) => "#" + [1, 3, 5].map((i) => Math.round(parseInt(hex.slice(i, i + 2), 16) * (1 - t) + (dark ? 255 : 0) * t).toString(16).padStart(2, "0")).join("");
  for (let t = 0; t < 1; t += 0.05) if (ok(mix(t))) return mix(t);
  return mix(1);
}
function applyTheme(t = {}) {
  themeState = { ...themeState, ...t };
  const root = document.documentElement;
  const dark = themeState.theme === "dark" || (themeState.theme === "system" && darkQuery.matches);
  root.dataset.theme = dark ? "dark" : "light";
  const styled = Object.hasOwn(SURFACES, themeState.style) && themeState.style !== "orchard";
  if (styled) root.dataset.style = themeState.style;
  else delete root.dataset.style;
  // A style keeps its own accent unless a preset is chosen; Orchard takes GNOME's.
  const accent = themeState.accent !== "system" ? themeState.accent : styled ? "" : themeState.accent_system;
  root.style.removeProperty("--accent");
  root.style.removeProperty("--on-accent");
  if (/^#[0-9a-f]{6}$/i.test(accent || "")) {
    const ui = uiAccent(accent.toLowerCase(), dark, themeState.style);
    root.style.setProperty("--accent", ui);
    root.style.setProperty("--on-accent", onAccent(ui));
  }
  // Follow GNOME stays "system" for the window too (final review I1): a fixed scheme would stop following it.
  host?.postMessage("theme:" + (themeState.theme === "system" ? "system" : root.dataset.theme));
}
darkQuery.addEventListener?.("change", () => applyTheme());
async function refreshTheme() {
  let r; try { r = await api("/api/settings/theme"); } catch { return; }
  if (!r || !r.theme) return;
  applyTheme(r);
  $("theme-select").value = r.theme;
  $("accent-select").value = r.accent;
  $("style-select").value = themeState.style;
}
async function saveTheme(change) {
  let r; try { r = await api("/api/settings/theme", { method: "POST", json: change }); } catch { r = null; }
  if (!r || !r.ok) { toast((r && r.error) || "Couldn't change the theme.", "bad"); return refreshTheme(); }
  applyTheme(change);
  return refreshTheme();   // final review M1: "system" needs GNOME's accent, which only the GET carries
}
$("theme-select").onchange = () => saveTheme({ theme: $("theme-select").value });
$("accent-select").onchange = () => saveTheme({ accent: $("accent-select").value });
$("style-select").onchange = () => saveTheme({ style: $("style-select").value });

// ---------- runtime resources (memory, CPU cores; UI-6) ----------
// "Save for next start" keeps macOS running; "Save and restart macOS" asks wsmacd to restart it
// in the same job (dynamic-resources R1). A failed restart answers ok:false with restored, and
// its error says whether macOS runs again on the old values.
let resourcesLoaded = null, resourcesBusy = false;
const gbText = (mib) => String(Math.round((mib / 1024) * 100) / 100);
async function refreshResources() {
  let r;
  try { r = await api("/api/settings/resources"); } catch { return; }
  if (!r || !r.cpus) { $("resources-row").hidden = true; return; }
  resourcesLoaded = r;
  const mem = $("res-memory"), cpu = $("res-cpus");
  mem.min = "4"; mem.max = String(Math.floor(r.max_mib / 1024)); mem.value = gbText(r.memory_mib);
  cpu.min = "2"; cpu.max = String(r.max_cpus); cpu.value = String(r.cpus);
  $("resources-note").textContent = `This PC has ${(r.host_mib / 1024).toFixed(0)} GB of memory and ${r.host_cpus} logical cores. ` +
    "More memory and cores help large apps such as Xcode; macOS uses them only while it runs.";
  $("resources-row").hidden = false;
  resourcesUi();
}
function resourcesUi() {
  const r = resourcesLoaded;
  if (!r) return;
  const gb = Number($("res-memory").value), cores = Number($("res-cpus").value);
  const maxGb = Math.floor(r.max_mib / 1024);
  const memErr = maxGb < 4 ? "This computer has too little memory for macOS: it needs 8 GB or more."   // the routes' own cap
    : gb >= 4 && gb <= maxGb ? "" : `Choose between 4 and ${maxGb} GB.`;
  const cpuErr = Number.isInteger(cores) && cores >= 2 && cores <= r.max_cpus ? "" : `Choose between 2 and ${r.max_cpus} cores.`;
  fieldError("res-memory", memErr); fieldError("res-cpus", cpuErr);
  const memChanged = Math.round(gb * 1024) !== r.memory_mib, cpuChanged = cores !== r.cpus;
  markDirty("res-memory", memChanged); markDirty("res-cpus", cpuChanged);
  const blocked = !(memChanged || cpuChanged) || !!memErr || !!cpuErr || resourcesBusy;
  const running = macosRunning() || !!r.running;
  $("res-save").disabled = blocked; $("res-restart").disabled = blocked;
  $("res-restart").hidden = !running;
  $("res-save").textContent = running ? "Save for next start" : "Save";
  // Windows must be able to commit the new memory when macOS starts (dynamic-resources 5.3).
  const free = r.host_commit_free_mib;
  const warn = typeof free === "number" && memChanged && !memErr && Math.round(gb * 1024) > free - 1024;
  $("res-commit-warning").hidden = !warn;
  $("res-commit-warning").textContent = warn ? `This computer has ${(free / 1024).toFixed(1)} GB free now. macOS may not start with this much memory; close programs or choose less.` : "";
}
$("res-memory").addEventListener("input", resourcesUi);
$("res-cpus").addEventListener("input", resourcesUi);
async function saveResources(restart) {
  if (restart && !confirm("Restart macOS now with the new memory and cores? Open Mac apps will close. Save your work in them first.")) return;
  resourcesBusy = true; resourcesUi();
  const body = { cpus: Number($("res-cpus").value), memory_mib: Math.round(Number($("res-memory").value) * 1024), restart };
  let r; try { r = await apiJob("/api/settings/resources", body); } catch { r = { ok: false }; }
  resourcesBusy = false;
  if (!r || r.ok === false) toast((r && r.error) || "Couldn't change the memory and cores.", "bad");
  else if (r.applies === "now") { clearRestart(); toast("macOS restarted with the new memory and cores.", "ok"); }
  else { if (r.restart_needed) noteRestart(); toast("Saved. The new memory and cores apply the next time macOS starts.", "ok"); }
  markDirty("res-memory", false); markDirty("res-cpus", false);
  await refreshResources();
  refreshRuntime();
}
$("res-save").onclick = () => saveResources(false);
$("res-restart").onclick = () => saveResources(true);

// ---------- SSH (P3 N3) ----------
let sshPort = null;
async function refreshSsh() {
  let r; try { r = await api("/api/settings/ssh"); } catch { r = null; }
  if (!r) { toast("Couldn't read the SSH settings.", "bad"); return; }
  setSwitch($("ssh-toggle"), r.enabled);
  $("ssh-command").textContent = r.command;
  sshPort = r.port; $("ssh-port").value = String(r.port); fieldError("ssh-port", "");
  $("ssh-key").textContent = r.key || "Not created yet: finish setup first.";
  $("ssh-key-fp").textContent = r.key_fingerprint || "—";
  $("ssh-host-fp").textContent = r.host_key_fingerprint || "Not known until macOS has started once.";
}
bindSwitch("ssh-toggle", refreshSsh, (on) => api("/api/settings/ssh", { method: "POST", json: { enabled: on } }), "Couldn't change the SSH setting.");
$("ssh-copy").onclick = async () => {
  try { await navigator.clipboard.writeText($("ssh-command").textContent); toast("Copied.", "ok"); }
  catch { toast("Couldn't copy. Select the command and copy it.", "bad"); }
};
$("ssh-port").addEventListener("blur", async () => {
  const text = $("ssh-port").value.trim(), n = Number(text);
  if (text === String(sshPort)) { fieldError("ssh-port", ""); return; }
  if (!/^\d+$/.test(text) || n < 1024 || n > 65535) { fieldError("ssh-port", "Choose a whole number from 1024 to 65535."); return; }
  fieldError("ssh-port", "");
  let r; try { r = await api("/api/settings/ssh", { method: "POST", json: { port: n } }); } catch { r = null; }
  if (!r || !r.ok) { await refreshSsh(); fieldError("ssh-port", (r && r.error) || "Couldn't save the port."); return; }
  noteRestart();
  await refreshSsh();
});

// ---------- GPU (P3 R3) ----------
let gpuListed = false;
async function refreshGpu() {
  const sel = $("gpu-choice");
  if (!gpuListed) {   // L-322: reims-ctl answers after 1.5 s or more; until the first answer the row shows as loading
    const wait = document.createElement("option"); wait.textContent = "Loading the GPUsâ€¦";
    sel.replaceChildren(wait); sel.disabled = true; $("gpu-row").hidden = false;
  }
  let r;
  try { r = await api("/api/settings/gpu"); } catch { r = null; }
  sel.disabled = false;
  if (!r && gpuListed) return;   // a failed refresh keeps the list shown
  if (r) gpuListed = true;
  if (!r || !Array.isArray(r.gpus) || r.gpus.length < 2) { $("gpu-row").hidden = true; return; }
  sel.replaceChildren();
  const auto = document.createElement("option"); auto.value = "auto"; auto.textContent = "Automatic";
  sel.appendChild(auto);
  r.gpus.forEach((g) => { const o = document.createElement("option"); o.value = String(g.index); o.textContent = g.name; sel.appendChild(o); });
  sel.value = String(r.selected);
  $("gpu-row").hidden = false;
}
$("gpu-choice").onchange = async () => {
  const v = $("gpu-choice").value;
  let r;
  try { r = await api("/api/settings/gpu", { method: "POST", json: { gpu: v === "auto" ? "auto" : Number(v) } }); }
  catch { r = { ok: false }; }
  if (!r || !r.ok) toast((r && r.error) || "Couldn't change the GPU.", "bad");
  else if (r.applies === "next-start") noteRestart();   // the badge and banner follow the reply, never a guess
  await refreshGpu();
};

// ---------- storage location and disk size (dynamic-resources API, UI-6) ----------
// Until wsmacd has the routes (404), the controls stay disabled with a note. Owner decisions: a
// move takes the whole storage to an internal drive; the old copy stays until Delete; the disk
// grows only, up to max_bytes (2 TiB by default); a warning at 80 % use.
const GiB = 1024 ** 3;
const gbOf = (bytes) => Math.round((bytes / GiB) * 10) / 10;
let storageInfo = null, storageJobId = null, diskInfo = null, diskBusy = false;
async function refreshStorage() {
  checkStorage();
  let s; try { s = await api("/api/settings/storage"); } catch { s = null; }
  storageInfo = s && typeof s.path === "string" ? s : null;
  $("storage-unavailable").hidden = !!storageInfo;
  const running = macosRunning() || !!(storageInfo && storageInfo.running);   // a move needs every instance stopped
  $("storage-move").disabled = !storageInfo || running || storageJobId !== null;
  $("storage-move-hint").textContent = storageInfo && running ? "Shut down macOS first." : "";
  if (!storageInfo) { $("storage-path").textContent = ""; $("storage-old-row").hidden = true; $("storage-resume-row").hidden = true; return; }
  $("storage-path").textContent = `${storageInfo.path} · ${gbOf(storageInfo.used_bytes)} GB used · ${gbOf(storageInfo.free_bytes)} GB free on this drive` +
    ((storageInfo.not_moved || []).length ? ` · Not moved (imported in place): ${storageInfo.not_moved.join(", ")}` : "");
  const m = storageInfo.move;
  $("storage-old-row").hidden = !(m && m.state === "switched");
  if (m) {
    $("storage-old-note").textContent = m.proven
      ? `The old copy is still at ${m.from}. macOS started from ${m.to}, so you can delete it.`
      : `The old copy is still at ${m.from}. Start macOS to check the new location; then you can delete it.`;
    $("storage-cleanup").disabled = !m.proven;
    $("storage-cleanup").textContent = typeof m.old_copy_bytes === "number" ? `Delete old copy (${gbOf(m.old_copy_bytes)} GB)` : "Delete old copy";
  }
  $("storage-resume-row").hidden = !(m && ["copying", "copied", "switching"].includes(m.state)) || storageJobId !== null;
  $("storage-rollback").hidden = !(m && ["copying", "copied", "switching"].includes(m.state));
}
async function runStorageJob(path, doneText) {
  storageJobId = 0;
  $("storage-progress").hidden = false; $("storage-stage").textContent = "Starting…"; $("storage-meter").style.width = "0%";
  $("storage-move").disabled = true; $("storage-resume-row").hidden = true;
  let r;
  try {
    r = await apiJob(path, {}, (s, id) => {
      storageJobId = id;
      if (typeof s.percent === "number") $("storage-meter").style.width = `${s.percent}%`;
      if (s.stage) $("storage-stage").textContent = typeof s.percent === "number" ? `${s.stage} · ${s.percent} %` : s.stage;
      $("storage-cancel").hidden = !s.cancellable;
    });
  } catch { r = { ok: false }; }
  storageJobId = null;
  $("storage-progress").hidden = true; $("storage-cancel").hidden = true;
  if (r && (r.cancelled || r.error === "Cancelled.")) toast("Cancelled.");
  else if (!r || r.ok === false) toast((r && r.error) || "The storage change didn't finish.", "bad");
  else toast(doneText(r), "ok");
  await refreshStorage();
}
$("storage-move").onclick = () => runStorageJob("/api/settings/storage/move",
  (r) => `Storage moved to ${r.path}. Start macOS to check it; then you can delete the old copy.`);
$("storage-resume").onclick = () => runStorageJob("/api/settings/storage/move/resume", (r) => `Storage moved to ${r.path || "the new folder"}.`);
$("storage-rollback").onclick = () => {
  if (!confirm("Undo the move? The partial copy is deleted and Quince keeps using the old folder.")) return;
  return runStorageJob("/api/settings/storage/move/rollback", () => "The move was undone. Quince uses the old folder.");
};
$("storage-cleanup").onclick = () => {
  const from = storageInfo && storageInfo.move ? storageInfo.move.from : "the old folder";
  if (!confirm(`Delete the old copy at ${from}? This can't be undone.`)) return;
  return runStorageJob("/api/settings/storage/cleanup", (r) => `Deleted the old copy. ${gbOf(r.freed_bytes || 0)} GB freed.`);
};
$("storage-cancel").onclick = async () => {
  if (!storageJobId) return;
  let r; try { r = await api("/api/jobs/cancel", { method: "POST", json: { id: storageJobId } }); } catch { r = null; }
  if (!r || r.ok === false) toast((r && r.error) || "It can't be cancelled now: Quince is switching to the new folder.", "bad");
};

async function refreshDisk() {
  let d; try { d = await api("/api/settings/disk"); } catch { d = null; }
  diskInfo = d && typeof d.virtual_bytes === "number" ? d : null;
  const input = $("disk-size");
  input.disabled = !diskInfo || diskBusy;
  if (!diskInfo) {
    $("disk-note").textContent = "Growing the disk needs a newer Quince service. It is not available in this build.";
    $("disk-apply").disabled = true; $("disk-warning").hidden = true; $("disk-max").disabled = true;
    return;
  }
  const size = diskInfo.virtual_bytes / GiB, maxGb = Math.floor(diskInfo.max_bytes / GiB);
  // used_bytes is APFS's own figure when macOS reported it ("guest"), else the disk file's size.
  const used = typeof diskInfo.used_bytes === "number" ? diskInfo.used_bytes : diskInfo.file_bytes;
  const where = diskInfo.used_source === "guest" ? "used in macOS" : "used on this computer";
  $("disk-note").textContent = `${gbOf(diskInfo.virtual_bytes)} GB disk · ${gbOf(used)} GB ${where} · ${gbOf(diskInfo.host_free_bytes)} GB free on this drive`;
  $("disk-meter").style.width = `${Math.min(100, (used / diskInfo.virtual_bytes) * 100).toFixed(0)}%`;
  const full = diskInfo.nearly_full ?? used / diskInfo.virtual_bytes >= 0.8;
  const warning = diskInfo.grow_failed ? "macOS couldn't use the new space after 3 starts. Save a diagnostic report on the Developer page."
    : full ? "The macOS disk is 80 % full or more. Grow the disk, or free up space." : "";
  $("disk-warning").hidden = !warning;
  $("disk-warning").textContent = warning;
  input.min = String(Math.floor(size) + 1); input.max = String(maxGb);
  if (!dirty.has("disk-size")) input.value = String(Math.floor(size));
  if (!dirty.has("disk-max")) { $("disk-max").value = String(maxGb); fieldError("disk-max", ""); }
  $("disk-max").disabled = false;
  $("disk-pending").hidden = !diskInfo.grow_pending || !!diskInfo.grow_failed;
  diskUi();
}
function diskUi() {
  if (!diskInfo) return;
  const size = diskInfo.virtual_bytes / GiB, maxGb = Math.floor(diskInfo.max_bytes / GiB);
  const n = Number($("disk-size").value);
  const changed = n !== Math.floor(size);
  const err = !changed ? "" : !Number.isInteger(n) ? "Use a whole number of GB."
    : n <= size ? `Choose a size bigger than ${gbOf(diskInfo.virtual_bytes)} GB. Quince can't make the disk smaller.`
    : n > maxGb ? `Choose at most ${maxGb} GB.` : "";
  fieldError("disk-size", err);
  markDirty("disk-size", changed);
  $("disk-apply").disabled = !changed || !!err || diskBusy;
  $("disk-apply").textContent = diskRunning() ? "Grow disk and restart macOS" : "Grow disk";
}
$("disk-size").addEventListener("input", diskUi);
const diskRunning = () => macosRunning() || !!(diskInfo && diskInfo.running);
// The cap is .wsmacconfig resources.maxDiskSize; wsmacd checks it and it applies at once.
$("disk-max").addEventListener("input", () => markDirty("disk-max", true));
$("disk-max").onchange = async () => {
  const n = Number($("disk-max").value);
  if (!Number.isInteger(n) || n < 1) { fieldError("disk-max", "Use a whole number of GB, 1 or more."); markDirty("disk-max", true); return; }
  const r = await saveConfig("resources.maxDiskSize", `${n}G`);
  if (!r.ok) { fieldError("disk-max", r.error); markDirty("disk-max", true); return; }
  markDirty("disk-max", false);
  await refreshDisk();
};
$("disk-apply").onclick = async () => {
  const n = Number($("disk-size").value), running = diskRunning();
  const ask = running ? `Grow the disk to ${n} GB and restart macOS? Open Mac apps will close. Save your work in them first. The disk can't be made smaller later.`
    : `Grow the disk to ${n} GB? The disk can't be made smaller later.`;
  if (!confirm(ask)) return;
  diskBusy = true; diskUi();
  let r;
  try {
    r = await apiJob("/api/settings/disk", { size_gib: n, restart: running }, (s) => {
      if (s.stage) $("disk-stage").textContent = typeof s.percent === "number" ? `${s.stage} · ${s.percent} %` : s.stage;
    });
  } catch { r = { ok: false }; }
  diskBusy = false; $("disk-stage").textContent = "";
  if (!r || r.ok === false) { fieldError("disk-size", (r && r.error) || "Couldn't grow the disk."); return; }
  markDirty("disk-size", false);
  toast(r.applies === "now" ? `The disk is ${n} GB now.` : "Saved. macOS uses the new space the next time it starts.", "ok");
  await refreshDisk();
  if (r.warn_overcommit) {
    $("disk-warning").hidden = false;
    $("disk-warning").textContent = "The drive could fill up before the disk does. If it fills up, macOS pauses. Free some space on the drive.";
  }
  refreshRuntime();
};

// ---------- macOS version and GPU badge (P3 B1) ----------
// The GPU part comes from reims-ctl's own `graphics` value, never from the version name; any other
// value (or none) gives no GPU part. Version 0 drops the number.
const GPU_TEXT = { "reims-vgpu": "reims Metal", "vmware-svga": "fallback display, no Metal" };
function versionBadge(name, version, graphics) {
  const base = (name || "macOS") + (version ? ` ${version}` : "");
  return Object.hasOwn(GPU_TEXT, graphics) ? `${base} · ${GPU_TEXT[graphics]}` : base;
}
const NO_METAL = "This macOS version runs without Metal acceleration: Mac apps open and draw, more slowly, and apps that need Metal may not start.";

// ---------- updates (0.3.0) ----------
// quinced checks GitHub daily; the bar shows its answer (GET /api/update/status never sends anything). Update runs
// the install job, which verifies the owner's signature and the SHA-256 before anything changes. "Later" hides the
// bar until another version (localStorage).
const UPDATE_DISMISSED = "quince-update-dismissed";
function updateBarState(st, dismissed) {
  if (!st || typeof st !== "object") return "hidden";
  if (st.staged === true) return "staged";
  if (st.available !== true || !st.latest || st.latest === dismissed) return "hidden";
  return st.is_signed === true ? "available" : "unsigned";
}
let updateStatus = null;
function dismissedUpdate() { try { return localStorage.getItem(UPDATE_DISMISSED); } catch { return null; } }
function renderUpdate(st = updateStatus) {
  const kind = updateBarState(st, dismissedUpdate());
  $("update-bar").hidden = kind === "hidden";
  if (kind === "hidden") return;
  const v = st.latest;
  $("update-text").textContent = kind === "staged" ? `${v ? "Quince " + v : "The update"} is ready. Applies when macOS next shuts down.`
    : kind === "unsigned" ? `Quince ${v} is available. It isn't signed, so Quince won't install it: download it from the release page.`
    : `Quince ${v} is available.`;
  if (st.page_url) $("update-notes").setAttribute("href", st.page_url);
  $("update-notes").hidden = !st.page_url;
  $("update-now").hidden = kind !== "available";
  $("update-later").hidden = kind === "staged";
}
async function refreshUpdate() {
  try { updateStatus = await api("/api/update/status"); } catch { return; }
  renderUpdate();
}
$("update-later").onclick = () => {
  try { localStorage.setItem(UPDATE_DISMISSED, updateStatus && updateStatus.latest || ""); } catch {}
  renderUpdate();
};
$("update-now").onclick = async () => {
  const b = $("update-now"), v = updateStatus && updateStatus.latest;
  b.disabled = true;
  $("update-text").textContent = `Downloading and verifying Quince ${v}…`;
  let r; try { r = await apiJob("/api/update/install", {}); } catch { r = null; }
  b.disabled = false;
  if (r && r.ok && r.staged) { updateStatus = { ...updateStatus, staged: true }; renderUpdate(); return; }
  const installed = () => { $("update-text").textContent = `Quince ${v} is installed. Quince restarts with it.`; b.hidden = true; };
  if (r && r.ok) { installed(); return; }
  // The apply restarts quinced, which can take the job's answer with it: the new service's version tells (60 s).
  if (!r || r.error === "Unknown job.") {   // no answer, or a restarted quinced that never ran this job
    for (let i = 0; i < 120; i++) {
      let h = null; try { h = await api("/api/health"); } catch {}
      if (h && h.version === v) { installed(); return; }
      await new Promise((done) => setTimeout(done, 500));
    }
  }
  toast((r && r.error) || "Quince couldn't install the update. Nothing was changed.", "bad");
  renderUpdate();
};
// Settings > General: [update] check (daily | off) and channel (stable | prerelease), saved like any quince.conf key.
bindSwitch("cfg-update-check", refreshWsmacConfig, (on) => saveConfig("update.check", on ? "daily" : "off"), "Couldn't save the setting.");
bindSwitch("cfg-update-prerelease", refreshWsmacConfig, (on) => saveConfig("update.channel", on ? "prerelease" : "stable"), "Couldn't save the setting.");

// ---------- About ----------
// The version is quinced's.
async function refreshAbout() {
  let h; try { h = await api("/api/health"); } catch { return; }
  $("about").textContent = h && h.version ? `Quince ${h.version}` : "Quince";
  try { const vm = await api("/api/vm/status"); if (vm.macos_name) $("about-macos").textContent = versionBadge(vm.macos_name, vm.macos_version, vm.graphics); } catch { /* no status: no line */ }
}

async function refreshUiScale() {
  let r;
  try { r = await api("/api/settings/ui-scale"); } catch { return; }
  $("ui-scale-select").value = r.setting;
  $("ui-scale-note").textContent = "How big Mac apps and their text appear. Auto matches your desktop's display scaling" +
    (r.setting === "auto" ? ` (${r.scale}% on this computer).` : ".");
}
$("ui-scale-select").onchange = async () => {
  const sel = $("ui-scale-select");
  sel.disabled = true;
  try {
    const r = await api("/api/settings/ui-scale", { method: "POST", json: { setting: sel.value === "auto" ? "auto" : Number(sel.value) } });
    if (!r.ok) toast("Couldn't change the size.", "bad");
  } catch { toast("Couldn't change the size.", "bad"); }
  sel.disabled = false;
  refreshUiScale();
};

async function refreshIdleShutdown() {
  let r;
  try { r = await api("/api/settings/idle-shutdown"); } catch { return; }
  setSwitch($("idle-shutdown-toggle"), !!r.enabled);
  if (r.host_mib && r.host_mib <= 8 * 1024 && !r.enabled)
    $("idle-shutdown-note").textContent = "Recommended on this computer: shut macOS down 10 minutes after the last Mac app closes, instead of pausing it. Gives its memory back to Linux; the next app takes longer to open.";
}
bindSwitch("idle-shutdown-toggle", refreshIdleShutdown, (on) => api("/api/settings/idle-shutdown", { method: "POST", json: { enabled: on } }), "Couldn't change the setting.");

// Shared folders (TD-06, spec 9): by default one folder, read-write; others only when the user
// adds them here. Each share is ~/Linux/<name> in macOS. Linux has no whole-drive shares ("/" is
// refused); a whole home folder needs confirm_home (quinced answers 409 needs_confirm first).
const DRIVE_ACCESS = [["off", "Off"], ["ro", "Read only"], ["rw", "Read and write"]];
const SENSITIVE_FOLDER_RW = "This folder is your home folder, a hidden folder in it, or outside it. macOS will be able to change any file in it, including programs and settings.";
let shareList = [];
async function saveShares(list, confirmHome = false) {
  const shares = list.map(({ path, mode }) => ({ path, mode }));
  try {
    let s = await api("/api/shares", { method: "POST", json: confirmHome ? { shares, confirm_home: true } : { shares } });
    if (s.needs_confirm && confirm(s.error)) s = await api("/api/shares", { method: "POST", json: { shares, confirm_home: true } });
    if (!s.ok) { if (!s.needs_confirm) toast(s.error || "Couldn't change the shared folders.", "bad"); }
    else if (s.warning) toast(s.warning);
  } catch { toast("Couldn't change the shared folders.", "bad"); }
  refreshShareDrives();
}
async function refreshShareDrives() {
  let r;
  try { r = await api("/api/shares"); } catch { return; }
  if (!r.ok || !Array.isArray(r.shares)) return;
  shareList = r.shares;
  const rows = r.shares.map((d, i) => {
    const row = document.createElement("div"); row.className = "row";
    const text = document.createElement("div");
    const title = document.createElement("div"); title.className = "row-title";
    title.textContent = d.path;
    const sub = document.createElement("div"); sub.className = "row-sub";
    sub.textContent = d.name ? `In macOS: Linux/${d.name}` : "Not available now";
    text.append(title, sub);
    const sel = document.createElement("select"); sel.className = "drive-access";
    sel.setAttribute("aria-label", `${d.path} in macOS`);
    for (const [value, label] of DRIVE_ACCESS) { const o = document.createElement("option"); o.value = value; o.textContent = label; sel.appendChild(o); }
    sel.value = d.mode;
    sel.onchange = async () => {
      if (sel.value === "rw" && d.warn_write && !confirm(SENSITIVE_FOLDER_RW)) { sel.value = d.mode; return; }
      sel.disabled = true;
      // Off removes the share from the list.
      const next = shareList.map((x, k) => (k === i ? { ...x, mode: sel.value } : x)).filter((x) => x.mode !== "off");
      await saveShares(next);
    };
    row.append(text, sel);
    return row;
  });
  const add = document.createElement("div"); add.className = "row";
  const addFolder = document.createElement("button"); addFolder.className = "btn"; addFolder.textContent = "Add folder…";
  addFolder.onclick = async () => {
    addFolder.disabled = true;
    const res = await apiJob("/api/shares/add-folder");
    // $HOME: quinced asks first (needs_confirm with the picked path); yes sends the list with confirm_home, no picker again.
    if (res && res.needs_confirm) { if (confirm(res.error)) return saveShares([...shareList, { path: res.path, mode: "ro" }], true); }
    else if (res && res.error) toast(res.error, "bad");
    refreshShareDrives();
  };
  add.append(addFolder);
  $("share-drives").replaceChildren(...rows, add);
}

// .wsmacconfig (P6 U3, UI-4, UI-5): each control is one key; wsmacd checks every value and
// answers 400 with the reason. interop.allow is shown, never written (a security boundary,
// file-only). The file is read again when a page opens or the window gets focus, so hand edits
// show; a field with an unsaved edit keeps it and offers the file's value instead.
const CFG_TOGGLES = { "cfg-automount": "automount.enabled", "cfg-hardlinks": "automount.allowHardLinks", "cfg-forwarding": "network.localhostForwarding",
  "cfg-interop": "interop.enabled", "cfg-interop-path": "interop.appendHostPath", "cfg-passwordless-sudo": "user.passwordlessSudo",
  "cfg-kb-translate": "keyboard.translateShortcuts", "cfg-kb-capture": "keyboard.captureSystemKeys" };
const CFG_TEXTS = { "cfg-exclude-ports": "network.excludePorts", "cfg-user-default": "user.default",
  "cfg-proxy-server": "proxy.server", "cfg-proxy-bypass": "proxy.bypass" };
const CFG_WARNING_PAGES = { network: ["network.", "proxy."], interop: ["interop.", "user."], storage: ["automount."], keyboard: ["keyboard", "input."] };
let cfgFile = {};
function portListError(v) {
  if (!v.trim()) return "";
  for (const p of v.split(",").map((s) => s.trim()))
    if (!/^\d+$/.test(p) || Number(p) < 1 || Number(p) > 65535) return `${p || "An empty entry"} is not a port. Use 1 to 65535.`;
  return "";
}
async function refreshWsmacConfig() {
  let r; try { r = await api("/api/settings/wsmacconfig"); } catch { return; }
  if (!r || !r.values) return;
  cfgFile = r.values;
  for (const [id, key] of Object.entries(CFG_TOGGLES)) {
    setSwitch($(id), !!r.values[key]);
    if (r.applies) setBadge(id + "-badge", r.applies[key]);
  }
  for (const [id, key] of Object.entries(CFG_TEXTS)) {
    const v = r.values[key] ?? "";
    if (r.applies) setBadge(id + "-badge", r.applies[key]);
    if (!dirty.has(id)) { $(id).value = v; continue; }
    if ($(id).value.trim() === v) { markDirty(id, false); fieldError(id, ""); continue; }
    const err = $(id + "-error");
    err.textContent = `Changed in the file: ${v || "(empty)"}. `;
    const use = document.createElement("button"); use.type = "button"; use.className = "link"; use.textContent = "Use file value";
    use.onclick = () => { $(id).value = v; markDirty(id, false); fieldError(id, ""); };
    err.appendChild(use);
  }
  refreshKeyboard(r);
  setSwitch($("cfg-update-check"), r.values["update.check"] !== "off");
  setSwitch($("cfg-update-prerelease"), r.values["update.channel"] === "prerelease");
  $("scroll-direction").value = r.values["input.scrollDirection"] || "traditional";
  $("cfg-graphics").value = r.values["runtime.graphics"] || "reims-vgpu";
  if (r.applies) setBadge("cfg-graphics-badge", r.applies["runtime.graphics"]);
  $("cfg-proxy-mode").value = r.values["proxy.mode"];
  $("cfg-proxy-manual").hidden = r.values["proxy.mode"] !== "manual";
  $("cfg-proxy-effective").textContent = r.proxy_effective ? "In effect: " + r.proxy_effective : "";
  $("cfg-interop-allow").textContent = "Allowed: " + ((r.interop_allow || []).join(", ") || "none");
  $("cfg-path").textContent = r.path || "—";
  const warnings = r.warnings || [];
  $("cfg-warnings").textContent = warnings.length ? "Problems in quince.conf, defaults used: " + warnings.join("; ") : "";
  for (const [page, prefixes] of Object.entries(CFG_WARNING_PAGES)) {
    const mine = warnings.filter((w) => prefixes.some((p) => w.startsWith(p)));
    $("cfg-warnings-" + page).textContent = mine.length ? "Problems in quince.conf, defaults used: " + mine.join("; ") : "";
  }
}
// Saves one key: {ok} or {ok:false, error}. A next-start change shows the restart banner.
async function saveConfig(key, value) {
  let r; try { r = await api("/api/settings/wsmacconfig", { method: "POST", json: { key, value } }); } catch { r = null; }
  if (!r || !r.ok) return { ok: false, error: (r && r.error) || "Couldn't save the setting." };
  if (r.applies === "next-start") noteRestart();
  return { ok: true, capture_turned_on: r.capture_turned_on === true };
}
for (const [id, key] of Object.entries(CFG_TOGGLES))
  bindSwitch(id, refreshWsmacConfig, (on) => saveConfig(key, on), "Couldn't save the setting.");
async function saveField(id, key) {
  const el = $(id), value = el.value.trim();
  const local = key === "network.excludePorts" ? portListError(value) : "";
  if (local) { fieldError(id, local); markDirty(id, true); return; }
  el.disabled = true;
  const r = await saveConfig(key, value);
  el.disabled = false;
  if (!r.ok) { fieldError(id, r.error); markDirty(id, true); return; }   // the text stays to fix
  fieldError(id, ""); markDirty(id, false);
  cfgFile[key] = value;
}
for (const [id, key] of Object.entries(CFG_TEXTS)) {
  $(id).addEventListener("input", () => markDirty(id, true));
  $(id).onchange = () => saveField(id, key);
}
$("cfg-open").onclick = async () => {
  let r; try { r = await api("/api/settings/wsmacconfig/open", { method: "POST" }); } catch { r = null; }
  if (!r || !r.ok) toast((r && r.error) || "Couldn't open quince.conf.", "bad");
};
// Graphics mode (runtime.graphics, reims-ctl's own values): applies at the next start.
$("cfg-graphics").onchange = async () => {
  const r = await saveConfig("runtime.graphics", $("cfg-graphics").value);
  if (!r.ok) toast(r.error, "bad");
  await refreshWsmacConfig();
};
$("cfg-proxy-mode").onchange = async () => {
  const r = await saveConfig("proxy.mode", $("cfg-proxy-mode").value);
  if (!r.ok) toast(r.error, "bad");
  await refreshWsmacConfig();
};

// ---------- keyboard (KB-2) ----------
// [keyboard] in .wsmacconfig: a preset, one override per key and two switches (in CFG_TOGGLES).
// wsmacd applies each change at once and sends keyboard_map, what every key sends now; the test
// box shows a key press as macOS gets it from that map.
const KB_KEYS = ["leftCtrl", "rightCtrl", "leftSuper", "rightSuper", "leftAlt", "rightAlt", "capsLock"];
const KB_CODES = { ControlLeft: "leftCtrl", ControlRight: "rightCtrl", MetaLeft: "leftSuper", MetaRight: "rightSuper", OSLeft: "leftSuper",
  OSRight: "rightSuper", AltLeft: "leftAlt", AltRight: "rightAlt", CapsLock: "capsLock" };
const KB_NAMES = { command: "Command", control: "Control", option: "Option", capsLock: "Caps Lock", escape: "Escape", none: "" };
const KB_SHORTCUTS = "CVXZASFWTNQ";   // translateShortcuts: Ctrl plus one of these sends Command
let kbMap = null, kbTranslate = false;
const kbHeld = new Set();
function refreshKeyboard(r) {
  if (!r.keyboard_map) return;   // an older wsmacd
  kbMap = r.keyboard_map;
  kbTranslate = r.values["keyboard.translateShortcuts"] === true;
  $("kb-preset").value = r.values["keyboard.preset"];
  for (const k of KB_KEYS) {
    $("kb-" + k).value = r.values["keyboard." + k] || "default";
    $("kb-" + k + "-now").textContent = kbMap[k] === "none" ? "Sends nothing" : "Sends " + KB_NAMES[kbMap[k]];
  }
}
async function saveKeyboard(key, value) {
  const r = await saveConfig(key, value);
  if (!r.ok) toast(r.error, "bad");
  else if (r.capture_turned_on) toast("Send desktop shortcuts to macOS was turned on for the Mac layout.");   // L-603
  await refreshWsmacConfig();   // the refused value goes back to the file's; the "Sends" text follows
}
$("kb-preset").onchange = () => saveKeyboard("keyboard.preset", $("kb-preset").value);
for (const k of KB_KEYS) $("kb-" + k).onchange = () => saveKeyboard("keyboard." + k, $("kb-" + k).value);
// WSMac B-6 [input] scrollDirection, on this page as Mouse: quinced gives it to the wheel path at once.
$("scroll-direction").onchange = () => saveKeyboard("input.scrollDirection", $("scroll-direction").value);
// The held keys, in press order, as macOS gets them: "Control + C", or "Command + C" when Ctrl+C is
// translated (never with Right Alt down: AltGr is a fake Left Ctrl plus Right Alt).
function kbDescribe(codes) {
  const letter = codes.map((c) => /^Key([A-Z])$/.exec(c)).find(Boolean);
  const translate = kbTranslate && letter && KB_SHORTCUTS.includes(letter[1]) && !codes.includes("AltRight");
  const names = [];
  for (const c of codes) {
    let n;
    if (KB_CODES[c]) {
      const to = kbMap ? kbMap[KB_CODES[c]] : "";
      n = KB_NAMES[to] || "";
      if (translate && to === "control" && /^Control/.test(c)) n = "Command";
    } else if (/^Shift/.test(c)) n = "Shift";
    else if (/^Key[A-Z]$/.test(c)) n = c.slice(3);
    else if (/^Digit\d$/.test(c)) n = c.slice(5);
    else n = c;
    if (n && !names.includes(n)) names.push(n);
  }
  return names.join(" + ");
}
function kbShow() {
  const d = kbDescribe([...kbHeld]);
  $("kb-test-result").textContent = d ? "macOS gets: " + d : "Press a key or a shortcut in the box.";
}
$("kb-test").addEventListener("keydown", (e) => {
  if (e.code === "Tab") { kbHeld.clear(); return; }   // keyboard users leave the box with Tab
  e.preventDefault(); e.stopPropagation();             // no Ctrl+F search, no Escape leaving Settings
  kbHeld.add(e.code);
  kbShow();
});
$("kb-test").addEventListener("keyup", (e) => { kbShow(); kbHeld.delete(e.code); });
$("kb-test").addEventListener("blur", () => { kbHeld.clear(); kbShow(); });

// ---------- ports (UI-6) ----------
// The forwarded ports, read every 3 s while the page shows. A port's switch edits
// network.excludePorts, so it takes effect at the next start (wsmacd has no live stop).
const parsePorts = (v) => String(v || "").split(",").map((s) => Number(s.trim())).filter((n) => Number.isInteger(n) && n > 0);
let portsTimer = 0;
async function refreshPorts() {
  let r; try { r = await api("/api/forwards"); } catch { r = null; }
  const live = r && Array.isArray(r.ports) ? r.ports : [];
  const excluded = parsePorts(cfgFile["network.excludePorts"]);
  const all = [...new Set([...live, ...excluded])].sort((a, b) => a - b);
  $("ports-note").textContent = cfgFile["network.localhostForwarding"] === false
    ? "Localhost forwarding is off. Turn it on in Network."
    : all.length ? "" : "No ports are forwarded now. Start a server in macOS, such as npm run dev, and it shows here.";
  $("ports-list").replaceChildren(...all.map((p) => {
    const row = document.createElement("div"); row.className = "row";
    const text = document.createElement("div");
    const title = document.createElement("div"); title.className = "row-title mono"; title.textContent = `localhost:${p}`;
    const sub = document.createElement("div"); sub.className = "row-sub";
    const off = excluded.includes(p);
    sub.textContent = off && live.includes(p) ? "Excluded. Stops at the next start." : off ? "Not forwarded" : "Forwarded from macOS";
    text.append(title, sub);
    const sw = document.createElement("button");
    sw.type = "button"; sw.className = "switch"; sw.id = `port-${p}`;
    sw.setAttribute("role", "switch"); sw.setAttribute("aria-label", `Forward port ${p}`);
    setSwitch(sw, !off);
    sw.onclick = async () => {
      sw.disabled = true;
      const next = off ? excluded.filter((x) => x !== p) : [...excluded, p].sort((a, b) => a - b);
      const res = await saveConfig("network.excludePorts", next.join(", "));
      if (!res.ok) toast(res.error, "bad");
      await refreshWsmacConfig();
      await refreshPorts();
    };
    row.append(text, sw);
    return row;
  }));
  clearTimeout(portsTimer);
  if (currentPage === "ports") portsTimer = setTimeout(refreshPorts, 3000);
}

// ---------- port rules (B-5) ----------
// Manual rules from [ports] rules: wsmacd checks each one, applies it to the running QEMU at once
// and again at every start. A LAN rule or one to macOS port 22 is confirmed here first.
const LAN_WARNING = "Devices on your network can reach this macOS service. Check your firewall (ufw).";
async function refreshRules(focusIndex) {
  let r; try { r = await api("/api/settings/ports"); } catch { r = null; }
  const rules = r && Array.isArray(r.rules) ? r.rules : [];
  const buttons = [];
  $("rules-list").replaceChildren(...rules.map((rule) => {
    const proto = String(rule.protocol).toUpperCase();
    const row = document.createElement("div"); row.className = "row"; row.id = `rule-${rule.protocol}-${rule.host_port}`;
    const text = document.createElement("div");
    const title = document.createElement("div"); title.className = "row-title mono";
    title.textContent = `${proto} ${rule.host_port} to macOS ${rule.guest_port}`;
    const sub = document.createElement("div"); sub.className = "row-sub";
    sub.textContent = rule.lan ? "Reachable from other devices" : "This PC only";
    text.append(title, sub);
    const rm = document.createElement("button");
    rm.type = "button"; rm.className = "btn"; rm.id = `rule-remove-${rule.protocol}-${rule.host_port}`; rm.textContent = "Remove";
    rm.setAttribute("aria-label", `Remove ${proto} rule for host port ${rule.host_port}`);
    rm.onclick = async () => {
      rm.disabled = true;
      let res; try { res = await api("/api/settings/ports/remove", { method: "POST", json: { protocol: rule.protocol, host_port: rule.host_port } }); } catch { res = null; }
      if (!res || !res.ok) toast((res && res.error) || "Couldn't remove the rule.", "bad");
      await refreshRules(buttons.indexOf(rm));
    };
    buttons.push(rm);
    row.append(text, rm);
    return row;
  }));
  // After a remove, keyboard focus goes to the next Remove button, else back to the form.
  if (focusIndex !== undefined) (buttons[Math.min(focusIndex, buttons.length - 1)] || $("rule-host")).focus();
}
setSwitch($("rule-lan"), false); $("rule-lan-warning").hidden = true;
$("rule-lan").onclick = () => {
  const on = $("rule-lan").getAttribute("aria-checked") !== "true";
  setSwitch($("rule-lan"), on);
  $("rule-lan-warning").hidden = !on;
};
const validPort = (v) => /^\d{1,5}$/.test(v) && Number(v) >= 1 && Number(v) <= 65535;
async function addRule() {
  const host = $("rule-host").value.trim(), guest = $("rule-guest").value.trim();
  if (!validPort(host) || !validPort(guest)) { $("rule-error").textContent = "Ports are numbers from 1 to 65535."; return; }
  const lan = $("rule-lan").getAttribute("aria-checked") === "true";
  const body = { protocol: $("rule-protocol").value === "udp" ? "udp" : "tcp", host_port: Number(host), guest_port: Number(guest), lan };
  const asks = [];
  if (body.guest_port === 22) asks.push(`This opens the macOS SSH server at host port ${host}. Anyone who can reach that port can try to sign in to macOS.`);
  if (lan) asks.push(LAN_WARNING);
  if (asks.length && !confirm(`${asks.join("\n\n")}\n\nAdd this rule?`)) return;
  body.confirm = asks.length > 0;
  $("rule-add").disabled = true;
  let r; try { r = await api("/api/settings/ports/add", { method: "POST", json: body }); } catch { r = null; }
  $("rule-add").disabled = false;
  if (!r || !r.ok) { $("rule-error").textContent = (r && r.error) || "Couldn't add the rule."; return; }
  $("rule-error").textContent = "";
  $("rule-host").value = ""; $("rule-guest").value = "";
  setSwitch($("rule-lan"), false); $("rule-lan-warning").hidden = true;
  toast(r.applies === "now" ? "Rule added." : "Rule saved. It applies when macOS starts.");
  await refreshRules();
}
$("rule-form").addEventListener("submit", (e) => { e.preventDefault(); return addRule(); });

// ---------- macOS instances (P6 U2) ----------
// One row per instance: wsmacd's macOS name and version, its state, the Default badge, and "In use"
// on the instance wsmacd runs now (/api/vm/status "instance") when that is not the default.
// focusName puts focus on that instance's row after the list is drawn again.
let knownVersions = [];
const INSTANCE_STATE = { running: "Running", stopped: "Stopped", paused: "Paused", broken: "Needs repair" };
async function refreshInstances(focusName) {
  let r, v;
  [r, v] = await Promise.all([api("/api/instances").catch(() => null), api("/api/versions").catch(() => null)]);   // each on its own
  if (r && Array.isArray(r.instances)) { state.instanceCount = r.instances.length; state.defaultInstance = r.default; renderInstanceLine(); }
  const versions = v && Array.isArray(v.versions) ? v.versions : [];
  // Each version is a row with its GPU text; "Select" shows the no-Metal note.
  if (versions.length) {
    $("versions-list").replaceChildren(...versions.filter((x) => x && typeof x.slug === "string").map((x) => {
      const row = document.createElement("div");
      row.append(versionBadge(x.name, 0, x.graphics) + (x.supported ? "" : " (not verified)") + " ");
      const b = document.createElement("button"); b.type = "button"; b.className = "btn"; b.id = `pick-version-${x.slug}`;
      b.textContent = "Select"; b.setAttribute("aria-label", `Show details of ${x.name}`);
      b.onclick = () => pickVersion(x);
      row.append(b);
      return row;
    }));
  } else $("versions-list").textContent = "—";
  knownVersions = versions.filter((x) => x && typeof x.slug === "string");
  const sel = $("new-instance-version"), chosen = sel.value;
  sel.replaceChildren(...knownVersions.map((x) => { const o = document.createElement("option"); o.value = x.slug; o.textContent = x.name + (x.supported ? "" : " (not verified)"); return o; }));
  if (chosen) sel.value = chosen;
  if (noInstanceList) return;   // final review I3: quinced without the instance routes (P3): versions and password only
  const list = $("instances-list");
  if (!r || !Array.isArray(r.instances)) { list.textContent = "Couldn't list the macOS instances."; $("instances-note").hidden = true; return; }
  // The default can change only while no macOS runs (wsmacd answers 409 otherwise).
  const running = macosRunning() || r.instances.some((i) => i.state === "running" || i.state === "paused");
  $("instances-note").textContent = "Shut down macOS to change the default instance.";
  $("instances-note").hidden = !running;
  const f = document.activeElement;
  const keep = focusName ? `instance-${focusName}` : f && list.contains(f) ? f.id : "";
  list.replaceChildren(...r.instances.map((i) => {
    const row = document.createElement("div"); row.className = "row"; row.id = `instance-${i.name}`;
    row.setAttribute("tabindex", "-1");   // focus target after a change; not in the Tab order
    const text = document.createElement("div");
    const title = document.createElement("div"); title.className = "row-title"; title.textContent = i.name;
    if (i.name === r.default) { const b = document.createElement("span"); b.className = "badge"; b.textContent = "Default"; title.append(" ", b); }
    const sub = document.createElement("div"); sub.className = "row-sub";
    const macos = versionBadge(i.macos_name, i.macos_version, i.graphics);
    const inUse = state.instance && i.name === state.instance && i.name !== r.default ? " · In use" : "";
    sub.textContent = `${macos} · ${i.ready ? INSTANCE_STATE[i.state] || i.state : "Not set up"}${inUse}`;
    text.append(title, sub);
    const b = document.createElement("button"); b.type = "button"; b.className = "btn"; b.id = `make-default-${i.name}`;
    b.textContent = "Make default";
    b.setAttribute("aria-label", `Make ${i.name} the default instance`);
    b.disabled = i.name === r.default || running;
    b.onclick = async () => {
      b.disabled = true;
      let res; try { res = await api("/api/instances/default", { method: "POST", json: { name: i.name } }); } catch { res = null; }
      const ok = res && res.ok === true;
      toast(ok ? `${i.name} is now the default instance.` : (res && res.error) || "Couldn't change the default instance.", ok ? "" : "bad");
      await refreshInstances(i.name);
      // wsmacd now runs the new default: its app list (L-319) and runtime card follow.
      if (ok) { refreshApps(); refreshRuntime(); }
    };
    row.append(text, b);
    return row;
  }));
  const el = keep && document.getElementById(keep);
  if (el) (el.disabled ? document.getElementById(keep.replace(/^make-default-/, "instance-")) : el).focus();
}

// Picking a version shows its Metal note (L-312) and selects it in the new-instance form.
function pickVersion(x) {
  $("new-instance-version").value = x.slug;
  $("version-note").hidden = x.graphics !== "vmware-svga";
  $("version-note").textContent = NO_METAL;
}

// New instance (P4 V3): POST /api/setup/begin. The name follows quinced's valid_instance_name and must
// not be in GET /api/instances; the licence tick is cleared after every submit, win or lose.
let creating = false;   // M3: Enter submits the form even while the button is disabled
async function newInstance() {
  if (creating) return;
  const name = $("new-instance-name").value, slug = $("new-instance-version").value, accepted = $("new-instance-licence").checked;
  const fail = (m) => { $("new-instance-error").textContent = m; };
  fail("");
  if (!/^[a-z0-9][a-z0-9-]{0,31}$/.test(name)) return fail("Name the instance with up to 32 lowercase letters, digits or hyphens, starting with a letter or digit.");
  const ver = knownVersions.find((x) => x.slug === slug);
  if (!ver) return fail("Choose a macOS version.");
  if (!accepted) return fail("Accept the macOS licence to set up macOS.");
  const b = $("new-instance-start"); b.disabled = true; creating = true;
  try {
    let list; try { list = await api("/api/instances"); } catch { list = null; }
    if (!list || !Array.isArray(list.instances)) return fail("Couldn't check the existing instances.");
    if (list.instances.some((i) => i.name === name)) return fail(`An instance named ${name} already exists.`);
    let r; try { r = await api("/api/setup/begin", { method: "POST", json: { instance: name, macos: slug, license_accepted: true, via: "setup wizard", allow_unsupported: !ver.supported } }); } catch { r = null; }
    if (r && r.ok !== false) { toast(`Setting up ${name}.`); $("new-instance-name").value = ""; refreshInstances(); }
    else fail((r && r.error) || "Couldn't start the setup.");
  } finally { b.disabled = false; creating = false; $("new-instance-licence").checked = false; }
}
$("new-instance").addEventListener("submit", (e) => { e.preventDefault(); return newInstance(); });
$("new-instance-start").onclick = newInstance;

// File access for wsmac (C0, L-314): Quince opens the pane in macOS and reads the result; the user
// turns Full Disk Access for sshd-keygen-wrapper on or off there.
const FILE_ACCESS_TEXT = {
  on: "On. wsmac can read your shared folders.",
  off: "Off. wsmac can't read your shared folders, or the Mac's Desktop, Documents and Downloads.",
  unknown: "Not known now. Start macOS, then select Check.",
};
async function refreshFileAccess() {
  $("file-access-state").textContent = "Checking…";
  let r; try { r = await api("/api/settings/file-access"); } catch { r = null; }
  const state = (r && FILE_ACCESS_TEXT[r.state]) ? r.state : "unknown";
  $("file-access-state").textContent = FILE_ACCESS_TEXT[state];
  $("file-access-open").textContent = state === "on" ? "Turn off in Mac settings" : "Open Mac settings";
}
$("file-access-check").onclick = () => refreshFileAccess();
$("file-access-open").onclick = async () => {
  const b = $("file-access-open"); b.disabled = true;
  const enable = b.textContent !== "Turn off in Mac settings";
  let r; try { r = await api("/api/settings/file-access/open", { method: "POST", json: { enable } }); } catch { r = null; }
  b.disabled = false;
  if (!r || !r.ok) { toast((r && r.error) || "Couldn't open System Settings in macOS.", "bad"); return; }
  $("file-access-state").textContent = r.steps + " Then select Check.";
};

async function refreshAutoStart() {
  try { setSwitch($("auto-start-toggle"), !!(await api("/api/settings/auto-start")).enabled); }
  catch { toast("Couldn't read startup settings.", "bad"); }
}
bindSwitch("auto-start-toggle", refreshAutoStart, (on) => api("/api/settings/auto-start", { method: "POST", json: { enabled: on } }), "Couldn't change startup settings.");
async function refreshClipboard() {
  try { setSwitch($("clipboard-toggle"), !!(await api("/api/settings/clipboard")).enabled); }
  catch { toast("Couldn't read the clipboard setting.", "bad"); }
}
bindSwitch("clipboard-toggle", refreshClipboard, (on) => api("/api/settings/clipboard", { method: "POST", json: { enabled: on } }), "Couldn't change the clipboard setting.");
async function refreshFileAssoc() {
  try { setSwitch($("file-assoc-toggle"), !!(await api("/api/settings/file-associations")).enabled); }
  catch { toast("Couldn't read the file associations setting.", "bad"); }
}
bindSwitch("file-assoc-toggle", refreshFileAssoc, (on) => api("/api/settings/file-associations", { method: "POST", json: { enabled: on } }), "Couldn't change the file associations.");
// P3 D2: the filtered list from quinced (reims-ctl usb attaches); polled every 2 s while the page shows (hot-plug).
// Final review I2: the list is rebuilt only when it changed, keeps keyboard focus on the same device's
// button, and the poll waits while a Connect or Disconnect is in flight (no second attach).
let usbShown = "", usbBusy = false;
async function refreshUsbDevices(quiet) {
  const list = $("usb-devices");
  const say = (text) => { usbShown = ""; list.textContent = text; };
  if (!quiet) say("Looking for USB devices…");
  try {
    const r = await api("/api/usb/devices");
    if (!Array.isArray(r.devices)) { say(r.error || "USB support is unavailable."); return; }
    const shown = JSON.stringify(r.devices.map((d) => [d.id, d.kind, d.vendor, d.product, !!d.attached, d.offered, d.reason, d.refused]));
    if (quiet && shown === usbShown) return;
    if (!r.devices.length) { say("No USB devices found."); return; }
    const focused = document.activeElement && list.contains(document.activeElement) ? document.activeElement.dataset.usbId : undefined;
    list.replaceChildren();
    usbShown = shown;
    for (const d of r.devices) {
      const row = document.createElement("div"); row.className = "row";
      const name = document.createElement("span");
      const hex = (n) => Number(n).toString(16).padStart(4, "0");
      const kinds = { serial: "Serial device (USB-serial, ESP32)", apple: "Apple device", camera: "Camera", audio: "Audio device", "smart card": "Smart card reader", printer: "Printer" };
      const label = `${kinds[d.kind] || "USB device"} ${hex(d.vendor)}:${hex(d.product)}`;
      if (d.refused) {   // U-1: greyed out with the reason, nothing to click
        row.classList.add("refused");
        name.textContent = `${label} · not offered: ${d.refused}`;
        row.append(name); list.appendChild(row);
        continue;
      }
      name.textContent = d.offered === false ? `${label} · ${d.reason}` : label;   // a saved choice Quince no longer offers: Disconnect only
      const button = document.createElement("button"); button.className = "btn";
      button.dataset.usbId = d.id;
      button.textContent = d.attached ? "Disconnect" : "Connect";
      button.setAttribute("aria-label", `${button.textContent} ${label}`);
      button.onclick = async () => {
        if (usbBusy) return;
        usbBusy = true; button.disabled = true;
        try {
          const result = await api(d.attached ? "/api/usb/detach" : "/api/usb/attach", { method: "POST", json: { id: d.id } });
          if (!result.ok) toast(result.error || "Couldn't change USB connection.", "bad");
          else if (result.applies === "next-start") toast(d.attached ? "Disconnected. macOS no longer gets it at its next start." : "Connected. macOS gets it at its next start.");
        } catch { toast("Couldn't change USB connection.", "bad"); }
        usbBusy = false; usbShown = "";   // rebuilt below: the button is enabled again
        await refreshUsbDevices(true);
      };
      row.append(name, button); list.appendChild(row);
      if (d.id === focused) button.focus();
    }
  } catch { say("Couldn't list USB devices."); }
}
$("usb-refresh").onclick = () => refreshUsbDevices();
setInterval(() => { if (currentPage === "devices" && !document.hidden && !absent.has("devices") && !usbBusy) refreshUsbDevices(true); }, 2000);
$("open-shared").onclick = async () => {
  const r = await apiJob("/api/fs/open");
  if (r.ok === false) toast(r.error || "Couldn't open Finder.", "bad");
};
// P6 U4: the saved report's path, then Show in folder (wsmacd shows the file it saved last).
$("export-report").onclick = async () => {
  let r; try { r = await apiJob("/api/diagnostics/export"); } catch { r = null; }
  const ok = !!(r && r.ok);
  $("report-saved").textContent = ok ? `Saved to ${r.path}` : (r && r.error) || "Couldn't save the report.";
  $("report-show").hidden = !ok;
};
$("report-show").onclick = async () => {
  let r; try { r = await api("/api/diagnostics/show", { method: "POST" }); } catch { r = null; }
  if (!r || !r.ok) toast((r && r.error) || "Couldn't open Files.", "bad");
};
$("show-runtime-password").onclick = () => {
  const input = $("runtime-password");
  if (input.type === "text") { input.value = ""; input.type = "password"; $("show-runtime-password").textContent = "Show"; return; }
  if (!host) { $("password-message").textContent = "Open Quince Manager to view the runtime password."; return; }
  host.postMessage("runtime-password:get");
};
$("change-runtime-password").onclick = () => { $("password-change-form").hidden = !$("password-change-form").hidden; };
$("save-runtime-password").onclick = () => {
  const value = $("new-runtime-password").value;
  const message = $("password-message");
  if (value !== $("confirm-runtime-password").value) { message.textContent = "Passwords do not match."; return; }
  if (value.length < 8 || value.length > 128 || !/^[\x20-\x7e]+$/.test(value)) {
    message.textContent = "Use 8–128 standard printable characters."; return;
  }
  if (!host) { message.textContent = "Open Quince Manager to change the password."; return; }
  $("save-runtime-password").disabled = true; message.textContent = "Changing password…";
  host.postMessage("runtime-password:set:" + value);
};
$("add-app").onclick = addApp;
$("empty-add").onclick = addApp;

// ---------- toast ----------
let toastTimer;
function toast(msg, tone = "") {
  const t = $("toast");
  t.hidden = true; void t.offsetWidth;          // restart the entrance animation
  t.textContent = msg; t.dataset.tone = tone; t.hidden = false;
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => (t.hidden = true), tone === "bad" ? 7000 : 4200);
}

// P6 U2: the library names the macOS instance its apps belong to (wsmacd's, /api/vm/status "instance").
// With several instances it says whether that one is the default; the runtime card names it then only.
function renderInstanceLine() {
  const name = state.instance, n = state.instanceCount, def = state.defaultInstance;
  let more = "";
  if (n >= 2) more = (!def || def === name ? " · Default" : ` · Default is ${def}`) + ` · ${n} instances`;
  $("lib-instance").textContent = `macOS instance: ${name}${more}`;
  $("lib-instance").hidden = !name;
  $("rt-instance").textContent = `Instance: ${name}`;
  $("rt-instance").hidden = !name || !(n >= 2);
}

// ---------- polling ----------
async function refreshApps() {
  try { state.apps = await api("/api/apps"); if (!Array.isArray(state.apps)) state.apps = []; } catch { state.apps = []; }
  renderApps();
}
async function refreshRuntime() {
  try {
    const [vm, wins] = await Promise.all([api("/api/vm/status"), api("/api/windows")]);
    const was = state.runtime, wasInstance = state.instance;
    state.runtime = vm.vm_exists === false ? "not_installed" : vm.state;
    state.instance = vm.instance || "";   // the instance wsmacd runs (B-1)
    state.graphics = vm.graphics; state.display = vm.display; state.gpuLost = vm.gpu_lost === true;
    // P6 U2: the list is asked for on a change of name (and by the Instances page); a failed ask is retried on the next poll.
    // shortcut: a default changed with the CLI while wsmacd keeps its instance shows on the next change of name or Instances visit.
    if (state.instance !== wasInstance || state.instanceCount === undefined) { const l = await api("/api/instances").catch(() => null); if (l && Array.isArray(l.instances)) { state.instanceCount = l.instances.length; state.defaultInstance = l.default; } }
    renderInstanceLine();
    renderBanners();
    // States and Make default follow a start or stop; "In use" follows a switch of wsmacd's instance.
    if (currentPage === "instances" && (state.runtime !== was || state.instance !== wasInstance)) refreshInstances();
    state.running = new Set(Array.isArray(wins) ? wins.map((w) => w.title) : []);
    if (vm.macos_name) $("empty-version").textContent = $("rt-version").textContent = versionBadge(vm.macos_name, vm.macos_version, vm.graphics);   // the instance's recorded macOS (L-313) and GPU mode (B1)
    if (vm.ram_mb) {
      const used = vm.working_set_mb || 0;
      $("rt-mem").textContent = used
        ? `${(used / 1024).toFixed(1)} GB in use of ${(vm.ram_mb / 1024).toFixed(0)} GB`
        : `Up to ${(vm.ram_mb / 1024).toFixed(0)} GB while Mac apps are open`;
      $("rt-meter").style.width = `${Math.min(100, (used / vm.ram_mb) * 100).toFixed(0)}%`;
    }
  } catch { state.runtime = "unknown"; }
  if (restartPending && !macosRunning()) clearRestart();   // the next start applies the changes
  if (currentPage === "resources") resourcesUi();
  if (currentPage === "storage") diskUi();
  renderStatus();
  renderApps();
  checkUnconfirmedQuits();
}

// An app asked to quit that macOS did not confirm keeps running (L-117): one notice row per app,
// with Force quit (after a step that says unsaved changes are lost) and Dismiss. A dismissed or
// force-quit app stays hidden even if a poll still lists it.
const doneQuits = new Set();
async function checkUnconfirmedQuits() {
  let list; try { list = await api("/api/apps/quit-unconfirmed"); } catch { return; }
  if (!Array.isArray(list)) return;
  const box = $("quit-notices");
  const shown = list.filter((q) => !doneQuits.has(`${q.pid}:${q.bundle}`));
  const keys = new Set(shown.map((q) => `${q.pid}:${q.bundle}`));
  for (const row of box.querySelectorAll(".quit-row")) if (!keys.has(row.dataset.key)) row.remove();
  for (const q of shown)
    if (!box.querySelectorAll(".quit-row").some((row) => row.dataset.key === `${q.pid}:${q.bundle}`)) box.appendChild(quitRow(q));
  box.hidden = box.querySelectorAll(".quit-row").length === 0;
}

function quitRow(q) {
  const app = (state.apps || []).find((a) => a.id === q.bundle);
  const name = app ? app.name : q.bundle || "A Mac app";
  const row = document.createElement("div");
  row.className = "warn quit-row"; row.dataset.key = `${q.pid}:${q.bundle}`; row.dataset.pid = String(q.pid);
  const text = document.createElement("span"); text.className = "quit-text";
  const actions = document.createElement("span"); actions.className = "quit-actions";
  const show = (message, ...buttons) => {
    text.textContent = message;
    actions.textContent = "";
    for (const [label, fn, primary] of buttons) {
      const b = document.createElement("button"); b.type = "button"; b.className = "btn" + (primary ? " primary" : " quiet");
      b.textContent = label; b.onclick = fn; actions.appendChild(b);
    }
  };
  const close = () => { doneQuits.add(row.dataset.key); row.remove(); $("quit-notices").hidden = $("quit-notices").querySelectorAll(".quit-row").length === 0; };
  const ask = () => show(`${name} didn't confirm it quit. It is still running.`, ["Force quit", confirm], ["Dismiss", close]);
  const confirm = () => {
    show(`Unsaved changes in ${name} will be lost.`, ["Force quit", force, true], ["Cancel", ask]);
    actions.querySelector("button").focus();
  };
  const force = async (event) => {
    event.currentTarget.disabled = true;
    let r; try { r = await api("/api/apps/force-quit", { method: "POST", json: { pid: q.pid } }); } catch { r = null; }
    if (r && r.ok === true) { close(); toast(`${name} was force quit.`, "ok"); return; }
    toast((r && r.error) || `Couldn't force quit ${name}.`, "bad");
    ask();
  };
  ask();
  row.append(text, actions);
  return row;
}

// The runtime's disk speed matters more than anything else. Say so once if it's a hard disk.
async function checkStorage() {
  let s; try { s = await api("/api/system/storage"); } catch { return; }
  if (!s || !s.drive) return;
  $("storage-note").textContent = s.slow
    ? `The runtime is on a hard disk (${s.drive}). Mac apps start much faster from an SSD.`
    : `The runtime is on ${s.drive}${s.bus === "nvme" ? " (NVMe SSD)" : s.bus === "usb" ? " (USB drive)" : ""}.`;
  let seen = false; try { seen = sessionStorage.getItem("wsm-slow-disk") === "1"; } catch {}
  if (s.slow && !seen) {
    toast(`Mac apps are on a hard disk (${s.drive}), so they'll start slowly. An SSD makes them start in seconds.`);
    try { sessionStorage.setItem("wsm-slow-disk", "1"); } catch {}
  }
}

$("free-space").onclick = async () => {
  const r = await api("/api/vm/compact", { method: "POST" }).catch(() => null);
  toast(r && r.ok ? "Quince will free up space the next time no Mac app is open for a few minutes." : "Couldn't schedule that. Try again.", r && r.ok ? "ok" : "bad");
};

applyTheme();
refreshTheme();
refreshApps();
refreshRuntime();
pollInstall();
checkStorage();
setInterval(refreshRuntime, 2500);
refreshUpdate();
setInterval(refreshUpdate, 60000);   // a local read: quinced's daily check fills it
// Pick up App Store registrations even if an automatic job starts and finishes between polls.
setInterval(refreshApps, 10000);

// Deep link: WsmacManager.exe --settings opens #settings; #settings/<page> opens that page.
if ((location.hash || "").startsWith("#settings")) route();

// ---------- Quit Quince (WSMac's tray "Quit completely"; Linux has no tray) ----------
$("quit-quince").onclick = () => {
  if (!confirm("Quit Quince? macOS shuts down and open Mac apps close.")) return;
  host?.postMessage("quit");   // quince-manager stops quinced and closes the window
};

// ---------- pages quinced may not have (older or CLI-only builds): a 404 hides the nav item and page ----------
async function probePages() {
  if (probed) return;
  probed = true;
  for (const [id, path] of [["instances", "/api/instances"], ["devices", "/api/usb/devices"]]) {
    let missing = false;
    try { missing = (await fetch(API + path)).status === 404; } catch {}
    if (!missing) continue;
    if (id === "instances") {   // final review I3: the versions list and the runtime password stay
      noInstanceList = true;
      for (const part of ["instances-list", "instances-note", "instances-cli", "new-instance"]) $(part).hidden = true;
      continue;
    }
    absent.add(id); $("nav-" + id).hidden = true; $("page-" + id).hidden = true;
    const li = $("nav-" + id).closest("li"); if (li) li.hidden = true;
    if (currentPage === id) showSettings("general");
  }
}

// ---------- banners from /api/vm/status ----------
function renderBanners() {
  $("banner-graphics").textContent = "Graphics acceleration is off (CLI-only mode). Mac apps open but draw slowly, and apps that need Metal may not start.";
  $("banner-display").textContent = "Open Quince from your desktop session to show Mac apps.";
  $("banner-graphics").hidden = state.graphics !== "vmware-svga";   // CLI-only mode: no Metal
  $("banner-display").hidden = !(state.display === false && state.launchFailed);   // quinced has no desktop session
  $("banner-gpu-lost-text").textContent = "The graphics device stopped working. Mac windows may show garbage until macOS restarts.";
  $("banner-gpu-lost").hidden = !state.gpuLost;   // P7: reims lost its GPU device; a restart of macOS brings it back
}
