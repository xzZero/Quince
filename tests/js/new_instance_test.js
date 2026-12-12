"use strict";
// P4 V3: the new-instance form in Settings > macOS instances. The name is checked like quinced's
// (32 chars, a-z 0-9 -, first alphanumeric) and against GET /api/instances; the licence tick is
// cleared after every submit; the server's error text is shown; the version select and the error
// are built with textContent. Unsupported versions send allow_unsupported.
// Usage: node new_instance_test.js <app.js>
const { load, settle, reply, check, done, fire } = require("./fake_dom");
const file = process.argv[2];
process.on("unhandledRejection", (e) => { if (!/at renderApps /.test(String(e && e.stack || e))) { console.error(e); process.exit(1); } });

(async () => {
  const s = { posts: [], err: null };
  const fetch = async (url, init = {}) => {
    const path = url.replace(/^https?:\/\/[^/]+/, "");
    if (init.method === "POST") { s.posts.push({ path, body: JSON.parse(init.body) }); return s.err ? reply({ ok: false, error: s.err }, 409) : reply({ ok: true }); }
    if (path === "/api/instances") return reply({ default: "main", instances: [{ name: "main", state: "stopped", macos: "tahoe", macos_name: "macOS Tahoe", macos_version: 26, ready: true }] });
    if (path === "/api/versions") return reply({ versions: [
      { slug: "tahoe", name: "macOS Tahoe", supported: true }, { slug: "sequoia", name: "macOS Sequoia", supported: false }, { slug: "sonoma", name: "macOS Sonoma", supported: false }] });
    if (path === "/api/windows" || path === "/api/apps") return reply([]);
    return reply({});
  };
  const w = load(file, { fetch, hash: "#settings/instances" });
  const $ = (id) => w.document.getElementById(id);
  await settle(); await w.ctx.refreshInstances().catch(() => {}); await settle();
  const submit = async (name, ver, licence) => {
    $("new-instance-name").value = name; $("new-instance-version").value = ver; $("new-instance-licence").checked = licence;
    await $("new-instance-start").click(); await settle();
  };
  const err = () => $("new-instance-error").textContent;

  // Final review M4: an unsupported version says so in the select, as in the versions list.
  check($("new-instance-version").children.map((o) => o.textContent).join() === "macOS Tahoe,macOS Sequoia (not verified),macOS Sonoma (not verified)", "select lists the versions: " + $("new-instance-version").children.map((o) => o.textContent));

  await submit("Bad_Name", "tahoe", true);
  check(!s.posts.length && err() !== "", "invalid name refused: " + err());
  await submit("-x", "tahoe", true);
  check(!s.posts.length, "leading hyphen refused");
  await submit("a".repeat(33), "tahoe", true);
  check(!s.posts.length, "33 characters refused");

  await submit("main", "tahoe", true);
  check(!s.posts.length && /already exists/.test(err()), "duplicate name refused: " + err());
  check($("new-instance-licence").checked === false, "licence reset after the duplicate refusal");

  await submit("work", "tahoe", false);
  check(!s.posts.length && /licen[cs]e/i.test(err()), "no licence: refused: " + err());

  await submit("work", "sonoma", true);
  const p = s.posts[0];
  check(p && p.path === "/api/setup/begin" && p.body.instance === "work" && p.body.macos === "sonoma" && p.body.license_accepted === true && p.body.allow_unsupported === true && p.body.via === "setup wizard", "posted: " + JSON.stringify(p));
  check($("new-instance-licence").checked === false, "licence reset after success");
  check($("toast").textContent === "Setting up work.", "success toast: " + $("toast").textContent);

  // Final review M3: Enter (the form's submit) while a submit is in flight posts nothing more.
  $("new-instance-name").value = "dup"; $("new-instance-version").value = "tahoe"; $("new-instance-licence").checked = true;
  $("new-instance-start").click(); fire($("new-instance"), "submit"); await settle();
  check(s.posts.filter((x) => x.body.instance === "dup").length === 1, "double submit posts once: " + s.posts.length);
  s.posts.length = 1;
  await submit("two", "tahoe", true);
  check(s.posts[1].body.allow_unsupported === false, "supported version: allow_unsupported false");

  s.err = "macOS runs in main. Shut it down first.";
  await submit("three", "tahoe", true);
  check(err() === s.err, "server error shown: " + err());
  check($("new-instance-licence").checked === false, "licence reset after failure");

  done("new_instance_test");
})().catch((e) => { console.error(e); process.exit(1); });
