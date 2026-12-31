// WebDog on the desktop. Moved from the base's tests/e2e/sdl.spec.ts with the split.
import { expect, test } from "@playwright/test";
import { readFileSync } from "node:fs";
import { boot, copyOutside, openTerminal, sh } from "@ossys/test-kit/e2e";

// WebDog, our browser based on NetSurf (components/webdog/ports/webdog), /apps/Internet/!WebDog: NetSurf's framebuffer
// front end on SDL's surface. A page written in a Terminal, given to !Run, opens a window titled WebDog that shows
// the page's blue box and the red one its script wrote (QuickJS-ng: the script's let and arrow function are
// ES2015, which Duktape did not run), under the browser's own toolbar. (In Chromium only: the port is tested in
// Node, components/webdog/ports/webdog/test/run.ts, with JavaScript on and off.)
test("WebDog shows a local page, with what its script wrote", async ({ page, browserName }) => {
  test.skip(browserName !== "chromium", "Chromium only");
  test.setTimeout(180_000);
  await boot(page);
  const term = await openTerminal(page);
  await sh(page, term, `printf '%s\\n' '<html><body style="margin:0;background:#fff"><div style="background:#1060c0;width:300px;height:120px">HTML</div>' '<script>let w = (s) => document.write(s); w("<div style=background:#c00000;width:300px;height:120px>script</div>")</script></body></html>' > /home/t.html`);
  await sh(page, term, "'/apps/Internet/!WebDog/!Run' file:///home/t.html &");
  const win = page.locator('.window[data-kind="canvas"]').filter({ has: page.locator('.title:text-is("WebDog")') });
  await expect(win).toBeVisible({ timeout: 60_000 });
  const canvas = win.locator("canvas");
  const count = (rgb: string) => canvas.evaluate((c, want) => {
    const cv = c as HTMLCanvasElement;
    const d = cv.getContext("2d")!.getImageData(0, 0, cv.width, cv.height).data;
    let n = 0;
    for (let i = 0; i < d.length; i += 4) if (`${d[i]},${d[i + 1]},${d[i + 2]}` === want) n++;
    return n;
  }, rgb);
  await expect.poll(() => count("16,96,192"), { timeout: 60_000 }).toBeGreaterThan(20_000);
  await expect.poll(() => count("192,0,0"), { timeout: 20_000 }).toBeGreaterThan(20_000);
  await win.locator(".close").click();
  await expect(win).toHaveCount(0, { timeout: 20_000 });
});

// A page's web font is kept in a file while the page is open: in a directory of WebDog's own in /tmp/.ossys, which confined
// programs do not have (OSSys's ADR 0178), or in /tmp if that cannot be made; the directory goes when WebDog ends.
test("WebDog shows a page in its web font, kept out of confined programs' reach, and leaves nothing behind", async ({ page, browserName }) => {
  test.skip(browserName !== "chromium", "Chromium only");
  test.setTimeout(180_000);
  await boot(page);
  const term = await openTerminal(page);
  // (The page logs it when its text has the web font's widths: DejaVu Sans Mono's, twice the fallback's for this text.)
  await sh(page, term, `cp /usr/share/fonts/dejavu/DejaVuSansMono.ttf /home/f.ttf; printf '%s\\n' '<html><head><style>@font-face { font-family: F; src: url(f.ttf) } span { display: inline-block }</style></head><body><span id=a style="font-family: F, sans-serif">iiiiiiiiiiiiiiii</span><br><span id=b style="font-family: sans-serif">iiiiiiiiiiiiiiii</span><script>setInterval(() => { const w = (i) => document.getElementById(i).getBoundingClientRect().width; if (w("a") > 1.5 * w("b") && !window.said) { window.said = 1; console.log("in the" + " web font"); } }, 200)</script></body></html>' > /home/f.html`);
  const win = page.locator('.window[data-kind="canvas"]').filter({ has: page.locator('.title:text-matches("WebDog")') });
  for (const [before, where] of [["true", "/tmp/.ossys"], ["mv /tmp/.ossys /tmp/was; touch /tmp/.ossys", "/tmp"]] as const) {
    await sh(page, term, `${before}; (WEBDOG_LOG=/tmp/font.log '/apps/Internet/!WebDog/!RunImage' -v file:///home/f.html 2>/dev/null &)`);
    await expect(win).toBeVisible({ timeout: 60_000 });
    await win.locator(".back").click(); // (It covers the Terminal.)
    await term.locator(".title").click();
    await expect.poll(() => sh(page, term, "grep -c 'in the web font' /tmp/font.log"), { timeout: 60_000 }).toMatch(/^[1-9]\n$/);
    expect((await sh(page, term, `cmp ${where}/webdog-fonts-*/1 /home/f.ttf && ls -d /tmp/webdog-fonts-* /tmp/.ossys/webdog-fonts-* 2>/dev/null`)).trim()).toMatch(new RegExp(`^${where.replace(".", "\\.")}/webdog-fonts-\\w{6}$`));
    await term.locator(".back").click();
    await win.locator(".close").click();
    await expect(win).toHaveCount(0, { timeout: 20_000 });
    await term.locator(".title").click();
    await expect.poll(() => sh(page, term, `ls -A ${where} | grep -c webdog-fonts`), { timeout: 20_000 }).toBe("0\n");
  }
});

