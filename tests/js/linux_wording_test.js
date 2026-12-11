"use strict";
// P3 M3: the Manager's visible text names Linux and Quince, never Windows or WSMac. The guest's own names (the
// Windows/Quince-share folder inside macOS) are not in these pages. Only the About credits paragraph may name
// WSMac. Usage: node linux_wording_test.js <src/wsm-manager/app.js>
const fs = require("fs");
const path = require("path");
const { check, done } = require("./fake_dom");
const dir = path.dirname(process.argv[2]);
const BAD = /Windows|Explorer|Start menu|\.wsmacconfig|WSMac/;
const visible = (html) => html.replace(/Windows\/Quince-share/g, "")   // the guest folder keeps its name (P2)
  .replace(/<!--[\s\S]*?-->/g, "").replace(/<(script|style)[\s\S]*?<\/\1>/g, "")
  .replace(/<p[^>]*id="about-credits"[\s\S]*?<\/p>/, "")
  .replace(/<(?:[^>"]|"[^"]*")*>/g, "\n");   // tags and their attributes are not text
const alt = (html) => [...html.matchAll(/(?:aria-label|title|placeholder|alt)="([^"]*)"/g)].map((m) => m[1]).join("\n");
for (const f of ["index.html", "setup.html"]) {
  const html = fs.readFileSync(path.join(dir, f), "utf8");
  for (const line of (visible(html) + "\n" + alt(html)).split("\n")) check(!BAD.test(line), `${f}: ${line.trim()}`);
}
const idx = fs.readFileSync(path.join(dir, "index.html"), "utf8");
check(/id="about-credits"[^>]*>[^<]*WSMac/.test(idx), "the About credits line names WSMac");
const text = visible(idx);
for (const want of ["in Files", "the app grid", "~/.config/quince/quince.conf"])
  check(text.includes(want), "index.html says: " + want);
check(!fs.readFileSync(process.argv[2], "utf8").includes("appendWindowsPath"), "appendWindowsPath is appendHostPath");
check(!/chrome\??\.webview/.test(fs.readFileSync(process.argv[2], "utf8")), "no window.chrome.webview left in app.js");
done("linux_wording_test");
