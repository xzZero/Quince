"use strict";
// P6 U2: Settings > macOS instances. Each row shows the instance's macOS name and version as
// wsmacd records them, its state, the Default badge and the instance wsmacd uses now
// (/api/vm/status "instance"). "Make default" has a name per instance, is off while any macOS
// runs (with a note saying why), keeps keyboard focus on its row, and the library and runtime
// card follow the new instance. The list stays current while the page shows.
// Usage: node instances_test.js <app.js>
const { load, settle, reply, check, done, fire } = require("./fake_dom");
const file = process.argv[2];
// The library render needs markup the fake DOM does not parse (as in settings_pages_test): its
// errors are ignored, and refreshRuntime's rejection from it is caught below.
process.on("unhandledRejection", (e) => { if (!/at renderApps /.test(String(e && e.stack || e))) { console.error(e); process.exit(1); } });

function world(over = {}) {
  const s = {
    vm: "stopped", active: "wsmac-default", def: "wsmac-default", posts: [], gets: [],
    list: [
      { name: "wsmac-default", state: "stopped", macos: "tahoe", macos_name: "macOS Tahoe", macos_version: 26, graphics: "reims-vgpu", ready: true },
      { name: "work", state: "stopped", macos: "sonoma", macos_name: "macOS Sonoma", macos_version: 14, ready: true },
      { name: "imp", state: "stopped", macos: "unknown", macos_name: "macOS (version unknown)", macos_version: 0, ready: true },
      { name: "new", state: "stopped", macos: "sequoia", macos_name: "macOS Sequoia", macos_version: 15, graphics: "vmware-svga", ready: false },
    ],
    ...over,
  };
  s.fetch = async (url, init = {}) => {
    const path = url.replace(/^https?:\/\/[^/]+/, "");
    const body = init.body ? JSON.parse(init.body) : null;
    if (init.method === "POST") s.posts.push({ path, body }); else s.gets.push(path);
    if (path === "/api/instances/default") {
      if (s.refuse) return reply({ ok: false, error: s.refuse }, 409);
      s.def = s.active = body.name; return reply({ ok: true });
    }
    if (path === "/api/instances") return reply({ default: s.def, instances: s.list });
    if (path === "/api/versions") return reply({ online: false, versions: [{ slug: "tahoe", name: "macOS Tahoe", supported: true, graphics: "reims-vgpu" }, { slug: "sonoma", name: "macOS Sonoma", supported: true, graphics: "vmware-svga" }] });
    if (path === "/api/vm/status") return reply({ state: s.vm, instance: s.active, macos_name: "macOS Tahoe" });
    if (path === "/api/windows" || path === "/api/apps") return reply([]);
    return reply({});
  };
  return s;
}
const rt = (w) => w.ctx.refreshRuntime().catch(() => {});
const rowOf = (w, name) => w.document.getElementById(`instance-${name}`);