// Text copied outside OSSys (in another tab of the browser), pasted into the address bar with each key that pastes, and
// the keys after it: Return is not taken before the text has come.
test("WebDog's address bar takes text copied outside OSSys", async ({ page }) => {
  test.setTimeout(120_000);
  await boot(page);
  const term = await openTerminal(page);
  await sh(page, term, "echo one > /home/one.html; echo two > /home/two.html; echo three > /home/three.html");
  await sh(page, term, "WEBDOG_LOG=/tmp/paste.log '/apps/Internet/!WebDog/!RunImage' -v about:blank 2>/dev/null &");
  const win = page.locator('.window[data-kind="canvas"]').filter({ has: page.locator('.title:text-is("WebDog")') });
  await expect(win).toBeVisible({ timeout: 60_000 });
  const canvas = win.locator("canvas");
  for (const [name, key] of [["one", "Control+v"], ["two", "Shift+Insert"], ["three", "Control+Shift+V"]] as const) {
    await copyOutside(page, `file:///home/${name}.html`);
    await canvas.click({ position: { x: 500, y: 13 } });
    await page.keyboard.press("Control+a");
    await page.keyboard.press(key);
    await page.keyboard.press("Enter");
    await page.waitForTimeout(1000);
  }
  await win.locator(".close").click();
  await term.locator(".title").click();
  for (const name of ["one", "two", "three"]) expect(await sh(page, term, `grep -c "Loading 'file:///home/${name}.html" /tmp/paste.log`), name).not.toBe("0\n");
});

// The addresses visited: a page shown is kept in ~/.webdog (for the user alone to read) and found again by its title in
// the next WebDog; a file that is not there is not kept; Shift-Delete takes one out; and "Clear history..." in the bar's menu, all.
test("WebDog keeps the addresses visited and sites' cookies, completes from the addresses, and deletes either when asked", async ({ page }) => {
  test.setTimeout(300_000);
  await boot(page);
  const term = await openTerminal(page);
  await sh(page, term, `echo '<title>Of otters</title>a' > /home/alpha.html; echo '<title>Of beavers</title>b' > /home/beta.html`);
  const win = page.locator('.window[data-kind="canvas"]').filter({ has: page.locator('.title:text-is("WebDog")') });
  const canvas = win.locator("canvas");
  const start = async (address: string) => {
    await term.locator(".title").click();
    await sh(page, term, `(WEBDOG_LOG=/tmp/kept.log '/apps/Internet/!WebDog/!RunImage' -v ${address} 2>/dev/null &)`);
    await expect(win).toBeVisible({ timeout: 60_000 });
    await page.waitForTimeout(1500);
  };
  const close = async () => {
    await win.locator(".close").click();
    await expect(win).toHaveCount(0, { timeout: 20_000 });
    await term.locator(".title").click();
  };
  const kept = () => sh(page, term, "cut -f 2- ~/.webdog/Addresses | tr '\\t' '|'");
  const type = async (text: string) => {
    await canvas.click({ position: { x: 500, y: 13 } });
    await page.keyboard.press("Control+a");
    await page.keyboard.type(text);
  };
  for (const name of ["alpha", "beta", "gone"]) { await start(`file:///home/${name}.html`); await close(); }
  expect(await kept()).toBe("WebDog addresses 1\n1|file:///home/beta.html|Of beavers\n1|file:///home/alpha.html|Of otters\n");
  expect(await sh(page, term, "stat -c %a ~/.webdog/Addresses")).toBe("600\n");
  await start("about:blank");
  await type("otters");
  await page.keyboard.press("ArrowDown");
  await page.keyboard.press("Enter");
  await page.waitForTimeout(1500);
  await type("beavers");
  await page.keyboard.press("ArrowDown");
  await page.keyboard.press("Shift+Delete");
  await close();
  expect(await sh(page, term, "grep -c \"Loading 'file:///home/alpha.html\" /tmp/kept.log")).not.toBe("0\n");
  expect(await kept()).toBe("WebDog addresses 1\n2|file:///home/alpha.html|Of otters\n");
  await start("about:blank");
  await canvas.click({ position: { x: 500, y: 13 }, button: "right" });
  await page.keyboard.press("ArrowDown");
  await page.keyboard.press("Enter");
  // (Asked, in the menu's place: the first is to delete them, the second to leave them.)
  await page.keyboard.press("ArrowDown");
  await page.keyboard.press("Enter");
  await close();
  expect(await kept()).toBe("WebDog addresses 1\n");

  // Cookies, of a site served inside OSSys: /s-a/d-b sets a and deletes b, and every page sets one for the session.
  const server = [
    "import http.server, re",
    "class H(http.server.BaseHTTPRequestHandler):",
    "    def do_GET(self):",
    "        if \"favicon\" in self.path: return self.send_error(404)",
    "        open(\"/tmp/asked\", \"a\").write(\"%s %s\\n\" % (self.path, self.headers.get(\"Cookie\", \"none\")))",
    "        self.send_response(200)",
    "        for how, name in re.findall(\"([sd])-([a-z]+)\", self.path): self.send_header(\"Set-Cookie\", name + (\"=1; Path=/; Max-Age=86400\" if how == \"s\" else \"=1; Path=/; Max-Age=0\"))",
    "        self.send_header(\"Set-Cookie\", \"visit=1; Path=/\")",
    "        self.send_header(\"Content-Type\", \"text/html\")",
    "        self.end_headers()",
    "        self.wfile.write(b\"<p>page\")",
    "http.server.HTTPServer((\"127.0.0.1\", 8123), H).serve_forever()",
  ].join("\n");
  await sh(page, term, `echo ${Buffer.from(server).toString("base64")} | base64 -d > /tmp/site.py; (python3 /tmp/site.py 2>/dev/null &) ; sleep 2`);
  const site = "http://127.0.0.1:8123";
  const cookies = () => sh(page, term, "grep '^[0-9]' ~/.webdog/Cookies | cut -f 11,12 | tr '\\t' '=' | sort");
  const both = async (one: string, other: string) => {
    await sh(page, term, `for p in ${one} ${other}; do (WEBDOG_LOG=/tmp/both.log '/apps/Internet/!WebDog/!RunImage' ${site}/$p 2>/dev/null &); done`);
    await expect(win).toHaveCount(2, { timeout: 60_000 });
    await page.waitForTimeout(3000);
  };
  // (The one in front, which may cover the other's title.)
  const front = page.locator('.window.focused[data-kind="canvas"]');
  const closeFront = async (left: number) => {
    await front.locator(".close").click();
    await expect(win).toHaveCount(left, { timeout: 20_000 });
    if (left > 0) await win.locator(".title").click();
    else await term.locator(".title").click();
  };
  await start(`${site}/s-old/s-gone`);
  await close();
  expect(await cookies(), "none of the session's").toBe("gone=1\nold=1\n");
  // Two at once: what each set is kept, and what one was told to delete is not brought back by the other.
  await both("s-one/d-gone", "s-two");
  await closeFront(1);
  await closeFront(0);
  expect(await cookies()).toBe("gone=-\nold=1\none=1\ntwo=1\n");
  // Cleared in one: the other sends none from then on, and writes none back.
  await both("s-three", "s-four");
  await front.locator("canvas").click({ position: { x: 500, y: 13 }, button: "right" });
  for (const key of ["ArrowDown", "ArrowDown", "ArrowDown", "Enter"]) await page.keyboard.press(key);
  await page.keyboard.press("ArrowDown");
  await page.keyboard.press("Enter");
  await page.waitForTimeout(1500);
  await closeFront(1);
  // (A colon with its Shift, as a real keyboard has it.)
  for (const [n, part] of `${site}/after`.split(":").entries()) {
    if (n === 0) await type(part);
    else { await page.keyboard.press("Shift+Semicolon"); await page.keyboard.type(part); }
  }
  await page.keyboard.press("Delete");
  await page.keyboard.press("Enter");
  await page.waitForTimeout(2000);
  await closeFront(0);
  expect(await sh(page, term, "grep -c 'old=1' /tmp/asked; grep after /tmp/asked")).toBe("4\n/after none\n");
  expect(await cookies()).toBe("");
});

