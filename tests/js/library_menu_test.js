"use strict";
// A2-6 (keyboard walk finding): an app tile's menu (right-click, Shift+F10 or the menu key) is a
// role="menu": Up and Down arrows move between its items and wrap, and Esc closes it and puts
// focus back on the tile it was opened from.
// Usage: node library_menu_test.js <src/wsm-manager/app.js>
const { load, settle, reply, check, done, fire } = require("./fake_dom");
const file = process.argv[2];
process.on("unhandledRejection", (e) => { if (!/at renderApps /.test(String(e && e.stack || e))) { console.error(e); process.exit(1); } });

const posts = [];
(async () => {
  const w = load(file, {
    fetch: async (url, init = {}) => { if (init.method === "POST") posts.push({ path: url.replace(/^https?:\/\/[^/]+/, ""), body: JSON.parse(init.body) }); return reply(/\/api\/apps$/.test(url) ? [] : {}); },
    expose: ["showMenu", "state"],
    extra: { innerWidth: 1000, innerHeight: 700 },
    before: (doc) => {
      const menu = doc.getElementById("menu");
      for (const act of ["open", "pin", "remove"]) { const b = doc.createElement("button"); b.dataset.act = act; b.setAttribute("role", "menuitem"); menu.appendChild(b); }
    },
  });
  await settle();
  const doc = w.document, menu = doc.getElementById("menu");
  const [open, pin, remove] = menu.querySelectorAll("button");
  const tile = doc.createElement("button"); tile.className = "tile";
  tile.focus();
  w.exposed.showMenu(10, 10, { id: "com.example.editor", name: "Editor" });
  check(!menu.hidden && doc.activeElement === open, "the menu opens with focus on its first item");

  const key = (k) => fire(menu, "keydown", { key: k });
  key("ArrowDown"); check(doc.activeElement === pin, "Down moves to the next item");
  key("ArrowDown"); check(doc.activeElement === remove, "Down reaches Remove");
  key("ArrowDown"); check(doc.activeElement === open, "Down on the last item wraps to the first");
  key("ArrowUp"); check(doc.activeElement === remove, "Up on the first item wraps to the last");

  fire(doc, "keydown", { key: "Escape" });
  check(menu.hidden && w.exposed.state.menuFor === null, "Esc closes the menu");
  check(doc.activeElement === tile, "Esc puts focus back on the tile the menu came from");

  // A click elsewhere closes the menu without moving focus back.
  w.exposed.showMenu(10, 10, { id: "com.example.editor", name: "Editor" });
  const other = doc.createElement("button"); other.focus();
  fire(doc, "click", { target: other });
  check(menu.hidden && doc.activeElement === other, "a click elsewhere closes the menu and leaves focus where it went");
  // P3 M3: Pin to dash posts the app id with pinned:true.
  w.exposed.showMenu(10, 10, { id: "com.apple.Safari", name: "Safari" });
  await fire(menu, "click", { target: pin })[0]; await settle();
  check(posts.some((p) => p.path === "/api/apps/pin" && p.body.id === "com.apple.Safari" && p.body.pinned === true), "Pin to dash posts {id, pinned:true}: " + JSON.stringify(posts));
  done("library_menu_test");
})();
