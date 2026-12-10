// WebDog on the desktop. Moved from the base's tests/e2e/sdl.spec.ts with the split.
import { expect, test } from "@playwright/test";
import { boot, openTerminal, sh } from "@ossys/test-kit/e2e";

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
