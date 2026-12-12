// The scoreboard's second half (run.ts --sites runs it; it can be run alone): node sites-report.ts <dir> [--no-ref]
// [--refresh-refs]. For each site in <dir>/results.json it takes Chromium's pictures of the same page (headless, the
// viewport of WebDog's page area, 944 x 592, at the top and 600 and 1200 pixels down, the pictures WebDog took),
// compares them with WebDog's (a rough likeness: both reduced to 59 x 37 in grey, 100 less the mean difference, as a
// percentage; a mostly white page scores high whatever is on it, so read it only as a way to find the worst), and
// writes <dir>/index.html (a row a site: the three pairs, the figures, the errors) and prints a summary: a line a
// site, and the names pages read and did not find (WEBDOG_MISSING), by the number of sites that asked.
import { existsSync, readFileSync, writeFileSync } from "node:fs";
import { chromium } from "@playwright/test";

const dir = process.argv[2]!.replace(/\/?$/, "/");
const noRef = process.argv.includes("--no-ref"), refresh = process.argv.includes("--refresh-refs");
const W = 944, H = 592, STEPS = [0, 600, 1200];
type Site = { url: string; name: string; status: string; exit: number | null; doneMs: number; started: number; finished: number; pictures: number;
  errors: { message: string; count: number }[]; missing: string[]; ms: number; tag: string; likeness?: (number | null)[] };
const results: Record<string, Site> = JSON.parse(readFileSync(`${dir}results.json`, "utf8"));
const sites = Object.values(results);
const exists = (f: string) => existsSync(`${dir}${f}`);

if (!noRef) {
  const browser = await chromium.launch();
  for (const site of sites) {
    if (!site.url.startsWith("http") || site.url.includes("127.0.0.1")) continue;
    if (!refresh && STEPS.every((_, n) => exists(`ref-${site.name}-${n}.png`))) continue;
    const page = await (await browser.newContext({ viewport: { width: W, height: H } })).newPage();
    try {
      await page.goto(site.url, { waitUntil: "load", timeout: 30_000 }).catch(() => {});
      await page.waitForLoadState("networkidle", { timeout: 8_000 }).catch(() => {});
      await page.waitForTimeout(1500);
      for (const [n, y] of STEPS.entries()) {
        await page.evaluate((top) => window.scrollTo(0, top), y).catch(() => {});
        await page.waitForTimeout(700);
        await page.screenshot({ path: `${dir}ref-${site.name}-${n}.png` }).catch(() => {});
      }
    } catch (e) {
      console.log(`reference for ${site.name}: ${(e as Error).message.split("\n")[0]}`);
    }
    await page.context().close();
  }
  // The likeness, by canvas, in a page of the browser's.
  const page = await browser.newPage();
  await page.setContent("<canvas id=c></canvas>");
  for (const site of sites) {
    site.likeness = [];
    for (const n of [0, 1, 2]) {
      const a = `${dir}${site.name}${site.tag}-${n}.png`, b = `${dir}ref-${site.name}-${n}.png`;
      if (!existsSync(a) || !existsSync(b)) { site.likeness.push(null); continue; }
      const grey = (f: string) => `data:image/png;base64,${readFileSync(f).toString("base64")}`;
      site.likeness.push(await page.evaluate(async ([x, y]) => {
        const small = async (src: string) => {
          const img = new Image();
          img.src = src;
          await img.decode();
          const c = document.createElement("canvas");
          c.width = 59; c.height = 37;
          const g = c.getContext("2d")!;
          g.imageSmoothingEnabled = true;
          g.drawImage(img, 0, 0, 59, 37);
          const d = g.getImageData(0, 0, 59, 37).data;
          const out = new Float32Array(59 * 37);
          for (let i = 0; i < out.length; i++) out[i] = 0.3 * d[i * 4]! + 0.59 * d[i * 4 + 1]! + 0.11 * d[i * 4 + 2]!;
          return out;
        };
        const p = await small(x!), q = await small(y!);
        let sum = 0;
        for (let i = 0; i < p.length; i++) sum += Math.abs(p[i]! - q[i]!);
        return Math.round(1000 - (1000 * sum / p.length) / 255) / 10;
      }, [grey(a), grey(b)]).catch(() => null));
    }
    results[site.name] = site;
  }
  await browser.close();
  writeFileSync(`${dir}results.json`, JSON.stringify(results, null, 1));
}

