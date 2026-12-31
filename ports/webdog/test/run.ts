// WebDog, our browser based on NetSurf (components/webdog/ports/webdog, /apps/Internet/!WebDog), inside OSSys on the
// whole stack in Node, with the Wimp module and the test host's stand-in screen. Run the recipe first. In the
// build environment:
//
//   node components/webdog/ports/webdog/test/run.ts                  the smoke test and the suite
//   node components/webdog/ports/webdog/test/run.ts --save after     ... also keeps the results as .cache/webdog-suite/after.json
//   node components/webdog/ports/webdog/test/run.ts --table before,after   prints kept results side by side
//   node components/webdog/ports/webdog/test/run.ts --sites [URL...]   the scoreboard of real sites (needs the internet; no URL: test/sites.txt): pictures, figures, script errors (see sites())
//   node components/webdog/ports/webdog/test/run.ts --idle /page.html...   what a settled page costs over 10 s (processor, screen)
//                                                              (a path, /page.html, is one of the suite's pages)
//   node components/webdog/ports/webdog/test/run.ts --busy /tick.html?mode=clock...   what a page that goes on changing
//                                                              costs over 10 s (processor, presents, and for
//                                                              ?mode=flag the time from each change to its paint;
//                                                              --settle S waits S seconds first, 5 by default)
//   node components/webdog/ports/webdog/test/run.ts --media clip.mp4...   what playing a video costs, stage by stage (see media())
//   WEBDOG_PROGRAM=/path/to/program  runs that program in place of the application's !RunImage (for an A/B)
//
// The smoke test: WebDog opens its window (SDL's Wimp hop: a canvas showing a pixel surface) and shows a local
// page fetched by file:. The page has a blue box of its own and writes a red one with JavaScript
// (document.write), so both colours on the surface say that HTML, CSS and scripts worked; then it is run again
// with --enable_javascript=0, and the red box must be missing.
//
// The suite: the pages in pages/, served over http by a server in this process (reached through the Net module
// on a relay in this process, as `ossys run` has it), each page loaded by WebDog once. A page's checks print
// "RESULT <name> PASS|FAIL" with console.log, which WebDog writes to its standard error (our framebuffer
// front end's console); a check whose script never ran is a failure. layout.html is also judged by the
// window's pixels: what its script showed, hid, restyled and added after load must be on the screen as such;
// frames.html likewise (its page changed around an iframe kept, one removed and one added: frame.html), and
// frameset.html (a frame's src, the columns, and in a nested frameset a frame removed, one added and the rows:
// fsframe.html), and geometry.html (the window scrolled by its script), and elements.html (custom elements and
// shadow trees: what they drew, how :defined, :host and their own style sheets styled them, slots), and css.html
// (custom properties, gradients, :has()), and sticky.html (a sticky bar held at the top as the window scrolled in steps,
// with no trace left behind), calc.html (a box of calc(100% - 100px)), webfonts.html (text hidden while a font with
// font-display: block comes, then drawn), objects.html (object-fit), transforms.html (moved, scaled, turned boxes), anim.html (opacity drawn; a box an animation moved, held where it ended) and grid.html (CSS Grid: four
// cells of a grid, each its own colour). vars.html (var() in many style attributes) and styles.html (style sheets
// rewritten, added, removed and moved by a script) and rebuild.html (pictures in floats arriving while the box tree is
// built again; both drawn after) check what once stopped the browser on real sites. partial.html (changes after load
// that only part of the box tree is built again for: their checks by script, and by pixels a picture, a box shrunk and
// one moved with nothing left behind, one hidden and one shown) checks building and drawing parts again.
// console.html is judged by what the console wrote (formatted as browsers show it); cors.html and windows.html
// are served with ?other=<port>, the same server on a second port, another origin (preflights, and a frame of
// another origin); input.html is given the pointer and the keyboard by the desktop's raw input (userInput) and
// checks the events its scripts heard (through listeners, and through handlers that are attributes or properties;
// the moves of a drag; Home and End); urlbar.html has the address bar worked the same way (addressBar: a double
// click selects the whole address, drawn in Classic's highlight colours, and what is typed replaces it; Ctrl-A and Backspace; Ctrl-A,
// Ctrl-C, and Ctrl-V into the page). Each page's output is kept in .cache/webdog-suite/pages/<page>.log;
// WEBDOG_ARGS (-v) is passed to the suite's runs too.
// webpack.html (a runtime as webpack 5 writes it, with chunks loaded by script elements and a style sheet by a link
// element) and vite.html (what Vite 8 built from test/vite: module chunks by import(), a modulepreload link, a chunk's
// style sheet) check that bundlers' chunk loaders work. svg.html is judged by pixels: SVG pictures drawn from http, from
// data: URLs (percent-encoded, raw, ";utf8", base64) in img elements and CSS backgrounds, and inline; their paths filled
// by both rules and stroked with their ends; opacity, currentColor, an aspect kept, what has a mask left out; colours
// with alpha mixed with what is under them; the address in the toolbar drawn. atrules.html checks @layer, @supports,
// @property, at-rules inside one another, inset and selectors that never match; jsonmodules.html JSON and CSS modules.
// diag.html checks that a script's error names what was missing (obj.a.go is not a function).
// workers.html (with wkecho.js, wkmod.js) checks dedicated workers: messages, transfers, fetch, errors, terminate().
// conns.html is loaded through a relay that gives 8 connections at once and refuses more: pictures from 20 hosts all come,
// and room is left. ahead.html: a long file is read a minute ahead of the place it is played at, and on from there.
// The server also makes fonts (/font/: DejaVu as TrueType, WOFF and WOFF2) and pictures (/img/rrggbb.png).
// The checks named in pages/expected.txt must pass, or the run fails.
import { createServer, type Server } from "node:http";
import { networkInterfaces } from "node:os";
import { existsSync, mkdirSync, readFileSync, readdirSync, statSync, writeFileSync } from "node:fs";
import { brotliCompressSync, constants as zlibConstants, deflateSync, crc32 } from "node:zlib";
import { bootStack, FakeAudio, install, NodeRelay, root, runProgram, surfaceOf } from "@ossys/test-kit";

// (With WEBDOG_PROGRAM, the Resources and Fonts beside that program: a build with its own data (ICU's) is tried with it.)
const app = process.env.WEBDOG_PROGRAM ? new URL("./", `file://${process.env.WEBDOG_PROGRAM}`) : new URL(".cache/ports/out/apps/Internet/!WebDog/", root);
const fonts = new URL(".cache/ports/out/usr/share/fonts/dejavu/", root);
const pagesDir = new URL("pages/", import.meta.url);
const keep = new URL(".cache/webdog-suite/", root);
const argv = process.argv.slice(2);
const opt = (name: string) => { const i = argv.indexOf(name); return i >= 0 ? argv[i + 1] : undefined; };
/** The words after an option that are not other options or their values (--save x, --settle 40...). */
const listAfter = (name: string) => {
  const out: string[] = [];
  for (let i = argv.indexOf(name) + 1; i < argv.length; i++) {
    if (argv[i]!.startsWith("--")) { if (["--save", "--wait", "--settle", "--pages", "--table", "--dir", "--trace", "--click", "--after", "--origin", "--steps", "--box", "--threads", "--slow", "--repeat", "--sound"].includes(argv[i]!)) i++; continue; }
    out.push(argv[i]!);
  }
  return out;
};

type Results = Record<string, { ok: boolean; info: string }>;

if (opt("--table")) {
  printTable(opt("--table")!.split(",").map((label) => [label, JSON.parse(readFileSync(new URL(`${label}.json`, keep), "utf8")) as Results]));
  process.exit(0);
}

// The stack: the browser's mounts, the image's /etc, and the network as `ossys run` has it. (The relay's address
// must have a path starting /ossys-: NodeRelay's port takes only those as its own, and gives any other WebSocket
// to Node, where nothing would answer and every fetch would be refused.)
// (--audio, for the scoreboard: the page's sound as a stand-in that plays at the clock's rate and counts what it was
// given, so a site's row says how much sound its media made. Without it there is no sound device, as before.)
const audio = argv.includes("--audio") ? new FakeAudio() : undefined;
audio?.run();
const token = crypto.randomUUID();
const relay = new NodeRelay({ system: true, token });
const s = await bootStack({}, {
  net: relay.port(),
  options: [["network.mode", "Relay only"], ["network.relay", "ws://127.0.0.1/ossys-webdog-test"], ["network.token", token]],
}, { mounts: "/=memfs /dev=devfs /proc=procfs", ...(audio ? { audio } : {}) });
const loaded = await s.kernel.load("wimp");
if (!loaded.ok) throw new Error(`could not load the Wimp: ${loaded.error}`);
// (The theme's highlight colours as the page reports them under Classic, the desktop every test runs on: black, and
// white text. WebDog's address bar draws its selection in them.)
s.host.user({ type: "theme-values", values: [["highlight-bg", "rgb(0, 0, 0)"], ["highlight-text", "rgb(255, 255, 255)"]] });
async function mkdirs(path: string): Promise<void> {
  let at = "";
  for (const part of path.split("/")) { at = at ? `${at}/${part}` : part; await s.root.createDirAtAsync(at, 0o755); }
}
for (const d of ["bin", "sys", "tmp", "home", "data", "usr/bin", "etc/ssl/certs", "apps/Internet/!WebDog/Resources", "apps/Internet/!WebDog/Fonts", "usr/share/fonts/dejavu"]) await mkdirs(d);
const etc = new URL("packages/image/root/etc/", root);
for (const f of readdirSync(etc)) if (statSync(new URL(f, etc)).isFile()) await install(s, `etc/${f}`, readFileSync(new URL(f, etc)), 0o644);
const bundle = new URL(".cache/ports/out/etc/ssl/certs/ca-certificates.crt", root);
if (existsSync(bundle)) await install(s, "etc/ssl/certs/ca-certificates.crt", readFileSync(bundle), 0o644);
for (const dir of ["Resources", "Fonts"]) {
  for (const f of readdirSync(new URL(`${dir}/`, app))) await install(s, `apps/Internet/!WebDog/${dir}/${f}`, readFileSync(new URL(`${dir}/${f}`, app)), 0o644);
}
for (const f of readdirSync(fonts)) await install(s, `usr/share/fonts/dejavu/${f}`, readFileSync(new URL(f, fonts)), 0o644);
// (The CJK and colour emoji fonts, 27 MB, only for the page that wants them: fonts.html. They come with their
// coverage index; no other page may read them.)
const noto = new URL(".cache/ports/out/usr/share/fonts/noto/", root);
if (existsSync(noto) && (opt("--pages") === undefined || opt("--pages")!.split(",").includes("fonts.html"))) {
  await mkdirs("usr/share/fonts/noto");
  for (const f of readdirSync(noto)) await install(s, `usr/share/fonts/noto/${f}`, readFileSync(new URL(f, noto)), 0o644);
}
await install(s, "data/t.html", new TextEncoder().encode(`<!DOCTYPE html>
<html><head><title>Test</title></head>
<body style="margin: 0; background: #ffffff">
<div style="background: #1060c0; width: 300px; height: 120px">HTML</div>
<script>document.write('<div style="background: #c00000; width: 300px; height: 120px">script</div>');</script>
</body></html>
`), 0o644);
const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));
// (WEBDOG_LAYOUT=times or check, for every run: the layout's debugging aids, html/relayout.c.)
if (process.env.WEBDOG_LAYOUT) await s.run(`*set WEBDOG_LAYOUT ${process.env.WEBDOG_LAYOUT}`);
// (WEBDOG_STYLE=nokeep or check, likewise: elements' styles kept or not when the tree is built again, html/keep.c.)
if (process.env.WEBDOG_STYLE) await s.run(`*set WEBDOG_STYLE ${process.env.WEBDOG_STYLE}`);
// (Media Source Extensions, mse.c: WEBDOG_MSE_DEMUX=ffmpeg has FFmpeg's demuxers read the segments in place of WebDog's
// own parsers; WEBDOG_MSE_TRACE=1 has each append and each coded frame said, for comparing the two.)
for (const name of ["WEBDOG_MSE_DEMUX", "WEBDOG_MSE_TRACE"]) if (process.env[name]) await s.run(`*set ${name} ${process.env[name]}`);

/** The canvas's surface (0xRRGGBB pixels), or null. */
function surface(id: number): { pixels: Uint8Array; width: number; height: number } | null {
  const attached = s.host.displayed.filter((c) => c.type === "surface-attach" && c.id === id).pop();
  return attached?.type === "surface-attach" ? surfaceOf(attached.buffer) : null;
}
/** The colours of the canvas's surface, counted. */
function colours(id: number): Map<number, number> {
  const seen = new Map<number, number>();
  const sf = surface(id);
  if (!sf) return seen;
  const { pixels, width, height } = sf;
  for (let i = 0; i < width * height; i++) {
    const v = (pixels[i * 4]! << 16) | (pixels[i * 4 + 1]! << 8) | pixels[i * 4 + 2]!;
    seen.set(v, (seen.get(v) ?? 0) + 1);
  }
  return seen;
}
/** WebDog's window, once it has opened. */
async function windowOf(since: number, ms = 120_000): Promise<number> {
  const t0 = performance.now();
  while (performance.now() - t0 < ms) {
    const open = s.host.displayed.slice(since).find((c) => c.type === "window-open" && c.kind === "canvas");
    if (open && open.type === "window-open") return open.id;
    await sleep(100);
  }
  return -1;
}
/** A WebDog that outlived its limit (begun after process `after`), and what it started, killed by their process ids,
 * so that the Supervisor's prompt comes back and later runs still get a window. */
async function reap(after: number): Promise<void> {
  const procs = s.kernel.processes().filter((p) => p.running && p.pid > after);
  const doomed = new Set(procs.filter((p) => p.name.includes("webdog")).map((p) => p.pid));
  for (let grew = true; grew;) { grew = false; for (const p of procs) if (!doomed.has(p.pid) && doomed.has(p.ppid)) { doomed.add(p.pid); grew = true; } }
  for (const pid of doomed) s.kernel.signal(pid, 9);
  if (doomed.size) console.log(`(killed ${[...doomed].join(", ")}: still running at the limit)`);
  for (const until = performance.now() + 10_000; performance.now() < until && !s.host.output().endsWith("*"); await sleep(100));
}
/** Runs WebDog on `args` while `watch` looks on; `watch` closes the window when it has seen enough. */
async function webdog(args: string, watch: (since: number, out: () => string) => Promise<string[]>): Promise<{ problems: string[]; ms: number; output: string }> {
  const since = s.host.displayed.length, from = s.host.output().length;
  const user = watch(since, () => s.host.output().slice(from));
  const program = process.env.WEBDOG_PROGRAM ? new URL(`file://${process.env.WEBDOG_PROGRAM}`) : new URL("!RunImage", app);
  const lastPid = s.kernel.stats().lastPid;
  const { result } = await runProgram(s, program, "webdog", Number(process.env.WEBDOG_TIMEOUT ?? 300_000), args);
  if (result.status === "timeout") await reap(lastPid);
  const problems = await user.catch((e: Error) => [e.message]);
  if (result.status !== "pass") problems.push(`${result.status}, exit ${result.exit}`);
  // (Its whole output, to the end: the runner's own is cut short.)
  return { problems, ms: result.ms, output: s.host.output().slice(from) };
}

// The smoke test.
let failed = 0;
for (const [args, js] of (opt("--pages") || argv.includes("--sites") ? [] : [["file:///data/t.html", true], ["--enable_javascript=0 file:///data/t.html", false]]) as [string, boolean][]) {
  const r = await webdog(args, async (since) => {
    const id = await windowOf(since);
    if (id < 0) return ["no window was opened"];
    let seen = new Map<number, number>();
    const blue = () => seen.get(0x1060c0) ?? 0, red = () => seen.get(0xc00000) ?? 0;
    const t1 = performance.now();
    while (performance.now() - t1 < 120_000) {
      seen = colours(id);
      if (blue() > 20_000 && (!js || red() > 20_000)) break;
      await sleep(200);
    }
    await sleep(800);
    seen = colours(id);
    console.log(`  page drawn after ${Math.round(performance.now() - t1)} ms: ${seen.size} colours, blue ${blue()}, red ${red()} pixels`);
    const problems: string[] = [];
    if (blue() < 20_000) problems.push(`the page's blue box is not there (${blue()} pixels)`);
    if (js && red() < 20_000) problems.push(`the box the script wrote is not there (${red()} pixels)`);
    if (!js && red() > 0) problems.push("the script ran with JavaScript off");
    if (seen.size < 8) problems.push("the toolbar and text are not drawn");
    s.host.user({ type: "window-close-request", id });
    return problems;
  });
  if (r.problems.length) failed++;
  console.log(`${r.problems.length ? "FAIL" : "pass"} webdog ${args} (${r.ms} ms)${r.problems.length ? `: ${r.problems.join("; ")}` : ""}`);
  if (r.problems.length) console.log(r.output.split("\n").slice(-30).map((l) => `  | ${l}`).join("\n"));
}

