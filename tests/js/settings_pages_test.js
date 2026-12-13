"use strict";
// Pages with their own data (UI-2, UI-6): theme, ports, about, instances, storage, disk and
// resources. Storage and disk use the dynamic-resources API when wsmacd has it, and show their
// controls disabled with a note when it does not. Usage: node settings_pages_test.js <app.js>
const { load, settle, reply, check, done, fire } = require("./fake_dom");
const file = process.argv[2];
const unhandled = [];
process.on("unhandledRejection", (e) => { const s = String(e && e.stack || e); if (!/at renderApps /.test(s)) unhandled.push(s); });
const GiB = 1024 ** 3;

function world(over = {}) {
  const s = {
    vm: "ready", theme: { theme: "system", accent: "system", accent_system: "#0078d4" },
    exclude: "5432", forwards: [3000, 5432], rules: [], posts: [], jobs: {}, nextJob: 1,
    storage: null, disk: null,
    resources: { cpus: 4, memory_mib: 5120, host_cpus: 6, host_mib: 16384, max_cpus: 6, max_mib: 10240, running: true, host_commit_free_mib: 7000 },
    ...over,
  };
  s.fetch = async (url, init = {}) => {
    const path = url.replace(/^https?:\/\/[^/]+/, "");
    const body = init.body ? JSON.parse(init.body) : null;
    if (init.method === "POST") s.posts.push({ path, body });
    const job = (result, extra = {}) => { const id = s.nextJob++; s.jobs[id] = { state: "done", result, ...extra }; return reply({ job: id }, 202); };
    if (path === "/api/apps") return reply([]);
    if (path === "/api/vm/status") return reply({ state: s.vm });
    if (path === "/api/settings/theme" && init.method === "POST") { Object.assign(s.theme, body); return reply({ ok: true }); }
    if (path === "/api/settings/theme") return reply(s.theme);
    if (path === "/api/forwards") return reply({ ports: s.forwards });
    if (path === "/api/settings/ports/add") {
      if ((body.guest_port === 22 || body.lan) && !body.confirm) return reply({ ok: false, needs_confirm: true, error: "Confirm this rule." }, 409);
      if (body.host_port === 17621) return reply({ ok: false, error: "Port 17621 is reserved for Quince's API. Choose another host port." }, 400);
      s.rules.push({ protocol: body.protocol, host_port: body.host_port, guest_port: body.guest_port, lan: !!body.lan });
      return reply({ ok: true, applies: "now" });
    }
    if (path === "/api/settings/ports/remove") { s.rules = s.rules.filter((r) => !(r.protocol === body.protocol && r.host_port === body.host_port)); return reply({ ok: true }); }
    if (path === "/api/settings/ports") return reply({ rules: s.rules });
    if (path === "/api/settings/wsmacconfig" && init.method === "POST") { if (body.key === "network.excludePorts") s.exclude = body.value; return reply({ ok: true, applies: "next-start" }); }
    if (path === "/api/settings/wsmacconfig")
      return reply({ path: "x", values: { "network.excludePorts": s.exclude, "network.localhostForwarding": true, "proxy.mode": "auto" }, interop_allow: [], warnings: [], applies: {} });
    if (path === "/api/instances" && s.noInstances) return reply("Not Found", 404);
    if (path === "/api/usb/devices" && s.noDevices) return reply("Not Found", 404);
    if (path === "/api/instances") return reply({ default: "wsmac-default", instances: [
      { name: "wsmac-default", state: "running", macos: "tahoe", macos_name: "macOS Tahoe", macos_version: 26, ready: true },
      { name: "work", state: "stopped", macos: "sonoma", macos_name: "macOS Sonoma", macos_version: 14, ready: true },
      { name: "imp", state: "stopped", macos: "unknown", macos_name: "macOS (version unknown)", macos_version: 0, ready: true }] });
    if (path === "/api/versions") return reply({ online: false, versions: [{ slug: "tahoe", name: "macOS Tahoe", supported: true }, { slug: "sonoma", name: "macOS Sonoma", supported: false }] });
    if (path === "/api/settings/gpu") return (s.gpuWait || Promise.resolve()).then(() => reply(s.gpu || { gpus: [], selected: "auto" }));
    if (path === "/api/settings/storage") return s.storage ? reply(s.storage) : reply("Not Found", 404);
    if (path === "/api/settings/disk" && init.method === "POST") return job({ ok: true, applies: "now", warn_overcommit: true });
    if (path === "/api/settings/disk") return s.disk ? reply(s.disk) : reply("Not Found", 404);
    if (path === "/api/settings/storage/move") {
      if (s.holdMove) return job({ ok: false, error: "Cancelled." }, { hold: true });
      // The picker's job answers with the move job it started (final review M4); the Manager follows it.
      const picker = s.nextJob++, move = s.nextJob++;
      s.jobs[move] = { state: "done", result: { ok: true, path: "/mnt/data/Quince-Runtime", same_volume: false } };
      s.jobs[picker] = { state: "done", result: { ok: true, job: move } };
      return reply({ job: picker }, 202);
    }
    if (path === "/api/settings/storage/cleanup") return job({ ok: true, freed_bytes: 30 * GiB });
    if (path === "/api/vm/compact") return reply({ ok: true, scheduled: true });
    if (path === "/api/settings/resources" && init.method === "POST") {
      if (s.failRestart && body.restart) return job({ ok: false, error: "Windows has 3 GB of memory free for macOS, which needs 8 GB. Close programs, or choose less memory. macOS was started again with its previous settings.", restored: true });
      return job({ ok: true, restart_needed: s.vm === "ready" && !body.restart, applies: body.restart ? "now" : "next-start" });
    }
    if (path === "/api/settings/resources") return reply({ ...s.resources, running: s.vm === "ready" });
    if (path === "/api/diagnostics/export") return job(s.report || { ok: true, path: "D:/Reports/WSMac-diagnostics-1.txt" });
    if (path === "/api/diagnostics/show") return reply(s.show || { ok: true }, s.show ? 404 : 200);
    if (path === "/api/jobs/cancel") { s.cancelled = body.id; return reply({ ok: true }); }
    if (path.startsWith("/api/jobs?id=")) {
      const j = s.jobs[Number(path.split("=")[1])];
      // A held job runs (with progress) until the test releases it.
      if (j.hold && !s.release) return reply({ id: 1, kind: "storage-move", state: "running", percent: 40, stage: "Copying", cancellable: true });
      return reply(j);
    }
    return reply({});
  };
  return s;
}

