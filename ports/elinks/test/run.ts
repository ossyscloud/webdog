// ELinks (components/webdog/ports/elinks) inside OSSys on the whole stack in Node: `elinks -dump` of a local HTML file
// gives its text, with a table laid out and a link listed (a dump runs no scripts: ELinks turns them off for it).
// Its scripts (QuickJS-ng, over libdom) are tried as ELinks's own tests try them (test/js/assert in its source):
// `--test 1` loads a page whose script makes console.assert()s and calls console.exit(), and the exit status says
// whether any failed; one page that should pass (the DOM read and changed, JSON, a closure) and one
// that should fail. Run the recipe first. In the build environment:
//
//   node components/webdog/ports/elinks/test/run.ts
import { boot, install, root, runProgram } from "@ossys/test-kit";

const elinks = new URL(".cache/ports/out/usr/bin/elinks", root);
const s = await boot();
await s.root.createDirAtAsync("data", 0o755);
await s.root.createDirAtAsync("tmp", 0o777);
await install(s, "data/pass.html", new TextEncoder().encode(`<html><body>
<p id="para">first</p><ul><li>one</li><li>two</li></ul>
<script>
console.error("pass.html");
console.assert(document.getElementById("para").textContent === "first", "getElementById");
console.assert(document.getElementsByTagName("li").length === 2, "two items");
document.getElementById("para").innerHTML = "<b>changed</b>";
console.assert(document.getElementById("para").outerHTML === '<p id="para"><b>changed</b></p>', "innerHTML");
console.assert(JSON.stringify({ a: [1, 2] }) === '{"a":[1,2]}', "JSON");
function counter() { var n = 0; return function () { return ++n; }; }
var c = counter(); c(); console.assert(c() === 2, "closure");
console.assert([3, 1, 2].sort().join() === "1,2,3", "sort");
console.exit();
</script></body></html>
`), 0o644);
await install(s, "data/fail.html", new TextEncoder().encode(`<html><body><script>
console.error("fail.html");
console.assert(6 * 7 === 42, "arithmetic");
console.assert(1 % 2 === 0, "1 is not even");
console.exit();
</script></body></html>
`), 0o644);
await install(s, "data/t.html", new TextEncoder().encode(`<!DOCTYPE html>
<html><head><title>Test page</title></head>
<body>
<h1>Hello from OSSys</h1>
<table border="1"><tr><td>left cell</td><td>right cell</td></tr></table>
<p>A <a href="http://example.com/">link</a>.</p>
<script>document.write('<p>Written by ' + 'QuickJS ' + (6 * 7) + '</p>');</script>
</body></html>
`), 0o644);

const problems: string[] = [];
async function dump(args: string): Promise<string> {
  const { result } = await runProgram(s, elinks, "elinks", 180_000, args);
  const out = result.output.replaceAll("\r\n", "\n");
  console.log(`$ elinks ${args}  (${result.ms} ms)\n${out.trimEnd().split("\n").map((l) => `  | ${l}`).join("\n")}`);
  if (result.status !== "pass") problems.push(`elinks ${args}: ${result.status}, exit ${result.exit}`);
  return out;
}

const on = await dump("-no-home -dump file:///data/t.html");
for (const want of ["Hello from OSSys", "left cell", "right cell", "1. http://example.com/"]) {
  if (!on.includes(want)) problems.push(`the dump has no "${want}"`);
}
if (on.includes("Written by")) problems.push("the dump ran the page's script");
// (Double-quoted words stay whole on the Supervisor's command line.)
const test = '--test 1 --eval "set ecmascript.enable = 1" --eval "set ecmascript.enable_console_log = 1" ' +
  '--eval "set ui.sessions.fork_on_start = 0" --no-connect 1 --no-home 1';
async function script(file: string, pass: boolean): Promise<void> {
  const { result } = await runProgram(s, elinks, "elinks", 180_000, `${test} file:///data/${file}`);
  const out = result.output.replaceAll("\r\n", "\n");
  console.log(`$ elinks --test 1 ... ${file}  (${result.ms} ms)\n${out.trimEnd().split("\n").map((l) => `  | ${l}`).join("\n")}`);
  if ((result.exit === 0) !== pass) problems.push(`${file}: exit ${result.exit}, ${pass ? "not passing" : "not failing"}`);
  if (/function signature mismatch|RuntimeError|unreachable/.test(out)) problems.push(`${file}: crashed`);
}
await script("pass.html", true);
await script("fail.html", false);
const version = await dump("-no-home -version");
if (!/ELinks 0\.20/.test(version) || !/ECMAScript/i.test(version)) problems.push("-version does not say ELinks 0.20 with ECMAScript");

console.log(problems.length ? `FAIL elinks: ${problems.join("; ")}` : "pass elinks");
process.exit(problems.length ? 1 : 0);
