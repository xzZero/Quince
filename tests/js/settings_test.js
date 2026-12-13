"use strict";
// WSL-style settings (P6 U3, C0, UI-4): the .wsmacconfig controls post one key each. Switches
// save on click and fields on change (blur or Enter), with no Save buttons. A refused value shows
// wsmacd's reason under the field and stays there to fix; a failed switch returns to the file's
// value. interop.allow is shown read-only; file access is read from wsmacd and only opened in
// macOS, never set. Usage: node settings_test.js <src/wsm-manager/app.js>
const { load, settle, reply, check, done } = require("./fake_dom");
const file = process.argv[2];

const unhandled = [];
// The app shelf needs index.html's templates, which the fake DOM does not parse (as in quit_notice_test).
process.on("unhandledRejection", (e) => { const s = String(e && e.stack || e); if (!/at renderApps /.test(s)) unhandled.push(s); });

(async () => {
  const values = {
    "automount.enabled": true, "interop.enabled": true, "interop.appendHostPath": true,
    "network.localhostForwarding": true, "network.excludePorts": "", "user.default": "wsm", "user.passwordlessSudo": true,
    "proxy.mode": "auto", "proxy.server": "", "proxy.bypass": "",
  };
  const posts = [];
  let faState = "off", failInterop = false;
  let openCfgReply = () => reply({ ok: true, path: "C:\\Users\\x\\.wsmacconfig" });
  let openReply = () => reply({ ok: true, steps: "In macOS, open System Settings > Privacy & Security > Full Disk Access and turn on sshd-keygen-wrapper." });
  const fetch = async (url, init = {}) => {
    const path = url.replace(/^https?:\/\/[^/]+/, "");
    if (path === "/api/apps") return reply([]);
    if (path === "/api/settings/wsmacconfig" && init.method === "POST") {
      const body = JSON.parse(init.body);
      posts.push(body);
      if (body.key === "network.excludePorts" && body.value === "6000")
        return reply({ ok: false, error: "network.excludePorts: '6000' is refused; ignored" }, 400);
      if (body.key === "interop.enabled" && failInterop) return reply({ ok: false, error: "The file is locked." }, 500);
      values[body.key] = body.value;
      return reply({ ok: true, applies: body.key === "user.default" || body.key === "interop.enabled" ? "now" : "next-start" });
    }
    if (path === "/api/settings/wsmacconfig")
      return reply({ path: "C:\\Users\\x\\.wsmacconfig", proxy_effective: "http proxy.corp:8080; skipped for localhost", values, interop_allow: ["code", "explorer"], warnings: [],
                     applies: { "automount.enabled": "next-start", "interop.enabled": "now", "user.default": "now" } });
    if (path === "/api/settings/wsmacconfig/open") { posts.push({ openCfg: true, body: init.body }); return openCfgReply(); }
    if (path === "/api/settings/file-access") return reply({ state: faState });
    if (path === "/api/settings/file-access/open") { posts.push({ open: true, ...JSON.parse(init.body) }); return openReply(); }
    return reply({});
  };
  const w = load(file, { fetch });
  await settle();
  const $ = (id) => w.document.getElementById(id);
  const toast = () => $("toast").textContent;
  await w.ctx.refreshWsmacConfig();
  await settle();

  // Values shown; switches are role="switch" with aria-checked; the allowlist is text only.
  check($("cfg-automount").textContent === "On" && $("cfg-automount").getAttribute("aria-checked") === "true", "automount shown on");
  check($("cfg-user-default").value === "wsm" && $("cfg-proxy-mode").value === "auto", "text and proxy mode shown");
  check($("cfg-proxy-manual").hidden === true, "manual proxy fields hidden in auto mode");
  check($("cfg-proxy-effective").textContent === "In effect: http proxy.corp:8080; skipped for localhost", "effective proxy shown: " + $("cfg-proxy-effective").textContent);
  check($("cfg-interop-allow").textContent === "Allowed: code, explorer", "allowlist read-only text: " + $("cfg-interop-allow").textContent);
  check(!$("cfg-interop-allow").onclick && !$("cfg-interop-allow-save").onclick, "no control writes the allowlist");
  check($("cfg-path").textContent === "C:\\Users\\x\\.wsmacconfig", "file path shown on Developer");

  // toggle_posts_key: one key, a boolean, then the refreshed state.
  await $("cfg-automount").click(); await settle();
  check(posts.length === 1 && posts[0].key === "automount.enabled" && posts[0].value === false, "toggle posts: " + JSON.stringify(posts[0]));
  check($("cfg-automount").textContent === "Off" && $("cfg-automount").getAttribute("aria-checked") === "false", "toggle shows the new value");

  // failed_save_reverts (switch): the switch shows the file's value again and the reason.
  failInterop = true;
  await $("cfg-interop").click(); await settle();
  check($("cfg-interop").getAttribute("aria-checked") === "true", "a failed switch shows the old value");
  check(toast() === "The file is locked." && $("toast").dataset.tone === "bad", "switch failure shown: " + toast());
  failInterop = false;

  // text_saves_on_change, trimmed, with no Save button.
  $("cfg-user-default").value = "  dev  ";
  await $("cfg-user-default").onchange(); await settle();
  check(posts.some((p) => p.key === "user.default" && p.value === "dev"), "text saved trimmed on change");
  check($("cfg-user-default-error").textContent === "" && $("cfg-user-default").getAttribute("aria-invalid") === "false", "no error after a good save");

  // failed_save_reverts (field): wsmacd's reason under the field; the text stays to fix.
  const before = posts.length;
  $("cfg-exclude-ports").value = "6000";
  await $("cfg-exclude-ports").onchange(); await settle();
  check(posts.length === before + 1, "a well-formed port list is posted");
  check($("cfg-exclude-ports-error").textContent.includes("is refused"), "refusal shown under the field: " + $("cfg-exclude-ports-error").textContent);
  check($("cfg-exclude-ports").getAttribute("aria-invalid") === "true" && $("cfg-exclude-ports").value === "6000", "a refused value stays, marked invalid");

  // client_rejects_port: a list that is not ports is refused before any POST.
  $("cfg-exclude-ports").value = "80, x";
  await $("cfg-exclude-ports").onchange(); await settle();
  check(posts.length === before + 1, "no POST for a malformed list");
  check($("cfg-exclude-ports-error").textContent === "x is not a port. Use 1 to 65535.", "client error: " + $("cfg-exclude-ports-error").textContent);
  $("cfg-exclude-ports").value = "70000";
  await $("cfg-exclude-ports").onchange(); await settle();
  check(posts.length === before + 1 && $("cfg-exclude-ports-error").textContent === "70000 is not a port. Use 1 to 65535.", "out of range caught before POST");
  $("cfg-exclude-ports").value = "5432, 6379";
  await $("cfg-exclude-ports").onchange(); await settle();
  check(posts.some((p) => p.key === "network.excludePorts" && p.value === "5432, 6379") && $("cfg-exclude-ports-error").textContent === "", "a fixed list saves and clears the error");

  // proxy_manual_shows_fields
  $("cfg-proxy-mode").value = "manual";
  await $("cfg-proxy-mode").onchange(); await settle();
  check(posts.some((p) => p.key === "proxy.mode" && p.value === "manual") && $("cfg-proxy-manual").hidden === false, "manual mode shows its fields");

  // file_access: state text, open only asks macOS to show the pane and prints the steps.
  await w.ctx.refreshFileAccess(); await settle();
  check($("file-access-state").textContent.startsWith("Off."), "off shown: " + $("file-access-state").textContent);
  check($("file-access-open").textContent === "Open Mac settings", "open button label");
  await $("file-access-open").click(); await settle();
  check(posts.some((p) => p.open && p.enable === true) && $("file-access-state").textContent.includes("Privacy & Security > Full Disk Access") &&
        $("file-access-state").textContent.endsWith("Then select Check."), "steps shown after open");
  faState = "on";
  await $("file-access-check").click(); await settle();
  check($("file-access-state").textContent.startsWith("On.") && $("file-access-open").textContent === "Turn off in Mac settings", "on after Check");
  await $("file-access-open").click(); await settle();
  check(posts.filter((p) => p.open).pop().enable === false, "on: the button asks for the steps to turn it off");
  faState = "weird";
  await w.ctx.refreshFileAccess(); await settle();
  check($("file-access-state").textContent.startsWith("Not known"), "an unknown answer is unknown");
  openReply = () => reply({ ok: false, error: "Start macOS first." }, 409);
  await $("file-access-open").click(); await settle();
  check(toast() === "Start macOS first.", "open refused: " + toast());

  // open_config: the button asks wsmacd to open the user's file; it sends no path.
  await $("cfg-open").click(); await settle();
  const oc = posts.filter((p) => p.openCfg);
  check(oc.length === 1 && JSON.parse(oc[0].body).path === undefined, "open posts no path: " + JSON.stringify(oc));
  openCfgReply = () => reply({ ok: false, error: "WSMac couldn't open C:\\Users\\x\\.wsmacconfig." }, 500);
  await $("cfg-open").click(); await settle();
  check(toast().startsWith("WSMac couldn't open") && $("toast").dataset.tone === "bad", "open failure shown: " + toast());

  // switch_roles and markup: every switch is a role="switch" with an accessible name; no Save buttons.
  const html = require("fs").readFileSync(require("path").join(require("path").dirname(file), "index.html"), "utf8");
  for (const id of ["cfg-automount", "cfg-forwarding", "cfg-interop", "cfg-interop-path", "cfg-proxy-mode", "cfg-proxy-manual", "cfg-interop-allow",
                    "cfg-warnings", "cfg-open", "file-access-open", "file-access-check", "file-access-state", "cfg-exclude-ports-error", "cfg-user-default-error"])
    check(html.includes(`id="${id}"`), "index.html has #" + id);
  for (const id of ["cfg-exclude-ports-save", "cfg-user-default-save", "cfg-proxy-server-save", "cfg-proxy-bypass-save"])
    check(!html.includes(`id="${id}"`), "no Save button #" + id);
  const switches = [...html.matchAll(/<button[^>]*class="switch"[^>]*>/g)].map((m) => m[0]);
  check(switches.length >= 8, "switches in index.html: " + switches.length);
  for (const s of switches)
    check(/role="switch"/.test(s) && /aria-checked="(true|false)"/.test(s) && /aria-label(ledby)?="[^"]+"/.test(s) && !/aria-pressed/.test(s), "switch markup: " + s);
  check(!/id="cfg-interop-allow"[^>]*>\s*<(input|select|button)/.test(html), "the allowlist is no input");
  check(!/Not available yet/.test(html) && !/class="segmented"/.test(html), "the disabled Light mode button is gone");

  // L-106: "Allow hard links in shared folders" is off by default, posts automount.allowHardLinks, and warns why.
  check($("cfg-hardlinks").getAttribute("aria-checked") === "false" && $("cfg-hardlinks").textContent === "Off", "hard links shown off");
  await $("cfg-hardlinks").click(); await settle();
  const hl = posts[posts.length - 1];
  check(hl.key === "automount.allowHardLinks" && hl.value === true, "hard-link switch posts: " + JSON.stringify(hl));
  check($("cfg-hardlinks").getAttribute("aria-checked") === "true", "hard links shown on");
  check(/id="cfg-hardlinks"[^>]*aria-labelledby="t-hardlinks"/.test(html) && /Allow hard links in shared folders/.test(html) && /expose a private file/.test(html), "hard-link switch labelled with its warning");
  // Passwordless sudo: on by default, posts user.passwordlessSudo, applies at the next start.
  check($("cfg-passwordless-sudo").getAttribute("aria-checked") === "true", "passwordless sudo shown on");
  await $("cfg-passwordless-sudo").click(); await settle();
  const ps = posts[posts.length - 1];
  check(ps.key === "user.passwordlessSudo" && ps.value === false, "passwordless sudo switch posts: " + JSON.stringify(ps));
  check(/id="cfg-passwordless-sudo"[^>]*aria-labelledby="t-passwordless-sudo"/.test(html) && /id="cfg-passwordless-sudo-badge" data-applies="next-start"/.test(html), "passwordless sudo row");
  check(unhandled.length === 0, "no unhandled rejection: " + unhandled.join("|"));
  done("settings_test");
})().catch((e) => { console.error("settings_test: " + (e && e.stack || e)); process.exit(1); });