(async () => {
  // ---- theme (UI-2): system follows GNOME (the fake prefers dark), accent from GNOME, adjusted to 3:1 on the surfaces ----
  let s = world();
  const messages = [];
  const asked = []; let answer = true;
  let w = load(file, { fetch: s.fetch, expose: ["onAccent"], extra: { confirm: (m) => { asked.push(m); return answer; }, quinceHost: { postMessage: (m) => messages.push(m), addEventListener() {} } } });
  await settle();
  let $ = (id) => w.document.getElementById(id);
  const root = w.document.documentElement;
  await w.ctx.refreshTheme(); await settle();
  check(root.dataset.theme === "dark", "system theme follows GNOME (dark): " + root.dataset.theme);
  const dk = w.ctx.uiAccent("#0078d4", true);
  check(dk !== "#0078d4" && root.style._props["--accent"] === dk && root.style._props["--on-accent"] === w.exposed.onAccent(dk), "GNOME accent lightened on dark, with readable text: " + JSON.stringify(root.style._props));
  check(messages.includes("theme:system") && !messages.includes("theme:dark"), "Follow GNOME: the window is told system, not dark: " + messages);
  $("theme-select").value = "light"; await $("theme-select").onchange(); await settle();
  check(s.posts.some((p) => p.path === "/api/settings/theme" && p.body.theme === "light") && root.dataset.theme === "light", "light theme applied");
  check(messages.at(-1) === "theme:light", "caption follows");
  $("accent-select").value = "#ffb900"; await $("accent-select").onchange(); await settle();
  const lt = w.ctx.uiAccent("#ffb900", false);
  check(lt !== "#ffb900" && root.style._props["--accent"] === lt && root.style._props["--on-accent"] === w.exposed.onAccent(lt), "preset accent darkened on light, with readable text: " + JSON.stringify(root.style._props));
  // Final review M1: back to the GNOME accent, the page asks for it again (it may have changed meanwhile).
  s.theme.accent_system = "#2190a4";
  $("accent-select").value = "system"; await $("accent-select").onchange(); await settle();
  check(root.style._props["--accent"] === w.ctx.uiAccent("#2190a4", false), "GNOME's accent fetched after choosing it: " + root.style._props["--accent"]);
  // Final review I1: Follow GNOME tells the window "system", never a fixed scheme it would then keep.
  $("theme-select").value = "system"; await $("theme-select").onchange(); await settle();
  check(messages.at(-1) === "theme:system", "window follows GNOME again: " + messages.at(-1));
  $("theme-select").value = "light"; await $("theme-select").onchange(); await settle();
  // Style: five colour styles in a labelled select (Orchard first, the default); data-style on the root, none for Orchard.
  const indexHtml = require("fs").readFileSync(require("path").join(require("path").dirname(file), "index.html"), "utf8");
  const sel = (indexHtml.match(/<select id="style-select"[^>]*>[\s\S]*?<\/select>/) || [""])[0];
  check(/aria-labelledby="t-style"/.test(sel) && /aria-describedby="d-style"/.test(sel) && /id="t-style">Style</.test(indexHtml) && /id="d-style">[^<]{10,}</.test(indexHtml), "Style select is labelled and described");
  check(JSON.stringify([...sel.matchAll(/<option value="([^"]+)">([^<]+)</g)].map((m) => m[1] + ":" + m[2])) ===
    JSON.stringify(["orchard:Orchard", "pear:Pear", "graphite:Graphite", "evergreen:Evergreen", "high-contrast:High contrast"]), "five styles: " + sel);
  await w.ctx.refreshTheme(); await settle();
  check(root.dataset.style === undefined && $("style-select").value === "orchard", "no style field: Orchard, no data-style: " + root.dataset.style);
  s.theme.style = "pear";
  await w.ctx.refreshTheme(); await settle();
  check(root.dataset.style === "pear" && $("style-select").value === "pear" && root.dataset.theme === "light", "the stored style applies: " + root.dataset.style);
  $("style-select").value = "graphite"; await $("style-select").onchange(); await settle();
  check(s.posts.some((p) => p.path === "/api/settings/theme" && p.body.style === "graphite") && root.dataset.style === "graphite", "Style select saves and applies now");
  check(!("--accent" in root.style._props), "a style keeps its own accent over GNOME's: " + root.style._props["--accent"]);
  $("accent-select").value = "#ffb900"; await $("accent-select").onchange(); await settle();
  check(root.style._props["--accent"] === w.ctx.uiAccent("#ffb900", false, "graphite") && root.dataset.style === "graphite", "a preset accent overrides the style's, fitted to its surfaces: " + root.style._props["--accent"]);
  $("accent-select").value = "system"; await $("accent-select").onchange(); await settle();
  $("style-select").value = "orchard"; await $("style-select").onchange(); await settle();
  check(root.dataset.style === undefined && root.style._props["--accent"] === w.ctx.uiAccent("#2190a4", false), "Orchard removes data-style and takes GNOME's accent again: " + root.dataset.style);

  // ---- ports (UI-6): forwarded and excluded ports, a switch edits excludePorts ----
  w.ctx.location.hash = "#settings/ports"; fire(w.ctx, "hashchange"); await settle();
  check($("port-3000").getAttribute("aria-checked") === "true" && $("port-5432").getAttribute("aria-checked") === "false", "3000 on, 5432 excluded");
  check($("port-3000").getAttribute("aria-label") === "Forward port 3000", "port switch name");
  await $("port-3000").click(); await settle();
  check(s.posts.some((p) => p.body && p.body.key === "network.excludePorts" && p.body.value === "3000, 5432"), "turning 3000 off excludes it: " + s.exclude);
  check($("restart-banner").hidden === false, "port change shows the restart banner");
  await $("port-5432").click(); await settle();
  check(s.exclude === "3000", "turning 5432 on removes it: " + s.exclude);
  s.forwards = []; s.exclude = "";
  await w.ctx.refreshWsmacConfig(); await w.ctx.refreshPorts(); await settle();
  check($("ports-note").textContent.startsWith("No ports are forwarded now."), "empty ports note");

  // ---- port rules (B-5): add, LAN switch and its warning, confirm for LAN and guest 22, remove ----
  {
    const html = require("fs").readFileSync(require("path").join(require("path").dirname(file), "index.html"), "utf8");
    check(html.includes("Devices on your network can reach this macOS service"), "LAN warning text in the page");
    check(/Check your firewall \(ufw\)/.test(html) && !/Windows Firewall|allow Quince.s runtime/.test(html), "LAN warning names ufw");
    check(html.includes("NAT (QEMU user network)") && html.includes("Mirrored mode is not available"), "Network page mode line");
    const asked = [];
    let answer = true;
    const s3 = world();
    const w3 = load(file, { fetch: s3.fetch, extra: { confirm: (m) => { asked.push(m); return answer; } } });
    await settle();
    const $3 = (id) => w3.document.getElementById(id);
    w3.ctx.location.hash = "#settings/ports"; fire(w3.ctx, "hashchange"); await settle();
    check($3("rules-list").children.length === 0, "no rules at first");
    check($3("rule-lan").getAttribute("aria-checked") === "false" && $3("rule-lan-warning").hidden === true, "LAN off, no warning");
    const submit = async () => { await Promise.all(fire($3("rule-form"), "submit")); await settle(); };
    const adds = () => s3.posts.filter((p) => p.path === "/api/settings/ports/add");
    // A plain TCP rule: no question, saved, listed with a named Remove button.
    $3("rule-host").value = "8080"; $3("rule-guest").value = "80";
    await submit();
    check(asked.length === 0, "no confirm for a localhost rule");
    check(JSON.stringify(adds().at(-1).body) === JSON.stringify({ protocol: "tcp", host_port: 8080, guest_port: 80, lan: false, confirm: false }), "add body: " + JSON.stringify(adds().at(-1)));
    check($3("rule-remove-tcp-8080").getAttribute("aria-label") === "Remove TCP rule for host port 8080", "remove button name");
    check($3("rule-tcp-8080").textContent.includes("This PC only"), "row says loopback: " + $3("rule-tcp-8080").textContent);
    check($3("rule-host").value === "" && $3("rule-guest").value === "", "form cleared");
    // Bad ports are caught before any request.
    $3("rule-host").value = "70000"; $3("rule-guest").value = "80";
    await submit();
    check($3("rule-error").textContent === "Ports are numbers from 1 to 65535." && adds().length === 1, "local port check: " + $3("rule-error").textContent);
    // LAN: the switch shows the warning, and adding asks first; No sends nothing.
    await $3("rule-lan").click();
    check($3("rule-lan").getAttribute("aria-checked") === "true" && $3("rule-lan-warning").hidden === false, "LAN on shows the warning");
    $3("rule-protocol").value = "udp"; $3("rule-host").value = "5000"; $3("rule-guest").value = "5000";
    answer = false;
    await submit();
    check(asked.length === 1 && asked[0].includes("Devices on your network can reach this macOS service") && adds().length === 1, "LAN asks, No keeps it out");
    answer = true;
    await submit();
    check(adds().at(-1).body.lan === true && adds().at(-1).body.confirm === true && adds().at(-1).body.protocol === "udp", "LAN rule sent with confirm");
    check($3("rule-udp-5000").textContent.includes("Reachable from other devices"), "LAN row: " + $3("rule-udp-5000").textContent);
    check($3("rule-lan").getAttribute("aria-checked") === "false" && $3("rule-lan-warning").hidden === true, "LAN switch back off after adding");
    // Guest port 22 asks too (SSH).
    $3("rule-protocol").value = "tcp"; $3("rule-host").value = "2222"; $3("rule-guest").value = "22";
    await submit();
    check(asked.length === 3 && asked[2].includes("SSH") && adds().at(-1).body.confirm === true, "guest 22 asks: " + asked[2]);
    // wsmacd's refusal is shown next to the form.
    $3("rule-host").value = "17621"; $3("rule-guest").value = "80";
    await submit();
    check($3("rule-error").textContent === "Port 17621 is reserved for Quince's API. Choose another host port.", "server refusal shown: " + $3("rule-error").textContent);
    // Remove: sent, row gone, focus stays in the list or the form.
    await $3("rule-remove-tcp-8080").click(); await settle();
    check(s3.posts.some((p) => p.path === "/api/settings/ports/remove" && p.body.protocol === "tcp" && p.body.host_port === 8080), "remove sent");
    check(!s3.rules.some((r) => r.host_port === 8080) && $3("rules-list").children.length === 2, "row removed");
    check(w3.document.activeElement && w3.document.activeElement.id.startsWith("rule-"), "focus kept: " + (w3.document.activeElement && w3.document.activeElement.id));
  }

  // ---- instances: default badge, Make default disabled while macOS runs ----
  await w.ctx.refreshRuntime().catch(() => {}); await w.ctx.refreshInstances(); await settle();
  check($("instance-work").textContent.includes("macOS Sonoma"), "instance row: " + $("instance-work").textContent);
  // L-320: an import whose export named no known version is not shown as Tahoe or as a bare slug.
  check($("instance-imp").textContent.includes("macOS (version unknown)"), "unknown instance row: " + $("instance-imp").textContent);
  check($("make-default-work").disabled === true && $("make-default-wsmac-default").disabled === true, "Make default disabled while running / for the default");
  check($("versions-list").children.map((r) => r.textContent).join("|") === "macOS Tahoe Select|macOS Sonoma (not verified) Select", "versions: " + $("versions-list").textContent);

  // ---- L-322: the Graphics row shows at once, as loading, while reims-ctl lists the GPUs (over 1.5 s) ----
  $("gpu-row").hidden = true;   // as index.html has it
  let release;
  s.gpuWait = new Promise((r) => { release = r; });
  s.gpu = { gpus: [{ index: 1, name: "NVIDIA GeForce GTX 1050 Ti" }, { index: 2, name: "Intel UHD Graphics 630" }], selected: "auto" };
  const gpuDone = w.ctx.refreshGpu();
  check($("gpu-row").hidden === false && $("gpu-choice").disabled === true && $("gpu-choice").textContent === "Loading the GPUsâ€¦",
    "Graphics row loading at once: " + $("gpu-choice").textContent);
  release(); await gpuDone; await settle();
  check($("gpu-row").hidden === false && $("gpu-choice").disabled === false && $("gpu-choice").children.length === 3, "Graphics row filled");
  s.gpuWait = null; s.gpu = { gpus: [{ index: 1, name: "NVIDIA GeForce GTX 1050 Ti" }], selected: "auto" };
  await w.ctx.refreshGpu(); await settle();
  check($("gpu-row").hidden === true, "one GPU: no Graphics row");
  s.gpuWait = new Promise((r) => { release = r; });
  const again = w.ctx.refreshGpu();
  check($("gpu-row").hidden === true, "a known single GPU does not show the loading row again");
  release(); await again; await settle();

  // ---- storage and disk without the dynamic-resources API: disabled with a note ----
  await w.ctx.refreshStorage(); await w.ctx.refreshDisk(); await settle();
  check($("storage-move").disabled === true && $("storage-unavailable").hidden === false, "move disabled with a note");
  check($("disk-size").disabled === true && $("disk-apply").disabled === true && /not available in this build/.test($("disk-note").textContent), "disk disabled: " + $("disk-note").textContent);

  // ---- resources: two buttons while running; restart asks first ----
  await w.ctx.refreshResources(); await settle();
  check($("res-memory").value === "5" && $("res-cpus").value === "4" && $("res-memory").max === "10", "resource values in GB");
  check($("res-save").disabled === true, "nothing to save yet");
  $("res-memory").value = "8"; fire($("res-memory"), "input");
  check($("res-save").disabled === false && $("res-restart").hidden === false && $("res-save").textContent === "Save for next start", "two buttons while running");
  $("res-memory").value = "12"; fire($("res-memory"), "input");
  check($("res-memory-error").textContent === "Choose between 4 and 10 GB." && $("res-save").disabled === true, "range error: " + $("res-memory-error").textContent);
  $("res-memory").value = "8"; fire($("res-memory"), "input");
  await $("res-save").click(); await settle();
  check(s.posts.some((p) => p.path === "/api/settings/resources" && p.body.memory_mib === 8192 && p.body.restart === false), "saved for next start");
  check($("restart-banner").hidden === false, "banner after a next-start resource change");
  $("res-cpus").value = "6"; fire($("res-cpus"), "input");
  await $("res-restart").click(); await settle();
  check(s.posts.some((p) => p.path === "/api/settings/resources" && p.body.cpus === 6 && p.body.restart === true), "saved with restart");
  check(s.posts.filter((p) => p.path === "/api/vm/stop").length === 0, "wsmacd restarts macOS itself; the Manager does not");
  // restored: a restart that could not use the new values; macOS runs again on the old ones.
  s.failRestart = true;
  await w.ctx.refreshResources(); await settle();
  $("res-memory").value = "8"; fire($("res-memory"), "input");
  await $("res-restart").click(); await settle();
  check(/previous settings/.test($("toast").textContent) && $("toast").dataset.tone === "bad", "restored failure shown: " + $("toast").textContent);
  s.failRestart = false;
  s.resources.host_commit_free_mib = 6000;
  await w.ctx.refreshResources(); await settle();
  $("res-memory").value = "6"; fire($("res-memory"), "input");
  check(/This computer has 5.9 GB free now/.test($("res-commit-warning").textContent), "commit warning: " + $("res-commit-warning").textContent);
  s.vm = "stopped"; await w.ctx.refreshRuntime().catch(() => {}); await w.ctx.refreshResources(); await settle();
  $("res-memory").value = "6"; fire($("res-memory"), "input");
  check($("res-restart").hidden === true && $("res-save").textContent === "Save", "one Save button while stopped");

  // ---- storage and disk with the API ----
  s = world({
    vm: "stopped",
    storage: { path: "/home/u/.local/share/quince/runtime/reims-ctl", used_bytes: 60 * GiB, free_bytes: 200 * GiB, fs: "ext4", move: null, not_moved: [] },
    disk: { ok: true, instance: "wsmac-default", virtual_bytes: 64 * GiB, file_bytes: 41 * GiB, used_bytes: 52 * GiB, used_source: "guest",
            nearly_full: true, host_free_bytes: 200 * GiB, max_bytes: 2048 * GiB, running: false, grow_pending: false, grow_failed: false },
  });
  const asks = [];
  w = load(file, { fetch: s.fetch, extra: { confirm: (m) => { asks.push(m); return true; } } });
  await settle();
  $ = (id) => w.document.getElementById(id);
  await w.ctx.refreshRuntime().catch(() => {}); await w.ctx.refreshStorage(); await w.ctx.refreshDisk(); await settle();
  check($("storage-unavailable").hidden === true && $("storage-move").disabled === false, "move available while stopped");
  check($("storage-path").textContent.startsWith("/home/u/.local/share/quince/runtime/reims-ctl · 60 GB used · 200 GB free on this drive"), "location shown: " + $("storage-path").textContent);
  const html = require("fs").readFileSync(require("path").join(require("path").dirname(file), "index.html"), "utf8");
  check(/id="storage-move-note">[^<]*another internal drive[^<]*The old copy stays until you delete it/.test(html), "move note states the owner's rules");
  check($("disk-warning").hidden === false && /80 %/.test($("disk-warning").textContent), "80 % warning from nearly_full");
  check(/52 GB used in macOS/.test($("disk-note").textContent), "guest use shown: " + $("disk-note").textContent);
  check($("disk-size").min === "65" && $("disk-size").max === "2048" && $("disk-max").value === "2048", "disk limits and cap shown");
  // disk_cap_saves: the cap is .wsmacconfig resources.maxDiskSize (owner: 2 TiB by default, user-changeable).
  $("disk-max").value = "4096"; await $("disk-max").onchange(); await settle();
  check(s.posts.some((p) => p.body && p.body.key === "resources.maxDiskSize" && p.body.value === "4096G"), "cap saved as 4096G");
  $("disk-max").value = "0"; await $("disk-max").onchange(); await settle();
  check($("disk-max-error").textContent === "Use a whole number of GB, 1 or more." && !s.posts.some((p) => p.body && p.body.value === "0G"), "bad cap refused before POST");
  $("disk-max").value = "2048"; await $("disk-max").onchange(); await settle();
  check($("disk-apply").disabled === true, "grow disabled until a bigger size");
  $("disk-size").value = "60"; fire($("disk-size"), "input");
  check(/bigger than 64 GB/.test($("disk-size-error").textContent) && $("disk-apply").disabled === true, "no shrink: " + $("disk-size-error").textContent);
  $("disk-size").value = "128"; fire($("disk-size"), "input");
  check($("disk-apply").disabled === false && $("disk-apply").textContent === "Grow disk", "grow enabled, stopped label");
  await $("disk-apply").click(); await settle();
  check(s.posts.some((p) => p.path === "/api/settings/disk" && p.body.size_gib === 128 && p.body.restart === false), "grow posted");
  check(/drive could fill up/.test($("disk-warning").textContent) && $("disk-warning").hidden === false, "overcommit warning: " + $("disk-warning").textContent);
  // move_cancel: progress and Cancel while the job is cancellable; a cancelled move is no error.
  s.holdMove = true; s.release = false;
  const moving = $("storage-move").click(); await settle();
  check($("storage-progress").hidden === false && $("storage-stage").textContent === "Copying · 40 %" && $("storage-cancel").hidden === false, "progress and cancel shown");
  await $("storage-cancel").click(); await settle();
  check(typeof s.cancelled === "number" && s.cancelled > 0, "cancel posted with the job id: " + s.cancelled);
  s.release = true; await moving; await settle();
  check($("toast").textContent === "Cancelled." && $("toast").dataset.tone !== "bad" && $("storage-progress").hidden === true, "cancelled quietly");
  s.holdMove = false;
  await $("storage-move").click(); await settle();
  check(s.posts.some((p) => p.path === "/api/settings/storage/move"), "move started");
  check(/Storage moved to \/mnt\/data\/Quince-Runtime\./.test($("toast").textContent), "move done: " + $("toast").textContent);
  s.storage.move = { state: "switched", from: "/home/u/.local/share/quince/runtime/reims-ctl", to: "/mnt/data/Quince-Runtime", proven: false, old_copy_bytes: 30 * GiB };
  await w.ctx.refreshStorage(); await settle();
  check($("storage-old-row").hidden === false && $("storage-cleanup").disabled === true && /Start macOS/.test($("storage-old-note").textContent), "delete waits for a good start: " + $("storage-old-note").textContent);
  s.storage.move.proven = true;
  await w.ctx.refreshStorage(); await settle();
  check($("storage-cleanup").disabled === false && $("storage-cleanup").textContent === "Delete old copy (30 GB)" && /\/home\/u\/.local\/share\/quince\/runtime\/reims-ctl/.test($("storage-old-note").textContent), "old copy kept and offered");
  await $("storage-cleanup").click(); await settle();
  check(asks.some((m) => /can't be undone/.test(m)) && s.posts.some((p) => p.path === "/api/settings/storage/cleanup"), "delete asks, then cleans up");
  // Free up space: scheduled with wsmacd for the next idle time.
  await $("free-space").click(); await settle();
  check(s.posts.some((p) => p.path === "/api/vm/compact") && /free up space the next time no Mac app is open/.test($("toast").textContent), "free up space scheduled: " + $("toast").textContent);
  // disk_running_from_route: the selected instance runs although the Manager has not polled yet.
  s.disk.running = true;
  await w.ctx.refreshDisk(); await settle();
  check($("disk-apply").textContent === "Grow disk and restart macOS", "label from the disk route's running");
  s.disk.running = false;
  s.vm = "ready"; await w.ctx.refreshRuntime().catch(() => {}); await w.ctx.refreshStorage(); await w.ctx.refreshDisk(); await settle();
  check($("storage-move").disabled === true && $("storage-move-hint").textContent === "Shut down macOS first.", "move needs macOS stopped");
  check($("disk-apply").textContent === "Grow disk and restart macOS", "running label");
  s.disk.grow_failed = true; s.disk.nearly_full = false;
  await w.ctx.refreshDisk(); await settle();
  check(/couldn't use the new space/.test($("disk-warning").textContent) && $("disk-warning").hidden === false, "grow failure shown: " + $("disk-warning").textContent);

  // ---- P6 U4: diagnostic report from Settings: the saved path, then Show in folder ----
  $("report-show").hidden = true;   // as index.html has it
  await $("export-report").click(); await settle();
  check($("report-saved").textContent === "Saved to D:/Reports/WSMac-diagnostics-1.txt", "saved path: " + $("report-saved").textContent);
  check($("report-show").hidden === false, "Show in folder offered after saving");
  await $("report-show").click(); await settle();
  check(s.posts.some((p) => p.path === "/api/diagnostics/show"), "Show in folder asks wsmacd (no path sent)");
  check(!s.posts.some((p) => p.path === "/api/diagnostics/show" && p.body && Object.keys(p.body).length), "no path in the show request");
  s.show = { ok: false, error: "Save a diagnostic report first." };
  await $("report-show").click(); await settle();
  check($("toast").textContent === "Save a diagnostic report first.", "show error toasted: " + $("toast").textContent);
  s.report = { ok: false, error: "Couldn't write the report." };
  await $("export-report").click(); await settle();
  check($("report-saved").textContent === "Couldn't write the report." && $("report-show").hidden === true, "failed save: error, no Show in folder");

  // ---- P3 M3: Quit Quince asks first, then posts the bridge message `quit` once ----
  const qmsgs = [], qasked = []; let qanswer = false;
  const wq = load(file, { fetch: world().fetch, extra: { confirm: (m) => { qasked.push(m); return qanswer; }, quinceHost: { postMessage: (m) => qmsgs.push(m), addEventListener() {} } } });
  await settle();
  const quits = () => qmsgs.filter((m) => m === "quit").length;
  await wq.document.getElementById("quit-quince").click(); await settle();
  check(quits() === 0 && qasked.at(-1) === "Quit Quince? macOS shuts down and open Mac apps close.", "a cancelled confirm posts nothing: " + qasked.at(-1));
  qanswer = true; await wq.document.getElementById("quit-quince").click(); await settle();
  check(quits() === 1, "Quit Quince posts exactly one `quit`: " + quits());

  // ---- P3 M3: Instances and Devices are probed when Settings opens; a 404 hides the Devices nav item and page.
  // Final review I3: without /api/instances only the instance list goes; versions and the runtime password stay. ----
  for (const [noInst, noDev] of [[true, true], [false, false]]) {
    const s2 = world({ noInstances: noInst, noDevices: noDev });
    const w2 = load(file, { fetch: s2.fetch, extra: { quinceHost: { postMessage() {}, addEventListener() {} } } });
    await settle();
    await w2.ctx.document.getElementById("open-settings").click(); await settle();
    const d = w2.document;
    check(d.getElementById("nav-instances").hidden === false && d.getElementById("instances-list").hidden === noInst &&
          d.getElementById("instances-cli").hidden === noInst, "Instances page kept, its list hidden=" + noInst);
    if (noInst) {
      w2.ctx.location.hash = "#settings/instances"; fire(w2.ctx, "hashchange"); await settle();
      check(d.getElementById("page-instances").hidden === false && d.getElementById("versions-list").textContent.includes("macOS Tahoe"), "versions still listed: " + d.getElementById("versions-list").textContent);
      d.getElementById("settings-search").value = "usb"; fire(d.getElementById("settings-search"), "input");
      check(d.getElementById("search-empty").hidden === false, "a hit only on the hidden Devices page counts as no result");
    }
    check(d.getElementById("nav-devices").hidden === noDev, "Devices nav hidden=" + noDev);
  }

  // ---- P3 D2: Devices lists the filtered USB devices, attaches by id, and refreshes every 2 s while shown ----
  {
    const u = world();
    let usb = [{ id: "3-p2-4776", kind: "apple", vendor: 0x05ac, product: 0x12a8, attached: false }];
    let usbGate = null;   // set: attach and detach wait for it
    const base = u.fetch;
    u.fetch = async (url, init = {}) => {
      const path = url.replace(/^https?:\/\/[^/]+/, "");
      if (path === "/api/usb/devices") return reply({ ok: true, devices: usb });
      if (path === "/api/usb/attach" || path === "/api/usb/detach") {
        const body = JSON.parse(init.body); u.posts.push({ path, body });
        if (usbGate) await usbGate;
        if (body.id === "chosen-046d:c31c" && path === "/api/usb/detach") { usb = []; return reply({ ok: true, applies: "next-start" }); }
        if (body.id !== "3-p2-4776") return reply({ ok: false, error: "No such USB device. Refresh the list." }, 404);
        usb[0].attached = path === "/api/usb/attach";
        return reply({ ok: true, applies: "next-start" });
      }
      return base(url, init);
    };
    const ticks = [];
    const wu = load(file, { fetch: u.fetch, extra: { setInterval: (fn, ms) => { ticks.push([fn, ms]); return 0; }, quinceHost: { postMessage() {}, addEventListener() {} } } });
    await settle();
    const $u = (id) => wu.document.getElementById(id);
    wu.ctx.location.hash = "#settings/devices"; fire(wu.ctx, "hashchange"); await settle();
    const rows = () => $u("usb-devices").children;
    check(rows().length === 1 && rows()[0].children[0].textContent.includes("Apple device") && rows()[0].children[0].textContent.includes("05ac:12a8"), "iPhone listed: " + $u("usb-devices").textContent);
    const btn = rows()[0].children[1];
    check(btn.textContent === "Connect" && btn.getAttribute("aria-label") === "Connect Apple device 05ac:12a8", "Connect button and its name");
    await btn.click(); await settle();
    check(u.posts.some((p) => p.path === "/api/usb/attach" && JSON.stringify(p.body) === '{"id":"3-p2-4776"}'), "attach posts only the id");
    check(rows()[0].children[1].textContent === "Disconnect" && /next start/.test($u("toast").textContent), "attached, applies next start: " + $u("toast").textContent);
    // Hot-plug: a 2 s poll while the page is shown; a new device appears without a click.
    const poll = ticks.find(([, ms]) => ms === 2000);
    check(!!poll, "a 2 s poll is set");
    usb = [...usb, { id: "3-p1-60000", kind: "serial", vendor: 0x10c4, product: 0xea60, attached: false }];
    await poll[0](); await settle();
    check(rows().length === 2 && rows()[1].children[0].textContent.includes("10c4:ea60"), "poll refreshed the list");
    // Final review I2: an unchanged list is not rebuilt (focus stays on the same button); a changed one keeps
    // focus on the same device's button; the poll waits while a Connect is in flight, and a second click waits too.
    const kept = rows()[0].children[1];
    kept.focus();
    await poll[0](); await settle();
    check(rows()[0].children[1] === kept && wu.document.activeElement === kept, "unchanged list: same button, still focused");
    usb = [...usb, { id: "3-p3-1", kind: "bluetooth", vendor: 0x0a12, product: 0x0001, attached: false }];
    await poll[0](); await settle();
    check(rows().length === 3 && wu.document.activeElement === rows()[0].children[1] && rows()[0].children[1].dataset.usbId === "3-p2-4776",
          "changed list: focus kept on the same device");
    let release;
    usbGate = new Promise((r) => (release = r));
    const sent = () => u.posts.filter((p) => p.path === "/api/usb/attach" || p.path === "/api/usb/detach").length;
    const before = sent();
    const busyBtn = rows()[1].children[1];
    const pending = busyBtn.click(); await settle();
    usb = usb.slice(0, 2);
    await poll[0](); await settle();
    check(rows().length === 3 && rows()[1].children[1] === busyBtn && busyBtn.disabled, "no rebuild while the attach is in flight");
    await rows()[2].children[1].click(); await settle();
    check(sent() === before + 1, "a second click waits for the first: " + (sent() - before));
    release(); usbGate = null; await pending; await settle();
    check(rows().length === 2 && !rows()[1].children[1].disabled, "rebuilt after it answered");
    wu.ctx.location.hash = "#settings/general"; fire(wu.ctx, "hashchange"); await settle();
    usb = [];
    await poll[0](); await settle();
    check(rows().length === 2, "no refresh while another page is shown");
    // Review I1: a saved choice Quince doesn't offer (here unplugged) is listed with its reason and can be disconnected.
    usb = [{ id: "chosen-046d:c31c", kind: "", vendor: 0x046d, product: 0xc31c, attached: true, offered: false, reason: "not plugged in" }];
    wu.ctx.location.hash = "#settings/devices"; fire(wu.ctx, "hashchange"); await settle();
    check(rows().length === 1 && rows()[0].children[0].textContent === "USB device 046d:c31c · not plugged in", "saved choice row: " + $u("usb-devices").textContent);
    check(rows()[0].children[1].textContent === "Disconnect", "a saved choice can be disconnected");
    await rows()[0].children[1].click(); await settle();
    check(u.posts.at(-1).path === "/api/usb/detach" && u.posts.at(-1).body.id === "chosen-046d:c31c", "detach posts the choice's id");
    // U-1: a refused device is listed greyed out with its reason, and has no Connect button.
    usb = [{ id: "3-p3-1552", kind: "", vendor: 0x05e3, product: 0x0610, attached: false, offered: false, refused: "it is a USB hub" }];
    await poll[0](); await settle();
    check(rows().length === 1 && rows()[0].children.length === 1 && rows()[0].className.includes("refused"), "refused row has no button: " + $u("usb-devices").textContent);
    check(rows()[0].children[0].textContent === "USB device 05e3:0610 · not offered: it is a USB hub", "refused row says why: " + rows()[0].children[0].textContent);
  }

  // ---- P3 M3: banners from /api/vm/status ----
  const s3 = world();
  const base = s3.fetch;
  const vm3 = { state: "ready", graphics: "vmware-svga", display: false };
  s3.fetch = async (url, init) => (/\/api\/vm\/status$/.test(url) ? reply(vm3) : /\/api\/apps\/launch$/.test(url) ? reply({ ok: false, error: "x" }) : base(url, init));
  const w3 = load(file, { fetch: s3.fetch, expose: ["openApp"], extra: { quinceHost: { postMessage() {}, addEventListener() {} } } });
  w3.ctx.renderApps = () => {};   // the fake DOM cannot build the System Apps folder
  await settle(); await w3.ctx.refreshRuntime(); await settle();
  const g = w3.document.getElementById("banner-graphics"), dp = w3.document.getElementById("banner-display");
  check(g.hidden === false && g.textContent === "Graphics acceleration is off (CLI-only mode). Mac apps open but draw slowly, and apps that need Metal may not start.", "graphics banner: " + g.textContent);
  check(dp.hidden === true, "display banner waits for a failed launch");
  await w3.exposed.openApp({ id: "com.apple.Safari", name: "Safari" }); await settle();
  check(dp.hidden === false && dp.textContent === "Open Quince from your desktop session to show Mac apps.", "display banner: " + dp.textContent);
  // P7: reims lost its GPU device (Xid 13): a banner says so, and its Restart macOS stops and starts macOS.
  const gl = w3.document.getElementById("banner-gpu-lost");
  check(gl.hidden === true, "no GPU-lost banner while the device works");
  vm3.gpu_lost = true; await w3.ctx.refreshRuntime(); await settle();
  check(gl.hidden === false && w3.document.getElementById("banner-gpu-lost-text").textContent ===
    "The graphics device stopped working. Mac windows may show garbage until macOS restarts.", "GPU-lost banner: " + w3.document.getElementById("banner-gpu-lost-text").textContent);
  await w3.document.getElementById("gpu-lost-restart").click(); await settle();
  const restartPosts = s3.posts.map((p) => p.path).filter((p) => /^\/api\/vm\/(stop|start)$/.test(p));
  check(JSON.stringify(restartPosts) === JSON.stringify(["/api/vm/stop", "/api/vm/start"]), "Restart macOS = stop then start: " + restartPosts);
  vm3.gpu_lost = false; await w3.ctx.refreshRuntime(); await settle();
  check(gl.hidden === true, "the banner goes once macOS restarted");

  // ---- G1: General, Resources, Storage sharing, Interop, Developer and About from a fake API, with the Settings map's badges ----
  {
    const fsx = require("fs"), px = require("path");
    const html = fsx.readFileSync(px.join(px.dirname(file), "index.html"), "utf8");
    const page = (id) => { const a = html.indexOf(`id="page-${id}"`); return html.slice(a, html.indexOf("</section>", a)); };
    const badges = (id) => [...page(id).matchAll(/data-applies="([a-z-]+)"/g)].map((m) => m[1]);
    // The Settings map's "Applies" column: General now; Resources next start; Interop now / next start / now / next start (passwordless sudo).
    check(badges("general").length === 6 && badges("general").every((b) => b === "now"), "General badges: " + badges("general"));   // + the two update rows (0.3.0)
    check(badges("resources").length === 3 && badges("resources").every((b) => b === "next-start"), "Resources badges: " + badges("resources"));
    check(JSON.stringify(badges("interop")) === JSON.stringify(["now", "next-start", "now", "next-start"]), "Interop badges: " + badges("interop"));
    check(!/data-applies="restart"/.test(html), "no badge says restart: next-start is the one word");
    check(!/update-auto|Install automatically/.test(html), "no automatic install control: updates install only on Update (0.3.0)");
    check(page("about").includes("Quince checks for updates daily (Settings › General).") && page("about").includes("not affiliated with Apple"), "About texts");
    check(/Apache-2\.0/.test(page("about")) && /GPL/.test(page("about")), "About names the licences");
    check(!/drive letter|Share a whole drive/.test(html + fsx.readFileSync(file, "utf8")), "no whole-drive share offer on Linux");

    const g = world();
    const st = { assoc: false, assocFail: false, autoStart: true, idle: false, graphics: "reims-vgpu", shares: [{ path: "/home/u/Quince-share", mode: "rw", name: "Quince-share", drive: false, warn_write: false }],
      homeAsked: 0, picks: 0 };
    // As quinced answers (spec 9): a list that newly adds $HOME (/home/u) needs confirm_home, from either route.
    const sharesReply = (list, confirmed) => {
      const adds = list.some((x) => x.path === "/home/u") && !st.shares.some((x) => x.path === "/home/u");
      if (adds && !confirmed) { st.homeAsked++; return { status: 409, body: { ok: false, needs_confirm: true, path: "/home/u", error: "Share your whole home folder with macOS?" } }; }
      st.shares = list.map((x) => ({ ...x, name: x.path.split("/").pop(), drive: false, warn_write: x.path === "/home/u" }));
      return { status: 200, body: { ok: true, shares: st.shares, default: "/home/u/Quince-share", ...(adds ? { warning: "Your whole home folder is shared." } : {}) } };
    };
    const base = g.fetch;
    g.fetch = async (url, init = {}) => {
      const path = url.replace(/^https?:\/\/[^/]+/, "");
      const body = init.body ? JSON.parse(init.body) : null;
      const post = init.method === "POST";
      if (post) g.posts.push({ path, body });
      if (path === "/api/settings/auto-start") { if (post) { st.autoStart = body.enabled; return reply({ ok: true, applies: "now" }); } return reply({ enabled: st.autoStart }); }
      if (path === "/api/settings/idle-shutdown") { if (post) { st.idle = body.enabled; return reply({ ok: true, applies: "now" }); } return reply({ enabled: st.idle, host_mib: 16384 }); }
      if (path === "/api/settings/file-associations") { if (post) { if (st.assocFail) return reply({ ok: false, error: "Quince couldn't change the file associations." }, 500); st.assoc = body.enabled; return reply({ ok: true, applies: "now" }); } return reply({ enabled: st.assoc }); }
      if (path === "/api/settings/clipboard") return reply(post ? { ok: true, applies: "now" } : { enabled: true });
      if (path === "/api/health") return reply({ status: "ok", version: "0.3.0", service: "wsmd" });
      if (path === "/api/shares/add-folder") {   // a job; the portal picks the home folder
        st.picks++;
        const r = sharesReply([...st.shares, { path: "/home/u", mode: "ro" }], !!(body && body.confirm_home));
        const id = g.nextJob++; g.jobs[id] = { state: "done", result: r.body }; return reply({ job: id }, 202);
      }
      if (path === "/api/shares" && post) { const r = sharesReply(body.shares, body.confirm_home === true); return reply(r.body, r.status); }
      if (path === "/api/shares") return reply({ ok: true, shares: st.shares, default: "/home/u/Quince-share" });
      if (path === "/api/settings/wsmacconfig" && post) { if (body.key === "runtime.graphics") st.graphics = body.value; return reply({ ok: true, applies: body.key === "runtime.graphics" ? "next-start" : "now" }); }
      if (path === "/api/settings/wsmacconfig")
        return reply({ path: "/home/u/.config/quince/quince.conf", values: { "runtime.graphics": st.graphics, "interop.enabled": true, "interop.appendHostPath": true,
          "user.default": "wsm", "automount.enabled": true, "proxy.mode": "auto" }, interop_allow: ["xdg-open", "code"], warnings: ["interop.allow: 'explorer' has no built-in interop rule; ignored"],
          applies: { "runtime.graphics": "next-start", "interop.enabled": "now", "interop.appendHostPath": "next-start", "user.default": "now", "automount.enabled": "next-start" } });
      return base(url, init);
    };
    const asks = [];
    const wg = load(file, { fetch: g.fetch, extra: { confirm: (m) => { asks.push(m); return true; }, quinceHost: { postMessage() {}, addEventListener() {} } } });
    await settle();
    const $g = (id) => wg.document.getElementById(id);
    const open = async (p) => { wg.ctx.location.hash = "#settings/" + p; fire(wg.ctx, "hashchange"); await settle(); };
    await wg.ctx.refreshRuntime().catch(() => {}); await settle();
    // General: the switches show the routes' values and post a bool.
    await open("general");
    check($g("auto-start-toggle").getAttribute("aria-checked") === "true" && $g("idle-shutdown-toggle").getAttribute("aria-checked") === "false", "General switches from the API");
    await $g("auto-start-toggle").click(); await settle();
    check(g.posts.some((p) => p.path === "/api/settings/auto-start" && p.body.enabled === false), "auto-start posts {enabled:false}");
    // General: Open .dmg and .pkg with Quince loads, saves, and on a "not applied" answer shows the error and reads the real state back.
    check($g("file-assoc-toggle").getAttribute("aria-checked") === "false", "file associations switch loads off");
    await $g("file-assoc-toggle").click(); await settle();
    check(g.posts.some((p) => p.path === "/api/settings/file-associations" && p.body.enabled === true) && $g("file-assoc-toggle").getAttribute("aria-checked") === "true", "file associations posts {enabled:true}");
    st.assocFail = true; await $g("file-assoc-toggle").click(); await settle();
    check($g("file-assoc-toggle").getAttribute("aria-checked") === "true" && !$g("file-assoc-toggle").disabled, "refused POST leaves the switch as the server has it");
    check(/file associations/.test($g("toast").textContent) && $g("toast").dataset.tone === "bad", "refusal shown: " + $g("toast").textContent);
    st.assocFail = false;
    // Resources: the graphics mode, its badge from applies, and the restart banner after a change.
    await open("resources");
    check($g("cfg-graphics").value === "reims-vgpu" && $g("cfg-graphics-badge").dataset.applies === "next-start" && $g("cfg-graphics-badge").textContent === "Next start", "graphics mode and badge");
    $g("cfg-graphics").value = "vmware-svga"; await $g("cfg-graphics").onchange(); await settle();
    check(g.posts.some((p) => p.body && p.body.key === "runtime.graphics" && p.body.value === "vmware-svga") && $g("restart-banner").hidden === false, "graphics mode saved, banner shown");
    // Storage: "Add folder…" picking $HOME gets needs_confirm (as quinced sends it); yes posts the list with confirm_home.
    await open("storage");
    check($g("cfg-automount-badge").dataset.applies === "next-start", "automount badge from applies");
    const addBtn = $g("share-drives").children.at(-1).children[0];
    check(addBtn.textContent === "Add folder…" && $g("share-drives").children[0].textContent.includes("/home/u/Quince-share"), "share rows rendered");
    await addBtn.click(); await settle();
    check(st.picks === 1 && st.homeAsked === 1 && asks.at(-1) === "Share your whole home folder with macOS?", "add-folder's needs_confirm asked: " + asks.at(-1));
    check(g.posts.some((p) => p.path === "/api/shares" && p.body.confirm_home === true && p.body.shares.some((x) => x.path === "/home/u" && x.mode === "ro")), "confirmed with the list, no second picker");
    check(st.shares.some((x) => x.path === "/home/u") && /whole home folder is shared/.test($g("toast").textContent), "write warning shown: " + $g("toast").textContent);
    // Interop: allowed apps are read-only, badges from applies.
    await open("interop");
    check($g("cfg-interop-allow").textContent === "Allowed: xdg-open, code", "allowed apps: " + $g("cfg-interop-allow").textContent);
    check($g("cfg-interop-badge").dataset.applies === "now" && $g("cfg-interop-path-badge").dataset.applies === "next-start" && $g("cfg-user-default-badge").dataset.applies === "now", "interop badges");
    check(/explorer/.test($g("cfg-warnings-interop").textContent), "config warning on its page");
    // Developer: the file path and Open file (no path sent).
    await open("developer");
    check($g("cfg-path").textContent === "/home/u/.config/quince/quince.conf", "quince.conf path");
    await $g("cfg-open").click(); await settle();
    check(g.posts.some((p) => p.path === "/api/settings/wsmacconfig/open" && !Object.keys(p.body || {}).length), "Open file posts no path");
    // About: the version from /api/health.
    await open("about");
    check($g("about").textContent === "Quince 0.3.0", "About version: " + $g("about").textContent);
  }

  check(unhandled.length === 0, "no unhandled rejection: " + unhandled.join("|"));

  // ---- Final re-review: under quince-manager the page is quince://app (no port); every call stays on that origin ----
  {
    const urls = [];
    const so = world();
    const wo = load(file, { fetch: async (url, init = {}) => { urls.push(url); return so.fetch(url, init); },
                            extra: { location: { origin: "quince://app", port: "", hash: "", href: "quince://app/" },
                                     quinceHost: { postMessage() {}, addEventListener() {} } } });
    await settle();
    await wo.ctx.refreshTheme(); await settle();
    check(urls.length > 0 && urls.every((u) => u.startsWith("quince://app/api/")), "API calls go to quince://app/api/: " + urls.slice(0, 3));
  }
  done("settings_pages_test");
})().catch((e) => { console.error("settings_pages_test: " + (e && e.stack || e)); process.exit(1); });
