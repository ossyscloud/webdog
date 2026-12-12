// A worker for workers.html: it answers the page's commands, and reports a few checks itself (through its
// console, which goes to the page's).
importScripts("check.js");
R("workers.import-scripts", typeof T === "function");
T("workers.scope", function () {
  return self instanceof WorkerGlobalScope && self instanceof EventTarget && typeof document === "undefined" && name === "echo" &&
    /\/wkecho\.js$/.test(location.pathname) && location.origin === origin && typeof navigator.userAgent === "string" || [name, location.href, origin].join(" ");
});
var ticks = [];
function ticked(t) {
  ticks.push(t);
  if (ticks.length === 4) setTimeout(function () {
    var s = ticks.join();
    R("workers.timers", ticks.indexOf("a") < ticks.indexOf("b") && s.split("i").length === 3 && ticks.length === 4, s);
  }, 100);
}
setTimeout(function () { ticked("b"); }, 40);
setTimeout(function () { ticked("a"); }, 10);
var n = 0, iv = setInterval(function () { if (++n === 2) clearInterval(iv); ticked("i"); }, 15);
onmessage = function (e) {
  var d = e.data;
  if (d && d.cmd === "transfer") { postMessage({ kind: "transfer", len: d.buf.byteLength, first: new Uint8Array(d.buf)[0] }); return; }
  if (d && d.cmd === "back") { var b = new ArrayBuffer(8); new Uint8Array(b)[0] = 9; postMessage({ kind: "back", buf: b }, [b]); postMessage({ kind: "back-detached", len: b.byteLength }); return; }
  if (d && d.cmd === "fetch") {
    fetch("check.js").then(function (r) { return r.text().then(function (t) { postMessage({ kind: "fetch", ok: r.status === 200 && t.indexOf("function R") >= 0, why: r.status }); }); },
      function (x) { postMessage({ kind: "fetch", ok: false, why: String(x) }); });
    return;
  }
  if (d && d.cmd === "xhr") { var x = new XMLHttpRequest(); x.open("GET", "check.js", false); x.send(); postMessage({ kind: "xhr", ok: x.status === 200 && x.responseText.indexOf("function T") >= 0, why: x.status }); return; }
  if (d && d.cmd === "blob") {
    d.blob.arrayBuffer().then(function (a) {
      var u = new Uint8Array(a).reverse(), out = new Blob([u], { type: d.blob.type });
      postMessage({ kind: "blob", blob: out, size: d.blob.size });
      return fetch("/echo", { method: "POST", body: out }).then(function (r) { return r.arrayBuffer(); }).then(function (b) {
        var got = Array.prototype.join.call(new Uint8Array(b));
        var fr = new FileReaderSync().readAsArrayBuffer(out);
        postMessage({ kind: "blob-post", ok: got === "254,255,2,1,0" && fr.byteLength === 5, why: got });
      });
    });
    return;
  }
  if (d && d.cmd === "throw") { console.log("about to throw %d", 1); throw new Error("boom"); }
  postMessage({ kind: "echo", value: d });
};
