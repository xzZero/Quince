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
      // a tile template as index.html has it (the fake DOM does not parse markup)
      doc.getElementById("tile-tpl").content = { firstElementChild: { cloneNode: () => {
        const t = doc.createElement("button"); t.className = "tile";
        const n = doc.createElement("span"); n.className = "tile-name"; t.append(doc.createElement("img"), n);
        t.getBoundingClientRect = () => ({ left: 40, bottom: 120 });
        return t;
      } } };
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

  // P6 UI-9: Esc stops there (a System Apps dialog under the menu stays open); Tab closes the menu from its
  // tile, so the browser moves on from the tile.
  let prevented = false; w.exposed.showMenu(10, 10, { id: "com.example.editor", name: "Editor" });
  fire(doc, "keydown", { key: "Escape", preventDefault() { prevented = true; } });
  check(menu.hidden && prevented, "menu_escape_not_dialog");
  tile.focus(); w.exposed.showMenu(10, 10, { id: "com.example.editor", name: "Editor" });
  fire(menu, "keydown", { key: "Tab" });
  check(menu.hidden && doc.activeElement === tile, "menu_tab_closes_to_tile");
  // A System Apps tile opens the menu inside the modal dialog (the page outside it is inert); later it opens on the page.
  const dialog = doc.getElementById("system-apps");
  dialog.open = true; w.exposed.showMenu(10, 10, { id: "com.apple.Safari", name: "Safari" });
  check(menu.parentNode === dialog && doc.activeElement === open, "menu_inside_open_dialog");
  fire(doc, "keydown", { key: "Escape" }); dialog.open = false;
  w.exposed.showMenu(10, 10, { id: "com.example.editor", name: "Editor" });
  check(menu.parentNode === doc.body, "menu back on the page");
  fire(doc, "keydown", { key: "Escape" });
  // Closing System Apps puts focus back on its folder tile.
  const folder = doc.createElement("button"); folder.className = "tile system-folder"; doc.getElementById("shelf").appendChild(folder);
  doc.createElement("button").focus(); fire(dialog, "close");
  check(doc.activeElement === folder, "dialog_close_returns_focus");

  // P6 UI-9: the menu key and Shift+F10 on an app tile open its menu below the tile; a second event for the same
  // press (the browser's contextmenu) keeps focus in the menu; a built-in suggestion has no menu.
  const t2 = w.ctx.makeTile({ id: "com.example.notes", name: "Notes" }, 0, false);
  t2.focus(); let kp = false;
  fire(t2, "keydown", { key: "ContextMenu", preventDefault() { kp = true; } });
  check(!menu.hidden && kp && doc.activeElement === open && menu.style.left === "40px" && menu.style.top === "120px", "menu_key_opens_menu: " + menu.style.left + "," + menu.style.top);
  fire(t2, "contextmenu", { clientX: 40, clientY: 120 });
  check(doc.activeElement === open, "a second open keeps focus in the menu");
  fire(doc, "keydown", { key: "Escape" });
  check(menu.hidden && doc.activeElement === t2, "Esc back on the tile after the menu key");
  fire(t2, "keydown", { key: "F10", shiftKey: true });
  check(!menu.hidden, "shift_f10_opens_menu");
  fire(doc, "keydown", { key: "Escape" });
  const t3 = w.ctx.makeTile({ id: "builtin.safari", name: "Safari", builtin: true }, 0, false);
  fire(t3, "keydown", { key: "ContextMenu" });
  check(menu.hidden, "no menu on a built-in suggestion");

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