// A YouTube video's address, in each of its forms, opens the site's own watch page (which the player is put in once it has
// come: not tried here, it needs the internet), or, for an embed address and with the option video_player_page (as shipped), WebDog's
// own player page, about:youtube/<id>, which frames the site's embedded player for that video (and tells it that this site
// frames it: the page's origin, the Wimp's system.origin, without which WebDog makes no player page). Judged by WebDog's
// log: the page it loaded in place of the address, and the frame that page asked for. Nothing of YouTube's is needed: a
// fetch fails where there is no network, after the line that says what was asked for.
test("WebDog shows a YouTube video's address as the watch page, or as its player page, which frames the embedded player", async ({ page, browserName }) => {
  test.skip(browserName !== "chromium", "Chromium only");
  test.setTimeout(360_000);
  await boot(page);
  const term = await openTerminal(page);
  const id = "aqz-KE-bpKQ";
  const watch = "https://www.youtube.com/watch?v=", embed = "https://www.youtube.com/embed/";
  const cases: [option: string, address: string, page: string, frame: string][] = [
    ["0", `https://m.youtube.com/watch?feature=share&v=${id}&t=1m30s`, `${watch}${id}&t=90s`, ""],
    ["0", `https://youtu.be/${id}`, `${watch}${id}`, ""],
    ["0", `https://www.youtube.com/shorts/${id}`, `${watch}${id}`, ""],
    ["0", `https://www.youtube.com/embed/${id}`, `about:youtube/${id}`, `${embed}${id}`],
    ["", `https://www.youtube.com/watch?v=${id}`, `about:youtube/${id}`, `${embed}${id}`],
    ["1", `https://www.youtube.com/live/${id}?t=15`, `about:youtube/${id}?start=15`, `${embed}${id}?start=15`],
  ];
  // (A script's work for each: WebDog's window takes the keyboard, so the wait for its log's lines, the page and the
  // embedded player it frames, is the shell's, which then ends it. $1 the option, $2 the address, $3 and $4 what is wanted.)
  const script = [
    "exec 2>/dev/null",
    "WEBDOG_LOG=/tmp/yt.log '/apps/Internet/!WebDog/!RunImage' -v ${1:+--video_player_page=$1} \"$2\" &",
    "a=$3; b=${4:-$3}; seen() { grep -q -F \"oading '$a'\" /tmp/yt.log && grep -q -F \"oading '$b'\" /tmp/yt.log; }",
    "for i in $(seq 60); do seen 2>/dev/null && break; sleep 1; done",
    "seen && echo both: shown; kill $!; wait; rm -f /tmp/yt.log",
  ].join("\n");
  await sh(page, term, `echo ${Buffer.from(script).toString("base64")} | base64 -d > /tmp/y.sh`);
  for (const [option, address, shown, frame] of cases) {
    await term.locator(".title").click(); // (the keyboard, which the last one's window had)
    expect(await sh(page, term, `sh /tmp/y.sh '${option}' '${address}' '${shown}' '${frame}'`, 90_000), address).toContain("both: shown");
  }
});