(async () => {
  let s = world();
  let w = load(file, { fetch: s.fetch, hash: "#settings/instances" });
  let $ = (id) => w.document.getElementById(id);
  await settle();
  await rt(w); await w.ctx.refreshInstances(); await settle();

  // ---- rows: macOS name and version from wsmacd, state, default badge ----
  check(rowOf(w, "work").textContent.includes("macOS Sonoma 14 · Stopped"), "work row: " + rowOf(w, "work").textContent);
  check(rowOf(w, "imp").textContent.includes("macOS (version unknown) · Stopped"), "unknown version row: " + rowOf(w, "imp").textContent);
  check(rowOf(w, "new").textContent.includes("macOS Sequoia 15 · fallback display, no Metal · Not set up"), "not set up row: " + rowOf(w, "new").textContent);
  check(rowOf(w, "wsmac-default").textContent.includes("Default") && !rowOf(w, "work").textContent.includes("Default"), "only the default has the badge");


  // ---- P3 B1: GPU badges on rows, and the version picker ----
  check(rowOf(w, "wsmac-default").textContent.includes("macOS Tahoe 26 · reims Metal · "), "tahoe row badge: " + rowOf(w, "wsmac-default").textContent);
  check(!rowOf(w, "work").textContent.includes("Metal"), "no graphics from wsmacd: no GPU part");
  const pickers = $("versions-list").children;
  check(pickers.length === 2 && pickers[0].textContent.includes("macOS Tahoe · reims Metal") && pickers[1].textContent.includes("macOS Sonoma · fallback display, no Metal"), "picker rows: " + $("versions-list").textContent);
  await $("pick-version-tahoe").click(); await settle();
  check($("version-note").hidden === true, "reims entry: no Metal warning");
  await $("pick-version-sonoma").click(); await settle();
  const L312 = "This macOS version runs without Metal acceleration: Mac apps open and draw, more slowly, and apps that need Metal may not start.";
  check($("version-note").hidden === false && $("version-note").textContent === L312, "L-340 text: " + $("version-note").textContent);
  check(!s.posts.length, "picking sends nothing");

  // ---- Narrator: one name per button; the row can take focus ----
  check($("make-default-work").getAttribute("aria-label") === "Make work the default instance", "button name: " + $("make-default-work").getAttribute("aria-label"));
  check(rowOf(w, "work").getAttribute("tabindex") === "-1", "row focusable from script only (keyboard order unchanged)");
  check($("make-default-wsmac-default").disabled === true && $("make-default-work").disabled === false, "default's button off, others on");
  check($("instances-note").hidden === true, "no note while nothing runs");

  // ---- another instance running (reims-ctl's list) blocks the switch, with a note ----
  s.list[1].state = "running";
  await w.ctx.refreshInstances(); await settle();
  check(rowOf(w, "work").textContent.includes("Running"), "running state: " + rowOf(w, "work").textContent);
  check($("make-default-imp").disabled === true && $("make-default-work").disabled === true, "every button off while an instance runs");
  check($("instances-note").hidden === false && $("instances-note").textContent === "Shut down macOS to change the default instance.", "note: " + $("instances-note").textContent);
  s.list[1].state = "stopped";

  // ---- the instance wsmacd uses now, when it is not the default ----
  s.active = "imp";
  await rt(w); await w.ctx.refreshInstances(); await settle();
  check(rowOf(w, "imp").textContent.includes("In use"), "active instance marked: " + rowOf(w, "imp").textContent);
  check(!rowOf(w, "wsmac-default").textContent.includes("In use"), "the default is not marked when another is in use");
  s.active = "wsmac-default";
  await rt(w); await w.ctx.refreshInstances(); await settle();
  check(!rowOf(w, "wsmac-default").textContent.includes("In use"), "no In use mark when the default is in use");

  // ---- Make default: posts, toasts, focus stays on the row, library and runtime follow ----
  $("make-default-work").focus();
  s.gets.length = 0;
  await $("make-default-work").click(); await settle();
  check(s.posts.some((p) => p.path === "/api/instances/default" && p.body.name === "work"), "default posted");
  check($("toast").textContent === "work is now the default instance." && $("toast").dataset.tone !== "bad", "success toast: " + $("toast").textContent);
  check(rowOf(w, "work").textContent.includes("Default") && $("make-default-work").disabled === true, "badge moved");
  check(w.document.activeElement === rowOf(w, "work"), "focus on the new default's row: " + (w.document.activeElement && w.document.activeElement.id));
  check(s.gets.includes("/api/apps") && s.gets.includes("/api/vm/status"), "library and runtime refreshed: " + s.gets.join(" "));
  // beta.1 T2: the old default is not "In use" once wsmacd follows the new one (the list was
  // drawn with the instance from before the switch and stayed so).
  check(!rowOf(w, "wsmac-default").textContent.includes("In use"), "old default not marked In use: " + rowOf(w, "wsmac-default").textContent);
  check(w.document.activeElement === rowOf(w, "work"), "focus still on the new default's row: " + (w.document.activeElement && w.document.activeElement.id));
  check($("lib-instance").textContent === "macOS instance: work · Default · 4 instances", "library line follows Make default: " + $("lib-instance").textContent);

  // ---- a refusal (409) shows wsmacd's error; focus stays on the row ----
  s.refuse = "macOS runs in wsmac-default. Shut it down first.";
  $("make-default-imp").focus();
  await $("make-default-imp").click(); await settle();
  check($("toast").textContent === s.refuse && $("toast").dataset.tone === "bad", "refusal toast: " + $("toast").textContent);
  check(w.document.activeElement === rowOf(w, "imp"), "focus kept on the refused row: " + (w.document.activeElement && w.document.activeElement.id));
  s.refuse = null;

  // ---- live: a start seen by the runtime poll re-renders the open page and keeps focus ----
  $("make-default-imp").focus();
  s.vm = "ready"; s.list[1].state = "running";
  await rt(w); await settle();
  check($("make-default-imp").disabled === true && rowOf(w, "work").textContent.includes("Running"), "list follows the start");
  check(w.document.activeElement === rowOf(w, "imp"), "focus moves to the row when its button turns off: " + (w.document.activeElement && w.document.activeElement.id));
  // Not on the page: no instance requests from the runtime poll.
  w.ctx.location.hash = "#settings/general"; fire(w.ctx, "hashchange"); await settle();
  s.gets.length = 0; s.vm = "stopped";
  await rt(w); await settle();
  check(!s.gets.includes("/api/instances"), "no list request off the page");

  // ---- P6 U2: the runtime card names the instance in use; one instance hides the line ----
  s = world({ active: "work" });
  w = load(file, { fetch: s.fetch, hash: "#settings/general" }); $ = (id) => w.document.getElementById(id);
  await settle(); await rt(w); await settle();
  check($("rt-instance").textContent === "Instance: work" && !$("rt-instance").hidden, "runtime_card_names_instance: " + $("rt-instance").textContent);
  s = world({ list: [world().list[0]] });
  w = load(file, { fetch: s.fetch, hash: "#settings/general" }); $ = (id) => w.document.getElementById(id);
  await settle(); await rt(w); await settle();
  check($("rt-instance").hidden === true, "runtime_card_hides_single_instance");

  // ---- P6 U2: the library names the instance its apps belong to; with several, whether it is the default ----
  s = world();
  w = load(file, { fetch: s.fetch }); $ = (id) => w.document.getElementById(id);
  await settle(); await rt(w); await settle();
  check($("lib-instance").textContent === "macOS instance: wsmac-default · Default · 4 instances" && !$("lib-instance").hidden, "library_names_default_instance: " + $("lib-instance").textContent);
  s.active = "imp"; await rt(w); await settle();
  check($("lib-instance").textContent === "macOS instance: imp · Default is wsmac-default · 4 instances", "library_names_non_default_instance: " + $("lib-instance").textContent);
  s.active = ""; await rt(w); await settle();
  check($("lib-instance").hidden === true, "library_line_hidden_without_instance");
  s = world({ list: [world().list[0]] });
  w = load(file, { fetch: s.fetch }); $ = (id) => w.document.getElementById(id);
  await settle(); await rt(w); await settle();
  check($("lib-instance").textContent === "macOS instance: wsmac-default" && !$("lib-instance").hidden, "library_names_single_instance: " + $("lib-instance").textContent);

  // a failed count request is retried on the next poll
  s = world({ active: "work" }); let fail = true; const f0 = s.fetch;
  s.fetch = async (u, i) => (fail && u.endsWith("/api/instances") ? reply({}, 500) : f0(u, i));
  w = load(file, { fetch: s.fetch, hash: "#settings/general" }); $ = (id) => w.document.getElementById(id);
  await settle(); await rt(w); await settle();
  check($("rt-instance").hidden === true, "hidden while the count is unknown");
  check($("lib-instance").textContent === "macOS instance: work" && !$("lib-instance").hidden, "library names the instance while the count is unknown");
  fail = false; await rt(w); await settle();
  check($("rt-instance").textContent === "Instance: work" && !$("rt-instance").hidden, "runtime_card_retries_failed_count: " + $("rt-instance").textContent);

  done("instances_test");
})().catch((e) => { console.error(e); process.exit(1); });
