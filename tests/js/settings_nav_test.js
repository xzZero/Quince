"use strict";
// Settings pages (UI-3): #settings/<page> opens one page, the nav marks it aria-current and
// focuses its heading, only that page's data is fetched, search filters the nav, arrow keys move
// in the nav, Esc and Alt+Left go back to the library, and an unsaved field asks before leaving.
// Usage: node settings_nav_test.js <src/wsm-manager/app.js>
const { load, settle, reply, check, done, fire } = require("./fake_dom");
const file = process.argv[2];
const unhandled = [];
process.on("unhandledRejection", (e) => { const s = String(e && e.stack || e); if (!/at renderApps /.test(s)) unhandled.push(s); });

(async () => {
  const fetched = [];
  const fetch = async (url) => {
    const path = url.replace(/^https?:\/\/[^/]+/, "");
    fetched.push(path);
    if (path === "/api/apps") return reply([]);
    if (path === "/api/settings/wsmacconfig")
      return reply({ path: "x", values: { "network.excludePorts": "", "proxy.mode": "auto" }, interop_allow: [], warnings: [],
        applies: { "automount.enabled": "next-start", "interop.enabled": "now", "interop.appendHostPath": "next-start",   // as wsmacd sends it
          "network.localhostForwarding": "next-start", "network.excludePorts": "next-start", "user.default": "now", "proxy.mode": "next-start",
          "proxy.server": "next-start", "proxy.bypass": "next-start", "resources.maxDiskSize": "now" } });
    return reply({});
  };
  const stored = {};
  const asks = [];
  let answer = true;
  // Like a browser, an id that index.html lacks and no script made is null (the fake would make it).
  const known = new Set([...require("fs").readFileSync(require("path").join(require("path").dirname(file), "index.html"), "utf8").matchAll(/id="([^"]+)"/g)].map((m) => m[1]));
  const w = load(file, {
    fetch,
    before: (doc) => { const get = doc.getElementById.bind(doc); doc.getElementById = (id) => (known.has(id) || doc._ids.has(id) ? get(id) : null); },
    extra: {
      sessionStorage: { getItem: (k) => stored[k] ?? null, setItem: (k, v) => { stored[k] = v; } },
      confirm: (m) => { asks.push(m); return answer; },
    },
  });
  await settle();
  const $ = (id) => w.document.getElementById(id);
  const go = async (hash) => { w.ctx.location.hash = hash; fire(w.ctx, "hashchange"); await settle(); };
  const PAGES = ["general", "appearance", "keyboard", "network", "ports", "storage", "resources", "ssh", "interop", "devices", "instances", "developer", "about"];

  // L-322: Developer opened first shows the .wsmacconfig path at once.
  await go("#settings/developer");
  check($("cfg-path").textContent === "x", "Developer shows the file path on its own: " + $("cfg-path").textContent);
  fire(w.document, "keydown", { key: "Escape" }); await settle();
  delete stored["wsmac-settings-page"];

  // unknown_page_is_general, and a plain #settings opens the last page (none yet: General).
  await go("#settings");
  check($("settings").hidden === false && $("library").hidden === true, "settings view shown, library hidden");
  check($("page-general").hidden === false && $("nav-general").getAttribute("aria-current") === "page", "General by default");
  check(w.document.activeElement === $("page-general-title"), "the page heading has focus");
  await go("#settings/nope");
  check($("page-general").hidden === false, "an unknown page opens General");

  // refresh_only_current_page: Network reads the config, not USB devices.
  fetched.length = 0;
  await go("#settings/network");
  check(PAGES.every((p) => $("page-" + p).hidden === (p !== "network")), "only Network is shown");
  check($("nav-network").getAttribute("aria-current") === "page" && $("nav-general").getAttribute("aria-current") === null, "nav marks Network");
  check(fetched.includes("/api/settings/wsmacconfig") && !fetched.includes("/api/usb/devices"), "fetched: " + fetched.join(","));

  // esc_returns_to_library; opens_last_page next time.
  fire(w.document, "keydown", { key: "Escape" }); await settle();
  check($("settings").hidden === true && $("library").hidden === false, "Esc leaves Settings");
  check(w.document.activeElement === $("open-settings"), "focus back on the Settings button");
  await $("open-settings").click(); await settle();
  check($("page-network").hidden === false, "the gear opens the last page");

  // nav_arrow_keys: ArrowDown moves to the next link, End to the last, Home to the first.
  $("nav-network").focus();
  fire($("settings-nav"), "keydown", { key: "ArrowDown" });
  check(w.document.activeElement === $("nav-ports"), "ArrowDown moves focus");
  fire($("settings-nav"), "keydown", { key: "End" });
  check(w.document.activeElement === $("nav-about"), "End goes to the last link");
  fire($("settings-nav"), "keydown", { key: "Home" });
  check(w.document.activeElement === $("nav-general"), "Home goes to the first link");
  fire($("settings-nav"), "keydown", { key: "ArrowUp" });
  check(w.document.activeElement === $("nav-general"), "ArrowUp stops at the first link");

  // search_filters: "proxy" leaves only Network; no match shows the note; Ctrl+F focuses search.
  const ev = fire(w.document, "keydown", { key: "f", ctrlKey: true });
  check(w.document.activeElement === $("settings-search"), "Ctrl+F focuses search");
  $("settings-search").value = "proxy"; fire($("settings-search"), "input");
  check(PAGES.every((p) => $("nav-" + p).hidden === (p !== "network")), "proxy matches only Network");
  $("settings-search").value = "memory cpu"; fire($("settings-search"), "input");
  check($("nav-resources").hidden === false && $("nav-network").hidden === true, "every word must match");
  $("settings-search").value = "zebra"; fire($("settings-search"), "input");
  check($("search-empty").hidden === false, "no match note shown");
  // P6 UI-9: Esc in a filled search field clears it and stays in Settings (it stops before the leave handler);
  // Esc in the empty field goes on to leave.
  let stopped = false;
  const esc = () => { stopped = false; return fire($("settings-search"), "keydown", { key: "Escape", stopPropagation() { stopped = true; } }); };
  esc();
  check($("settings-search").value === "" && PAGES.every((p) => $("nav-" + p).hidden === false) && $("search-empty").hidden === true && stopped && !$("settings").hidden, "search_escape_clears_first");
  esc();
  check(!stopped, "search_escape_empty_goes_on");
  $("settings-search").value = ""; fire($("settings-search"), "input");
  check(PAGES.every((p) => $("nav-" + p).hidden === false) && $("search-empty").hidden === true, "empty search shows all");

  // unsaved_asks_before_leaving: an edited field marks its nav link; leaving asks; Keep editing stays.
  await go("#settings/network");
  $("cfg-proxy-server").value = "proxy:8080"; fire($("cfg-proxy-server"), "input");
  check($("nav-network").classList.contains("dirty"), "the nav link shows the unsaved dot");
  answer = false;
  fire(w.document, "keydown", { key: "ArrowLeft", altKey: true }); await settle();
  check(asks.length === 1 && /Proxy server/.test(asks[0]) && $("settings").hidden === false, "asked, and stayed: " + asks[0]);
  answer = true;
  fire(w.document, "keydown", { key: "ArrowLeft", altKey: true }); await settle();
  check($("settings").hidden === true && !$("nav-network").classList.contains("dirty"), "discarded and left");

  const html = require("fs").readFileSync(require("path").join(require("path").dirname(file), "index.html"), "utf8");
  for (const p of PAGES) {
    check(new RegExp(`<a[^>]*id="nav-${p}"[^>]*href="#settings/${p}"`).test(html), "nav link for " + p);
    check(new RegExp(`<section[^>]*id="page-${p}"`).test(html) && new RegExp(`<h2[^>]*id="page-${p}-title"[^>]*tabindex="-1"`).test(html), "page and heading for " + p);
  }
  // L-322: in a narrow window (150 %) the row of pages wraps instead of cutting "Developer" and "About" off.
  const css = require("fs").readFileSync(require("path").join(require("path").dirname(file), "styles.css"), "utf8");
  const narrow = /@media \(max-width: 900px\) \{([\s\S]*?)\n\}/.exec(css);
  check(narrow && /\.settings-nav ul \{[^}]*flex-wrap: wrap/.test(narrow[1]) && !/\.settings-nav ul \{[^}]*overflow-x/.test(narrow[1]), "narrow nav wraps");
  check(unhandled.length === 0, "no unhandled rejection: " + unhandled.join("|"));
  done("settings_nav_test");
})().catch((e) => { console.error("settings_nav_test: " + (e && e.stack || e)); process.exit(1); });