// On a screen with two pixels to each of the desktop's, WebDog's window is as big on the desktop and holds twice the pixels
// each way; the page is laid out as before and drawn twice as large in them (a 300 by 120 box is 600 by 240), and a click
// lands where it is on the desktop.
test.describe("on a dense screen", () => {
  test.use({ deviceScaleFactor: 2 });
  test("WebDog draws pages at the screen's density, the same size on the desktop, and a click lands on the box", async ({ page, browserName }) => {
    test.skip(browserName !== "chromium", "Chromium only");
    test.setTimeout(180_000);
    await boot(page);
    const term = await openTerminal(page);
    await sh(page, term, `printf '%s\\n' '<html><body style="margin:0;background:#fff"><div id=b style="background:#1060c0;width:300px;height:120px" title="#c00000" onclick="this.style.background=this.title">box</div></body></html>' > /home/d.html`);
    await sh(page, term, "'/apps/Internet/!WebDog/!Run' file:///home/d.html &");
    const win = page.locator('.window[data-kind="canvas"]').filter({ has: page.locator('.title:text-is("WebDog")') });
    await expect(win).toBeVisible({ timeout: 60_000 });
    const canvas = win.locator("canvas");
    const count = (rgb: string) => canvas.evaluate((c, want) => {
      const cv = c as HTMLCanvasElement;
      const d = cv.getContext("2d")!.getImageData(0, 0, cv.width, cv.height).data;
      let n = 0;
      for (let i = 0; i < d.length; i += 4) if (`${d[i]},${d[i + 1]},${d[i + 2]}` === want) n++;
      return n;
    }, rgb);
    await expect.poll(() => count("16,96,192"), { timeout: 60_000 }).toBeGreaterThan(120_000);
    expect(await canvas.evaluate((c) => [(c as HTMLCanvasElement).width, c.clientWidth])).toEqual([1920, 960]);
    const top = await canvas.evaluate((c) => {
      const cv = c as HTMLCanvasElement;
      const d = cv.getContext("2d")!.getImageData(20, 0, 1, cv.height).data;
      for (let y = 0; y < cv.height; y++) if (d[y * 4] === 16 && d[y * 4 + 1] === 96 && d[y * 4 + 2] === 192) return y;
      return -1;
    });
    expect(top).toBeGreaterThan(0);
    await canvas.click({ position: { x: 150, y: top / 2 + 60 } });
    await expect.poll(() => count("192,0,0"), { timeout: 20_000 }).toBeGreaterThan(120_000);
    await win.locator(".close").click();
    await expect(win).toHaveCount(0, { timeout: 20_000 });
  });
});

