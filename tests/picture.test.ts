// The painter's pixels from a decoded picture (ports/webdog/media/picture.h), tried by picture.c with the FFmpeg that the
// recipe built for WebDog: NV12, a hardware decoder's, against I420, and the colours a picture says.
import { execFileSync } from "node:child_process";
import { existsSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { expect, test } from "vitest";
import { boot, root, runProgram } from "@ossys/test-kit";

const deps = new URL(".cache/ports/webdog-build/deps/", root);
if (!existsSync(new URL("lib/libswscale.a", deps))) throw new Error("WebDog is not built. Run: pnpm ports webdog");

test("a hardware decoder's pictures come to the pixels a program's decoder's do", async () => {
  const program = `${tmpdir()}/webdog-picture-${process.pid}.wasm`;
  execFileSync(new URL("toolchains/musl/ossys-cc", root).pathname, ["-O2", "-pthread", "-ossys-sjlj", "-Wall", "-Werror", `-I${new URL("include", deps).pathname}`,
    "-o", program, new URL("picture.c", import.meta.url).pathname, `-L${new URL("lib", deps).pathname}`, "-lswscale", "-lavutil", "-lm"], { stdio: "inherit" });
  try {
    const { result } = await runProgram(await boot(), new URL(`file://${program}`), "picture", 60_000);
    expect(result.output).toContain("96 pictures, at most");
    expect(result.output).not.toContain("FAIL");
    expect(result.exit).toBe(0);
  } finally { rmSync(program, { force: true }); }
}, 120_000);
