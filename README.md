# webdog

WebDog, the web browser based on NetSurf, and ELinks: a component of OSSys
It holds WebDog (NetSurf 3.11 with OSSys's files
and patches; /apps/Internet/!WebDog) and ELinks 0.20.0 on GnuTLS. ELinks's
recipe sources WebDog's libs.sh (NetSurf's libraries, built for both);
WebDog's runs the GNU Autotools of ossys-gnu.

Licence: GPL-2.0-only (MIT for the files that change NetSurf's libraries).
NOTICE says which files are under which licence; OSSys's own files here (the recipes, the scripts, the applications and the tests) are under GPL-2.0-only, as the component is.

Optional: an image built without it simply has none of its applications. It
builds on the base and on ossys-gnu.

## How it is built

`pnpm ports`, in the base, runs the recipes `component.json` lists under
`ports`, in that order, after the base's own and those of the components this
one needs; a recipe not listed is run by another that needs it. Each recipe
sources the base's `toolchains/ports/lib.sh` (through `OSSYS_ROOT`) and names
another recipe, of this component or any other, as `port <name>`, found along
`OSSYS_PORTS_PATH`. What a recipe installs goes into the base's cache
(`.cache/ports`), as for the base's own.

The applications (`apps`, under `apps/` here, each at its place under /apps)
are packed into the image by the base's `pnpm image`, with what the recipes
stage for them.

WebDog's recipe (`ports/webdog`) also compiles in two files of the base's, `toolchains/ports/common/vdec_lavc.c`
and `.h` (BSD-3-Clause): the browser's own video decoder (WebCodecs) in place
of libavcodec's, which then stands by and takes over if the browser's fails.
It is used unless Configure's tick is taken off (`OSSYS_WEBCODECS=auto` in the environment of programs is the
tick); with it off, it is turned on by WebDog's choice `experimental_browser_video_decoder:1` in `~/.webdog/Choices`
(or `--experimental_browser_video_decoder=1` on its command line), which WebDog reads as it starts, starting
itself again with `OSSYS_WEBCODECS=1` in its environment, or by that variable in the environment it is started with.
The choice set to `0` keeps it off whatever the tick says. Pictures are copied into WebDog, which draws them in the page.
FFmpeg itself is not changed.

## Tests

Its own tests are in `tests/`: Vitest files (`*.test.ts`, the whole stack in
Node) and Playwright specs (`*.spec.ts`, the desktop in a browser). They import
the base's helpers only from `@ossys/test-kit` (the base's packages/test-kit),
so they are run from a base checkout, against the image as built there:

    pnpm components check webdog            # its Vitest files, and its specs in Chromium
    pnpm components check webdog --record   # the same; once they pass, `tested-with` in component.json

The base's `pnpm check` runs them when this component's files have changed,
and `pnpm check:full` always, in both browsers. The base's own tests do not
assume this component. The recipes' own tests (`ports/<name>/test/run.ts`) are
run by hand with node, as each says. `component.json`'s `tests` lists them all.

Here: `tests/webdog.spec.ts` (WebDog on the desktop) and `tests/checkpoint.test.ts` (WebDog frozen and thawed), `tests/picture.test.ts` (with `picture.c`: decoded pictures made into pixels), `tests/media-bench.spec.ts` (a measurement of what playing a video costs, run only when asked for; its clips are made by `ports/webdog/test/bench/clips.sh`), `tests/media/` (the tiny clips the tests play, among them the fragmented ones for Media Source Extensions; its README says how each was made); `ports/webdog/test/run.ts` (the port's own suite) and `ports/elinks/test/run.ts`.

## Corresponding source

What an OSSys image carries from this component is built from three things, which
together are its complete corresponding source, with the scripts that control its
compilation and installation:

- each program's upstream release, which its recipe (`ports/<name>/build.sh`) names by
  URL and SHA-256 and refuses in any other form (the image's
  `/usr/share/doc/<name>/SOURCE`, or an application's `doc/SOURCE`, repeats both);
- this repository at the commit the base's `components.json` pins: the recipes, the
  patches, the files compiled with the programs, and the edits the recipes make in place;
- the base repository at the commit the image was built from: its `toolchains/` (`lib.sh`,
  `ossys-cc`, the C library's port, the scripts that pin the compilers) and the files of
  its own that recipes compile in (`packages/c` among them).

Whoever distributes binaries built from this component (an image, or a site that serves
one: a browser fetching the image's files receives copies of them) must give those who
receive them that source, under the same licence. The way that suits every licence here
is to offer it from the same place as the binaries: copies of this repository and of the
base at their commits, and a copy of each release the recipes name, since those addresses
are third parties' and may change. For programs under version 3 of the GPL, LGPL or AGPL
sent over a network, that equivalent access from the same place (or from another server
the distributor makes sure stays available) is what the licence asks (GPL-3.0 section
6(d)). For programs under version 2 of the GPL or 2.1 of the LGPL, and under version 3
only with copies on a physical medium (GPL-3.0 section 6(b)), a written offer will do
instead (GPL-2.0 section 3(b), LGPL-2.1 section 6(c)), worded for instance:

    For at least three years from the date you received this copy, <distributor> will
    give anyone who asks, for no more than the cost of making and sending it, a complete
    machine-readable copy of the corresponding source of the programs in this OSSys
    image that are under the GNU GPL, LGPL or AGPL, on a medium customarily used for
    software interchange. Write to <address>. Each program's SOURCE note in
    /usr/share/doc (or its application's doc/) names its release, the changes made to
    it and the recipe it was built with.

## Where it lives

Its repository is named in the base's `components.json`
(https://github.com/ossyscloud/webdog), which pins the commit the base is
built with. In a checkout of the base it sits at `components/webdog`, or
`pnpm components fetch` puts it in `.cache/components/webdog`.