// Video and audio (media/media.c, ADR 0120): the clips of tests/media (README.md there) written through a Terminal, and a page
// that plays them when it is clicked (they are not muted: WebDog's autoplay choice lets them play with sound only once the
// user has acted on the page; before the click play() is refused, and the strip says so if it was not). The video's hue turns as it plays, so its picture is seen red, then green, then blue; its time moves and
// it ends (the page's script turns its strip green then, red on an error). The audio's sound reaches the Audio module: one of
// its streams took frames, and they were not silence. (Headless Firefox runs no AudioContext here, as the base's audio spec
// says: the sound is not measured there.)
test("WebDog plays a video, and an audio file whose sound reaches the sound device", async ({ page, browserName }) => {
  test.setTimeout(240_000);
  await boot(page);
  await page.locator("#iconbar").click({ position: { x: 5, y: 5 } }); // (the user's gesture, for the page's AudioContext)
  const term = await openTerminal(page);
  const put = async (path: string, file: string) => {
    const b64 = readFileSync(new URL(`media/${file}`, import.meta.url)).toString("base64");
    await sh(page, term, `: > ${path}.b64`);
    for (let i = 0; i < b64.length; i += 2000) await sh(page, term, `printf %s '${b64.slice(i, i + 2000)}' >> ${path}.b64`);
    expect(await sh(page, term, `base64 -d ${path}.b64 > ${path} && rm ${path}.b64 && echo ok`)).toBe("ok\n");
  };
  await put("/home/v.mp4", "late.mp4");
  await put("/home/a.ogg", "tone.ogg");
  await sh(page, term, `printf '%s\\n' '<html><body style="margin:0;background:#fff"><video id=v src=v.mp4 width=48 height=36></video><div id=s style="width:200px;height:40px;background:#888"></div>' '<script>var v = document.getElementById("v"), s = document.getElementById("s"); var a = new Audio("a.ogg"), early = 0; a.loop = true; v.play().then(function () { early++; }, function () { }); v.addEventListener("ended", function () { s.style.background = v.currentTime > 1.5 && !early ? "#00a000" : "#a000a0"; }); v.addEventListener("error", function () { s.style.background = "#c00000"; }); document.addEventListener("click", function () { v.play(); a.play(); }, { once: true });</script></body></html>' > /home/m.html`);
  // (WEBDOG_MEDIA_STATS: what playing cost is said in its log, /tmp/.ossys/WebDog.log. By WebDog's own decoder, whatever the browser takes.)
  await sh(page, term, "OSSYS_WEBCODECS=0 WEBDOG_MEDIA_STATS=1 '/apps/Internet/!WebDog/!Run' file:///home/m.html &");
  const win = page.locator('.window[data-kind="canvas"]').filter({ has: page.locator('.title:text-is("WebDog")') });
  await expect(win).toBeVisible({ timeout: 60_000 });
  const canvas = win.locator("canvas");
  // (the user's click in the page, once it has had time to load: what lets its media play with sound)
  await page.waitForTimeout(3000);
  await canvas.click({ position: { x: 400, y: 300 } });
  // (how many of the canvas's pixels are strongly red, green and blue, and how many are the strip's colour)
  const census = () => canvas.evaluate((c) => {
    const cv = c as HTMLCanvasElement;
    const d = cv.getContext("2d")!.getImageData(0, 0, cv.width, cv.height).data;
    const n = { r: 0, g: 0, b: 0, done: 0, wrong: 0 };
    for (let i = 0; i < d.length; i += 4) {
      const [r, g, b] = [d[i]!, d[i + 1]!, d[i + 2]!];
      if (r === 0 && g === 160 && b === 0) n.done++;
      else if ((r === 160 && g === 0 && b === 160) || (r === 192 && g === 0 && b === 0)) n.wrong++;
      else if (r > 170 && g < 90 && b < 90) n.r++;
      else if (g > 170 && r < 90 && b < 90) n.g++;
      else if (b > 170 && r < 90 && g < 90) n.b++;
    }
    return n;
  });
  const seen = new Set<string>();
  let last = { r: 0, g: 0, b: 0, done: 0, wrong: 0 };
  await expect.poll(async () => {
    last = await census();
    for (const k of ["r", "g", "b"] as const) if (last[k] > 48 * 36 * 0.5) seen.add(k);
    return last.done > 0 || last.wrong > 0;
  }, { timeout: 60_000, intervals: [100] }).toBe(true);
  expect(last.wrong).toBe(0);
  expect(last.done).toBeGreaterThan(200 * 40 * 0.8);
  // (the strip turns green only if the video ended past 1.5 s; on the way its picture was at least two of the three colours)
  expect(seen.size, [...seen].join()).toBeGreaterThanOrEqual(2);
  if (browserName !== "firefox") {
    type Probe = { state(): string; streams(): { framesTaken: number; peak: number }[]; finished(): { framesTaken: number; peak: number }[] };
    const state = await page.evaluate(() => (window as unknown as { __ossysAudio: Probe }).__ossysAudio.state());
    test.skip(state !== "running", `no AudioContext here (state "${state}")`);
    await expect.poll(() => page.evaluate(() => {
      const a = (window as unknown as { __ossysAudio: Probe }).__ossysAudio;
      return [...a.streams(), ...a.finished()].some((s) => s.framesTaken > 20_000 && s.peak > 0.05);
    }), { timeout: 30_000 }).toBe(true);
  }
  await win.locator(".close").click();
  await expect(win).toHaveCount(0, { timeout: 20_000 });
  // (the picture, 64 by 48, was drawn in a box of 48 by 36: it was converted at that size, and the summary asked for says so)
  await term.click({ position: { x: 80, y: 80 } }); // (the keyboard, back to the Terminal)
  expect(await sh(page, term, "grep -c 'media-stats: ended video=64x48 as=48x36 ' /tmp/.ossys/WebDog.log")).toMatch(/^1\n/);
  // (A decoder too slow for the clip, WEBDOG_MEDIA_SLOW=400: each picture costs 400 ms more, so its 20 would take 8 s and
  // the last be shown nearly 6 s after its time. Pictures are left out instead: the summary counts them, and the latest
  // picture shown was far less late than that.)
  await sh(page, term, "printf '%s\\n' '<video muted autoplay src=v.mp4></video>' > /home/k.html; OSSYS_WEBCODECS=0 WEBDOG_MEDIA_STATS=1 WEBDOG_MEDIA_SLOW=400 '/apps/Internet/!WebDog/!Run' file:///home/k.html &");
  await expect(win).toBeVisible({ timeout: 60_000 });
  await page.waitForTimeout(8000);
  await win.locator(".close").click();
  await expect(win).toHaveCount(0, { timeout: 20_000 });
  await term.click({ position: { x: 80, y: 80 } });
  const slow = /dropped=(\d+) .* late=[\d.]+\/([\d.]+) .* skipped=(\d+) /.exec(await sh(page, term, "grep 'media-stats: ended' /tmp/.ossys/WebDog.log | tail -1")) ?? [];
  expect([Number(slow[1]) + Number(slow[3]) > 0, Number(slow[2]) < 4000], slow[0]).toEqual([true, true]);
});

