// What playing a video costs in a browser, stage by stage: a measurement, not a test, run only when asked for.
//
//   WEBDOG_MEDIA_BENCH=h264-720.mp4,h264-1080.mp4 pnpm exec playwright test --project=chromium:webdog media-bench
//   (Firefox: OSSYS_FULL=1 and --project=firefox:webdog)
//
// Each clip named (a file of .cache/media-bench, made for the purpose and never kept in the tree: see
// docs/ref/webdog.md) is played from its start to its end, muted, in a box of WEBDOG_MEDIA_BENCH_BOX (896x504), by each
// program of WEBDOG_MEDIA_BENCH_PROGRAMS in turn ("label=path" or "label=image", separated by commas, a label
// optionally followed by ":N" for WEBDOG_MEDIA_THREADS=N; "new=image" if not given), so that two builds are measured
// alternately in one desktop (WEBDOG_MEDIA_BENCH_ENV adds to WebDog's environment, as "WEBDOG_MEDIA_SLOW=60", or "OSSYS_WEBCODECS=0" for WebDog's own decoder: the browser's is used otherwise, and the last column counts its pictures). WebDog runs with WEBDOG_MEDIA_STATS set and its last "media-stats:" line makes the row
// (media.c's stats_say; nsfb-sdl2.c's "present-stats:" the presents). The clips and programs reach the desktop from this
// test, answered at the page's own origin, and are fetched in a Terminal by Python with the browser's own fetch (ossys.net).
import { expect, test } from "@playwright/test";
import { readFileSync } from "node:fs";
import { openTerminal, repo, sh } from "@ossys/test-kit/e2e";

const clips = (process.env.WEBDOG_MEDIA_BENCH ?? "").split(",").filter(Boolean);
const programs = (process.env.WEBDOG_MEDIA_BENCH_PROGRAMS ?? "new=image").split(",").map((p) => {
  const [label, path] = p.split("=") as [string, string];
  return { label, threads: label.split(":")[1], path };
});
// (WEBDOG_MEDIA_BENCH_ENV: more of WebDog's environment, as "WEBDOG_MEDIA_SLOW=60")
const extra = (process.env.WEBDOG_MEDIA_BENCH_ENV ?? "").replace(/[^A-Za-z0-9_=. -]/g, "");
const [bw, bh] = (process.env.WEBDOG_MEDIA_BENCH_BOX ?? "896x504").split("x").map(Number) as [number, number];

test("what playing a video costs in WebDog", async ({ page, browserName }) => {
  test.skip(clips.length === 0, "a measurement: WEBDOG_MEDIA_BENCH names the clips");
  test.setTimeout(clips.length * programs.length * 90_000 + 300_000);
  await page.addInitScript(() => { localStorage.setItem("ossys-options", JSON.stringify([["network.mode", "Browser only"]])); });
  await page.context().route("**/bench-file/**", (route) => {
    const name = decodeURIComponent(new URL(route.request().url()).pathname.split("/bench-file/")[1]!);
    const program = programs.find((p) => p.label === name);
    return route.fulfill({ body: readFileSync(program ? program.path : new URL(`.cache/media-bench/${name.replace(/[^a-z0-9.-]/gi, "")}`, repo)), contentType: "application/octet-stream" });
  });
  await page.goto("/");
  await expect(page.locator("body")).toHaveAttribute("data-view", "desktop", { timeout: 60_000 });
  await page.locator("#iconbar").click({ position: { x: 5, y: 5 } }); // (the user's gesture, for the page's AudioContext)
  const term = await openTerminal(page);
  const origin = new URL(page.url()).origin;
  // (with the browser's own fetch, through the Net module: curl would want the relay)
  const get = (name: string, to: string) => sh(page, term, `python -c "from ossys import net; open('${to}', 'wb').write(net.urlopen('${origin}/bench-file/${name}').read())" && echo ok`, 180_000);
  for (const p of programs) if (p.path !== "image") expect(await get(p.label, `/home/wd-${p.label}`) + await sh(page, term, `chmod +x /home/wd-${p.label}`)).toMatch(/k\n$/);
  const rows: string[][] = [["clip", "program", "drawn", "thr", "decoded", "shown", "dropped", "a second", "late ms", "demux", "decode", "convert", "paint", "present", "first ms", "played s", "skipped", "skip", "gaps", "browser"]];
  for (const clip of clips) {
    expect(await get(clip, "/home/b.mp4")).toMatch(/k\n$/); // (a long line's echo may take the first letter of what follows it)
    await sh(page, term, `printf '%s\\n' '<html><body style="margin:0;background:#fff"><video id=v muted src=b.mp4 width=${bw} height=${bh}></video><script>document.getElementById("v").play();</script></body></html>' > /home/b.html`);
    for (const p of programs) {
      const run = p.path === "image" ? "/apps/Internet/!WebDog/!RunImage" : `/home/wd-${p.label}`;
      await sh(page, term, `WEBDOG_MEDIA_STATS=2 ${extra} ${p.threads ? `WEBDOG_MEDIA_THREADS=${p.threads} ` : ""}'${run}' file:///home/b.html 2> /home/b.log &`);
      const win = page.locator('.window[data-kind="canvas"]').filter({ has: page.locator('.title:text-is("WebDog")') });
      await expect(win).toBeVisible({ timeout: 60_000 });
      // (WebDog has the keyboard, so nothing is asked of the Terminal while it plays: the clips are 5 s long, and one
      // that has not ended in 10 s is told of as it stood, "playing" or "stopped" in place of "ended")
      await page.waitForTimeout(10_000);
      await win.locator(".close").click();
      await expect(win).toHaveCount(0, { timeout: 20_000 });
      await term.click({ position: { x: 80, y: 80 } }); // (the keyboard, back to the Terminal)
      const f = Object.fromEntries((await sh(page, term, "grep 'media-stats: ' /home/b.log | grep -v ' decoded=0 ' | awk '/ ended /{e=$0} {l=$0} END{print e ? e : l}' | tr ' ' '\\n'")).split("\n").filter((w) => w.includes("=")).map((w) => w.trim().split("=") as [string, string]));
      const ps = (await sh(page, term, "grep present-stats /home/b.log | cut -d' ' -f2-3")).split("\n").map((l) => /presents=(\d+) ms=([\d.]+)\/([\d.]+)/.exec(l)).filter(Boolean).map((m) => [Number(m![1]), Number(m![2]), Number(m![3])] as [number, number, number]);
      const pn = ps.reduce((x, q) => x + q[0], 0);
      const stage = (v?: string) => v ? v.split("/").slice(1).join("/") : "-";
      rows.push([clip, p.label + (f.video ? "" : " (no line)"), `${f.video}>${f.as}`, f.threads ?? "", f.decoded ?? "", f.shown ?? "", f.dropped ?? "", f.fps ?? "", f.late ?? "", stage(f.demux), stage(f.decode), stage(f.convert), stage(f.paint),
        pn ? `${(ps.reduce((x, q) => x + q[0] * q[1], 0) / pn).toFixed(2)}/${Math.max(...ps.map((q) => q[2])).toFixed(1)}` : "-", f.first ?? "", f.played ?? "", f.skipped ?? "", f.skip ?? "", f.gaps ?? "", f.browser ?? ""]);
    }
  }
  const widths = rows[0]!.map((_, i) => Math.max(...rows.map((r) => (r[i] ?? "").length)));
  console.log(`\n${browserName} (stages: mean/longest milliseconds each; late: how long after its time a picture was shown)\n${rows.map((r) => r.map((c, i) => c.padEnd(widths[i] ?? 0)).join("  ")).join("\n")}`);
});
