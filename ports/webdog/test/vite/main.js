// The suite's Vite page (../pages/vite.html and vite*.js, vitea.css), as Vite builds an application: a module
// entry, chunks loaded by import(), a chunk shared by all (named by a modulepreload link in the page), a chunk's
// style sheet waited for by Vite's preload helper (a link element's load event), and Vite's modulepreload
// polyfill. Made by `vite build` (Vite 8.3.8) in a copy of this directory, with this config; dist/index.html is
// pages/vite.html, the rest copied as they are.
import { label } from "./shared.js";
window.viteLog = ["main " + label];
R("vite.entry-ran", true);
import("./a.js").then(function (m) {
  var a = m.a();
  R("vite.import-a", a === "a shared", a);
  return import("./b.js");
}).then(function (m) {
  var b = m.b();
  R("vite.import-b", b === "b shared", b);
  R("vite.order", window.viteLog.join() === "main shared,a,b", window.viteLog.join());
  // (Once the page is laid out: before that, WebDog has no computed style but an element's own.)
  var styled = function () {
    var cs = getComputedStyle(document.getElementById("vbox"));
    R("vite.css-chunk", cs.backgroundColor === "rgb(32, 160, 64)", cs.backgroundColor);
    // (The shared chunk, named by a modulepreload link and imported by all three, ran once.)
    R("vite.shared-once", window.sharedRuns === 1, String(window.sharedRuns));
  };
  if (document.readyState === "complete") setTimeout(styled, 0); else window.addEventListener("load", function () { setTimeout(styled, 0); });
}, function (e) { R("vite.import-a", false, "threw " + e); });