// Media Source Extensions (ADR 0149): a page's script gives a video element a MediaSource and appends a clip to it piece
// by piece (media/mse-v.mp4: H.264 in four fragments of a second, 64 by 48, its hue turning 90 degrees a second, carried in
// the page itself), then says it has ended. The picture must change as it plays (at least two of red, green and blue seen),
// the page's strip turn green when it ends past 3.5 s, and the summary in the log say pictures were shown. Then the same
// by each setting of whose decoder it is (ADR 0158, 0159; `browser=` in the summary counts the browser's pictures): the
// browser's as shipped, with nothing set; WebDog's with Configure's tick off (`video.browser-decoder`); and WebDog's own choice,
// experimental_browser_video_decoder in ~/.webdog/Choices, before the tick either way (at 1 with the tick off, WebDog
// starts itself again with OSSYS_WEBCODECS=1 in its environment).
for (const [tick, choice, browsers] of [["on", "", true], ["off", "", false], ["off", "1", true], ["on", "0", false]] as const) test(`WebDog plays a clip that a page streams through a MediaSource, the browser's own decoder's tick ${tick}${choice ? ` and WebDog's choice ${choice}` : ""}`, async ({ page }) => {
  test.setTimeout(240_000);
  if (tick === "off") await page.addInitScript(() => { localStorage.setItem("ossys-options", JSON.stringify([["video.browser-decoder", "off"]])); });
  await boot(page);
  const term = await openTerminal(page);
  const clip = readFileSync(new URL("media/mse-v.mp4", import.meta.url)).toString("base64");
  const html = `<html><body style="margin:0;background:#fff"><video id=v muted width=64 height=48></video><div id=s style="width:200px;height:40px;background:#888"></div><script>
var v = document.getElementById("v"), s = document.getElementById("s"), u = Uint8Array.from(atob("${clip}"), function (c) { return c.charCodeAt(0); }), parts = [], start = 0;
for (var o = 0; o + 8 <= u.length; o += ((u[o] << 24) | (u[o + 1] << 16) | (u[o + 2] << 8) | u[o + 3]) >>> 0) {
  var t = String.fromCharCode(u[o + 4], u[o + 5], u[o + 6], u[o + 7]);
  if (t === "moof" || t === "mfra") { parts.push(u.slice(start, o)); start = o; }
  if (t === "mfra") break;
}
var ms = new MediaSource(), bad = function () { s.style.background = "#a000a0"; };
ms.addEventListener("sourceopen", function () {
  var sb = ms.addSourceBuffer('video/mp4; codecs="avc1.64000a"'), i = 0;
  sb.addEventListener("error", bad);
  sb.addEventListener("updateend", function () { if (i < parts.length) sb.appendBuffer(parts[i++]); else if (ms.readyState === "open") ms.endOfStream(); });
  sb.appendBuffer(parts[i++]);
});
v.addEventListener("error", bad);
v.addEventListener("ended", function () { s.style.background = v.currentTime > 3.5 && v.buffered.length === 1 ? "#00a000" : "#c00000"; });
v.src = URL.createObjectURL(ms);
v.play();
</script>`;
  const b64 = Buffer.from(html).toString("base64");
  await sh(page, term, ": > /home/s.b64");
  for (let i = 0; i < b64.length; i += 2000) await sh(page, term, `printf %s '${b64.slice(i, i + 2000)}' >> /home/s.b64`);
  expect(await sh(page, term, "base64 -d /home/s.b64 > /home/s.html && echo ok")).toBe("ok\n");
  // (The user's Choices are read in place of the shipped ones: those, with the choice added.)
  if (choice) expect(await sh(page, term, `mkdir -p ~/.webdog && (cat '/apps/Internet/!WebDog/Resources/Choices'; echo experimental_browser_video_decoder:${choice}) > ~/.webdog/Choices && grep -c '^experimental_browser_video_decoder:${choice}$' ~/.webdog/Choices`)).toBe("1\n");
  await sh(page, term, "WEBDOG_MEDIA_STATS=1 '/apps/Internet/!WebDog/!Run' file:///home/s.html &");
  const win = page.locator('.window[data-kind="canvas"]').filter({ has: page.locator('.title:text-is("WebDog")') });
  await expect(win).toBeVisible({ timeout: 60_000 });
  const census = () => win.locator("canvas").evaluate((c) => {
    const cv = c as HTMLCanvasElement;
    const d = cv.getContext("2d")!.getImageData(0, 0, cv.width, cv.height).data;
    const n = { r: 0, g: 0, b: 0, done: 0, wrong: 0 };
    for (let i = 0; i < d.length; i += 4) {
      const [r, g, b] = [d[i]!, d[i + 1]!, d[i + 2]!];
      if (r === 0 && g === 160 && b === 0) n.done++;
      else if ((r === 160 && g === 0 && b === 160) || (r === 192 && g === 0 && b === 0)) n.wrong++;
      else if (r > 150 && g < 100 && b < 100) n.r++;
      else if (g > 150 && r < 100 && b < 100) n.g++;
      else if (b > 150 && r < 100 && g < 100) n.b++;
    }
    return n;
  });
  const seen = new Set<string>();
  let last = { r: 0, g: 0, b: 0, done: 0, wrong: 0 };
  await expect.poll(async () => {
    last = await census();
    for (const k of ["r", "g", "b"] as const) if (last[k] > 64 * 48 * 0.5) seen.add(k);
    return last.done > 200 * 40 * 0.8 || last.wrong > 0;
  }, { timeout: 60_000, intervals: [100] }).toBe(true);
  expect(last.wrong).toBe(0);
  expect(last.done).toBeGreaterThan(200 * 40 * 0.8);
  expect(seen.size, [...seen].join()).toBeGreaterThanOrEqual(2);
  await win.locator(".close").click();
  await expect(win).toHaveCount(0, { timeout: 20_000 });
  await term.click({ position: { x: 80, y: 80 } });
  const shown = /media-stats: ended video=64x48 .* shown=(\d+) .* browser=(\d+)/.exec(await sh(page, term, "grep 'media-stats: ended' /tmp/.ossys/WebDog.log | tail -1")) ?? [];
  expect(Number(shown[1]), shown[0]).toBeGreaterThan(20);
  if (browsers) expect(Number(shown[2]), shown[0]).toBeGreaterThan(20);
  else expect(Number(shown[2]), shown[0]).toBe(0);
});

