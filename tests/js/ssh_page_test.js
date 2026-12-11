"use strict";
// Settings > SSH (P3 N3): the command with a Copy button, the switch that posts {enabled}, the
// port field that checks 1024..65535 on blur and posts {port}, and read-only fingerprints.
// Usage: node ssh_page_test.js <src/wsm-manager/app.js>
const { load, settle, reply, check, done, fire } = require("./fake_dom");
const file = process.argv[2];
const unhandled = [];
process.on("unhandledRejection", (e) => { const s = String(e && e.stack || e); if (!/at renderApps /.test(s)) unhandled.push(s); });

(async () => {
  const s = { enabled: false, port: 2422, posts: [], copied: [], portError: "" };
  const fetch = async (url, init = {}) => {
    const path = url.replace(/^https?:\/\/[^/]+/, "");
    const body = init.body ? JSON.parse(init.body) : null;
    if (path === "/api/apps") return reply([]);
    if (path === "/api/settings/ssh" && init.method === "POST") {
      s.posts.push(body);
      if ("enabled" in body) s.enabled = body.enabled;
      if ("port" in body) { if (s.portError) return reply({ ok: false, error: s.portError }, 400); s.port = body.port; return reply({ ok: true, applies: "next-start" }); }
      return reply({ ok: true, applies: "now" });
    }
    if (path === "/api/settings/ssh")
      return reply({ enabled: s.enabled, port: s.port, key: "/home/u/.local/share/quince/guest/id_ed25519",
        key_fingerprint: "SHA256:AAAA", host_key_fingerprint: "SHA256:BBBB", command: "ssh quince-guest" });
    return reply({});
  };
  const w = load(file, { fetch, extra: { navigator: { clipboard: { writeText: async (t) => { s.copied.push(t); } } } } });
  await settle();
  const $ = (id) => w.document.getElementById(id);
  w.ctx.location.hash = "#settings/ssh"; fire(w.ctx, "hashchange"); await settle();
  check($("page-ssh").hidden === false && $("nav-ssh").getAttribute("aria-current") === "page", "SSH page opens");
  check($("ssh-command").textContent === "ssh quince-guest", "the command is shown: " + $("ssh-command").textContent);
  await $("ssh-copy").click(); await settle();
  check(s.copied[0] === "ssh quince-guest", "Copy puts the command on the clipboard: " + JSON.stringify(s.copied));
  check($("ssh-key").textContent.includes("id_ed25519") && $("ssh-key-fp").textContent === "SHA256:AAAA" && $("ssh-host-fp").textContent === "SHA256:BBBB", "key path and fingerprints");
  check(/id="ssh-remote-login-note"[^>]*>[^<]*Remote Login in macOS always stays on/.test(require("fs").readFileSync(require("path").join(require("path").dirname(file), "index.html"), "utf8")), "the page says Remote Login in macOS stays on");
  check($("ssh-toggle").getAttribute("aria-checked") === "false", "switch off");
  await $("ssh-toggle").click(); await settle();
  check(JSON.stringify(s.posts) === '[{"enabled":true}]' && $("ssh-toggle").getAttribute("aria-checked") === "true", "the switch posts: " + JSON.stringify(s.posts));
  check($("ssh-port").value === "2422", "port shown");
  // Port: 1024..65535 on blur, before any request.
  for (const bad of ["80", "1023", "65536", "abc", "22.5", ""]) {
    $("ssh-port").value = bad; fire($("ssh-port"), "blur"); await settle();
    check($("ssh-port-error").textContent !== "" && $("ssh-port").getAttribute("aria-invalid") === "true", "refused locally: " + JSON.stringify(bad));
  }
  check(s.posts.length === 1, "no request for a bad port");
  $("ssh-port").value = "2522"; fire($("ssh-port"), "blur"); await settle();
  check(s.posts.at(-1).port === 2522 && $("ssh-port-error").textContent === "", "a good port posts: " + JSON.stringify(s.posts.at(-1)));
  // quinced's refusal (in use, a rule's port) shows under the field, and the shown port goes back.
  s.portError = "Port 3000 is already in use."; $("ssh-port").value = "3000"; fire($("ssh-port"), "blur"); await settle();
  check($("ssh-port-error").textContent === "Port 3000 is already in use." && $("ssh-port").value === "2522", "server error shown, port restored");
  check(unhandled.length === 0, "no unhandled rejections: " + unhandled.join("\n"));
  done("ssh_page");
})();
