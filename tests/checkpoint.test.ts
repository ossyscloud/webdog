// WebDog frozen in one whole stack in Node and thawed in another, freshly booted, where it draws on
// (a port given a wait-path list after the link). Moved from the base's packages/personalities/test/checkpoint.test.ts
// with the split; the test is the test kit's.
import { existsSync } from "node:fs";
import { describe } from "vitest";
import { out } from "@ossys/test-kit";
import { drawsOn, filesOf } from "@ossys/test-kit/checkpoint";

if (!existsSync(new URL("bin/bash", out))) throw new Error("The ports are not built. Run: pnpm image");

describe("ports with a wait-path list made after the link", () => {
  // (Its fonts are the base's, which Mechanism has; it draws its page once and then waits for the user, and is given a
  // key after the thaw.)
  const games = new URL("apps/Games/", out);
  const webdog = new URL("apps/Internet/!WebDog/", out);
  drawsOn("WebDog", { ...filesOf(webdog, "apps/Internet/!WebDog"), "usr/share/fonts/dejavu/DejaVuSans.ttf": new URL("!Mechanism/fonts/DejaVuSans.ttf", games), "usr/share/fonts/dejavu/DejaVuSans-Bold.ttf": new URL("!Mechanism/fonts/DejaVuSans-Bold.ttf", games) }, "/apps/Internet/!WebDog/!RunImage about:licence", false);
});