// Seeking, by the browser's decoder: three places, each with seven pictures between it and the key frame before it
// (media/mse-v.mp4, whose times begin at 0.2 s), first in the clip as a file, then from a MediaSource given all of it. The pictures passed
// over on the way stay in the browser, and `copied=` in the summary counts none of them; and the last place is right
// (the clip's hue turns 90 degrees a second: at 3.95 s it is crimson, at the key frame before it violet).
test("a seek in WebDog's video copies only the pictures it shows, in a file and in a MediaSource", async ({ page }) => {
  test.setTimeout(240_000);
  await boot(page);
  const term = await openTerminal(page);
  const clip = readFileSync(new URL("media/mse-v.mp4", import.meta.url)).toString("base64");
  const html = `<html><body style="margin:0;background:#fff"><video id=v muted width=256 height=192></video><div id=s style="width:200px;height:40px;background:#888"></div><script>
var v = document.getElementById("v"), s = document.getElementById("s"), u = Uint8Array.from(atob("${clip}"), function (c) { return c.charCodeAt(0); }), to = [1.95, 2.95, 3.95];
function next() { if (to.length) v.currentTime = to.shift(); else s.style.background = "#00a000"; }
v.addEventListener("seeked", function () { setTimeout(next, 200); });
v.addEventListener("error", function () { s.style.background = "#c00000"; });
if (location.search === "?file") { v.addEventListener("loadeddata", next, { once: true }); v.src = "seek.mp4"; }
else { var ms = new MediaSource(); ms.addEventListener("sourceopen", function () {
  var sb = ms.addSourceBuffer('video/mp4; codecs="avc1.64000a"');
  sb.addEventListener("updateend", function () { ms.endOfStream(); next(); }, { once: true }); sb.appendBuffer(u);
}); v.src = URL.createObjectURL(ms); }
</script>`;
  for (const [path, b64] of [["seek.html", Buffer.from(html).toString("base64")], ["seek.mp4", clip]] as const) {
    await sh(page, term, ": > /home/s.b64");
    for (let i = 0; i < b64.length; i += 2000) await sh(page, term, `printf %s '${b64.slice(i, i + 2000)}' >> /home/s.b64`);
    expect(await sh(page, term, `base64 -d /home/s.b64 > /home/${path} && echo ok`)).toBe("ok\n");
  }
  const win = page.locator('.window[data-kind="canvas"]').filter({ has: page.locator('.title:text-is("WebDog")') });
  for (const from of ["?file", "?mse"]) {
    await sh(page, term, `WEBDOG_MEDIA_STATS=1 '/apps/Internet/!WebDog/!Run' 'file:///home/seek.html${from}' &`);
    await expect(win).toBeVisible({ timeout: 60_000 });
    const count = () => win.locator("canvas").evaluate((c) => {
      const d = (c as HTMLCanvasElement).getContext("2d")!.getImageData(0, 0, 256, 300).data, n = { red: 0, done: 0 };
      for (let i = 0; i < d.length; i += 4) { if (d[i + 1] === 160 && d[i] === 0 && d[i + 2] === 0) n.done++; else if (d[i]! > 235 && d[i + 1]! < 40 && d[i + 2]! < 130) n.red++; }
      return n;
    });
    await expect.poll(async () => { const { red, done } = await count(); return done > 6000 && red > 256 * 192 * 0.8; }, { timeout: 60_000 }).toBe(true);
    await win.locator(".close").click();
    await expect(win).toHaveCount(0, { timeout: 20_000 });
    await term.click({ position: { x: 80, y: 80 } });
    const said = await sh(page, term, "grep 'media-stats: ' /tmp/.ossys/WebDog.log | tail -1"), [, browsers, copied] = /browser=(\d+) copied=(\d+)/.exec(said) ?? [];
    expect(Number(copied), said).toBeGreaterThan(2);
    expect(Number(browsers) - Number(copied), said).toBeGreaterThanOrEqual(21);
  }
});