// The names pages read and did not find, by how many sites. (Not the names a page or its libraries made up for
// their own marks on elements and objects: jQuery's and React's, Closure's, a minified class's.)
const own = (m: string) => {
  const [recv, ...rest] = m.split(".prototype.");
  const prop = rest.length ? rest.join(".prototype.") : m.slice(m.indexOf(".") + 1);
  return /^(jQuery|__react|_react|closure_|\$)|\d{6}|^on[a-z]*[A-Z]/.test(prop) || (rest.length > 0 && recv!.length <= 2);
};
const asked = new Map<string, number>();
for (const s of sites) for (const m of s.missing) if (!own(m)) asked.set(m, (asked.get(m) ?? 0) + 1);
const ranked = [...asked].sort((a, b) => b[1] - a[1] || a[0].localeCompare(b[0]));
// (Errors, by how many sites.)
const errorSites = new Map<string, number>();
for (const s of sites) for (const e of s.errors) errorSites.set(e.message, (errorSites.get(e.message) ?? 0) + 1);
const rankedErrors = [...errorSites].sort((a, b) => b[1] - a[1]);

const esc = (t: string) => t.replace(/[&<>"]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" })[c]!);
const pic = (f: string) => exists(f) ? `<a href="${f}"><img src="${f}" loading="lazy"></a>` : `<div class="none">no picture</div>`;
const rows = sites.map((s) => {
  const errs = s.errors.slice(0, 6).map((e) => `<li>${e.count} &times; ${esc(e.message)}</li>`).join("") + (s.errors.length > 6 ? `<li>${s.errors.length - 6} more kinds</li>` : "");
  const pairs = [0, 1, 2].map((n) => `<td><div class="pair"><div>WebDog${s.likeness?.[n] != null ? ` <small>likeness ${s.likeness[n]}</small>` : ""}${pic(`${s.name}${s.tag}-${n}.png`)}</div><div>Chromium${pic(`ref-${s.name}-${n}.png`)}</div></div></td>`).join("");
  return `<tr class="${s.status}"><td class="fig"><a href="${esc(s.url)}">${esc(s.name)}</a><br><b>${s.status}${s.status === "crash" ? ` (exit ${s.exit})` : ""}</b><br>settled ${s.doneMs} ms<br>${s.started} fetches, ${s.finished} finished<br><a href="${s.name}${s.tag}.log">log</a><ul>${errs}</ul>${s.missing.length ? `<small>${s.missing.length} missing names</small>` : ""}</td>${pairs}</tr>`;
}).join("\n");
const summaryRows = (list: [string, number][]) => list.slice(0, 60).map(([n, c]) => `<tr><td>${c}</td><td>${esc(n)}</td></tr>`).join("");
writeFileSync(`${dir}index.html`, `<!DOCTYPE html><html><head><meta charset="utf-8"><title>WebDog scoreboard</title><style>
body { font: 13px sans-serif; margin: 8px; } table { border-collapse: collapse; } td { vertical-align: top; border-top: 1px solid #aaa; padding: 4px; }
td.fig { width: 260px; } img { width: 230px; border: 1px solid #888; display: block; } .pair { display: flex; gap: 4px; } .none { width: 230px; height: 150px; background: #eee; }
tr.crash td.fig { background: #fcc; } tr.fetching td.fig { background: #ffd; } tr.nowindow td.fig { background: #fcc; } ul { padding-left: 14px; margin: 4px 0; } small { color: #555; }
</style></head><body><h1>WebDog scoreboard</h1>
<p>${sites.length} sites; ${sites.filter((s) => s.status === "done").length} settled, ${sites.filter((s) => s.status === "fetching").length} still fetching at the end, ${sites.filter((s) => s.status === "crash").length} crashed.
Each row: the window's page area at the top and 600 and 1200 pixels down, WebDog's beside Chromium's. Likeness is rough (59 x 37 grey, 100 less the mean difference).</p>
<table>${rows}</table>
${ranked.length ? `<h2>Names pages read and did not find, by sites asking</h2><table>${summaryRows(ranked)}</table>` : ""}
<h2>Script errors, by sites having them</h2><table>${summaryRows(rankedErrors)}</table>
</body></html>
`);

console.log("\nsite                          status    settled   errs kinds  likeness(0/600/1200)");
for (const s of sites) {
  console.log(`${s.name.slice(0, 29).padEnd(29)} ${(s.status + (s.status === "crash" ? `/${s.exit}` : "")).padEnd(9)} ${String(s.doneMs).padStart(6)} ms ${String(s.errors.reduce((a, e) => a + e.count, 0)).padStart(5)} ${String(s.errors.length).padStart(4)}  ${(s.likeness ?? []).map((l) => (l == null ? "-" : l)).join(" / ")}`);
}
if (ranked.length) {
  console.log("\nnames read and not found (sites asking; all of them in missing.txt):");
  for (const [n, c] of ranked.slice(0, 40)) console.log(`  ${String(c).padStart(3)}  ${n}`);
  writeFileSync(`${dir}missing.txt`, ranked.map(([n, c]) => `${String(c).padStart(3)}  ${n}`).join("\n") + "\n");
}
console.log(`\nreport: ${dir}index.html`);