// Fonts for webfonts.html: DejaVu Sans Mono, Sans and Sans Bold as TrueType, WOFF and WOFF2 (made here from the
// TrueType files: WOFF's tables deflated; WOFF2's brotli'd, every table untransformed).
function sfntTables(ttf: Buffer): { flavor: number; tables: { tag: string; data: Buffer; checksum: number }[] } {
  const n = ttf.readUInt16BE(4), tables = [];
  for (let i = 0; i < n; i++) {
    const at = 12 + i * 16, offset = ttf.readUInt32BE(at + 8), length = ttf.readUInt32BE(at + 12);
    tables.push({ tag: ttf.toString("latin1", at, at + 4), checksum: ttf.readUInt32BE(at + 4), data: ttf.subarray(offset, offset + length) });
  }
  return { flavor: ttf.readUInt32BE(0), tables };
}
const pad4 = (n: number) => (n + 3) & ~3;
function woff(ttf: Buffer): Buffer {
  const { flavor, tables } = sfntTables(ttf);
  const parts = tables.map((t) => { const z = deflateSync(t.data); return z.length < t.data.length ? z : t.data; });
  let at = 44 + 20 * tables.length;
  const head = Buffer.alloc(at);
  head.write("wOFF", 0, "latin1"); head.writeUInt32BE(flavor, 4); head.writeUInt16BE(tables.length, 12);
  head.writeUInt32BE(12 + 16 * tables.length + tables.reduce((a, t) => a + pad4(t.data.length), 0), 16);
  head.writeUInt16BE(1, 20);
  const body: Buffer[] = [];
  tables.forEach((t, i) => {
    const e = 44 + 20 * i;
    head.write(t.tag, e, "latin1"); head.writeUInt32BE(at, e + 4); head.writeUInt32BE(parts[i]!.length, e + 8);
    head.writeUInt32BE(t.data.length, e + 12); head.writeUInt32BE(t.checksum, e + 16);
    body.push(parts[i]!, Buffer.alloc(pad4(parts[i]!.length) - parts[i]!.length));
    at += pad4(parts[i]!.length);
  });
  head.writeUInt32BE(at, 8);
  return Buffer.concat([head, ...body]);
}
function woff2(ttf: Buffer): Buffer {
  const { flavor, tables: all } = sfntTables(ttf);
  // (loca follows glyf; glyf and loca untransformed is transform 3, every other table's untransformed is 0)
  const tables = all.filter((t) => t.tag !== "loca");
  const loca = all.find((t) => t.tag === "loca");
  if (loca) tables.splice(tables.findIndex((t) => t.tag === "glyf") + 1, 0, loca);
  const base128 = (v: number) => { const out = [v & 0x7f]; while ((v >>>= 7) > 0) out.unshift(0x80 | (v & 0x7f)); return Buffer.from(out); };
  const dir = Buffer.concat(tables.map((t) => Buffer.concat([Buffer.from([63 | ((t.tag === "glyf" || t.tag === "loca") ? 0xc0 : 0)]), Buffer.from(t.tag, "latin1"), base128(t.data.length)])));
  const stream = brotliCompressSync(Buffer.concat(tables.map((t) => t.data)), { params: { [zlibConstants.BROTLI_PARAM_QUALITY]: 11 } });
  const head = Buffer.alloc(48);
  head.write("wOF2", 0, "latin1"); head.writeUInt32BE(flavor, 4); head.writeUInt16BE(tables.length, 12);
  head.writeUInt32BE(12 + 16 * tables.length + tables.reduce((a, t) => a + pad4(t.data.length), 0), 16);
  head.writeUInt32BE(stream.length, 20); head.writeUInt16BE(1, 24);
  const body = Buffer.concat([head, dir, stream]);
  const out = Buffer.concat([body, Buffer.alloc(pad4(body.length) - body.length)]);
  out.writeUInt32BE(out.length, 8);
  return out;
}
const fontFiles: Record<string, Buffer> = {};
for (const [name, file] of [["mono", "DejaVuSansMono.ttf"], ["sans", "DejaVuSans.ttf"], ["bold", "DejaVuSans-Bold.ttf"]]) {
  const ttf = readFileSync(new URL(file!, fonts));
  fontFiles[`${name}.ttf`] = ttf; fontFiles[`${name}.woff`] = woff(ttf); fontFiles[`${name}.woff2`] = woff2(ttf);
}
fontFiles["broken.woff2"] = Buffer.from("Sorry: what you asked for is not here (a page, not a font).");

// The suite's server: the pages, and what the network checks ask for. It listens on two ports, two origins
// (cors.html asks the other one).
const preflights = new Map<string, number>();
// (Fetch metadata, fetchmeta.html: /sfm/<key>.<ext> and /sfm-redirect?key=&to= keep the Sec-Fetch headers of the requests to them
// ("dest mode site user", - for a header that was not sent) under their key (each different set once), and /sfm-seen?key= says what was kept.)
const metaSeen = new Map<string, string[]>();
// (media.html: the Range of each request for a clip asked for with ?key=, by key)
const mediaRanges = new Map<string, string[]>();
function longWav(rate = 22050, seconds = 10): Buffer {
  const n = rate * seconds, b = Buffer.alloc(44 + n * 2);
  b.write("RIFF", 0); b.writeUInt32LE(36 + n * 2, 4); b.write("WAVEfmt ", 8); b.writeUInt32LE(16, 16); b.writeUInt16LE(1, 20);
  b.writeUInt16LE(1, 22); b.writeUInt32LE(rate, 24); b.writeUInt32LE(rate * 2, 28); b.writeUInt16LE(2, 32); b.writeUInt16LE(16, 34);
  b.write("data", 36); b.writeUInt32LE(n * 2, 40);
  for (let i = 0; i < n; i++) b.writeInt16LE(Math.round(8000 * Math.sin(2 * Math.PI * 440 * i / rate)), 44 + i * 2);
  return b;
}
function padMdat(mp4: Buffer, pad: number): Buffer {
  for (let at = 0; at + 8 <= mp4.length;) {
    const size = mp4.readUInt32BE(at), kind = mp4.toString("latin1", at + 4, at + 8);
    if (size < 8) break;
    if (kind === "mdat") {
      const head = Buffer.from(mp4.subarray(at, at + 8));
      head.writeUInt32BE(size + pad, 0);
      return Buffer.concat([mp4.subarray(0, at), head, mp4.subarray(at + 8, at + size), Buffer.alloc(pad), mp4.subarray(at + size)]);
    }
    at += size;
  }
  return mp4;
}
let film: Buffer | undefined;
const beacons = new Map<string, string>();
const metaKept = (req: import("node:http").IncomingMessage, key: string) =>
  metaSeen.set(key, [...new Set([...(metaSeen.get(key) ?? []), ["dest", "mode", "site", "user"].map((n) => req.headers[`sec-fetch-${n}`] ?? "-").join(" ")])]);
const handler = (req: import("node:http").IncomingMessage, res: import("node:http").ServerResponse) => {
  const url = new URL(req.url ?? "/", "http://x");
  const sfm = /^\/sfm\/([a-z0-9]+)\.(png|css|js|html|json|woff)$/.exec(url.pathname);
  if (sfm || url.pathname === "/sfm-redirect" || url.pathname === "/sfm-seen" || (url.pathname === "/fetchmeta.html" && !metaSeen.has("page"))) {
    const cors = { "access-control-allow-origin": "*" };
    if (url.pathname === "/fetchmeta.html") metaKept(req, "page");
    else if (url.pathname === "/sfm-seen") { res.writeHead(200, { "content-type": "text/plain", ...cors }); res.end((metaSeen.get(url.searchParams.get("key") ?? "") ?? []).join("\n")); return; }
    else if (url.pathname === "/sfm-redirect") { metaKept(req, url.searchParams.get("key") ?? ""); res.writeHead(302, { location: url.searchParams.get("to") ?? "/", ...cors }); res.end(); return; }
    else {
      metaKept(req, sfm![1]!);
      const pixels = new Uint8Array(4 * 4 * 4).fill(255);
      const [type, body] = ({ png: ["image/png", png({ pixels, width: 4, height: 4 })], css: ["text/css", "body { margin: 8px }"], html: ["text/html", "<p>frame</p>"],
        json: ["application/json", "{}"], woff: ["font/woff", fontFiles["sans.woff"]!],
        js: ["text/javascript", sfm![1] === "worker" ? "importScripts('/sfm/import.js'); fetch('/sfm/inworker.json').then(() => postMessage('done'));" : "/* a script */"] } as Record<string, [string, string | Buffer]>)[sfm![2]!]!;
      res.writeHead(200, { "content-type": type, ...cors }); res.end(body); return;
    }
  }
  // (/method: the method, the type and the body it was sent; /cors/...: what cors.html asks of the other origin)
  if (url.pathname === "/method" || url.pathname.startsWith("/cors/")) {
    const parts: Buffer[] = [];
    req.on("data", (d: Buffer) => parts.push(d));
    req.on("end", () => {
      const body = Buffer.concat(parts).toString(), m = req.method ?? "";
      if (url.pathname === "/method") {
        // (?html: as a page, for a frame, gaps15.html)
        res.writeHead(200, { "content-type": url.searchParams.has("html") ? "text/html" : "text/plain", "x-method": m });
        res.end(`${m} ${req.headers["content-type"] ?? "-"} ${body}`);
      } else if (url.pathname === "/cors/count") {
        res.writeHead(200, { "content-type": "text/plain", "access-control-allow-origin": "*" });
        res.end(String(preflights.get(url.searchParams.get("u") ?? "") ?? 0));
      } else if (m === "OPTIONS") {
        const key = url.pathname + url.search;
        preflights.set(key, (preflights.get(key) ?? 0) + 1);
        res.writeHead(204, url.pathname === "/cors/allow" ? {
          "access-control-allow-origin": req.headers.origin ?? "", "access-control-allow-methods": "PUT, DELETE, PATCH",
          "access-control-allow-headers": "x-test, content-type", "access-control-max-age": "60",
        } : { "access-control-allow-origin": req.headers.origin ?? "" });
        res.end();
      } else {
        res.writeHead(200, { "content-type": "text/plain", "access-control-allow-origin": "*", "x-shown": "yes", "x-secret": "no", "access-control-expose-headers": "x-shown" });
        res.end(`${m} ${body}`);
      }
    });
    return;
  }
  // (/img/rrggbb.png: a picture of one colour, 80 by 40, for objects.html)
  // (a 1 by 1 lossless WebP, for objects.html)
  if (url.pathname === "/img/tiny.webp") { res.writeHead(200, { "content-type": "image/webp" }); res.end(Buffer.from("UklGRhoAAABXRUJQVlA4TA0AAAAvAAAAEAcQERGIiP4HAA==", "base64")); return; }
  // (?w=160&h=80 makes it that size: objects.html's responsive images)
  const img = /^\/img\/([0-9a-f]{6})\.png$/.exec(url.pathname);
  if (img) {
    const c = parseInt(img[1]!, 16), iw = Number(url.searchParams.get("w") ?? 80), ih = Number(url.searchParams.get("h") ?? 40);
    const pixels = new Uint8Array(iw * ih * 4);
    for (let i = 0; i < pixels.length; i += 4) { pixels[i] = c >> 16; pixels[i + 1] = (c >> 8) & 0xff; pixels[i + 2] = c & 0xff; pixels[i + 3] = 255; }
    // (?delay=ms holds a picture back: objects.html's pictures that arrive after the layout)
    setTimeout(() => { res.writeHead(200, { "content-type": "image/png" }); res.end(png({ pixels, width: iw, height: ih })); },
      Number(url.searchParams.get("delay") ?? 0));
    return;
  }
  if (url.pathname.startsWith("/font/")) {
    const f = fontFiles[url.pathname.slice(6)];
    setTimeout(() => {
      if (!f) { res.writeHead(404, { "content-type": "text/plain" }); res.end("not found"); return; }
      res.writeHead(200, { "content-type": "font/" + url.pathname.split(".").pop() }); res.end(f);
    }, Number(url.searchParams.get("delay") ?? 0));
    return;
  }
  // (/media/<file>: the clips of components/webdog/tests/media, for media.html; a missing one is 404)
  if (url.pathname.startsWith("/media/")) {
    const file = new URL(`../../../tests/media/${url.pathname.slice(7).replace(/[^a-z0-9.-]/gi, "")}`, import.meta.url);
    const types: Record<string, string> = { mp4: "video/mp4", mkv: "video/x-matroska", wav: "audio/wav", ogg: "audio/ogg", webm: "audio/webm" };
    // (long.wav is made here: 10 s of a 440 Hz tone, 22050 Hz, 16 bits, one channel: 441 kB, far more than FFmpeg reads
    // through rather than seek; film.wav likewise, 4 minutes and 23 MB)
    const made = url.pathname === "/media/long.wav" ? () => longWav() : url.pathname === "/media/film.wav" ? () => (film ??= longWav(48000, 240)) : undefined;
    if (!made && !existsSync(file)) { res.writeHead(404, { "content-type": "text/plain" }); res.end("not found"); return; }
    // (?chunked: no Content-Length, so a length guessed is no more than that. ?ranges: Accept-Ranges, and a Range of
    // bytes=N- answered with 206 (?ranges=ignored: said, and the whole sent all the same). ?rate=N: N bytes a second, in
    // tenths. ?key=K: each request's Range kept, for /media-ranges?key=K. ?pad=N: an MP4's mdat made N bytes longer at
    // its end (nothing refers to them), so that its index after it is far from its start.)
    let body = made ? made() : readFileSync(file);
    const pad = Number(url.searchParams.get("pad") ?? 0);
    if (pad > 0) body = padMdat(body, pad);
    const type = types[url.pathname.split(".").pop()!] ?? "application/octet-stream";
    const ranges = url.searchParams.get("ranges"), rate = Number(url.searchParams.get("rate") ?? 0), key = url.searchParams.get("key");
    if (key) mediaRanges.set(key, [...(mediaRanges.get(key) ?? []), req.headers.range ?? "whole"]);
    const headers: Record<string, string> = { "content-type": type };
    let status = 200, start = 0;
    if (ranges !== null) headers["accept-ranges"] = "bytes";
    const asked = /^bytes=(\d+)-$/.exec(req.headers.range ?? "");
    if (ranges === "" && asked) {
      start = Number(asked[1]);
      if (start >= body.length) { res.writeHead(416, { "content-range": `bytes */${body.length}` }); res.end(); return; }
      status = 206;
      headers["content-range"] = `bytes ${start}-${body.length - 1}/${body.length}`;
    }
    const part = body.subarray(start);
    if (!url.searchParams.has("chunked")) headers["content-length"] = String(part.length);
    res.writeHead(status, headers);
    if (!(rate > 0)) { res.end(part); return; }
    let at = 0;
    const step = Math.max(1, Math.round(rate / 10));
    const timer = setInterval(() => {
      const n = part.subarray(at, at + step);
      at += n.length;
      if (at >= part.length) { clearInterval(timer); res.end(n); } else res.write(n);
    }, 100);
    res.on("close", () => clearInterval(timer));
    return;
  }
  if (url.pathname === "/media-ranges") { res.writeHead(200, { "content-type": "text/plain" }); res.end((mediaRanges.get(url.searchParams.get("key") ?? "") ?? []).join("\n")); return; }
  if (url.pathname === "/early.js") { setTimeout(() => { res.writeHead(200, { "content-type": "text/javascript" }); res.end("earlyScript();"); }, 2500); return; }
  if (url.pathname === "/data.json") { res.writeHead(200, { "content-type": "application/json" }); res.end('{"hello":"world","n":3}'); return; }
  // (/beacon?key=: keeps what a POST brought, "<type> <body>"; /beacon-seen?key= says it, or "-")
  if (url.pathname === "/beacon" || url.pathname === "/beacon-seen") {
    const parts: Buffer[] = [];
    req.on("data", (d: Buffer) => parts.push(d));
    req.on("end", () => {
      const key = url.searchParams.get("key") ?? "";
      if (url.pathname === "/beacon") beacons.set(key, `${req.method} ${req.headers["content-type"] ?? "-"} ${Buffer.concat(parts).toString()}`);
      res.writeHead(200, { "content-type": "text/plain" }); res.end(url.pathname === "/beacon" ? "" : beacons.get(key) ?? "-");
    });
    return;
  }
  // (press.html's frame: who the request says frames it, told to the page)
  if (url.pathname === "/framed") { res.writeHead(200, { "content-type": "text/html" }); res.end(`<script>parent.postMessage(${JSON.stringify(`framed ${req.headers.referer ?? "-"}`)}, "*")</script>`); return; }
  if (url.pathname === "/echo") {
    const parts: Buffer[] = [];
    req.on("data", (d: Buffer) => parts.push(d));
    req.on("end", () => { res.writeHead(200, { "content-type": req.headers["content-type"] ?? "text/plain", "x-echo": "ok" }); res.end(Buffer.concat(parts)); });
    return;
  }
  const name = url.pathname.slice(1);
  if (/^[a-z0-9]+\.(html|js|css|svg|json)$/.test(name) && existsSync(new URL(name, pagesDir))) {
    // (A script whose name says "plain" is served as text, which a module may not be; one whose name
    // starts "modcors" may be read by other origins; ?delay=ms holds the answer back.)
    const type = name.endsWith(".js") ? (name.includes("plain") ? "text/plain" : "text/javascript") : name.endsWith(".css") ? "text/css"
      : name.endsWith(".svg") ? "image/svg+xml" : name.endsWith(".json") ? "application/json" : "text/html; charset=utf-8";
    setTimeout(() => {
      res.writeHead(200, { "content-type": type, ...(name.startsWith("modcors") ? { "access-control-allow-origin": "*" } : {}) });
      res.end(readFileSync(new URL(name, pagesDir)));
    }, Number(url.searchParams.get("delay") ?? 0));
    return;
  }
  // (--media: /bench/<file>, a clip of .cache/media-bench (made for the measurement, never kept in the tree), and
  // /bench-page?clip=<file>&w=&h=, a page that plays it muted in a box of that size and says when it began and ended.)
  if (url.pathname.startsWith("/bench/")) {
    const file = new URL(`.cache/media-bench/${url.pathname.slice(7).replace(/[^a-z0-9.-]/gi, "")}`, root);
    if (!existsSync(file)) { res.writeHead(404, { "content-type": "text/plain" }); res.end("not found"); return; }
    const body = readFileSync(file);
    res.writeHead(200, { "content-type": "video/mp4", "content-length": String(body.length) }); res.end(body);
    return;
  }
  if (url.pathname === "/bench-page") {
    const q = url.searchParams;
    res.writeHead(200, { "content-type": "text/html" });
    res.end(`<!DOCTYPE html><html><body style="margin:0;background:#fff"><video id=v muted${Number(q.get("w")) > 0 ? ` width=${Number(q.get("w"))} height=${Number(q.get("h"))}` : ""}></video><script>
var v = document.getElementById("v"), t0 = performance.now();
["loadedmetadata", "playing", "ended"].forEach(function (n) { v.addEventListener(n, function () { console.log("BENCH " + n + " " + (performance.now() - t0).toFixed(0) + " " + v.currentTime.toFixed(2)); }); });
${q.get("mse") ? `
// (through a MediaSource: the clip, an MP4 of fragments, appended piece by piece, "repeat" times one after another; with
// "audio", a second buffer of that file's sound, likewise)
function split(buf) {
  var u = new Uint8Array(buf), o = 0, parts = [], start = 0;
  while (o + 8 <= u.length) {
    var n = ((u[o] << 24) | (u[o + 1] << 16) | (u[o + 2] << 8) | u[o + 3]) >>> 0, t = String.fromCharCode(u[o + 4], u[o + 5], u[o + 6], u[o + 7]);
    if (t === "mfra") break;
    if (t === "moof") { parts.push(u.slice(start, o)); start = o; }
    o += n;
  }
  parts.push(u.slice(start, o));
  return parts;
}
function append(sb, data) { return new Promise(function (res, rej) { sb.addEventListener("updateend", res, { once: true }); sb.addEventListener("error", function () { rej(new Error("append")); }, { once: true }); sb.appendBuffer(data); }); }
async function fill(ms, file, type, repeat) {
  var sb = ms.addSourceBuffer(type), parts = split(await (await fetch("/bench/" + file)).arrayBuffer()), len = 0;
  await append(sb, parts[0]);
  for (var r = 0; r < repeat; r++) {
    sb.timestampOffset = r * len;
    for (var i = 1; i < parts.length; i++) await append(sb, parts[i]);
    if (r === 0) len = sb.buffered.end(0) - sb.buffered.start(0);
  }
  return sb;
}
var ms = new MediaSource();
ms.addEventListener("sourceopen", function () {
  var jobs = [fill(ms, "${(q.get("clip") ?? "").replace(/[^a-z0-9.-]/gi, "")}", 'video/mp4; codecs="avc1.640028"', ${Number(q.get("repeat")) || 1})];
  ${q.get("audio") ? `jobs.push(fill(ms, "${(q.get("audio") ?? "").replace(/[^a-z0-9.-]/gi, "")}", 'audio/mp4; codecs="mp4a.40.2"', 1));` : ""}
  Promise.all(jobs).then(function (b) { console.log("BENCH appended " + (performance.now() - t0).toFixed(0) + " " + b.map(function (x) { return x.buffered.end(0).toFixed(2); }).join("/")); ms.endOfStream(); },
    function (e) { console.log("BENCH failed " + e); });
}, { once: true });
v.src = URL.createObjectURL(ms);` : `v.src = "/bench/${(q.get("clip") ?? "").replace(/[^a-z0-9.-]/gi, "")}";`}
v.play();
</script></body></html>`);
    return;
  }
  res.writeHead(404, { "content-type": "text/plain" }); res.end("not found");
};
const server: Server = createServer(handler), otherServer: Server = createServer(handler);
await new Promise<void>((r) => server.listen(0, "127.0.0.1", r));
await new Promise<void>((r) => otherServer.listen(0, "127.0.0.1", r));
const base = `http://127.0.0.1:${(server.address() as { port: number }).port}/`;
const otherPort = (otherServer.address() as { port: number }).port;
// (fetchmeta.html: a server on an address of this computer that is not the loopback's, if it has one: http to a host that is not this one)
const lanAddress = Object.values(networkInterfaces()).flat().find((i) => i && i.family === "IPv4" && !i.internal)?.address;
const lanServer: Server = createServer(handler);
if (lanAddress) await new Promise<void>((r) => lanServer.listen(0, lanAddress, r));
const lanHost = lanAddress ? `${lanAddress}:${(lanServer.address() as { port: number }).port}` : "";

