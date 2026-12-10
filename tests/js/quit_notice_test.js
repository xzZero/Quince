"use strict";
// P6 U5 (L-117): a Mac app whose quit macOS did not confirm gets a notice row with "Force quit"
// (only after a confirm step that says unsaved changes are lost) and "Dismiss".
// Usage: node quit_notice_test.js <src/wsm-manager/app.js>
const { load, settle, reply, check, done } = require("./fake_dom");
const file = process.argv[2];

const unhandled = [];
// The app shelf needs index.html's templates, which the fake DOM does not parse: its failures
// (renderApps) are not this test's concern; any other rejection is.
process.on("unhandledRejection", (e) => { const s = String(e && e.stack || e); if (!/at renderApps /.test(s)) unhandled.push(s); });

(async () => {
  let pending = [{ pid: 876, bundle: "com.apple.TextEdit" }, { pid: 901, bundle: "com.example.Unknown" }];
  let forceReply = () => reply({ ok: true });
  const posts = [];
  const fetch = async (url, init = {}) => {
    const path = url.replace(/^https?:\/\/[^/]+/, "");
    if (path === "/api/apps") return reply([]);   // the tiles need the HTML template; names come from state.apps below
    if (path === "/api/apps/quit-unconfirmed") return reply(pending);
    if (path === "/api/apps/force-quit") { posts.push(JSON.parse(init.body)); return forceReply(); }
    return reply({});
  };
  const w = load(file, { fetch, expose: ["state"] });
  await settle();
  w.exposed.state.apps = [{ id: "com.apple.TextEdit", name: "TextEdit" }];
  const notices = w.document.getElementById("quit-notices");
  const rows = () => notices.querySelectorAll(".quit-row");
  const row = (pid) => rows().find((r) => r.dataset.pid === String(pid));
  const buttons = (r) => r.querySelectorAll("button").map((b) => b.textContent);
  const press = async (r, label) => { await r.querySelectorAll("button").find((b) => b.textContent === label).click(); await settle(); };
  const poll = async () => { await w.ctx.checkUnconfirmedQuits(); await settle(); };
  const toast = () => w.document.getElementById("toast");

  await poll();
  check(!notices.hidden && rows().length === 2, "one row per unconfirmed quit");
  const text = row(876).querySelector(".quit-text").textContent;
  check(text === "TextEdit didn't confirm it quit. It is still running.", "row text: " + text);
  check(row(901).querySelector(".quit-text").textContent.startsWith("com.example.Unknown didn't"), "unknown app: its bundle id");
  check(buttons(row(876)).join(",") === "Force quit,Dismiss", "row buttons: " + buttons(row(876)));
  const html = require("fs").readFileSync(require("path").join(require("path").dirname(file), "index.html"), "utf8");
  check(/<section[^>]*id="quit-notices"[^>]*hidden[\s\S]*?id="quit-hint"[^>]*>[^<]*macOS asks/.test(html), "index.html: the notice and its one permission hint");

  // force_quit_asks_first
  await press(row(876), "Force quit");
  check(posts.length === 0, "the first Force quit only asks");
  check(row(876).querySelector(".quit-text").textContent === "Unsaved changes in TextEdit will be lost.", "confirm text");
  check(buttons(row(876)).join(",") === "Force quit,Cancel", "confirm buttons: " + buttons(row(876)));
  await press(row(876), "Cancel");
  check(posts.length === 0 && buttons(row(876)).join(",") === "Force quit,Dismiss", "Cancel goes back, nothing sent");

  // force_quit_error_is_shown: the row stays
  forceReply = () => reply({ ok: false, error: "That app has no pending quit." }, 409);
  await press(row(876), "Force quit");
  await press(row(876), "Force quit");
  check(posts.length === 1 && posts[0].pid === 876, "force quit sent for pid 876");
  check(toast().textContent === "That app has no pending quit." && !toast().hidden, "the error is shown: " + toast().textContent);
  check(row(876) && buttons(row(876)).join(",") === "Force quit,Dismiss", "the row stays after an error");

  // force_quit_ok_removes_row, also when a poll still lists it
  forceReply = () => reply({ ok: true });
  await press(row(876), "Force quit");
  await press(row(876), "Force quit");
  check(posts.length === 2 && !row(876), "row gone after a force quit");
  await poll();
  check(!row(876), "a stale list does not bring it back");

  // dismiss_hides_row
  await press(row(901), "Dismiss");
  check(posts.length === 2 && rows().length === 0 && notices.hidden, "Dismiss hides the row and the notice, nothing sent");
  await poll();
  check(rows().length === 0 && notices.hidden, "a dismissed quit stays hidden");

  // gone_from_list_removes_row
  pending = [{ pid: 950, bundle: "com.apple.TextEdit" }];
  await poll();
  check(rows().length === 1 && !notices.hidden, "a new unconfirmed quit shows");
  pending = [];
  await poll();
  check(rows().length === 0 && notices.hidden, "a quit that is no longer listed goes");

  check(unhandled.length === 0, "no unhandled rejection: " + unhandled.join("|"));
  done("quit_notice_test");
})().catch((e) => { console.error("quit_notice_test: " + (e && e.stack || e)); process.exit(1); });