// Sound that ends before the pictures (media/tail.mp4: 0.4 s of sound, 1.2 s of pictures): the clock was the sound's and
// stood still at its end, so `ended` never came. As a file: paused and played again in the part without sound, played to the
// end, from a place past the sound, and round twice as a loop; then from a MediaSource with a second of sound and two of
// pictures, and the other way about. The strip turns green after all of it; its blue says which step was wrong.
test("WebDog's video ends when its pictures go on longer than its sound, and the other way about", async ({ page }) => {
  test.setTimeout(240_000);
  await boot(page);
  await page.locator("#iconbar").click({ position: { x: 5, y: 5 } }); // (the user's gesture, for the page's AudioContext)
  const term = await openTerminal(page);
  const clip = (name: string) => readFileSync(new URL(`media/${name}`, import.meta.url)).toString("base64");
  const html = `<html><body style="margin:0;background:#fff"><video id=v muted width=64 height=48></video><div id=s style="width:200px;height:40px;background:#888"></div><script>
var v = document.getElementById("v"), s = document.getElementById("s"), step = 0;
function sleep(ms) { return new Promise(function (r) { setTimeout(r, ms); }); }
function told(name) { return new Promise(function (r) { v.addEventListener(name, r, { once: true }); }); }
function check(ok) { step++; if (!ok) throw step; }
function near(t) { return v.ended && Math.abs(v.currentTime - t) < 0.15; }
function parts(b64) {
  var u = Uint8Array.from(atob(b64), function (c) { return c.charCodeAt(0); }), out = [], start = 0;
  for (var o = 0; o + 8 <= u.length; o += ((u[o] << 24) | (u[o + 1] << 16) | (u[o + 2] << 8) | u[o + 3]) >>> 0) {
    var t = String.fromCharCode(u[o + 4], u[o + 5], u[o + 6], u[o + 7]);
    if (t === "moof" || t === "mfra") { out.push(u.slice(start, o)); start = o; }
  }
  return out;
}
async function stream(video, sound) {
  var ms = new MediaSource(), open = new Promise(function (r) { ms.addEventListener("sourceopen", r, { once: true }); });
  v.src = URL.createObjectURL(ms); await open;
  var of = [['video/mp4; codecs="avc1.64000a"', parts("${clip("mse-v.mp4")}"), video], ['audio/mp4; codecs="mp4a.40.2"', parts("${clip("mse-a.mp4")}"), sound]];
  of.forEach(function (x) { x.push(ms.addSourceBuffer(x[0])); });
  for (var k = 0; k < 2; k++) for (var i = 0; i <= of[k][2]; i++) {
    var done = new Promise(function (r) { of[k][3].addEventListener("updateend", r, { once: true }); });
    of[k][3].appendBuffer(of[k][1][i]); await done;
  }
  ms.endOfStream(); v.play(); await told("ended");
}
(async function () {
  v.src = "tail.mp4"; v.play();
  while (v.currentTime < 0.7) await sleep(20);
  v.pause(); var at = v.currentTime; await sleep(300); check(v.currentTime === at && !v.ended);
  v.play(); await told("ended"); check(near(1.2));
  v.currentTime = 0.9; await told("seeked"); check(!v.ended); v.play(); await told("ended"); check(near(1.2));
  v.loop = true; v.play();
  for (var turns = 0, last = 0; turns < 2; last = v.currentTime) { await sleep(20); if (v.currentTime < last - 0.5) turns++; }
  check(!v.ended); v.loop = false; await told("ended"); check(near(1.2));
  await stream(2, 1); check(near(2.2));
  await stream(1, 2); check(near(2));
  s.style.background = "#00a000";
})().catch(function (n) { s.style.background = "rgb(192,0," + (n > 0 ? n : 99) + ")"; });
</script>`;
  for (const [path, b64] of [["tail.html", Buffer.from(html).toString("base64")], ["tail.mp4", clip("tail.mp4")]] as const) {
    await sh(page, term, ": > /home/s.b64");
    for (let i = 0; i < b64.length; i += 2000) await sh(page, term, `printf %s '${b64.slice(i, i + 2000)}' >> /home/s.b64`);
    expect(await sh(page, term, `base64 -d /home/s.b64 > /home/${path} && echo ok`)).toBe("ok\n");
  }
  await sh(page, term, "'/apps/Internet/!WebDog/!Run' file:///home/tail.html &");
  const canvas = page.locator('.window[data-kind="canvas"]').filter({ has: page.locator('.title:text-is("WebDog")') }).locator("canvas");
  await expect(canvas).toBeVisible({ timeout: 60_000 });
  // (the strip's colour, once it is one of the two: 6000 pixels or more of it)
  const strip = () => canvas.evaluate((c) => {
    const d = (c as HTMLCanvasElement).getContext("2d")!.getImageData(0, 0, 256, 300).data, n = new Map<string, number>();
    for (let i = 0; i < d.length; i += 4) { const k = `${d[i]},${d[i + 1]},${d[i + 2]}`; n.set(k, (n.get(k) ?? 0) + 1); }
    return [...n].find(([k, count]) => count > 6000 && /^(0,160,0|192,0,\d+)$/.test(k))?.[0] ?? "";
  });
  await expect.poll(strip, { timeout: 60_000 }).not.toBe("");
  expect(await strip()).toBe("0,160,0");
});