// (conns.html: a server on every loopback address, 127.0.0.2 and so on, each a host of its own to a browser)
const manyServer: Server = createServer(handler);
const FEW = 8;

if (argv.includes("--idle")) {
  await idle(listAfter("--idle"));
  server.close(); otherServer.close();
  process.exit(0);
}

if (argv.includes("--media")) {
  await media(listAfter("--media"));
  server.close(); otherServer.close();
  process.exit(0);
}

if (argv.includes("--busy")) {
  await busy(listAfter("--busy"));
  server.close(); otherServer.close();
  process.exit(0);
}

// (Element state: --pointer, see pointerCost below.)
if (argv.includes("--pointer")) {
  await pointerCost(listAfter("--pointer"));
  server.close(); otherServer.close();
  process.exit(0);
}

if (argv.includes("--sites")) {
  await sites(listAfter("--sites"));
  server.close(); otherServer.close();
  process.exit(0);
}

/** The checks a page names (R("name", T("name" and C("name"), in order. */
function checksOf(page: string): string[] {
  const text = readFileSync(new URL(page, pagesDir), "utf8");
  return [...new Set([...text.matchAll(/\b[RTC]\("([a-zA-Z0-9.-]+)"/g)].map((m) => m[1]!))];
}
/** RESULT lines in WebDog's output. */
function resultsIn(out: string): Results {
  const r: Results = {};
  for (const m of out.matchAll(/RESULT ([a-zA-Z0-9.-]+) (PASS|FAIL) ?([^\r\n]*)/g)) if (!(m[1]! in r) || !m[2]!.startsWith("P")) r[m[1]!] = { ok: m[2] === "PASS", info: m[3]!.slice(0, 120) };
  return r;
}

const results: Results = {};
const framesSeen: { a?: Map<number, number>; b?: Map<number, number> } = {};
// (media.html: the colour at the middle of its video, 128 by 96 at the page's top left, at two moments)
const mediaSeen: { a?: number[]; b?: number[] } = {};
function videoColour(id: number): number[] {
  const sf = surface(id);
  if (!sf) return [];
  const i = (48 * sf.width + 64) * 4;
  return [sf.pixels[i]!, sf.pixels[i + 1]!, sf.pixels[i + 2]!];
}
const timing: Record<string, number> = {};
const only = opt("--pages")?.split(",");
// (state.html: what stateInput saw of its inline SVG, hovered and after)
let stateSvg = { hovered: -1, before: -1, left: -1, leftHovered: -1 };
for (const [page, extra] of [["lang.html", []], ["dom.html", []], ["events.html", []], ["timers.html", []], ["net.html", []], ["storage.html", ["storage2.html"]], ["layout.html", []], ["frames.html", ["frame.html"]], ["frameset.html", ["fsframe.html"]], ["modules.html", ["moda.js", "modplain.js", "modasync.js"]], ["scripts.html", ["scrcurrent.js", "scrmade.js"]], ["geometry.html", []], ["elements.html", []], ["css.html", []], ["vars.html", []], ["styles.html", []], ["grid.html", []], ["sticky.html", []], ["calc.html", []], ["webfonts.html", []], ["objects.html", []], ["ratio.html", []], ["transforms.html", []], ["anim.html", []], ["console.html", []], ["cors.html", []], ["conns.html", []], ["early.html", []], ["input.html", []], ["press.html", []], ["links.html", []], ["urlbar.html", []], ["windows.html", ["winframe.html"]], ["rebuild.html", []], ["partial.html", []], ["keep.html", []], ["intl.html", []], ["webpack.html", ["wpmain.js", "wpchunk101.js"]], ["vite.html", ["viteindex.js"]], ["svg.html", []], ["atrules.html", []], ["jsonmodules.html", []], ["diag.html", []], ["state.html", []], ["forms.html", []], ["paint.html", []] /* (paint) */, ["canvas.html", []] /* (canvas) */, ["text.html", []] /* (text) */, ["fonts.html", []] /* (fonts) */, ["layers.html", []] /* (layers) */, ["workers.html", ["wkecho.js"]] /* (workers) */, ["fetchmeta.html", []], ["media.html", []], ["ahead.html", []], ["mse.html", []], ["msequota.html", []] /* (media) */, ["composite.html", []] /* (composite) */, ["gaps15.html", []], ["watching.html", []], ["parts.html", []], ["subgrid.html", []], ["done.html", []]] as const) {
  if (only && !only.includes(page)) continue;
  const want = [...new Set([...checksOf(page), ...extra.flatMap((p) => checksOf(p))])];
  const pixelChecks = page === "layout.html" ? ["layout.shown", "layout.hidden", "layout.restyled", "layout.added", "layout.text-added"]
    : page === "frames.html" ? ["frames.restyled", "frames.added", "frames.kept-resized", "frames.removed", "frames.added-shown", "frames.srcdoc-drawn", "frames.srcdoc-rewritten-drawn", "frames.written-drawn", "frames.dom-drawn", "frames.srcdoc-changed-drawn", "frames.hidden-not-drawn"]
    : page === "frameset.html" ? ["frameset.src-shown", "frameset.cols", "frameset.added-shown", "frameset.removed", "frameset.nested"]
    : page === "geometry.html" ? ["geometry.scrolled-shown"]
    : page === "css.html" ? ["css.var-root-shown", "css.var-inherit-shown", "css.var-fallback-shown", "css.var-cycle-shown", "css.var-short-shown", "css.var-script-shown",
      "css.gradient-hard-stop", "css.gradient-down", "css.gradient-angle", "css.gradient-radial", "css.gradient-repeating", "css.gradient-var", "css.selector-has-shown"]
    : page === "sticky.html" ? ["sticky.held", "sticky.gone", "sticky.no-trails", "sticky.fixed-drawn", "sticky.late-image-drawn"]
    : page === "canvas.html" ? ["canvas.drawn-on-page", "canvas.redrawn-after-change"] // (canvas)
    : page === "fonts.html" ? ["fonts.cjk-drawn", "fonts.emoji-colour"] // (fonts)
    : page === "calc.html" ? ["calc.painted"]
    : page === "rebuild.html" ? ["rebuild.drawn"]
    : page === "svg.html" ? ["svg.ref-drawn", "svg.data-pct-drawn", "svg.data-raw-drawn", "svg.data-utf8-drawn", "svg.data-base64-drawn", "svg.css-data-raw-drawn", "svg.css-data-base64-drawn", "svg.css-data-quoted-drawn", "svg.path-evenodd", "svg.path-nonzero", "svg.stroke-butt", "svg.stroke-square", "svg.stroke-current-color", "svg.fill-opacity", "svg.circle-smoothed", "colour.alpha-fill", "colour.alpha-faint", "colour.alpha-border", "toolbar.address-drawn", "svg.inline-drawn", "svg.inline-current-color", "svg.inline-hidden", "svg.aspect-kept", "svg.masked-drawn", "svg.css-class", "svg.css-var", "svg.css-current-color", "svg.css-over-attribute", "svg.css-style-attribute", "svg.css-stroke", "svg.css-fill-opacity", "svg.css-gradient", "svg.css-fill-rule", "svg.css-display-none", "svg.css-use-inherits", "svg.css-changed-drawn", "svg.kept-drawn", "svg.bad-name-drawn"]
    : page === "partial.html" ? ["partial.picture-drawn", "partial.shrunk-no-trail", "partial.moved-no-trail", "partial.hidden-gone", "partial.shown-drawn"]
    : page === "grid.html" ? ["grid.painted"]
    : page === "state.html" ? ["state.svg-hover-drawn", "state.svg-unhover-drawn"]
    : page === "urlbar.html" ? ["urlbar.selected-drawn", "urlbar.selection-replaced"]
    : page === "webfonts.html" ? ["webfonts.block-hidden", "webfonts.block-shown"]
    : page === "transforms.html" ? ["transform.drawn-moved", "transform.drawn-scaled", "transform.drawn-rotated", "transform.drawn-rotated-shape", "transform.drawn-nested"]
    : page === "layers.html" ? ["layers.backdrop-drawn", "layers.modal-drawn"] // (layers)
    : page === "paint.html" ? ["paint.round", "paint.corner", "paint.shadow", "paint.inset", "paint.blur", "paint.grayscale", "paint.clip-circle", "paint.mask-gradient", "paint.clip-polygon", "paint.object-position", "paint.group-opacity", "paint.z-index", "paint.flex-clip", "paint.child-rounded"] // (paint)
    : page === "media.html" ? ["media.frame-changed"] // (media)
    : page === "conns.html" ? ["conns.room-left"]
    : page === "early.html" ? ["early.drawn-while-loading"]
    : page === "anim.html" ? ["anim.opacity-drawn", "anim.opacity-zero-hidden", "anim.moved-drawn"]
    : page === "objects.html" ? ["objects.fit-fill", "objects.fit-contain", "objects.fit-cover", "objects.fit-none", "objects.fit-scale-down", "objects.fit-cover-clipped", "objects.image-set-drawn"]
    : page === "elements.html" ? ["ce.drawn", "ce.defined-css", "ce.not-defined-css", "shadow.shown", "shadow.host-styled", "shadow.style-own", "shadow.changed-shown", "shadow.fallback-shown", "shadow.unassigned-hidden", "shadow.adopted-shown", "dom.template-hidden"] : [];
  // (msequota.html: each track of a MediaSource's buffer keeps 4 KiB, so that the clips' few fragments fill it)
  if (page === "msequota.html") await s.run("*set WEBDOG_MSE_BUDGET 4,4");
  if (page === "conns.html") { await new Promise<void>((r) => manyServer.listen(0, "0.0.0.0", r)); relay.maxStreams = FEW; relay.refused = 0; }
  const t0 = performance.now();
  const r = await webdog(`${process.env.WEBDOG_ARGS ?? ""} ${base}${page}${page === "conns.html" ? `?many=${(manyServer.address() as { port: number }).port}` : ""}${page === "cors.html" || page === "windows.html" ? `?other=${otherPort}` : page === "fetchmeta.html" ? `?other=${otherPort}${lanHost ? `&lan=${lanHost}` : ""}` : ""}`.trim(), async (since, out) => {
    const id = await windowOf(since);
    if (id < 0) return ["no window was opened"];
    const t1 = performance.now();
    let early = -1;
    if (page === "input.html") await userInput(id, out);
    if (page === "urlbar.html") await addressBar(id, out);
    if (page === "press.html") await presses(id, out);
    if (page === "links.html") await presses(id, out, "links", [25, 59, 93, 127, 183, 211, 245, 279, 313, 347, 381, 415]);
    if (page === "anim.html") await motion(id, out);
    if (page === "state.html") await stateInput(id, out);
    if (page === "layers.html") await layersInput(id, out); // (layers)
    // (input.html's input takes most of 25 s itself)
    while (performance.now() - t1 < (page === "input.html" ? 40_000 : 20_000)) {
      const got = resultsIn(out());
      // (webfonts.html: while its block font is coming, its red text is not drawn)
      // (frames.html: its frames of no address, seen as each stage of them is drawn)
      if (page === "frames.html") {
        if (!framesSeen.a && "frames.load-events" in got) { await sleep(500); framesSeen.a = colours(id); }
        if (!framesSeen.b && "frames.srcdoc-rewritten" in got) { await sleep(700); framesSeen.b = colours(id); }
      }
      // (early.html: its green box seen before its script, which comes late and makes it blue, has run)
      if (page === "early.html" && early <= 0 && !("early.answers-after" in got)) early = colours(id).get(0x20c040) ?? 0;
      if (page === "webfonts.html" && early < 0 && "webfonts.block-early" in got) early = colours(id).get(0xd02020) ?? 0;
      // (media.html: the video's picture paused near its start, and after a seek two seconds on)
      if (page === "media.html") {
        if (!mediaSeen.a && "media.frame-a" in got) mediaSeen.a = videoColour(id);
        if (!mediaSeen.b && "media.frame-b" in got) mediaSeen.b = videoColour(id);
      }
      if (want.every((w) => w in got)) break;
      await sleep(200);
    }
    // (blob.download: a link with the download attribute, clicked by script, saved the Blob's bytes under its name in /home)
    if (page === "net.html") {
      let saved = "";
      for (let i = 0; i < 20 && saved === ""; i++) {
        await sleep(300);
        const o = await s.root.openAtAsync("home/blobdl.bin", 1, 0);
        if (!o.ok) continue;
        const r = await o.value.readAsync(4096);
        await o.value.dropAsync();
        if (r.ok) saved = Buffer.from(r.value).toString("latin1");
      }
      results["blob.download"] = { ok: saved === "downloaded bytes\0\x01", info: JSON.stringify(saved) };
    }
    if (page === "frames.html") {
      await sleep(1500);
      const seen = colours(id);
      const at = (c: number) => seen.get(c) ?? 0;
      const box = 200 * 60 * 0.8;
      const has = (m: Map<number, number> | undefined, c: number) => m?.get(c) ?? 0;
      results["frames.restyled"] = { ok: at(0xf08000) > box && at(0x808080) < box, info: `${at(0xf08000)} orange, ${at(0x808080)} grey pixels` };
      results["frames.added"] = { ok: at(0x00c0c0) > box, info: `${at(0x00c0c0)} cyan pixels` };
      // (The kept frame, 200 by 60 at first, is 300 by 100 now.)
      results["frames.kept-resized"] = { ok: at(0x2050e0) > 300 * 100 * 0.8, info: `${at(0x2050e0)} blue pixels` };
      results["frames.removed"] = { ok: at(0xe02050) === 0, info: `${at(0xe02050)} red pixels` };
      // (the frames not shown, loaded all the same: frames.hidden-loaded)
      results["frames.hidden-not-drawn"] = { ok: at(0x9030a0) === 0, info: `${at(0x9030a0)} purple pixels` };
      results["frames.added-shown"] = { ok: at(0x20c040) > box, info: `${at(0x20c040)} green pixels` };
      // (The frames of no address, each 100 by 40: the srcdoc one's markup, the document written into it, and its attribute changed; the
      // one script wrote into, and the one it filled through the DOM.)
      results["frames.srcdoc-drawn"] = { ok: has(framesSeen.a, 0xc04080) > 3000, info: `${has(framesSeen.a, 0xc04080)} pixels` };
      results["frames.srcdoc-rewritten-drawn"] = { ok: has(framesSeen.b, 0x8040c0) > 3000 && has(framesSeen.b, 0xc04080) === 0, info: `${has(framesSeen.b, 0x8040c0)} pixels` };
      results["frames.srcdoc-changed-drawn"] = { ok: at(0x40c040) > 3000 && at(0x8040c0) === 0, info: `${at(0x40c040)} new, ${at(0x8040c0)} old pixels` };
      results["frames.written-drawn"] = { ok: has(framesSeen.a, 0x40c0c0) > 3000 && at(0x40c0c0) > 3000, info: `${has(framesSeen.a, 0x40c0c0)} pixels` };
      results["frames.dom-drawn"] = { ok: has(framesSeen.a, 0xc0c040) > 3000 && at(0xc0c040) > 3000, info: `${has(framesSeen.a, 0xc0c040)} pixels` };
    } else if (page === "early.html") {
      await sleep(500);
      const at = colours(id).get(0x20c040) ?? 0;
      results["early.drawn-while-loading"] = { ok: early > 5000 && at === 0, info: `${early} green pixels as it loaded, ${at} after` };
    } else if (page === "media.html") {
      // (the clip's hue turns 120 degrees a second: red at the start, about blue two seconds on)
      const [a, b] = [mediaSeen.a ?? [], mediaSeen.b ?? []];
      const sat = (c: number[]) => c.length === 3 && Math.max(...c) - Math.min(...c) > 100;
      const diff = a.length && b.length ? Math.abs(a[0]! - b[0]!) + Math.abs(a[1]! - b[1]!) + Math.abs(a[2]! - b[2]!) : 0;
      results["media.frame-changed"] = { ok: sat(a) && sat(b) && diff > 150, info: `${a.join(",")} then ${b.join(",")}` };
    } else if (page === "frameset.html") {
      await sleep(1000);
      const seen = colours(id);
      const at = (c: number) => seen.get(c) ?? 0;
      // (Along a row through the frames, how wide each frame's colour is; down a column through the nested
      // frameset, how high.)
      const sf = surface(id);
      const row = new Map<number, number>(), column = new Map<number, number>();
      const pixel = (x: number, y: number) => { const i = (y * sf!.width + x) * 4; return (sf!.pixels[i]! << 16) | (sf!.pixels[i + 1]! << 8) | sf!.pixels[i + 2]!; };
      if (sf) {
        for (let x = 0; x < sf.width; x++) { const v = pixel(x, Math.floor(sf.height / 2)); row.set(v, (row.get(v) ?? 0) + 1); }
        for (let y = 0; y < sf.height; y++) { const v = pixel(sf.width - 60, y); column.set(v, (column.get(v) ?? 0) + 1); }
      }
      const wide = (c: number) => row.get(c) ?? 0, high = (c: number) => column.get(c) ?? 0;
      results["frameset.src-shown"] = { ok: at(0x20b0b0) > 0 && at(0xe0e020) === 0, info: `${at(0x20b0b0)} of c's, ${at(0xe0e020)} of a's pixels` };
      results["frameset.cols"] = { ok: Math.abs(wide(0x20b0b0) - 150) <= 4 && Math.abs(wide(0x3070d0) - 300) <= 4, info: `c ${wide(0x20b0b0)}, b ${wide(0x3070d0)} pixels wide` };
      results["frameset.added-shown"] = { ok: wide(0x60c060) > 50 && at(0xb040c0) === 0, info: `f ${wide(0x60c060)} pixels wide, ${at(0xb040c0)} of d's pixels` };
      results["frameset.removed"] = { ok: at(0xe04040) === 0, info: `${at(0xe04040)} of e's pixels` };
      results["frameset.nested"] = { ok: Math.abs(high(0xc08030) - 100) <= 4, info: `g ${high(0xc08030)} pixels high` };
    } else if (page === "geometry.html") {
      // (The script scrolled the window down by 400 pixels: the blue box, 40 from the top, is gone.)
      await sleep(1500);
      const blue = colours(id).get(0x0000ff) ?? 0;
      results["geometry.scrolled-shown"] = { ok: blue === 0, info: `${blue} blue pixels` };
    } else if (page === "elements.html") {
      // (A custom element drew an orange box when connected; a defined one is styled by :defined, one
      // never defined hidden by :not(:defined); the card's shadow tree, a box on the host's green, styled
      // by its own style element and :host, its colour changed after load (blue, then yellow); the
      // document's red .box rule reaches nothing in it; a slot with nothing assigned shows its purple
      // fallback, and a child assigned to no slot (cyan) is not shown; nor is a template's content; a
      // shadow tree styled by an adopted sheet shows its red-orange box.)
      await sleep(2000);
      const seen = colours(id);
      const at = (c: number) => seen.get(c) ?? 0;
      const box = 200 * 60 * 0.8;
      results["ce.drawn"] = { ok: at(0xe0a020) > box, info: `${at(0xe0a020)} orange pixels` };
      results["ce.defined-css"] = { ok: at(0x60a0e0) > box, info: `${at(0x60a0e0)} light blue pixels` };
      results["ce.not-defined-css"] = { ok: at(0xc04080) === 0, info: `${at(0xc04080)} pink pixels` };
      results["shadow.shown"] = { ok: at(0x3050d0) + at(0xc0c040) > box, info: `${at(0x3050d0)} blue, ${at(0xc0c040)} yellow pixels` };
      results["shadow.host-styled"] = { ok: at(0x20c0a0) > 2000, info: `${at(0x20c0a0)} green pixels` };
      results["shadow.style-own"] = { ok: at(0xff0000) === 0, info: `${at(0xff0000)} red pixels` };
      results["shadow.changed-shown"] = { ok: at(0xc0c040) > box && at(0x3050d0) === 0, info: `${at(0xc0c040)} yellow, ${at(0x3050d0)} blue pixels` };
      results["shadow.fallback-shown"] = { ok: at(0xa040e0) > box, info: `${at(0xa040e0)} purple pixels` };
      results["shadow.unassigned-hidden"] = { ok: at(0x40e0e0) === 0, info: `${at(0x40e0e0)} cyan pixels` };
      results["shadow.adopted-shown"] = { ok: at(0xd06030) > box, info: `${at(0xd06030)} red-orange pixels` };
      results["dom.template-hidden"] = { ok: at(0x80ff80) === 0, info: `${at(0x80ff80)} pale green pixels (a template's content)` };
    } else if (page === "sticky.html") {
      // (Scrolled down 800: the orange bar stuck 10 pixels below the top of the page's area, which is
      // under NetSurf's 30-pixel toolbar; the blue one gone with its section.)
      await sleep(1500);
      const sf = surface(id);
      const pixel = (x: number, y: number) => { const i = (y * sf!.width + x) * 4; return (sf!.pixels[i]! << 16) | (sf!.pixels[i + 1]! << 8) | sf!.pixels[i + 2]!; };
      const seen = colours(id);
      const at = (c: number) => seen.get(c) ?? 0;
      const top = sf ? [pixel(100, 30 + 5), pixel(100, 30 + 12), pixel(100, 30 + 48)] : [];
      results["sticky.held"] = { ok: top[0] !== 0xf0a030 && top[1] === 0xf0a030 && top[2] === 0xf0a030, info: `at 5, 12, 48: ${top.map((v) => v.toString(16)).join(", ")}` };
      results["sticky.gone"] = { ok: at(0x30a0f0) === 0, info: `${at(0x30a0f0)} blue pixels` };
      // (Only the bar is orange: 40 rows of it, as wide as it is.)
      let wide = 0;
      if (sf) for (let x = 0; x < sf.width; x++) if (pixel(x, 30 + 12) === 0xf0a030) wide++;
      results["sticky.no-trails"] = { ok: wide > 100 && at(0xf0a030) === 40 * wide, info: `${at(0xf0a030)} orange pixels, the bar ${wide} wide` };
      // (The fixed box: 30 by 30 in the page area's bottom right corner (above the scroll bar and status
      // line), once, with no trace of where it was before the scrolls.)
      results["sticky.fixed-drawn"] = { ok: at(0xa030f0) === 900, info: `${at(0xa030f0)} purple pixels` };
      // (The picture that came after the scroll left it as it was: nothing of the page's top, the pale blue spacer, is drawn.)
      results["sticky.late-image-drawn"] = { ok: at(0xc8d8e8) === 0 && top[1] === 0xf0a030, info: `${at(0xc8d8e8)} pixels of the spacer` };
    } else if (page === "transforms.html") {
      // (Under NetSurf's 30-pixel toolbar. The blue box moved to 170, 40 in its row; the orange one, 50 by 20,
      // drawn twice the size; the green square of 60 turned 45 degrees about its centre (130, 50 in the fourth
      // row, which is at 300): as much green as before, its top corner 42 above the centre and its own corner
      // gone.)
      await sleep(1000);
      const sf = surface(id);
      const seen = colours(id);
      const c = (v: number) => seen.get(v) ?? 0;
      const pixel = (x: number, y: number) => { if (!sf) return -1; const i = (y * sf.width + x) * 4; return (sf.pixels[i]! << 16) | (sf.pixels[i + 1]! << 8) | sf.pixels[i + 2]!; };
      results["transform.drawn-moved"] = { ok: pixel(220, 30 + 60) === 0x2050e0 && pixel(40, 30 + 30) !== 0x2050e0, info: `${pixel(220, 90).toString(16)} at the new place, ${pixel(40, 60).toString(16)} at the old` };
      results["transform.drawn-scaled"] = { ok: Math.abs(c(0xf08020) - 4000) < 200, info: `${c(0xf08020)} orange pixels` };
      results["transform.drawn-rotated"] = { ok: Math.abs(c(0x20b040) - 3600) < 300, info: `${c(0x20b040)} green pixels` };
      results["transform.drawn-nested"] = { ok: Math.abs(c(0xb0b0f0) - 1000) < 40, info: `${c(0xb0b0f0)} pixels of the box moved inside a moved box` };
      results["transform.drawn-rotated-shape"] = { ok: pixel(130, 30 + 300 + 50 - 38) === 0x20b040 && pixel(130 - 28, 30 + 300 + 50 - 28) === 0xffffff, info: `${pixel(130, 342).toString(16)} near the top corner, ${pixel(102, 352).toString(16)} where its own corner was` };
    } else if (page === "layers.html") {
      // (layers: white under the user agent's rgba(0, 0, 0, 0.1) is 0xe6e6e6, #high's red 0xb40000; the dialog over both.)
      await sleep(500);
      const sf = surface(id);
      const pixel = (x: number, y: number) => { if (!sf) return -1; const i = ((y + 30) * sf.width + x) * 4; return (sf.pixels[i]! << 16) | (sf.pixels[i + 1]! << 8) | sf.pixels[i + 2]!; };
      const near = (v: number, w: number) => [16, 8, 0].every((b) => Math.abs(((v >> b) & 255) - ((w >> b) & 255)) <= 3);
      results["layers.backdrop-drawn"] = { ok: near(pixel(700, 300), 0xe6e6e6) && near(pixel(500, 90), 0xb40000), info: `${pixel(700, 300).toString(16)} on white, ${pixel(500, 90).toString(16)} on red` };
      results["layers.modal-drawn"] = { ok: pixel(670, 470) === 0x28a028, info: `${pixel(670, 470).toString(16)} in the dialog` };
    } else if (page === "paint.html") {
      // (paint: the drawing layer's CSS, each box its own colour; see the page.)
      await sleep(1000);
      const sf = surface(id);
      const seen = colours(id);
      const c = (v: number) => seen.get(v) ?? 0;
      const pixel = (x: number, y: number) => { if (!sf) return -1; const i = ((y + 30) * sf.width + x) * 4; return (sf.pixels[i]! << 16) | (sf.pixels[i + 1]! << 8) | sf.pixels[i + 2]!; };
      const near = (n: number, want: number, by: number) => Math.abs(n - want) <= by;
      let grey = 0;
      for (const [v, k] of seen) if ((v >> 16) === ((v >> 8) & 0xff) && (v >> 16) === (v & 0xff) && (v >> 16) >= 40 && (v >> 16) <= 80) grey += k;
      results["paint.round"] = { ok: c(0xe04080) > 7500 && c(0xe04080) < 7950, info: `${c(0xe04080)} pixels of the circle` };
      results["paint.corner"] = { ok: pixel(131, 11) === 0xffffff && c(0xf0e060) > 4000 && c(0xf0e060) < 4224 && c(0x105010) > 1500 && c(0x105010) < 1776, info: `${pixel(131, 11).toString(16)} at the corner, ${c(0xf0e060)} inside, ${c(0x105010)} of the border` };
      results["paint.shadow"] = { ok: near(c(0x40c040), 2000, 10), info: `${c(0x40c040)} pixels of shadow` };
      results["paint.inset"] = { ok: near(c(0xa04000), 2000, 10) && near(c(0xf0f0a0), 1600, 10), info: `${c(0xa04000)} of the inset shadow, ${c(0xf0f0a0)} inside it` };
      results["paint.blur"] = { ok: c(0xc08020) < 2500 && pixel(6, 160) !== 0xffffff, info: `${c(0xc08020)} unblurred, ${pixel(6, 160).toString(16)} beside it` };
      results["paint.grayscale"] = { ok: c(0xff0000) === 0 && grey >= 2400, info: `${c(0xff0000)} red, ${grey} grey pixels` };
      results["paint.clip-circle"] = { ok: c(0x8020e0) > 1800 && c(0x8020e0) < 2000, info: `${c(0x8020e0)} pixels in the circle` };
      results["paint.mask-gradient"] = { ok: near(c(0x20a0a0), 1600, 60), info: `${c(0x20a0a0)} pixels where the mask is` };
      results["paint.clip-polygon"] = { ok: c(0xe0a020) > 1700 && c(0xe0a020) < 1850, info: `${c(0xe0a020)} pixels in the triangle` };
      results["paint.object-position"] = { ok: pixel(11, 221) === 0x60c0e0 && pixel(95, 270) === 0xffffff, info: `${pixel(11, 221).toString(16)} at the top left, ${pixel(95, 270).toString(16)} at the centre's right` };
      results["paint.group-opacity"] = { ok: near(c(0x8080ff), 3600, 40), info: `${c(0x8080ff)} pixels of the half-blue group` };
      results["paint.z-index"] = { ok: c(0xd04010) === 2400 && c(0x10d040) === 1200, info: `${c(0xd04010)} of the higher, ${c(0x10d040)} of the lower` };
      results["paint.child-rounded"] = { ok: pixel(551, 221) === 0xffffff && c(0xb03070) > 1950 && c(0xb03070) < 2150, info: `${pixel(551, 221).toString(16)} at the corner, ${c(0xb03070)} pixels of the child` };
      results["paint.flex-clip"] = { ok: c(0x3070b0) === 2400, info: `${c(0x3070b0)} pixels of the flex container's lines` };
    } else if (page === "anim.html") {
      // (A red box at opacity 0.5 over white: pink; a green one at opacity 0: not drawn; a blue box
      // slid by its animation 300 pixels to the right, and held there.)
      await sleep(500);
      const sf = surface(id);
      const seen = colours(id);
      const at = (c: number) => seen.get(c) ?? 0;
      let minx = -1;
      if (sf) for (let y = 0; y < sf.height && minx < 0; y++) for (let x = 0; x < sf.width; x++) {
        const i = (y * sf.width + x) * 4;
        if (((sf.pixels[i]! << 16) | (sf.pixels[i + 1]! << 8) | sf.pixels[i + 2]!) === 0x3070f0) { minx = x; break; }
      }
      results["anim.opacity-drawn"] = { ok: at(0xff8080) > 200 * 60 * 0.8 && at(0xff0000) === 0, info: `${at(0xff8080)} pink, ${at(0xff0000)} red pixels` };
      results["anim.opacity-zero-hidden"] = { ok: at(0x20c020) === 0, info: `${at(0x20c020)} green pixels` };
      results["anim.moved-drawn"] = { ok: minx >= 298 && minx <= 302 && Math.abs(at(0x3070f0) - 4000) < 200, info: `left edge at ${minx}, ${at(0x3070f0)} blue pixels` };
    } else if (page === "objects.html") {
      // (Pictures of 80 by 40, each its own colour, in boxes of 100 by 100: filled, the whole box; contained,
      // 100 by 50; covering, the whole box and no more; at their own size, 80 by 40.)
      await sleep(1000);
      const seen = colours(id);
      const at = (c: number) => seen.get(c) ?? 0;
      const near = (n: number, want: number) => Math.abs(n - want) <= want * 0.03 + 20;
      results["objects.fit-fill"] = { ok: near(at(0x2080f0), 10000), info: `${at(0x2080f0)} pixels` };
      results["objects.fit-contain"] = { ok: near(at(0xf08020), 5000), info: `${at(0xf08020)} pixels` };
      results["objects.fit-cover"] = { ok: near(at(0x20c060), 10000), info: `${at(0x20c060)} pixels` };
      results["objects.fit-none"] = { ok: near(at(0xc020c0), 3200), info: `${at(0xc020c0)} pixels` };
      results["objects.fit-scale-down"] = { ok: near(at(0x808000), 3200), info: `${at(0x808000)} pixels` };
      results["objects.fit-cover-clipped"] = { ok: near(at(0x30d0d0), 20 * 100), info: `${at(0x30d0d0)} pixels (a box 100 by 20)` };
      // (the image-set()'s 2x picture, 160 by 80, drawn at 80 by 40; neither of the others)
      results["objects.image-set-drawn"] = { ok: near(at(0x40a0e0), 3200) && at(0xe0e000) === 0 && at(0xff0000) === 0, info: `${at(0x40a0e0)} pixels, ${at(0xe0e000)} and ${at(0xff0000)} of the others` };
    } else if (page === "webfonts.html") {
      await sleep(500);
      const red = colours(id).get(0xd02020) ?? 0;
      results["webfonts.block-hidden"] = { ok: early === 0, info: `${early} red pixels while the font was coming` };
      results["webfonts.block-shown"] = { ok: red > 300, info: `${red} red pixels once it came` };
    } else if (page === "grid.html") {
      // (Its last grid: four cells of 60 by 40 pixels, each its own colour.)
      await sleep(500);
      const seen = colours(id);
      const cells = [0x1fa055, 0xa0551f, 0x551fa0, 0xa01f55].map((c) => seen.get(c) ?? 0);
      results["grid.painted"] = { ok: cells.every((n) => Math.abs(n - 2400) <= 24), info: `${cells.join(", ")} pixels of the four cells` };
    } else if (page === "state.html") {
      // (stateInput: the icon of 20 by 20 in #ih drawn in its hover colour while the pointer was over it, and
      // in its own once it had left)
      results["state.svg-hover-drawn"] = { ok: stateSvg.hovered === 400 && stateSvg.before === 0, info: `${stateSvg.hovered} pixels hovered, ${stateSvg.before} not` };
      results["state.svg-unhover-drawn"] = { ok: stateSvg.left === 400 && stateSvg.leftHovered === 0, info: `${stateSvg.left} pixels after, ${stateSvg.leftHovered} hovered` };
    } else if (page === "svg.html") {
      // (SVG pictures of 100 by 50, each its own colour: one fetched over http, then the same given as data:
      // URLs, percent-encoded, raw, with ";utf8" and in base64, in img elements and as CSS backgrounds.)
      await sleep(1000);
      const seen = colours(id);
      const at = (c: number) => seen.get(c) ?? 0;
      const whole = (c: number) => ({ ok: Math.abs(at(c) - 5000) <= 100, info: `${at(c)} pixels of ${c.toString(16)}` });
      results["svg.ref-drawn"] = whole(0x3080e0);
      results["svg.data-pct-drawn"] = whole(0x20a0c0);
      results["svg.data-raw-drawn"] = whole(0xc04020);
      results["svg.data-utf8-drawn"] = whole(0x40c040);
      results["svg.data-base64-drawn"] = whole(0xa040c0);
      results["svg.css-data-raw-drawn"] = whole(0xe0c020);
      results["svg.css-data-base64-drawn"] = whole(0x20c0a0);
      results["svg.css-data-quoted-drawn"] = whole(0xc02080);
      // (Paths: a square of 60 with a hole of 20 by the even-odd rule, and none by nonzero; lines 80 long and 10
      // wide, ends butt and square; a line in currentColor; a rectangle at half opacity, red over white; a
      // circle of radius 20, its edge smoothed.)
      const near = (c: number, want: number, by: number) => ({ ok: Math.abs(at(c) - want) <= by, info: `${at(c)} pixels of ${c.toString(16)}` });
      results["svg.path-evenodd"] = near(0x3060a0, 3200, 10);
      results["svg.path-nonzero"] = near(0xa06030, 3600, 10);
      results["svg.stroke-butt"] = near(0x208040, 800, 4);
      results["svg.stroke-square"] = near(0x804020, 900, 4);
      results["svg.stroke-current-color"] = near(0x4020a0, 800, 4);
      let pink = 0;
      for (const [c, n] of seen) if (c >> 16 === 0xff && Math.abs(((c >> 8) & 0xff) - 0x80) <= 1 && Math.abs((c & 0xff) - 0x80) <= 1) pink += n;
      results["svg.fill-opacity"] = { ok: Math.abs(pink - 1600) <= 4, info: `${pink} pink pixels` };
      let edge = 0;
      for (const [c, n] of seen) {
        const t = ((c >> 16) - 16) / 239, tg = (((c >> 8) & 0xff) - 128) / 127, tb = ((c & 0xff) - 112) / 143;
        if (t > 0.02 && t < 0.98 && Math.abs(t - tg) < 0.04 && Math.abs(t - tb) < 0.04) edge += n;
      }
      // (Colours with alpha, mixed with the white under them: a fill at half, one at 0.06 (as many sites
      // draw a faint grey), and a border at half.)
      const around = (r: number, g: number, b: number, by = 1) => { let n = 0; for (const [c, k] of seen) if (Math.abs((c >> 16) - r) <= by && Math.abs(((c >> 8) & 0xff) - g) <= by && Math.abs((c & 0xff) - b) <= by) n += k; return n; };
      // (Inline SVG: an svg element drawn as a picture of its own; currentColor its color; one not shown.)
      results["svg.inline-drawn"] = near(0x5080a0, 5000, 10);
      results["svg.bad-name-drawn"] = near(0xa05080, 1200, 60);
      results["svg.inline-current-color"] = near(0xa02050, 1600, 10);
      results["svg.inline-hidden"] = near(0xe0e030, 0, 0);
      // (An SVG of 100 by 50 in a box of 100 by 100: drawn 100 by 50, centred, not stretched; what has a mask
      // or a clipping path, which are not drawn, left out.)
      results["svg.aspect-kept"] = near(0x70a030, 5000, 10);
      // (paint: the mask shows 10 by 10 of the green, under the blue; a clipping path that is not there clips nothing)
      results["svg.masked-drawn"] = { ok: at(0x30e0a0) === 0 && at(0x30a0e0) === 300, info: `${at(0x30e0a0)} and ${at(0x30a0e0)} pixels of what had a mask or a clipping path` };
      // (Inline SVG styled from CSS, svg.html's #css-svg: squares of 20 by 20, each its own colour, from a class on
      // the svg element, a custom property, currentColor, a rule over a presentation attribute, a style attribute
      // over a rule, a stroke of 40 by 4, a fill at half over white, a gradient, a hole by fill-rule, a path not
      // shown, a use element's fill inherited; and those changed after load, none left in its first colour.)
      const sq = (c: number, n = 400) => ({ ok: Math.abs(at(c) - n) <= 4, info: `${at(c)} pixels of ${c.toString(16)}` });
      results["svg.css-class"] = sq(0xc03070);
      results["svg.css-var"] = sq(0x2070c0);
      results["svg.css-current-color"] = sq(0x30b050);
      results["svg.css-over-attribute"] = { ok: sq(0x806020).ok && at(0xff0000) === 0, info: `${at(0x806020)} pixels, ${at(0xff0000)} red` };
      results["svg.css-style-attribute"] = sq(0x5050d0);
      results["svg.css-stroke"] = sq(0xa0a020, 160);
      results["svg.css-fill-opacity"] = { ok: Math.abs(around(127, 255, 127, 2) - 400) <= 4, info: `${around(127, 255, 127, 2)} pixels of the half-green fill` };
      results["svg.css-gradient"] = sq(0x10a0a0);
      results["svg.css-fill-rule"] = sq(0x906090, 300);
      results["svg.css-display-none"] = { ok: at(0xe07070) === 0, info: `${at(0xe07070)} pixels` };
      results["svg.css-use-inherits"] = sq(0x6030c0);
      {
        const now = [0xe06010, 0x20a050, 0x7040a0, 0xa07020, 0x3090d0, 0x50c0c0, 0xc0c040].map((c) => at(c));
        const was = [0xff00ff, 0xff00fe, 0xff00fd, 0xff00fc, 0xff00fb, 0xff00fa].map((c) => at(c));
        results["svg.css-changed-drawn"] = { ok: now.every((n) => Math.abs(n - 400) <= 4) && was.every((n) => n === 0), info: `${now.join(", ")} pixels of the new colours, ${was.join(", ")} of the old` };
      }
      {
        // (#kp's pictures, kept as its part was built again, then four of them changed as it was built again: svg.kept)
        const now = [0xc06090, 0x6090c0, 0x90c060, 0xb06040, 0x40a0a0].map((c) => at(c));
        const was = [0xff00f9, 0xff00f8, 0xff00f7, 0xff00f6].map((c) => at(c));
        results["svg.kept-drawn"] = { ok: now.every((n) => Math.abs(n - 400) <= 4) && was.every((n) => n === 0), info: `${now.join(", ")} pixels of the new colours, ${was.join(", ")} of the old` };
      }
      results["colour.alpha-fill"] = { ok: Math.abs(around(127, 127, 255) - 5000) <= 10, info: `${around(127, 127, 255)} pixels of the half-blue fill` };
      results["colour.alpha-faint"] = { ok: around(240, 240, 240) >= 4990 && around(240, 240, 240) <= 5040 && at(0) < 3000, info: `${around(240, 240, 240)} faint grey pixels, ${at(0)} black` };
      results["colour.alpha-border"] = { ok: around(127, 191, 127, 2) >= 2650 && around(127, 191, 127, 2) <= 2810, info: `${around(127, 191, 127, 2)} pixels of the half-green border` };
      // (The front end's own widgets give their colours alpha first: the address in the toolbar is drawn.)
      let dark = 0;
      const sfu = surface(id);
      if (sfu) for (let y = 4; y < 26; y++) for (let x = 140; x < 600; x++) { const i = (y * sfu.width + x) * 4; if (sfu.pixels[i]! < 100 && sfu.pixels[i + 1]! < 100) dark++; }
      results["toolbar.address-drawn"] = { ok: dark > 150, info: `${dark} dark pixels in the address bar` };
      results["svg.circle-smoothed"] = { ok: at(0x108070) > 1100 && at(0x108070) < 1260 && edge > 60, info: `${at(0x108070)} pixels inside, ${edge} on the edge` };
    } else if (page === "canvas.html") {
      // (canvas: its element at 20, 20, 100 by 50: blue with a red square of 20 by 20, and after 0.6 s a green one)
      await sleep(1500);
      const seen = colours(id);
      const at = (c: number) => seen.get(c) ?? 0;
      results["canvas.drawn-on-page"] = { ok: Math.abs(at(0x2040e0) - 4200) <= 40 && at(0xe02020) === 400, info: `${at(0x2040e0)} blue, ${at(0xe02020)} red pixels` };
      results["canvas.redrawn-after-change"] = { ok: at(0x20e040) === 400, info: `${at(0x20e040)} green pixels` };
    } else if (page === "rebuild.html") {
      // (After the tree was built again eight times, both pictures drawn, 40 by 40: green and blue.)
      await sleep(1000);
      const seen = colours(id), green = seen.get(0x20a040) ?? 0, blue = seen.get(0x2040c0) ?? 0;
      results["rebuild.drawn"] = { ok: green >= 1500 && blue >= 1500, info: `${green} green, ${blue} blue pixels` };
    } else if (page === "partial.html") {
      // (What its last changes show, each built again alone and drawn where it was and is: the picture of a
      // part built again, 80 by 40; a box shrunk from 200 by 100 to 50 by 50 and one of 60 by 40 moved
      // 300 pixels, nothing left where they were; a box hidden; two green ones of 100 by 20, one shown.)
      await sleep(1000);
      const seen = colours(id);
      const at = (c: number) => seen.get(c) ?? 0;
      results["partial.picture-drawn"] = { ok: at(0xe0a020) === 3200, info: `${at(0xe0a020)} yellow pixels` };
      results["partial.shrunk-no-trail"] = { ok: at(0xd04010) === 2500, info: `${at(0xd04010)} red pixels` };
      results["partial.moved-no-trail"] = { ok: at(0x2080d0) === 2400, info: `${at(0x2080d0)} blue pixels` };
      results["partial.hidden-gone"] = { ok: at(0x9050c0) === 0, info: `${at(0x9050c0)} purple pixels` };
      results["partial.shown-drawn"] = { ok: at(0x30b050) === 4000, info: `${at(0x30b050)} green pixels` };
    } else if (page === "conns.html") {
      const held = relay.sessions.reduce((n, x) => n + x.session.streams.size, 0);
      results["conns.room-left"] = { ok: relay.refused > 0 && held > 0 && held <= FEW - 2, info: `${relay.refused} refused, then ${held} held of ${FEW}` };
    } else if (page === "calc.html") {
      // (A box 100 pixels narrower than its 500-pixel parent, 40 high: 400 by 40 of pink.)
      await sleep(1000);
      const pink = colours(id).get(0xd02090) ?? 0;
      results["calc.painted"] = { ok: Math.abs(pink - 16000) <= 80, info: `${pink} pink pixels` };
    } else if (page === "fonts.html") { // (fonts)
      // (The window's page area starts 30 pixels down. The first line, 40 high, in black, has ink where the CJK font
      // drew; the second, the emoji, has pixels that are not grey, where the text is black on white and anything of
      // colour is the emoji's own.)
      await sleep(1500);
      const sf = surface(id);
      let ink = 0, coloured = 0;
      if (sf) for (let y = 0; y < Math.min(sf.height, 130); y++) for (let x = 0; x < Math.min(sf.width, 700); x++) {
        const i = (y * sf.width + x) * 4, r = sf.pixels[i]!, g = sf.pixels[i + 1]!, b = sf.pixels[i + 2]!;
        if (y >= 30 && y < 78 && r < 90 && g < 90 && b < 90) ink++;
        if (y >= 78 && Math.max(r, g, b) - Math.min(r, g, b) >= 60) coloured++;
      }
      results["fonts.cjk-drawn"] = { ok: ink > 1400, info: `${ink} dark pixels in the first line` };
      results["fonts.emoji-colour"] = { ok: coloured > 400, info: `${coloured} coloured pixels in the emoji line` };
    } else if (page === "css.html") {
      // (Custom properties: each box in the colour its var() gave it; the cycle's grey not shown.)
      await sleep(1500);
      const seen = colours(id);
      const at = (c: number) => seen.get(c) ?? 0;
      const box = 200 * 60 * 0.8;
      results["css.var-root-shown"] = { ok: at(0x20a060) > box, info: `${at(0x20a060)} green pixels` };
      results["css.var-inherit-shown"] = { ok: at(0x6020a0) > box, info: `${at(0x6020a0)} purple pixels` };
      results["css.var-fallback-shown"] = { ok: at(0xa06020) > box, info: `${at(0xa06020)} brown pixels` };
      results["css.var-cycle-shown"] = { ok: at(0xc3c1c2) === 0, info: `${at(0xc3c1c2)} grey pixels` };
      results["css.var-short-shown"] = { ok: at(0x2080c0) > box, info: `${at(0x2080c0)} blue pixels` };
      results["css.var-script-shown"] = { ok: at(0xa02020) > box, info: `${at(0xa02020)} dark red pixels` };
      // (Gradients, in a column 220 pixels from the left, under the 30 of NetSurf's toolbar: a hard stop halves its box exactly; top to bottom, red above and blue below; at an
      // angle, the pink half below the diagonal; a magenta disc of radius 10 in cyan; stripes 10 pixels
      // wide; a custom property's.)
      const sf = surface(id);
      const pixel = (x: number, y: number) => { const i = (y * sf!.width + x) * 4; return (sf!.pixels[i]! << 16) | (sf!.pixels[i + 1]! << 8) | sf!.pixels[i + 2]!; };
      results["css.gradient-hard-stop"] = { ok: Math.abs(at(0x00ff00) - 6000) <= 120 && Math.abs(at(0xffff00) - 6000) <= 120, info: `${at(0x00ff00)} green, ${at(0xffff00)} yellow pixels` };
      const top = sf ? pixel(320, 30 + 60 + 1) : 0, bottom = sf ? pixel(320, 30 + 120 - 2) : 0, middle = sf ? pixel(320, 30 + 60 + 30) : 0;
      results["css.gradient-down"] = { ok: top >> 16 > 0xf0 && (top & 0xff) < 0x10 && (bottom & 0xff) > 0xf0 && bottom >> 16 < 0x10 && Math.abs((middle >> 16) - (middle & 0xff)) < 12, info: `top ${top.toString(16)}, middle ${middle.toString(16)}, bottom ${bottom.toString(16)}` };
      const bl = sf ? pixel(225, 30 + 180 - 3) : 0, tr = sf ? pixel(415, 30 + 120 + 2) : 0;
      results["css.gradient-angle"] = { ok: bl === 0xe01090 && tr === 0xffffff && at(0xe01090) > 5000 && at(0xe01090) < 7000, info: `bottom left ${bl.toString(16)}, top right ${tr.toString(16)}, ${at(0xe01090)} pink pixels` };
      results["css.gradient-radial"] = { ok: at(0xff00ff) > 280 && at(0xff00ff) < 350 && at(0x00ffff) > 11000, info: `${at(0xff00ff)} magenta, ${at(0x00ffff)} cyan pixels` };
      results["css.gradient-repeating"] = { ok: Math.abs(at(0x102030) - 6000) <= 120 && Math.abs(at(0xf0e0d0) - 6000) <= 120, info: `${at(0x102030)} dark, ${at(0xf0e0d0)} light pixels` };
      results["css.gradient-var"] = { ok: at(0x3060f0) > box, info: `${at(0x3060f0)} blue pixels` };
      results["css.selector-has-shown"] = { ok: at(0xe07010) > 200 * 40 * 0.8, info: `${at(0xe07010)} orange pixels (:has())` };
    } else if (page === "urlbar.html") {
      // (Its pixel checks were made by addressBar, as it worked the address bar.)
    } else if (pixelChecks.length) {
      // (The page changes itself 100 ms after load: give the screen time to follow.)
      await sleep(2500);
      const seen = colours(id);
      const at = (c: number) => seen.get(c) ?? 0;
      const box = 200 * 60 * 0.8;
      results["layout.shown"] = { ok: at(0x00a000) > box, info: `${at(0x00a000)} green pixels` };
      results["layout.hidden"] = { ok: at(0xa000a0) === 0, info: `${at(0xa000a0)} purple pixels` };
      results["layout.restyled"] = { ok: at(0xf08000) > box && at(0x808080) < box, info: `${at(0xf08000)} orange, ${at(0x808080)} grey pixels` };
      results["layout.added"] = { ok: at(0x00c0c0) > box, info: `${at(0x00c0c0)} cyan pixels` };
      // ("Changed by script" in black: the text the script added, below the boxes.)
      const sf = surface(id);
      let dark = 0;
      if (sf) for (let y = 200; y < Math.min(sf.height, 600); y++) for (let x = 0; x < Math.min(sf.width, 400); x++) {
        const i = (y * sf.width + x) * 4;
        if (sf.pixels[i]! < 80 && sf.pixels[i + 1]! < 80 && sf.pixels[i + 2]! < 80) dark++;
      }
      results["layout.text-added"] = { ok: dark > 100, info: `${dark} dark pixels where the text goes` };
    }
    s.host.user({ type: "window-close-request", id });
    return [];
  });
  if (page === "msequota.html") await s.run("*unset WEBDOG_MSE_BUDGET");
  if (page === "conns.html") { relay.maxStreams = 256; manyServer.close(); manyServer.closeAllConnections(); }
  timing[page] = Math.round(performance.now() - t0);
  if (page === "anim.html") s.host.user({ type: "theme-values", values: [["reduced-motion", "off"]] });
  // (What WebDog said, kept for looking at: .cache/webdog-suite/pages/<page>.log)
  mkdirSync(new URL("pages/", keep), { recursive: true });
  writeFileSync(new URL(`pages/${page}.log`, keep), r.output);
  const got = resultsIn(r.output);
  for (const w of want) results[w] = got[w] ?? { ok: false, info: "no result (the script did not run)" };
  if (page === "console.html") {
    // (What the console wrote for each line, as browsers show it.)
    const lines = new Map<string, string>();
    for (const m of r.output.matchAll(/console \w+: ([^\r\n]*)/g)) { const n = /CONSOLE (\d+):/.exec(m[1]!); if (n) lines.set(n[1]!, m[1]!); }
    for (const [name, n, wanted, whole] of [
      ["console.args", "1", "CONSOLE 1: a 1 true null undefined", true], ["console.substitutions", "2", "CONSOLE 2: cart has 3 items costing 2.5", true],
      ["console.object", "3", "CONSOLE 3: {a: 1, b: 'x', c: [1, 2, {…}]}", true], ["console.o-and-O", "4", "CONSOLE 4: [1, 'two'] and {k: 'v'}", true],
      ["console.c-dropped", "5", "CONSOLE 5: styled", true], ["console.map-set", "6", "CONSOLE 6: Map(1) {'k' => 1} Set(2) {1, 2}", true],
      ["console.element", "7", 'CONSOLE 7: <div id="x" class="c">', true], ["console.percent", "8", "CONSOLE 8: 100% done", true],
      ["console.error-object", "9", "CONSOLE 9: Error: boom", false], ["console.class-instance", "10", "CONSOLE 10: Point {x: 1, y: 2}", true],
      ["console.assert", "11", "Assertion failed: CONSOLE 11: broken", true], ["console.primitives", "12", "CONSOLE 12: [1, empty, 3] -0 12n Symbol(s) ƒ named()", true],
      ["console.depth", "13", "CONSOLE 13: info {nested: {deeper: {…}}}", true], ["console.extra-args", "14", "CONSOLE 14: extra and more args 5", true],
      ["console.later-strings", "15", "CONSOLE 15: %s is left as it is", true],
    ] as [string, string, string, boolean][]) {
      const got = lines.get(n) ?? "";
      results[name] = { ok: whole ? got === wanted : got.startsWith(wanted), info: JSON.stringify(got) };
      pixelChecks.push(name);
    }
  }
  if (page === "net.html") pixelChecks.push("blob.download"); // (judged above)
  for (const w of pixelChecks) results[w] ??= { ok: false, info: "not looked at" };
  const errors = [...r.output.matchAll(/console script error[^\r\n]*/g)].map((m) => m[0]);
  const passed = [...want, ...pixelChecks].filter((w) => results[w]!.ok).length;
  console.log(`${page}: ${passed}/${want.length + pixelChecks.length} passed (${timing[page]} ms)${r.problems.length ? `; ${r.problems.join("; ")}` : ""}`);
  for (const e of errors.slice(0, 5)) console.log(`  | ${e.slice(0, 200)}`);
  if (argv.includes("--verbose")) console.log(r.output.split("\n").filter((l) => !l.includes("RESULT")).slice(-60).map((l) => `  > ${l.slice(0, 240)}`).join("\n"));
}
server.close(); otherServer.close();

const label = opt("--save");
if (label) { mkdirSync(keep, { recursive: true }); writeFileSync(new URL(`${label}.json`, keep), JSON.stringify(results, null, 1)); }
const old = existsSync(new URL("before.json", keep)) && label !== "before" ? JSON.parse(readFileSync(new URL("before.json", keep), "utf8")) as Results : null;
printTable(old ? [["before", old], ["now", results]] : [["now", results]]);
const expected = readFileSync(new URL("expected.txt", pagesDir), "utf8").split("\n").map((l) => l.replace(/#.*/, "").trim()).filter(Boolean);
const missing = expected.filter((e) => (!only || e in results) && !results[e]?.ok);
if (missing.length) { failed++; console.log(`FAIL: expected to pass but did not: ${missing.join(", ")}`); }
const total = Object.keys(results).length, ok = Object.values(results).filter((r) => r.ok).length;
console.log(`${failed ? "FAIL" : "pass"} webdog suite: ${ok}/${total} checks pass`);
process.exit(failed ? 1 : 0);

function printTable(columns: [string, Results][]): void {
  const names = [...new Set(columns.flatMap(([, r]) => Object.keys(r)))];
  const w = Math.max(...names.map((n) => n.length));
  console.log(`${"check".padEnd(w)}  ${columns.map(([l]) => l.padEnd(6)).join("  ")}  detail`);
  for (const n of names) {
    const cells = columns.map(([, r]) => (r[n] ? (r[n]!.ok ? "pass" : "FAIL") : "-").padEnd(Math.max(6, 0)));
    const last = columns[columns.length - 1]![1][n];
    console.log(`${n.padEnd(w)}  ${cells.join("  ")}  ${last && !last.ok ? last.info : ""}`);
  }
  console.log(`${"total".padEnd(w)}  ${columns.map(([, r]) => `${Object.values(r).filter((x) => x.ok).length}/${names.length}`.padEnd(6)).join("  ")}`);
}

/** anim.html: once its first media checks are in, the browser's reduced-motion preference turns on (as the page
 * reports it to the Wimp: system.reduced-motion follows it) and WebDog's window takes the keyboard again, when it
 * reads the setting anew. Turned off again once the page is done (below). */
async function motion(id: number, out: () => string): Promise<void> {
  const t0 = performance.now();
  while (!out().includes("RESULT anim.matchmedia") && performance.now() - t0 < 20_000) await sleep(100);
  s.host.user({ type: "theme-values", values: [["reduced-motion", "on"]] });
  for (const kind of ["focus-out", "focus-in"]) {
    s.host.user({ type: "input", id, kind, x: 0, y: 0, button: 0, buttons: 0, clicks: 0, code: "", key: "", location: 0, mods: 0, repeat: false, dx: 0, dy: 0, time: 0, text: "" } as never);
    await sleep(100);
  }
}

/** input.html: once it is ready, the pointer moved, buttons pressed and keys typed at its places (in the
 * window, under NetSurf's 30-pixel toolbar), as the desktop's raw input gives them to SDL. */
async function userInput(id: number, out: () => string): Promise<void> {
  const t0 = performance.now();
  while (!out().includes("RESULT input.ready") && performance.now() - t0 < 20_000) await sleep(100);
  await sleep(300);
  const act = async (kind: string, more: Record<string, unknown> = {}, wait = 120) => {
    s.host.user({ type: "input", id, kind, x: 0, y: 0, button: 0, buttons: 0, clicks: 0, code: "", key: "", location: 0, mods: 0, repeat: false, dx: 0, dy: 0, time: 0, text: "", ...more } as never);
    await sleep(wait);
  };
  const at = (x: number, y: number) => ({ x, y: y + 30 });
  const click = async (x: number, y: number, button = 1, wait = 120) => {
    await act("pointer-move", at(x, y));
    await act("pointer-down", { ...at(x, y), button, buttons: button === 3 ? 4 : 1, clicks: 1 });
    await act("pointer-up", { ...at(x, y), button }, wait);
  };
  const key = async (code: string, k: string, mods = 0) => {
    await act("key-down", { code, key: k, mods });
    await act("key-up", { code, key: k, mods });
  };
  await act("focus-in");
  await act("pointer-move", at(100, 50));
  await act("pointer-move", at(150, 60));
  await act("key-down", { code: "ShiftLeft", key: "Shift", location: 1, mods: 1 });
  await click(150, 60);
  await act("key-up", { code: "ShiftLeft", key: "Shift", location: 1 }, 700);
  await click(300, 60, 1, 60);
  await click(300, 60, 1, 700);
  await click(100, 50, 3, 700);
  await click(30, 130, 1, 700);
  await click(70, 130, 1, 700);
  await click(100, 172, 1, 300);
  await key("KeyH", "h");
  await key("KeyI", "i");
  await key("Backspace", "Backspace");
  await click(300, 172, 1, 300);
  await key("KeyX", "x");
  await click(40, 220, 1, 700);
  // (the wheel down over #box2, which prevents it, then over #box, which scrolls the page 100 down; then up over
  // empty page, back to the top; then over the frame)
  await act("pointer-move", at(300, 60));
  await act("wheel", { ...at(300, 60), dy: -1 }, 700);
  await act("pointer-move", at(100, 60));
  await act("wheel", { ...at(100, 60), dy: -1 }, 700);
  await act("pointer-move", at(600, 300));
  await act("wheel", { ...at(600, 300), dy: 1 }, 700);
  // (and up over the frame, whose own document hears it)
  await act("pointer-move", at(500, 60));
  await act("wheel", { ...at(500, 60), dy: 1 }, 700);
  // (the send buttons of a form with a required field empty, then of one with novalidate, whose submit event the
  // page prevents)
  // (a radio button of a form's group, then one of a group with no form, then that group's prevented one, then the
  // form's reset button)
  await click(140, 130, 1, 300);
  await click(270, 130, 1, 300);
  await click(300, 130, 1, 300);
  await click(185, 130, 1, 500);
  await click(440, 232, 1, 700);
  await click(560, 232, 1, 700);
  // (a form's button and a link whose target names the frame #tfr)
  await click(660, 202, 1, 1000);
  await click(650, 232, 1, 2500);
  // (the labels: one naming a check box, the check box in another, and the one holding a text field)
  await click(50, 310, 1, 400);
  await click(160, 310, 1, 400);
  await click(280, 312, 1, 400);
  // (a box whose handlers are properties and an attribute; a box dragged across, and one dragged upwards whose press
  // the page prevents; then End and Home, with no field holding the keyboard)
  const drag = async (x1: number, y1: number, x2: number, y2: number) => {
    await act("pointer-move", at(x1, y1));
    await act("pointer-down", { ...at(x1, y1), button: 1, buttons: 1, clicks: 1 });
    for (let i = 1; i <= 8; i++) await act("pointer-move", { ...at(x1 + ((x2 - x1) * i) / 8, y1 + ((y2 - y1) * i) / 8), buttons: 1 }, 60);
    await act("pointer-up", { ...at(x2, y2), button: 1 }, 300);
  };
  // (a drag in the frame, then a key, which the frame's document hears; the click after it gives the page the keyboard back)
  await drag(420, 40, 560, 40);
  await key("KeyQ", "q");
  await click(60, 355, 1, 300);
  await drag(160, 355, 320, 355);
  await drag(410, 430, 410, 350);
  await key("End", "End");
  await sleep(500);
  await key("Home", "Home");
  await sleep(500);
  await click(60, 265);
}

/** press.html: once it is ready, its five covered links clicked in turn, then #done (links.html's likewise). */
async function presses(id: number, out: () => string, page = "press", tops = [40, 100, 160, 220, 280, 345]): Promise<void> {
  const t0 = performance.now();
  while (!out().includes(`RESULT ${page}.ready`) && performance.now() - t0 < 20_000) await sleep(100);
  await sleep(300);
  const act = async (kind: string, more: Record<string, unknown> = {}, wait = 120) => {
    s.host.user({ type: "input", id, kind, x: 100, y: 0, button: 0, buttons: 0, clicks: 0, code: "", key: "", location: 0, mods: 0, repeat: false, dx: 0, dy: 0, time: 0, text: "", ...more } as never);
    await sleep(wait);
  };
  await act("focus-in");
  for (const top of tops) {
    const y = top + 30;
    await act("pointer-move", { y });
    await act("pointer-down", { y, button: 1, buttons: 1, clicks: 1 });
    await act("pointer-up", { y, button: 1 }, 1000);
  }
}

/** urlbar.html: WebDog's address bar (in its 30-pixel toolbar, 140 to 600 pixels across) worked by the desktop's
 * raw input: a double click there selects the whole address, drawn in the theme's highlight colours (Classic's, as
 * given above: black, with the text white; not the light blue, 0xb4d5fe, used when the theme's cannot be read: the
 * address's own text is black too, so the black is counted against what the text alone gives), and the page's own
 * address typed with "?typed" replaces it (the page says so when it arrives); a click, Ctrl-A and Backspace clear it
 * for the address with "?ctrla"; then Ctrl-A and Ctrl-C copy it, pasted by Ctrl-V into the page's field. */
async function addressBar(id: number, out: () => string): Promise<void> {
  const until = async (name: string) => {
    const t0 = performance.now();
    while (!out().includes(`RESULT ${name}`) && performance.now() - t0 < 20_000) await sleep(100);
    await sleep(400);
  };
  const act = async (kind: string, more: Record<string, unknown> = {}, wait = 40) => {
    s.host.user({ type: "input", id, kind, x: 0, y: 0, button: 0, buttons: 0, clicks: 0, code: "", key: "", location: 0, mods: 0, repeat: false, dx: 0, dy: 0, time: 0, text: "", ...more } as never);
    await sleep(wait);
  };
  const bar = { x: 300, y: 15 };
  const press = async (x: number, y: number, clicks: number, wait = 40) => {
    await act("pointer-down", { x, y, button: 1, buttons: 1, clicks });
    await act("pointer-up", { x, y, button: 1 }, wait);
  };
  const key = async (code: string, k: string, mods = 0) => {
    await act("key-down", { code, key: k, mods }, 20);
    await act("key-up", { code, key: k, mods }, 20);
  };
  const ctrl = async (code: string, k: string) => {
    await act("key-down", { code: "ControlLeft", key: "Control", location: 1, mods: 2 }, 20);
    await key(code, k, 2);
    await act("key-up", { code: "ControlLeft", key: "Control", location: 1 }, 60);
  };
  const type = async (text: string) => {
    const shifted: Record<string, string> = { ":": "Semicolon", "?": "Slash" };
    const plain: Record<string, string> = { ".": "Period", "/": "Slash", "-": "Minus", "=": "Equal" };
    for (const ch of text) {
      if (ch in shifted) {
        await act("key-down", { code: "ShiftLeft", key: "Shift", location: 1, mods: 1 }, 20);
        await key(shifted[ch]!, ch, 1);
        await act("key-up", { code: "ShiftLeft", key: "Shift", location: 1 }, 20);
      } else if (/[a-z]/.test(ch)) await key(`Key${ch.toUpperCase()}`, ch);
      else if (/[0-9]/.test(ch)) await key(`Digit${ch}`, ch);
      else await key(plain[ch]!, ch);
    }
  };
  const count = (r: number, g: number, b: number) => {
    const sf = surface(id);
    let n = 0;
    if (sf) for (let y = 2; y < 28; y++) for (let x = 140; x < Math.min(sf.width, 600); x++) {
      const i = (y * sf.width + x) * 4;
      if (sf.pixels[i] === r && sf.pixels[i + 1] === g && sf.pixels[i + 2] === b) n++;
    }
    return n;
  };
  const black = () => count(0, 0, 0), blue = () => count(0xb4, 0xd5, 0xfe);
  await until("urlbar.ready");
  await act("focus-in");
  await act("pointer-move", bar);
  await press(bar.x, bar.y, 1, 300);
  const text = black();
  await press(bar.x, bar.y, 2, 500);
  const selected = black(), lightBlue = blue();
  results["urlbar.selected-drawn"] = { ok: selected - text > 1000 && lightBlue === 0, info: `${selected} black pixels in the address bar after a double click (${text} before it: its outline and text), ${lightBlue} light blue` };
  await type(`${base}urlbar.html?typed`);
  await sleep(300);
  const left = black();
  results["urlbar.selection-replaced"] = { ok: left - text < (selected - text) / 3, info: `${left} black pixels in the address bar after typing (${selected} while selected)` };
  await key("Enter", "Enter");
  await until("urlbar.typed-replaces");
  await press(bar.x, bar.y, 1, 600);
  await ctrl("KeyA", "a");
  await key("Backspace", "Backspace");
  await type(`${base}urlbar.html?ctrla`);
  await key("Enter", "Enter");
  await until("urlbar.ctrl-a-replaces");
  await press(bar.x, bar.y, 1, 600);
  await ctrl("KeyA", "a");
  await ctrl("KeyC", "c");
  await act("pointer-move", { x: 100, y: 30 + 32 });
  await press(100, 30 + 32, 1, 300);
  await ctrl("KeyV", "v");
}

/** The scoreboard (see sites.txt): each site loaded by WebDog, its window shown at the top and one and two screens
 * down (the wheel, through raw input), with the time to settle (every fetch it began finished), whether it
 * crashed, and its script errors grouped by message; and, with WEBDOG_MISSING=1 in the program, the names a page
 * read and did not find ("missing: window.IntersectionObserver"). The pictures (the window's page area, 944 x 592),
 * the logs and results.json go to .cache/webdog-suite/<--dir, "sites">; sites-report.ts then makes Chromium's
 * pictures of the same pages and index.html (a row a site) and prints the summary. Options: --wait S (the longest
 * wait for a site to settle, 30), --save TAG (a suffix for the files), --dir NAME, --missing (sets WEBDOG_MISSING,
 * which a program with the hook, built from webzdiag, logs by), --trace N (sets WEBDOG_TRACE: webzdiag.c's "trace:"
 * lines), --no-report, --click X,Y or --click video (once the page has settled and its first picture is taken, a
 * click at that point of the page area, or at the middle of the largest video or player's box, which a program
 * traced tells of in "trace: media-box" lines: so needs --trace), --after S (with or without --click: the page is
 * then left S seconds more, 20 with --click alone, and a picture more is taken, <name>-after.png, in place of the
 * scrolled ones: for a page that plays), --origin suite|URL (the site OSSys is served from, for WebDog's player
 * pages: see below), --audio (a sound device that counts: the row then says how many seconds of sound the page's
 * media made, and its peak; and after a click how many different pictures the page area showed, for a video that
 * should move), --steps "wait 5; key k; click 300,340; move 300,300; shot paused" (after the click and --after: what
 * the user does next, in order: seconds to wait, a key by its letter, digit or code (Space, ArrowRight, End), a click
 * or the pointer moved to a point of the page area, a drag from one point to another (drag 60,298,330,298), a picture <name>-<word>.png; each is noted in the log where it
 * was taken, as "step: ..."). A word that begins with / is a page of the suite's. */
async function sites(urls: string[]): Promise<void> {
  // (The window's page area under the toolbar and beside the scroll bar; the wheel notches that scroll about a screen: 100 pixels each, so 600 and 1200 pixels down.)
  const PAGE = { x: 0, y: 30, w: 944, h: 592 }, SCREEN_NOTCHES = 6;
  const dir = new URL(`${opt("--dir") ?? "sites"}/`, keep);
  mkdirSync(dir, { recursive: true });
  const tag = opt("--save") ? `-${opt("--save")}` : "";
  if (urls.length === 0) urls = readFileSync(new URL("sites.txt", import.meta.url), "utf8").split("\n").map((l) => l.replace(/#.*/, "").trim()).filter(Boolean);
  if (argv.includes("--missing")) await s.run("*set WEBDOG_MISSING 1");
  if (opt("--trace")) await s.run(`*set WEBDOG_TRACE ${opt("--trace")}`);
  // (--origin: the Wimp's system.origin, the page OSSys runs in, which a player page names as its framer and without
  // which WebDog makes none. Node has no page: "suite" stands this suite's server in for the site, as it serves the pages.)
  if (opt("--origin")) (globalThis as { location?: { origin: string } }).location = { origin: opt("--origin") === "suite" ? new URL(base).origin : opt("--origin")! };
  const wait = Number(opt("--wait") ?? 30) * 1000;
  const resultsFile = new URL("results.json", dir);
  const results: Record<string, Record<string, unknown>> = existsSync(resultsFile) ? JSON.parse(readFileSync(resultsFile, "utf8")) : {};
  for (const given of urls) {
    // (A path is a page of the suite's.)
    const url = given.startsWith("/") ? `${base}${given.slice(1)}` : given;
    const u = new URL(url);
    const name = (given.startsWith("/") ? given.slice(1) : u.hostname.replace(/^www\./, "") + (u.pathname === "/" ? "" : u.pathname)).replace(/\W+/g, "-").replace(/-$/, "");
    const t0 = performance.now();
    let doneMs = -1, settled = false, crashed = false, begun = 0, ended = 0, pictures = 0, full = "", closedAt = 0, clicked = "";
    // (--audio: the sound played since the last look, counted and let go; the pictures the page area showed after the click.)
    const sound = { seconds: 0, peak: 0 };
    const hear = () => {
      if (!audio) return;
      for (const st of [...audio.streams.values(), ...audio.gone]) {
        for (const v of st.played) if (Math.abs(v) > sound.peak) sound.peak = Math.abs(v);
        sound.seconds += st.played.length / st.ring.channels / st.ring.rate;
        st.played.length = 0;
      }
    };
    hear(); sound.seconds = 0; sound.peak = 0;
    const seen = new Set<number>();
    let looks = 0;
    const marks: [number, string][] = [];
    // (-v: its log, from which the fetches are counted; WEBDOG_ARGS: more of its options. WEBDOG_QUIET=1 leaves the log
    // out, which costs time of its own, for timings: the page is then given the whole of --wait.)
    const r = await webdog(`${process.env.WEBDOG_QUIET ? "" : "-v "}${process.env.WEBDOG_ARGS ?? ""} ${url}`.trim(), async (since, out) => {
      const id = await windowOf(since);
      if (id < 0) return ["no window was opened"];
      const t1 = performance.now();
      let scanned = 0, quiet = performance.now();
      const scan = () => {
        const text = out();
        const fresh = text.slice(scanned);
        scanned = text.length;
        const b = (fresh.match(/fetch_curl_setup/g) ?? []).length, e = (fresh.match(/fetch_curl_stop/g) ?? []).length;
        if (b || e) quiet = performance.now();
        begun += b; ended += e;
        full = text;
        return /Return code \d+/.test(fresh) || /signature mismatch|unreachable/.test(fresh);
      };
      // Settled: it fetched, and everything fetched has finished for 2 s.
      while (performance.now() - t1 < wait) {
        if (scan()) { crashed = true; break; }
        if (begun > 0 && ended >= begun && performance.now() - quiet > 2000) { settled = true; break; }
        await sleep(200);
      }
      doneMs = Math.round(settled ? quiet - t1 : performance.now() - t1);
      const shoot = async (n: number | string) => {
        const sf = surface(id);
        if (!sf) return;
        const px = new Uint8Array(PAGE.w * PAGE.h * 4);
        for (let y = 0; y < PAGE.h; y++) px.set(sf.pixels.subarray(((y + PAGE.y) * sf.width + PAGE.x) * 4, ((y + PAGE.y) * sf.width + PAGE.x + PAGE.w) * 4), y * PAGE.w * 4);
        writeFileSync(new URL(`${name}${tag}-${n}.png`, dir), png({ pixels: px, width: PAGE.w, height: PAGE.h }));
        if (typeof n === "number") pictures = Math.max(pictures, n + 1);
      };
      // (A page that has fetched everything may not have painted yet, and one being built again is blank for a
      // moment: a picture waits until the page area is not all one colour, for so long.)
      const painted = async (ms: number) => {
        for (const until = performance.now() + ms; performance.now() < until; await sleep(250)) {
          const sf = surface(id);
          if (!sf) continue;
          const first = sf.pixels[(PAGE.y * sf.width + PAGE.x) * 4]! << 16 | sf.pixels[(PAGE.y * sf.width + PAGE.x) * 4 + 1]! << 8 | sf.pixels[(PAGE.y * sf.width + PAGE.x) * 4 + 2]!;
          let other = 0;
          for (let y = 3; y < PAGE.h && other < 40; y += 7) for (let x = 3; x < PAGE.w - 24; x += 5) {
            const i = ((y + PAGE.y) * sf.width + PAGE.x + x) * 4;
            if ((sf.pixels[i]! << 16 | sf.pixels[i + 1]! << 8 | sf.pixels[i + 2]!) !== first) other++;
          }
          if (other >= 40) return;
        }
      };
      if (!crashed) {
        await painted(12000);
        await sleep(1000);
        await shoot(0);
        const click = opt("--click");
        const act = async (kind: string, more: Record<string, unknown> = {}, ms = 120) => {
          s.host.user({ type: "input", id, kind, x: 0, y: 0, button: 0, buttons: 0, clicks: 0, code: "", key: "", location: 0, mods: 0, repeat: false, dx: 0, dy: 0, time: 0, text: "", ...more } as never);
          await sleep(ms);
        };
        await act("focus-in");
        if (click || opt("--after")) {
          // (The box the top document last told of, not a frame's, whose places are its own.)
          const boxes = [...out().matchAll(/^trace: media-box (-?\d+) (-?\d+) (\d+) (\d+) (\S+)/gm)].filter((m) => new URL(m[5]!).host === new URL(url).host);
          const box = boxes[boxes.length - 1];
          const at = !click ? null : /^\d+,\d+$/.test(click) ? { x: Number(click.split(",")[0]), y: Number(click.split(",")[1]) } : box ? { x: Number(box[1]) + (Number(box[3]) >> 1), y: Number(box[2]) + (Number(box[4]) >> 1) } : null;
          if (at && at.x >= 0 && at.x < PAGE.w && at.y >= 0 && at.y < PAGE.h) {
            const p = { x: PAGE.x + at.x, y: PAGE.y + at.y };
            clicked = `${at.x},${at.y}`;
            await act("pointer-move", p);
            await act("pointer-down", { ...p, button: 1, buttons: 1, clicks: 1 });
            await act("pointer-up", { ...p, button: 1 });
          } else if (click) clicked = "nowhere";
          const watch = async (seconds: number) => {
            for (const until = performance.now() + seconds * 1000; performance.now() < until && !crashed; await sleep(500)) {
              if (scan()) crashed = true;
              hear();
              // (what the page area shows now, as a number: how many different pictures there were says whether a video's moved)
              const sf = surface(id);
              if (sf) { looks++; seen.add(crc32(sf.pixels.subarray((PAGE.y * sf.width) * 4, ((PAGE.y + PAGE.h) * sf.width) * 4))); }
            }
          };
          await watch(Number(opt("--after") ?? 20));
          // (--steps: what the user does next, in order; each is noted in the log as "step: ...", with the sound so far.)
          for (const step of (opt("--steps") ?? "").split(";").map((t) => t.trim()).filter(Boolean)) {
            if (crashed) break;
            const [what, arg = ""] = step.split(/\s+/);
            s.host.user({ type: "input", id, kind: "focus-in", x: 0, y: 0, button: 0, buttons: 0, clicks: 0, code: "", key: "", location: 0, mods: 0, repeat: false, dx: 0, dy: 0, time: 0, text: "" } as never);
            const xy = () => ({ x: PAGE.x + Number(arg.split(",")[0]), y: PAGE.y + Number(arg.split(",")[1]) });
            hear();
            marks.push([out().length, `step: ${step} (${sound.seconds.toFixed(1)} s of sound so far)`]);
            if (what === "wait") await watch(Number(arg));
            else if (what === "move") await act("pointer-move", xy());
            else if (what === "click") { const p = xy(); await act("pointer-move", p); await act("pointer-down", { ...p, button: 1, buttons: 1, clicks: 1 }); await act("pointer-up", { ...p, button: 1 }); }
            else if (what === "drag") {
              const [x1, y1, x2, y2] = arg.split(",").map(Number) as [number, number, number, number];
              const at = (f: number) => ({ x: PAGE.x + Math.round(x1 + (x2 - x1) * f), y: PAGE.y + Math.round(y1 + (y2 - y1) * f) });
              await act("pointer-move", at(0)); await act("pointer-down", { ...at(0), button: 1, buttons: 1, clicks: 1 });
              for (let i = 1; i <= 8; i++) await act("pointer-move", { ...at(i / 8), buttons: 1 }, 40);
              await act("pointer-up", { ...at(1), button: 1 });
            }
            else if (what === "key") { const k = arg.length === 1 ? { code: /\d/.test(arg) ? `Digit${arg}` : `Key${arg.toUpperCase()}`, key: arg } : { code: arg, key: arg === "Space" ? " " : arg }; await act("key-down", k, 20); await act("key-up", k, 20); }
            else if (what === "shot") await shoot(arg);
          }
          if (!crashed) await shoot("after");
        } else {
        await act("pointer-move", { x: PAGE.w >> 1, y: PAGE.y + (PAGE.h >> 1) });
        for (const n of [1, 2]) {
          for (let i = 0; i < SCREEN_NOTCHES; i++) await act("wheel", { x: PAGE.w >> 1, y: PAGE.y + (PAGE.h >> 1), dy: -1 }, 60);
          await sleep(1200);
          if (scan()) { crashed = true; break; }
          await painted(4000);
          await shoot(n);
        }
        }
      }
      if (!crashed) { s.host.user({ type: "window-close-request", id }); closedAt = performance.now(); }
      return [];
    });
    // (How long it took to quit once its window was asked to close.)
    const quitMs = closedAt ? Math.round(performance.now() - closedAt) : -1;
    const out = full.length > r.output.length ? full : r.output;
    // (Each step's note goes where the log stood when it was taken, at the next line's start.)
    let noted = "", from = 0;
    for (const [at, text] of marks) { const nl = out.indexOf("\n", at), to = nl < 0 ? out.length : nl + 1; noted += `${out.slice(from, to)}${text}\n`; from = to; }
    writeFileSync(new URL(`${name}${tag}.log`, dir), noted + out.slice(from));
    const groups = new Map<string, number>();
    for (const m of out.matchAll(/^console script error error: ([^\r\n]*)/gm)) groups.set(m[1]!.replace(/^Uncaught /, "").slice(0, 200), (groups.get(m[1]!.replace(/^Uncaught /, "").slice(0, 200)) ?? 0) + 1);
    const missing = [...new Set([...out.matchAll(/^missing: ([^\r\n]+)/gm)].map((m) => m[1]!))];
    const exit = /Return code (\d+)/.exec(out)?.[1];
    const status = crashed || (exit && exit !== "0" && r.problems.some((p) => /crash|fail/.test(p))) ? "crash" : doneMs < 0 ? "nowindow" : settled ? "done" : "fetching";
    results[name] = { url, name, status, exit: exit === undefined ? null : Number(exit), doneMs, started: begun, finished: ended, pictures,
      errors: [...groups].map(([message, count]) => ({ message, count })).sort((a, b) => b.count - a.count), missing, ms: Math.round(performance.now() - t0), quitMs, tag, ...(clicked ? { clicked } : {}),
      ...(looks ? { looks, different: seen.size } : {}), ...(audio ? { sound: { seconds: Math.round(sound.seconds * 10) / 10, peak: Math.round(sound.peak * 1000) / 1000 } } : {}) };
    writeFileSync(resultsFile, JSON.stringify(results, null, 1));
    console.log(`${name}: ${status}${status === "crash" ? ` (exit ${exit})` : ""}, settled in ${doneMs} ms (${begun} fetches begun, ${ended} finished); ${[...groups.values()].reduce((a, b) => a + b, 0)} script errors in ${groups.size} kinds; quit ${quitMs} ms after the close${missing.length ? `; ${missing.length} missing names` : ""}${clicked ? `; clicked at ${clicked}` : ""}${looks ? `; ${seen.size} different pictures in ${looks} looks` : ""}${audio ? `; ${sound.seconds.toFixed(1)} s of sound, peak ${sound.peak.toFixed(3)}` : ""}`);
  }
  if (!argv.includes("--no-report")) {
    const { spawnSync } = await import("node:child_process");
    spawnSync(process.execPath, [new URL("sites-report.ts", import.meta.url).pathname, dir.pathname, ...(argv.includes("--no-ref") ? ["--no-ref"] : [])], { stdio: "inherit" });
  }
}
/** What playing a video costs (--media clip...): each clip of .cache/media-bench (a file's name there) played from
 * its start to its end, muted, by a page that shows it in a box of --box WxH (896x504 if not given; "video" for the
 * clip's own size), with WEBDOG_MEDIA_STATS set, so that WebDog says what each stage cost (media.c's stats_say): a
 * row a clip, of its last "media-stats:" line, with the time from the page's script setting the source to `playing`,
 * how long the play took against the clip's length, the window's presents, the processor time the whole system
 * spent, and the most memory its programs had (their own memories: a thread's worker costs the host more). --slow N sets WEBDOG_MEDIA_SLOW (each picture decoded costs N ms more; -N, the same with nothing skipped to keep up). --threads N sets WEBDOG_MEDIA_THREADS (the video decoder's threads; 1 is as it was before they were used).
 * Node has no sound device, so the clock is the wall's. The figures are the machine's at that moment: compare runs
 * taken alternately. */
async function media(clips: string[]): Promise<void> {
  const [bw, bh] = (opt("--box") ?? "896x504").split("x").map(Number) as [number, number];
  await s.run("*set WEBDOG_MEDIA_STATS 2");
  if (opt("--threads")) await s.run(`*set WEBDOG_MEDIA_THREADS ${opt("--threads")}`);
  if (opt("--slow")) await s.run(`*set WEBDOG_MEDIA_SLOW ${opt("--slow")}`);
  const rows: string[][] = [["clip", "drawn", "thr", "decoded", "shown", "dropped", "a second", "late ms", "demux", "decode", "convert", "paint", "pick", "present", "first ms", "start ms", "took s", "presents", "cpu %", "MiB", "skipped", "skip"]];
  for (const clip of clips) {
    const own = opt("--box") === "video";
    let row: string[] = [clip, "no result"];
    // (--mse: the clip, one of fragments, given to the element through a MediaSource; --repeat N, N times over, one after
    // another; --sound FILE, with that file's sound in a second buffer)
    const mse = argv.includes("--mse") ? `&mse=1&repeat=${Number(opt("--repeat") ?? 1)}${opt("--sound") ? `&audio=${opt("--sound")}` : ""}` : "";
    const r = await webdog(`${base}bench-page?clip=${clip}${mse}&w=${own ? 0 : bw}&h=${own ? 0 : bh}`.replace(/&w=0&h=0$/, ""), async (since, out) => {
      const id = await windowOf(since);
      if (id < 0) return ["no window was opened"];
      const a = s.kernel.stats(), t0 = performance.now();
      let seq0 = -1, seq1 = -1, memory = 0n;
      // (The page's part: the stand-in screen takes no frames, and a present waits up to 50 ms for the one before it
      // to be taken, which would hold WebDog to 20 a second. So frames are taken here as a page takes them, about
      // 60 times a second (SEQ to TAKEN, and whoever waits woken); the page's own copy to its canvas is not made.)
      const page = setInterval(() => {
        const h = (surface(id) as { header?: Int32Array } | null)?.header;
        if (!h || Atomics.load(h, 3) === Atomics.load(h, 4)) return;
        if (Atomics.compareExchange(h, 6, 0, 1) === 0) { Atomics.store(h, 7, 0); Atomics.store(h, 8, 0); Atomics.store(h, 6, 0); }
        Atomics.store(h, 4, Atomics.load(h, 3));
        Atomics.add(h, 5, 1);
        Atomics.notify(h, 4);
      }, 16);
      // (to the end of the play, or two minutes)
      while (performance.now() - t0 < 120_000 && !/BENCH ended|Return code \d+/.test(out())) {
        const sf = surface(id) as { header?: Int32Array } | null;
        if (sf?.header) { if (seq0 < 0 && out().includes("BENCH playing")) seq0 = sf.header[3]!; seq1 = sf.header[3]!; }
        // (the most memory all the programs' own memories came to: WebDog's but for a few MiB; its threads share one)
        const m = s.kernel.stats().memory;
        if (m > memory) memory = m;
        await sleep(50);
      }
      await sleep(300);
      clearInterval(page);
      const b = s.kernel.stats(), ms = performance.now() - t0;
      const text = out();
      const line = [...text.matchAll(/^media-stats: (.*)$/gm)].pop()?.[1] ?? "";
      const f = Object.fromEntries(line.split(" ").filter((w) => w.includes("=")).map((w) => w.split("=") as [string, string]));
      const at = (n: string) => Number(new RegExp(`BENCH ${n} (\\d+) ([\\d.]+)`).exec(text)?.[1] ?? NaN);
      const length = Number(/BENCH ended \d+ ([\d.]+)/.exec(text)?.[1] ?? NaN);
      const stage = (v?: string) => v ? v.split("/").slice(1).join("/") : "-";
      // (the presents while it played: the mean of the "present-stats:" lines' means, weighted, and the longest)
      const ps = [...text.matchAll(/^present-stats: presents=(\d+) ms=([\d.]+)\/([\d.]+)/gm)].map((m) => [Number(m[1]), Number(m[2]), Number(m[3])] as [number, number, number]);
      const pn = ps.reduce((x, p) => x + p[0], 0);
      const present = pn ? `${(ps.reduce((x, p) => x + p[0] * p[1], 0) / pn).toFixed(2)}/${Math.max(...ps.map((p) => p[2])).toFixed(1)}` : "-";
      const cpu = 100 * (Number(b.userTime - a.userTime) + Number(b.kernelTime - a.kernelTime)) / 1000 / ms;
      if (line) row = [clip, `${f.video}>${f.as}`, f.threads ?? "", f.decoded ?? "", f.shown ?? "", f.dropped ?? "", f.fps ?? "", f.late ?? "", stage(f.demux), stage(f.decode), stage(f.convert), stage(f.paint), stage(f.pick), present, f.first ?? "",
        String(at("playing")), `${((at("ended") - at("playing")) / 1000).toFixed(2)}/${length.toFixed(2)}`, String(seq1 - seq0), cpu.toFixed(0), (Number(memory) / 1048576).toFixed(0), f.skipped ?? "", f.skip ?? ""];
      mkdirSync(keep, { recursive: true });
      writeFileSync(new URL(`media-${clip.replace(/\W/g, "-")}.log`, keep), text);
      s.host.user({ type: "window-close-request", id });
      return [];
    });
    if (r.problems.length) row.push(r.problems.join("; "));
    rows.push(row);
  }
  console.log("(stages: mean/longest milliseconds each; late: how long after its time a picture was shown, mean/longest)");
  const widths = rows[0]!.map((_, i) => Math.max(...rows.map((r) => (r[i] ?? "").length)));
  for (const r of rows) console.log(r.map((c, i) => c.padEnd(widths[i] ?? 0)).join("  "));
}

/** Idle pages: once a page has settled (5 s), the processor time the system spends and what is sent to
 * the screen over the next 10 s (a page on which nothing moves should cost neither). */
async function idle(urls: string[]): Promise<void> {
  for (const given of urls) {
    const url = given.startsWith("/") ? `${base}${given.slice(1)}` : given;
    await webdog(url, async (since) => {
      const id = await windowOf(since);
      if (id < 0) return ["no window was opened"];
      await sleep(5000);
      const a = s.kernel.stats(), d0 = s.host.displayed.length, t0 = performance.now();
      // (the picture, looked at ten times: how many different ones were seen)
      const pictures = new Set<number>();
      for (let i = 0; i < 10; i++) {
        const sf = surface(id);
        if (sf) { let h = 0; for (let k = 0; k < sf.pixels.length; k += 4) h = (Math.imul(h, 31) + sf.pixels[k]! + (sf.pixels[k + 1]! << 8) + (sf.pixels[k + 2]! << 16)) | 0; pictures.add(h); }
        await sleep(1000);
      }
      const b = s.kernel.stats(), d1 = s.host.displayed.length, ms = performance.now() - t0;
      const user = Number(b.userTime - a.userTime) / 1000, kern = Number(b.kernelTime - a.kernelTime) / 1000;
      console.log(`idle ${given}: ${(100 * (user + kern) / ms).toFixed(2)}% of a processor (user ${user.toFixed(0)} ms, kernel ${kern.toFixed(0)} ms in ${ms.toFixed(0)} ms), ${d1 - d0} display messages, ${pictures.size} different pictures in 10 looks`);
      s.host.user({ type: "window-close-request", id });
      return [];
    });
  }
}

/** Busy pages (tick.html): once the page has settled (5 s), the processor time the system spends over the next
 * 10 s, the presents of WebDog's surface, and, where the page writes "FLAG <a|b> <ms>" as it changes #flag's
 * colour (?mode=flag), the time from each change to the first present that shows it. */
async function busy(urls: string[]): Promise<void> {
  for (const given of urls) {
    const url = given.startsWith("/") ? `${base}${given.slice(1)}` : given;
    await webdog(url, async (since, out) => {
      const id = await windowOf(since);
      if (id < 0) return ["no window was opened"];
      await sleep(Number(opt("--settle") ?? 5) * 1000);
      const sf = surface(id);
      if (!sf) return ["no surface"];
      const px = (i: number) => (sf.pixels[i * 4]! << 16) | (sf.pixels[i * 4 + 1]! << 8) | sf.pixels[i * 4 + 2]!;
      // (the flag: the first pixel of either colour, looked at every 2 ms)
      let flag = -1;
      for (let i = 0; i < sf.width * sf.height && flag < 0; i++) if (px(i) === 0x1060c0 || px(i) === 0xc00000) flag = i + 4 * sf.width + 4;
      const a = s.kernel.stats(), seq0 = sf.header[3]!, t0 = performance.now(), from = out().length;
      const lags: number[] = [];
      let last = flag >= 0 ? px(flag) : 0, lastLine = 0;
      const pending: number[] = [];
      while (performance.now() - t0 < 10_000) {
        if (flag >= 0) {
          const text = out().slice(from);
          const lines = [...text.matchAll(/FLAG ([ab]) (\d+)/g)];
          for (; lastLine < lines.length; lastLine++) pending.push(Number(lines[lastLine]![2]));
          const now = px(flag);
          if (now !== last) { last = now; const at = pending.shift(); if (at !== undefined) lags.push(Date.now() - at); }
          await sleep(2);
        } else await sleep(200);
      }
      const b = s.kernel.stats(), ms = performance.now() - t0, presents = sf.header[3]! - seq0;
      const user = Number(b.userTime - a.userTime) / 1000, kern = Number(b.kernelTime - a.kernelTime) / 1000;
      lags.sort((x, y) => x - y);
      const lag = lags.length ? `; change to paint: ${lags.length} changes, mean ${(lags.reduce((x, y) => x + y, 0) / lags.length).toFixed(1)} ms, median ${lags[lags.length >> 1]} ms, worst ${lags[lags.length - 1]} ms` : "";
      mkdirSync(keep, { recursive: true });
      writeFileSync(new URL(`busy-${given.slice(1).replace(/\W/g, "-")}.log`, keep), out());
      console.log(`busy ${given}: ${(100 * (user + kern) / ms).toFixed(2)}% of a processor (user ${user.toFixed(0)} ms, kernel ${kern.toFixed(0)} ms in ${ms.toFixed(0)} ms), ${presents} presents (${(presents * 1000 / ms).toFixed(1)} a second)${lag}`);
      s.host.user({ type: "window-close-request", id });
      return [];
    });
  }
}

// ---- element state (state.html, --pointer) ----------------------------------------------------------------------

/** state.html: once it is ready, the pointer moved over plain text, into and out of boxes whose :hover, :active and
 * transitions it tests, and buttons pressed and keys typed at its places, as the desktop's raw input gives them. */
async function stateInput(id: number, out: () => string): Promise<void> {
  const t0 = performance.now();
  while (!out().includes("RESULT state.ready") && performance.now() - t0 < 20_000) await sleep(100);
  await sleep(300);
  const act = async (kind: string, more: Record<string, unknown> = {}, wait = 120) => {
    s.host.user({ type: "input", id, kind, x: 0, y: 0, button: 0, buttons: 0, clicks: 0, code: "", key: "", location: 0, mods: 0, repeat: false, dx: 0, dy: 0, time: 0, text: "", ...more } as never);
    await sleep(wait);
  };
  const at = (x: number, y: number) => ({ x, y: y + 30 });
  const away = () => act("pointer-move", at(560, 380), 700);
  const click = async (x: number, y: number, hold = 120, wait = 600) => {
    await act("pointer-move", at(x, y));
    await act("pointer-down", { ...at(x, y), button: 1, buttons: 1, clicks: 1 }, hold);
    await act("pointer-up", { ...at(x, y), button: 1 }, wait);
  };
  const key = async (code: string, k: string, wait = 600) => { await act("key-down", { code, key: k }); await act("key-up", { code, key: k }, wait); };
  await act("focus-in");
  await away();
  for (const y of [265, 285, 305, 325, 345]) await act("pointer-move", at(100, y), 60);
  await away();
  await act("pointer-move", at(60, 30), 600);
  await away();
  await act("pointer-move", at(180, 30), 600);
  await away();
  await click(300, 30, 450, 600);
  await click(60, 90);
  await click(240, 90);
  await act("pointer-move", at(60, 150), 900);
  await away();
  await click(30, 200);
  await click(300, 210);
  await key("Escape", "Escape");
  await click(420, 210);
  await key("Tab", "Tab", 800);
  // (an inline SVG's path recoloured by :hover on the box holding it, then back)
  await act("pointer-move", at(530, 150), 700);
  const hovered = colours(id);
  await away();
  const left = colours(id);
  stateSvg = { hovered: hovered.get(0x20a080) ?? 0, before: hovered.get(0x6040a0) ?? 0, left: left.get(0x6040a0) ?? 0, leftHovered: left.get(0x20a080) ?? 0 };
}

/** (layers) layers.html: a click outside its modal dialog, three Tabs, then the backdrop and the dialog by pixels. */
async function layersInput(id: number, out: () => string): Promise<void> {
  const t0 = performance.now();
  while (!out().includes("RESULT layers.ready") && performance.now() - t0 < 20_000) await sleep(100);
  await sleep(300);
  const act = async (kind: string, more: Record<string, unknown> = {}, wait = 120) => {
    s.host.user({ type: "input", id, kind, x: 0, y: 0, button: 0, buttons: 0, clicks: 0, code: "", key: "", location: 0, mods: 0, repeat: false, dx: 0, dy: 0, time: 0, text: "", ...more } as never);
    await sleep(wait);
  };
  await act("focus-in");
  await act("pointer-move", { x: 430, y: 90 });
  await act("pointer-down", { x: 430, y: 90, button: 1, buttons: 1, clicks: 1 });
  await act("pointer-up", { x: 430, y: 90, button: 1 }, 600);
  for (let i = 0; i < 3; i++) { await act("key-down", { code: "Tab", key: "Tab" }); await act("key-up", { code: "Tab", key: "Tab" }, 400); }
  await act("pointer-move", { x: 900, y: 600 }, 800);
}

/** --pointer /statemove.html[?hover]...: what the pointer moving over a long page costs (it sweeps up and down
 * through its lines for 10 s, once the page has settled): the processor time, the presents, and with ?hover
 * (a :hover rule on each line) how many lines it went into. */
async function pointerCost(urls: string[]): Promise<void> {
  for (const given of urls) {
    const url = given.startsWith("/") ? `${base}${given.slice(1)}` : given;
    await webdog(url, async (since) => {
      const id = await windowOf(since);
      if (id < 0) return ["no window was opened"];
      await sleep(5000);
      const sf = surface(id);
      if (!sf) return ["no surface"];
      const move = (y: number) => s.host.user({ type: "input", id, kind: "pointer-move", x: 200, y: y + 30, button: 0, buttons: 0, clicks: 0, code: "", key: "", location: 0, mods: 0, repeat: false, dx: 0, dy: 0, time: 0, text: "" } as never);
      s.host.user({ type: "input", id, kind: "focus-in", x: 0, y: 0, button: 0, buttons: 0, clicks: 0, code: "", key: "", location: 0, mods: 0, repeat: false, dx: 0, dy: 0, time: 0, text: "" } as never);
      const a = s.kernel.stats(), seq0 = sf.header[3]!, t0 = performance.now();
      let y = 10, dy = 4, moves = 0, lines = 0, line = -1;
      while (performance.now() - t0 < 10_000) {
        move(y); moves++;
        if (Math.floor(y / 20) !== line) { line = Math.floor(y / 20); lines++; }
        y += dy;
        if (y > 400 || y < 10) dy = -dy;
        await sleep(16);
      }
      const b = s.kernel.stats(), ms = performance.now() - t0, presents = sf.header[3]! - seq0;
      const user = Number(b.userTime - a.userTime) / 1000, kern = Number(b.kernelTime - a.kernelTime) / 1000;
      console.log(`pointer ${given}: ${(100 * (user + kern) / ms).toFixed(2)}% of a processor (user ${user.toFixed(0)} ms, kernel ${kern.toFixed(0)} ms in ${ms.toFixed(0)} ms), ${moves} moves, ${lines} lines entered, ${presents} presents`);
      s.host.user({ type: "window-close-request", id });
      return [];
    });
  }
}
// ---- (end of element state) ------------------------------------------------------------------------------------

/** A PNG of a surface (RGBX). */
function png(sf: { pixels: Uint8Array; width: number; height: number }): Buffer {
  const { pixels, width, height } = sf;
  const raw = Buffer.alloc((width * 3 + 1) * height);
  for (let y = 0; y < height; y++) {
    raw[y * (width * 3 + 1)] = 0;
    for (let x = 0; x < width; x++) {
      const i = (y * width + x) * 4, o = y * (width * 3 + 1) + 1 + x * 3;
      raw[o] = pixels[i]!; raw[o + 1] = pixels[i + 1]!; raw[o + 2] = pixels[i + 2]!;
    }
  }
  const chunk = (type: string, data: Buffer) => {
    const len = Buffer.alloc(4); len.writeUInt32BE(data.length);
    const td = Buffer.concat([Buffer.from(type, "latin1"), data]);
    const crc = Buffer.alloc(4); crc.writeUInt32BE(crc32(td) >>> 0);
    return Buffer.concat([len, td, crc]);
  };
  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(width, 0); ihdr.writeUInt32BE(height, 4); ihdr[8] = 8; ihdr[9] = 2;
  return Buffer.concat([Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]), chunk("IHDR", ihdr), chunk("IDAT", deflateSync(raw)), chunk("IEND", Buffer.alloc(0))]);
}
