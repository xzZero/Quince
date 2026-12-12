"use strict";
// Applies badges, restart banner and .wsmacconfig sync (UI-5). Badges come from wsmacd's
// "applies" map; a next-start change while macOS runs shows the banner, which goes when macOS
// stops or restarts from it; a hand edit of the file shows on the next read, but never replaces a
// field the user is editing. Usage: node settings_sync_test.js <src/wsm-manager/app.js>
const { load, settle, reply, check, done, fire } = require("./fake_dom");
const file = process.argv[2];
const unhandled = [];
process.on("unhandledRejection", (e) => { const s = String(e && e.stack || e); if (!/at renderApps /.test(s)) unhandled.push(s); });

(async () => {
  const values = { "network.localhostForwarding": true, "network.excludePorts": "", "proxy.mode": "manual",
                   "proxy.server": "old:8080", "proxy.bypass": "", "user.default": "wsm" };
  let vmState = "ready";
  const calls = [];
  const fetch = async (url, init = {}) => {
    const path = url.replace(/^https?:\/\/[^/]+/, "");
    if (init.method === "POST") calls.push(path);
    if (path === "/api/apps") return reply([]);
    if (path === "/api/vm/status") return reply({ state: vmState });
    if (path === "/api/vm/stop") { vmState = "stopped"; return reply({ ok: true }); }
    if (path === "/api/vm/start") { vmState = "ready"; return reply({ ok: true }); }
    if (path === "/api/settings/wsmacconfig" && init.method === "POST") {
      const b = JSON.parse(init.body); values[b.key] = b.value;
      return reply({ ok: true, applies: b.key === "user.default" ? "now" : "next-start" });
    }
    if (path === "/api/settings/wsmacconfig")
      return reply({ path: "x", values, interop_allow: [], warnings: ["proxy.server: bad"],
                     applies: { "network.localhostForwarding": "next-start", "user.default": "now", "proxy.mode": "next-start" } });
    return reply({});
  };
  const w = load(file, { fetch });
  await settle();
  const $ = (id) => w.document.getElementById(id);
  $("restart-banner").hidden = true;   // index.html starts it hidden; the fake DOM does not parse it
  await w.ctx.refreshRuntime().catch(() => {}); await w.ctx.refreshWsmacConfig(); await settle();

  // badges_from_get
  check($("cfg-forwarding-badge").textContent === "Next start" && $("cfg-forwarding-badge").dataset.applies === "next-start", "forwarding badge");
  check($("cfg-user-default-badge").textContent === "Applies now", "user badge: " + $("cfg-user-default-badge").textContent);
  check($("cfg-warnings").textContent.includes("proxy.server: bad") && $("cfg-warnings-network").textContent.includes("proxy.server: bad"), "warnings on Developer and Network");

  // banner_after_restart_change: a now-change shows no banner; a next-start change while running does.
  $("cfg-user-default").value = "dev"; await $("cfg-user-default").onchange(); await settle();
  check($("restart-banner").hidden === true, "no banner for an applies-now change");
  await $("cfg-forwarding").click(); await settle();
  check($("restart-banner").hidden === false, "banner after a next-start change while macOS runs");
  await $("restart-later").click(); await settle();
  check($("restart-banner").hidden === true, "Later hides it");

  // banner_clears_after_restart: Restart macOS stops and starts, then the banner is gone.
  await $("cfg-forwarding").click(); await settle();
  check($("restart-banner").hidden === false, "banner again");
  await $("restart-now").click(); await settle();
  check(calls.includes("/api/vm/stop") && calls.indexOf("/api/vm/start") > calls.indexOf("/api/vm/stop"), "restart = stop then start: " + calls.join(","));
  check($("restart-banner").hidden === true, "banner gone after the restart");

  // A next-start change while macOS is stopped needs no banner; a stop clears a pending one.
  await $("cfg-forwarding").click(); await settle();
  vmState = "stopped"; await w.ctx.refreshRuntime().catch(() => {}); await settle();
  check($("restart-banner").hidden === true, "a stop clears the banner");
  await $("cfg-forwarding").click(); await settle();
  check($("restart-banner").hidden === true, "no banner while macOS is stopped");

  // hand_edit_conflict: an unsaved edit stays and the file value is offered.
  $("cfg-proxy-server").value = "mine:1"; fire($("cfg-proxy-server"), "input");
  values["proxy.server"] = "file:2";
  fire(w.ctx, "focus"); await w.ctx.refreshWsmacConfig(); await settle();
  check($("cfg-proxy-server").value === "mine:1", "the user's edit stays");
  check($("cfg-proxy-server-error").textContent.includes("Changed in the file: file:2"), "file value offered: " + $("cfg-proxy-server-error").textContent);
  const use = $("cfg-proxy-server-error").querySelector("button");
  check(use && use.textContent === "Use file value", "Use file value button");
  await use.click(); await settle();
  check($("cfg-proxy-server").value === "file:2" && $("cfg-proxy-server-error").textContent === "", "file value taken");
  // Without an edit, a hand edit simply shows.
  values["proxy.bypass"] = "*.corp";
  await w.ctx.refreshWsmacConfig(); await settle();
  check($("cfg-proxy-bypass").value === "*.corp", "a hand edit shows on the next read");

  check(unhandled.length === 0, "no unhandled rejection: " + unhandled.join("|"));
  done("settings_sync_test");
})().catch((e) => { console.error("settings_sync_test: " + (e && e.stack || e)); process.exit(1); });
