// The suite's reporting, in ES5 so that any engine runs it: each check prints one console line,
// "RESULT <name> PASS|FAIL [detail]", which the runner (../run.ts) reads from NetSurf's log. A check
// whose script did not run at all (a syntax the engine lacks) prints nothing, and the runner counts
// it as failed; the runner finds every check's name in the page's source (R(" and T(").
function R(name, ok, info) {
  console.log("RESULT " + name + " " + (ok ? "PASS" : "FAIL") + (info ? " " + info : ""));
}
function T(name, fn) {
  var v;
  try { v = fn(); } catch (e) { R(name, false, "threw " + e); return; }
  R(name, v === true, v === true ? "" : "got " + v);
}
