#!/usr/bin/env bash
# WebDog, OSSys's web browser: NetSurf 3.11 (GPL-2.0-only; its libraries MIT) with our changes, as
# /apps/Internet/!WebDog: the program is the application's !RunImage, with its resources beside it. It ships
# under a name of its own because it has changed a great deal and nothing of it goes upstream, so that nobody
# takes it for NetSurf as its developers release it (or reports its faults to them); inside, it is NetSurf, and
# NetSurf's names inside it (its sources' identifiers and files, its build options, its libraries) stay, while
# what a user or a developer of OSSys meets is WebDog's: this recipe (components/webdog/ports/webdog), ~/.webdog (Choices,
# Cookies), WEBDOG_LOG, WEBDOG_DOWNLOADS, WEBDOG_TITLE, /tmp/.ossys/webdog-fonts-*. A separate program, shipped with its
# licence and those of the libraries in it in /usr/share/doc/webdog, with SOURCE there naming exactly what it was
# built from (the release tarball by URL and SHA-256, and our changes, copies of which are beside it) and CHANGES
# the files our changes touch (GPL-2.0 section 2a). Its version is webdog_version below; it is in the About page
# (about:credits) and in the User-Agent, which keeps NetSurf's own token so that sites that look for it serve
# the same pages: "Mozilla/5.0 (<system>) NetSurf/3.11 WebDog/<version>".
#
# The front end is NetSurf's own framebuffer front end (TARGET=framebuffer: its toolkit, fbtk, draws the
# toolbar, the address bar, the scroll bars and the status line into a framebuffer), on libnsfb's "sdl"
# surface. That surface is written for SDL 1.2; ours, nsfb-sdl2.c (written for OSSys after it; MIT), is SDL 2
# (toolchains/ports/sdl2: a pixel surface in a desktop window and raw input; no X server, and the window opens
# with its first frame). Our changes to the front end (patches/framebuffer-ossys.patch): the pointer is the
# desktop's own, in NetSurf's shapes; the clipboard is the desktop's; downloads are saved (the front end had
# none) in $WEBDOG_DOWNLOADS, else $HOME; what it says goes to the file $WEBDOG_LOG names, and $WEBDOG_TITLE
# titles its window. The address bar (fbtk's writable text, patches/framebuffer-urlbar.patch) has a selection:
# a double or triple click or Ctrl-A selects the whole address, drawn in the theme's highlight colours (the Wimp's
# read-only options theme.highlight-bg and theme.highlight-text, CSS's computed rgb() or rgba(), read when a selection
# is first drawn and again after the window has taken the keyboard; without the text colour black or white by
# contrast; without the background colour light blue, as before); typing or Ctrl-V replaces
# it, Backspace or Delete clears it, Ctrl-C and Ctrl-X put it on the desktop's clipboard; a single click places
# the caret, as before. Keys that are not printable (Tab, Escape) no longer put a stray byte in it.
#
# Fetching: libcurl (curl 8.23.0, as toolchains/ports/curl configures it, but over the threaded OpenSSL, so
# that NetSurf can show a page's certificates: built here, threaded, into this recipe's own prefix), the file:
# and data: schemes NetSurf's own. https needs the relay helper (ossys-netd), as for every TLS client in OSSys.
# JavaScript: QuickJS-ng 0.18.0 (ES2023 and more; libs.sh's ns_quickjs, the release /bin/qjs is built from) in
# place of the Duktape 2 (ES5) NetSurf bundles. NetSurf's bindings (the .bnd files, and what nsgenbind generates
# from them and the WebIDL) are written against Duktape's C API; they are kept as they are, and quickjs/
# duk_quickjs.c gives them that part of Duktape's API over QuickJS (a value stack per page, Duktape's hidden
# names as symbols, its errors by longjmp to the call that protects them). The switch is NetSurf's own kind,
# NETSURF_USE_QUICKJS (patches/quickjs.patch), with NETSURF_USE_DUKTAPE still building the Duktape original.
# What the bindings lack and pages expect (events with capture and bubbling, querySelector, dataset, style,
# XMLHttpRequest and fetch, localStorage, the history API, timers' relatives, URL...) is quickjs/ossys.js, over
# a few native helpers (quickjs/ossys_native.c: requests through NetSurf's own fetchers, storage kept for the
# session); ossys.js goes into the program as bytecode, made by qjsc of the same release, which each page reads
# instead of compiling the source. And what scripts change after a page was laid out now shows:
# patches/dom-changes.patch builds the box tree again from the DOM when it changes (carrying a page's iframes,
# with their contents and state, over to the new tree by their elements, so they are never loaded again for it;
# a frameset document's frames likewise, matched to the frameset made anew, so a changed src, rows or cols, or a
# frame added or removed, shows; a picture that arrives for the new tree while it is being built is given no place,
# nor drawn, until the tree is complete and laid out, as its boxes have none yet), and fires DOMContentLoaded;
# patches/webwhatchanged.patch (with css/restyle.c and .h copied into content/handlers/html) builds again only the
# part of the box tree a change touches where that can be told apart from the rest (an element's own boxes and what
# is under them, put in place of the old ones; the page laid out again, and only where the part was and is drawn
# again when nothing else moved), and the whole tree otherwise, with patches/libcss-webwhatchanged.patch, by which
# libcss says what its selectors with "+", "~" and :has() test;
# patches/libdom-class-cache.patch makes libdom's element class cache follow a changed class attribute, and
# patches/libdom-event-dispatch.patch calls a target's own listeners once (not again in the capture and bubbling
# phases) and keeps an event that
# does not bubble from the target's ancestors. Module scripts run (patches/scripts-modules.patch, and in ossys_native.c the
# module loader: graphs fetched whole through NetSurf's fetchers, each module compiled once and evaluated once,
# import(), import maps, and JSON and CSS modules: import ... with { type: "json" } gives the value the JSON holds,
# with { type: "css" } a CSSStyleSheet, each known by its URL and its type); nomodule scripts do not; document.currentScript is exact; script elements hear load
# and error; scripts made by scripts never hold the parser up, and run in order when their async was set false.
# Scripts can ask where things are (patches/scripts-geometry.patch: the layout brought up to date at once when
# the DOM changed; getBoundingClientRect, offset*, client*, scroll*, the window's size and scroll,
# getComputedStyle from libcss's computed values and the boxes' used ones). Custom elements and shadow trees
# (patches/webcomponents.patch, with shadow/shadow.c and .h copied into content/handlers/html, and in ossys.js
# and ossys_native.c customElements and attachShadow): elements of a defined name upgraded however they were
# made, with their callbacks; a shadow tree shown in place of its host's children, slots showing what is
# assigned to them, styled by its own style elements and :host; patches/libcss-defined.patch gives libcss
# :defined, and patches/libdom-parser-names.patch keeps the attributes HTML's parser makes whose names are not XML
# names (as browsers do: Lit's templates are full of them). What the web components polyfill needs of the
# platform when a page forces it on (YouTube's): one EventTarget.prototype, the bindings', for the window, nodes and
# ossys.js's own targets; a slot and a template with the prototypes of HTMLSlotElement and HTMLTemplateElement
# (patches/webzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzslotproto.patch); a list's indexes not read through an item the
# page gave the list (patches/webzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzlistitem.patch); and an attribute changed
# before its DOMAttrModified event is heard, so that attributeChangedCallback finds the new value and an element that
# reflects a property stops (patches/libdom-zzzzzzzzzzattrafter.patch).
# CSS (patches/libcss-webcss.patch in libcss, and
# patches/webcss.patch with css/gradient.c and .h copied into content/handlers/html): custom properties and
# var() (cascaded and inherited; a declaration with var() resolved once the element's are known, a cycle
# invalid), linear and radial gradients and their repeating forms as backgrounds (kept by libcss as text in a
# form of our own where an image's URL would be, drawn by NetSurf), row-gap and gap, flexbox's gaps,
# justify-content and align-content, position: sticky (moved with the window's scroll as it is drawn; as the
# page scrolls, what was drawn is moved and only where the sticky boxes were and what comes into view is drawn
# again), :is(), :where(), :not() with lists and :has(), calc(), min(), max() and clamp() (folded when parsed
# where their terms come to one unit; otherwise kept by libcss as a small program, css/calc.c in its tree,
# worked out at layout against what a percentage is of: widths, heights and their limits, margins, padding,
# offsets, flex bases, gaps, text-indent, font-size), aspect-ratio, object-fit, transform and transform-origin
# (2D: translate, scale, rotate, skew, matrix; css/transform.c and .h: a translation or an even scale drawn by
# NetSurf as it draws, anything else drawn twice into a picture of its own and drawn through the matrix by the
# framebuffer front end; what is under the pointer found through the inverse; geometry and getComputedStyle
# take it in), and web fonts (css/webfont.c and .h: @font-face's fonts fetched when text in their family is
# first laid out, TrueType, OpenType, WOFF and WOFF2, with font-display's periods, weights as ranges and
# unicode-range choosing a face for Latin text; a character a font lacks drawn in the fallback). libcss's vh and
# vw were the wrong way round, and its flex shorthand took "flex: 0 0 50%" as invalid: both put right. CSS Grid
# (patches/libcss-webgrid.patch in libcss: grid-template-columns, -rows and -areas, grid-auto-*, the lines an
# item is placed by, justify-items and justify-self, their shorthands, kept as text in a form of libcss's own; and
# patches/webgrid.patch with css/layout_grid.c and .h copied into content/handlers/html/: a grid container is a
# box of the flex container's type, which layout_flex() hands to layout_grid(): placement by lines, names, spans,
# areas and auto-placement, and the track sizing algorithm with fr, minmax(), repeat() and auto-fill/auto-fit). Style
# sheets that change after the page was laid out (patches/webstyles.patch): a style element rewritten, a sheet
# added or a style or link element removed by a script makes a new selection context, the old let go before the
# sheets it holds are, and the box tree is built again (upstream ignored such changes and freed the old sheet
# while the context still held it). Transitions and animations (patches/libcss-webtransitions.patch in libcss:
# transition-* and animation-* and their shorthands kept as text in a form of libcss's own, @keyframes and
# @-webkit-keyframes kept by the sheet as text, the (prefers-reduced-motion) media feature, and a computed style
# of the caller's own to set animated values in; patches/webtransitions.patch with css/anim.c and .h copied into
# content/handlers/html/): when a box tree is built, a property that changed where transition-* says so starts a
# transition and an animation-name naming a @keyframes rule an animation; while any runs, NetSurf's scheduler
# calls a tick about sixty times a second (never when nothing runs), which gives the element's boxes a style of
# their own with the values of the moment and redraws only the element's area (colours, opacity, transform,
# visibility) or lays the page out again (lengths); their events reach scripts. Opacity is drawn (it was
# ignored): a box drawn as a picture of its own, as a transform is, mixed with what is under it. The windows of
# frames: every page is a context of its own in one QuickJS runtime (duk_quickjs.c), so that a frame's window
# of the page's origin is given out as itself (contentWindow, contentDocument, parent, top, frames,
# frameElement), one of another origin as a stand-in that can only be posted messages and navigated
# (ossys_native.c, ossys.js), and postMessage carries messages between them. Requests (patches/
# webrequests.patch: the curl fetcher takes the method from an X-NetSurf-Method header it does not send): any
# method, and a request to another origin that is not a simple one preflighted with OPTIONS (ossys_native.c).
# The user's input (patches/webuserinput.patch, with input/webinput.c and .h copied into content/handlers/html/):
# pointer, mouse, keyboard, input, change and focus events with what browsers give them, a default prevented
# honoured; a text field keeps the keyboard when the box tree is built again; and a text field's value
# attribute, which NetSurf sets as it makes the field, no longer has the tree built again and again. Images:
# PNG, JPEG (IJG libjpeg 10, threaded, built here), GIF, WebP (libwebp 1.6.0), BMP/ICO, SVG (libsvgtiny), RISC OS sprites. SVG is drawn
# (patches/webdrawing.patch: the framebuffer front end drew no paths at all, so no SVG ever showed): each path's
# curves flattened, filled by the nonzero or even-odd rule and stroked with smoothed edges, from <img>, CSS
# backgrounds and data: URLs alike; colours with an alpha between none and all (rgba(0,0,0,.06)) are mixed with
# what is under them in fills, outlines, lines and text, where libnsfb drew them opaque; and a picture's
# shapes are no longer drawn once more at each reformat (svg.c parsed again into the same diagram).
# patches/libsvgtiny-paint.patch gives libsvgtiny fill-rule, stroke-linecap, fill-opacity, stroke-opacity,
# opacity, color and currentColor, rgba() and #rrggbbaa, unrounded stroke widths, preserveAspectRatio's
# "none", and leaves out what has a mask, a clipping path or a filter, which it cannot draw. Inline SVG
# (patches/webpages.patch): an svg element with a size, from its attributes or CSS, is written out as a document
# of its own (its color for currentColor) and drawn as an img of it would be; one with no size stays undrawn.
# The same patch has a block picture's width worked out from its CSS height and its proportions when its width
# is auto (an SVG 1155 wide shown 16 high made its container that wide), and the fetches of a box tree let go
# when it is built again no longer counted (a page stayed "Fetching" for ever). At-rules and selectors
# (patches/libcss-webxrules.patch): @layer (its rules as if it were not there, in their order), @supports
# (declarations held to what libcss reads, not, and, or, selector()), @property (its initial value, given to
# every element when it is not inherited, outranked by any declaration), @media and these inside one another,
# inset and its logical forms, and pseudo-classes and -elements browsers know that never match here (:host,
# :focus-visible, ::backdrop, ::placeholder...) no longer making a whole rule invalid. Container queries
# (patches/libcss-webzzzzz4container.patch and webzzzzzzzzzzzzzzzzzzcontainer.patch, with css/cq.c and .h copied
# into content/handlers/html): container-type, container-name, container, @container and the container units.
# Selection on large pages (patches/libcss-webzzzzzzzhas.patch and webzzzzzzzzzzzzzzzzzzzzzzzselect.patch): libcss
# keeps each :has()'s answer for an element until the document next changes (NetSurf's nscss_changed), tries at
# most eight earlier siblings for a style to share, and NetSurf counts an element's place among its siblings from
# the last it counted; libcss lists each :has() of a sheet with what its anchor and its selectors name
# (css_stylesheet_has_dependencies), from which html/restyle.c works out the elements a change may restyle through
# it, and tells NetSurf the condition each container is asked, so that css/cq.c restyles what is under a
# container whose size changed only when a condition asked of it is answered otherwise. Its second step
# (patches/libcss-webzzzzzzzzrestyle.patch and webzzzzzzzzzzzzzzzzzzzzzzzzrestyle.patch): libcss lists what the
# compounds before a descendant or child combinator test (css_stylesheet_descendant_dependencies), says which
# container units a composed style used (css_unit_ctx's cq_used) and whether any element took a property that is
# not inherited from its parent (css_select_ctx_inherits_explicitly); from these html/restyle.c and keep.c style
# an element whose class, id, style, data- or aria- attribute changed, and what is under it only where what it
# inherits changed, given in place and laid out where the boxes stay as they are, and css/cq.c restyles only the
# elements that used a container's units when its size changes across no condition. Gaps of 22 Dec 2026
# (patches/libcss-webzzzzzzzzzgaps.patch and webzzzzzzzzzzzzzzzzzzzzzzzzzgaps.patch): libcss orders the cascade by
# @layer (a sheet's layers ranked as the document names them, unlayered rules over them and the order reversed for
# !important), finds a @keyframes rule by the @media and @supports it is in (css_select_ctx_find_keyframes, for
# css/anim.c), and asks NetSurf of :valid and :invalid as states (state/webstate.c); NetSurf matches :lang() by the
# lang attribute of the element or an ancestor, lays out a position: fixed box against the viewport and draws it
# moved by the scroll (as a stuck sticky box is), lets transformed and filtered boxes contain absolute and fixed
# ones, places inline-blocks and replaced boxes on their line's baseline (and by vertical-align) and flex items by
# align-items: baseline, and tells scripts of the wheel (input/webinput.c) before it scrolls. More of 22 Dec 2026
# (patches/libcss-webzzzzzzzzzzmore.patch and webzzzzzzzzzzzzzzzzzzzzzzzzzzmore.patch): libcss reads isolation,
# will-change and image-set() in background-image (its candidates kept as text, chosen by img/img_choose.c), and
# gives a node's kept partial styles (css_select_kept_partial) for css/restyle.c to compose again with a new parent
# style where an inherited property changed high in the tree; NetSurf draws a background at its image-set()
# density, lets will-change hold absolute and fixed boxes, keeps the page where it was scrolled when the last
# picture arrives, and checks a form's constraints before the user's submission (input/webinput.c). Inline SVG
# styled from CSS (patches/libcss-webzzzzzzzzzzzsvg.patch and webzzzzzzzzzzzzzzzzzzzzzzzzzzzsvg.patch, with
# css/svgstyle.c and .h copied into content/handlers/html): libcss reads fill, stroke, stroke-width and fill-rule
# (fill-opacity and stroke-opacity it had), inherited, and NetSurf gives an SVG element's presentation attributes
# as hints under the sheets; the picture of an inline svg is written from the styles its elements were given, and
# made again in place (the old one shown until the new one is ready) when one of them changes. Frames by name
# (webzzzzzzzzzzzzzzzzzzzzzzzzzzzztargets.patch): a link's or a form's target naming an iframe with no document
# of its own, or one not shown, gives it a window rather than opening one apart. An input's value
# (patches/libdom-zzzzzzzvalue.patch): one set by a script, or typed, is the input's own and leaves the value
# attribute (which defaultValue reflects) as it was, for the types whose value HTML keeps so. Video and audio
# (patches/webzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzmedia.patch, with media/media.c and .h copied into
# content/handlers/html, over FFmpeg's libraries built below; ADR 0120): decoded on threads of WebDog's, the
# picture drawn at the element's box, the sound to /dev/dsp; Media Source Extensions (media/mse.c, which media.c
# includes: a page's script gives the element its media in segments; ADR 0149). Player pages
# (patches/webzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzembed.patch, with embed/embed.c and .h copied into desktop/): a
# YouTube watch address opened at the top of a window is shown as about:youtube/<id>, a page of WebDog's own that
# frames the site's embedded player, which is told that the site OSSys is served from frames it (the Wimp's
# system.origin, read as WebDog starts; with none, no address is turned). The site's own watch page holds that
# player too (patches/webzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzplayer.patch, ossys.js and ossys_native.c's
# playerFor): put over the place of the page's own, which does not play here, and started before the page's scripts,
# which are kept until it has (content/handlers/html/script.c); a page being left makes no iframes again. A fetch refused a
# connection (patches/webzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzconns.patch: a relay
# holds each account to so many) waits and is made again, with fewer held from then on; with no relay at all the
# error page says so (webzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzrelay.patch); and media
# read a bounded way ahead (media/media.c). A page is shown as it is parsed, while its scripts are fetched and run
# (patches/webzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzearly.patch). What large pages of web components met
# (patches/webzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzpages.patch and libcss-webzzzzzzzzzzzzzzzlogical.patch):
# 96 dpi, the flex layout's automatic minimum and centring, an empty text without a box, scroll events, the root's
# overflow, logical properties. Shift-Insert and Ctrl-Shift-V paste as Ctrl-V does
# (patches/webzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzpaste.patch). The addresses
# visited (patches/webzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzvisited.patch, with visited/visited.c and addresses.c and their headers
# copied into frontends/framebuffer/): kept in ~/.webdog/Addresses, found again as an address is typed; the cookies are
# now kept too (their path's ~ was never made into the home directory). A column of a flex
# container in another is laid out once a level and not twice (patches/webzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzcolumns.patch). Cookies can be cleared, and
# WebDogs that run at once keep each other's (patches/webzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzcookies.patch). What a press goes
# to (patches/libcss-webzzzzzzzzzzzzzzzzpointer.patch: pointer-events; webzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzpress.patch: a click
# follows the link that holds what it went to, held while scripts hear it; what is in a line of text is of the inline element
# round it, paint/html_layer.c, html_layer_node_at; a frame's Referer is the address its
# page has given itself). A page whose last fetches went with its old box tree is done only once the new one is laid
# out (patches/webzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzdone.patch). The pointer and handlers
# (patches/webzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzpointer.patch, with input/webinput.c and ossys.js): an on...
# handler, an attribute's or a property's, hears the whole event as a listener does; a drag's moves reach scripts
# while NetSurf moves the page with the pointer, and a press a script prevented begins no drag of NetSurf's; a
# press in a frame gives the frame the keyboard; Home and End are keys. A script animation's composite and
# iterationComposite (patches/libcss-webzzzzzzzzzzzzzcompose.patch: libcss makes the calc() of a percentage and
# a length; css/anim.c stacks the effects). Subgrid (patches/libcss-webzzzzzzzzzzzzzzsubgrid.patch: libcss keeps
# subgrid; css/layout_grid.c stands a subgrid's items in its parent's tracks). ::part() and exportparts
# (webzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzparts.patch: css/select.c answers [ossys-part-host]; shadow/shadow.c adds
# the outside's part rules to a shadow tree's context). Fonts:
# FreeType (built here again, as toolchains/ports/sjlj-libs builds it but with Brotli 1.1.0's decoder, MIT, for
# WOFF2), with the DejaVu fonts in /usr/share/fonts/dejavu and the four faces the image lacks (serif and
# oblique) in the application's Fonts directory. Loaders of chunks (webpack's, Vite's, Next.js's Turbopack)
# work: a link element hears load or error once its style sheet came or failed, and an element's onerror is a
# handler like its onload (patches/websubresources.patch); text that is not ASCII reaches scripts whole
# (patches/webstrings.patch: the bindings gave a string's length in characters where its length in bytes was
# meant, cutting it short, and nsgenbind's generated getters did the same, changed below); streams, a decoder
# that keeps a character cut between pieces, location's parts with their punctuation, an input's type and
# relList are ossys.js's. Pages' (prefers-reduced-motion) and matchMedia follow the desktop's reduced-motion
# setting (patches/webxmotion.patch: the front end reads the Wimp's read-only option system.reduced-motion at the
# start and whenever its window takes the keyboard, which nsfb-sdl2.c counts; on a change every document's
# styles are selected again and matchMedia's lists hear "change"); NetSurf's option prefers_reduced_motion
# still reduces it whatever the desktop says.
# On a dense screen (patches/webxscale.patch, with nsfb-sdl2.c's high-density window): the window is made with
# SDL_WINDOW_ALLOW_HIGHDPI (unless SDL_VIDEO_HIGHDPI_DISABLED=1), so its framebuffer has the screen's pixels, density times
# the window's size each way; the front end draws pages at that scale (NetSurf's own zoom: laid out at the
# window's size, text drawn by FreeType at the larger size, pictures scaled), the toolbar and scroll bars by their
# options that much larger and their pictures scaled once at the start, and steps of the wheel and arrow keys that
# much further. At a density of 1 the window, the framebuffer and every drawing are as before.
#
# Intl (intl/: intl.c, intl_zone.cc and intl.js, OSSys's own): ECMAScript's Intl on ICU 79.1 (toolchains/ports/icu,
# threaded; Unicode licence), whose code is linked in and whose data is a file of its own, Resources/icudt79l.dat,
# made here from ICU's data sources by ICU's own tools (the build machine's, from that recipe) with the filter
# intl/icu-filter.json: fifteen languages (en, de, fr, es, it, nl, pt, pl, ru, sv, ja, zh, ko, tr, ar), collation
# with the root order and the tailorings of all but Chinese, Japanese and Korean (which sort in the root order),
# no dictionaries for word breaking, line breaking, transliteration, character names, spelled-out numbers, or
# the names of languages and regions. The program carries ICU's stub of its data (stubdata.cpp), so nothing of
# the data is in it: the file is read when a page first uses Intl. intl.js (bytecode, by the same qjsc as
# ossys.js) is the whole of Intl's interface, run on a page only when the page first uses Intl; intl.c its
# natives, and the stand-ins put on every page (an accessor named Intl, and Date's, Number's, BigInt's, String's
# and Array's locale methods), which run it. The default time zone is TZ's POSIX rule as such (intl_zone.cc),
# named after the first zone of OSSys's own table with that rule (packages/desktop/src/zones.ts, made into
# intl-zones.h here); the default locale is LC_ALL's or LANG's, else en-US.
#
# Threads (-pthread), as SDL has them. setjmp and longjmp (the bindings' errors, in duk_quickjs.c, and libpng's
# and libjpeg's in NetSurf's image handlers) are WebAssembly exceptions (ossys-cc -ossys-sjlj, with the libpng and FreeType of
# toolchains/ports/sjlj-libs): no Asyncify. NetSurf never forks.
source "${OSSYS_ROOT:?the base checkout: pnpm ports sets it}/toolchains/ports/lib.sh"
here="$(port webdog)"
source "$here/libs.sh"
"$(port sdl2)/build.sh"
"$(port sjlj-libs)/build.sh"
OSSYS_PORT_THREADS=1 "$(port zlib)/build.sh"
OSSYS_PORT_THREADS=1 "$(port openssl)/build.sh"
"$(port curl)/build.sh" # (for its CA bundle in the image)
"$(port icu)/build.sh"

webdog_version=1.0.2.3
# WEBDOG_TREE=<name>: everything this recipe unpacks, builds and stages goes to directories of that name
# (.cache/ports/netsurf-src-<name>, webdog-build-<name>, and webdog-tree-<name> in place of out), always built
# anew and never taken for the real one: for work in progress, several at once. The program is then
# webdog-tree-<name>/apps/Internet/!WebDog/!RunImage (test/run.ts runs it with WEBDOG_PROGRAM).
tree="${WEBDOG_TREE:+-$WEBDOG_TREE}"
[ -z "$tree" ] || out="$ports/webdog-tree$tree"
app="$out/apps/Internet/!WebDog"
doc="$out/usr/share/doc/webdog"
# (What was staged, and built, under NetSurf's own name before the program and this recipe were called WebDog.)
rm -rf "$out/apps/Internet/!NetSurf" "$out/usr/share/doc/netsurf" "$ports/netsurf-build" "$ports/.netsurf.built" \
  "$ports/netsurf-src/netsurf-all-netsurf" "$ports/netsurf-src/quickjs-$(printf %s "$ports/netsurf-build/deps" | sha256sum | cut -c1-8)" \
  "$ports/netsurf-src/expat-$(printf %s "$ports/netsurf-build/deps" | sha256sum | cut -c1-8)"
sjlj_c="$repo/toolchains/musl/dl/sjlj.c"
dev="$ports/dev-threads" sjlj_dev="$ports/dev-threads-sjlj"
# Its waits can be frozen for a suspended session: the program is linked keeping its
# function names ($ports/webdog-build/webdog), and packages/cli/src/freeze-build.ts makes !RunImage of it with the
# wait-path list webdog.freeze beside this file (ossys-cc gives no list to a program with threads or -ossys-sjlj). The
# list is recorded again with packages/cli/src/freeze-list.ts on the linked program, as its header says; no rebuild.
finish() { node "$repo/packages/cli/src/freeze-build.ts" "$ports/webdog-build$tree/webdog" "$here/webdog.freeze" "$app/!RunImage"; }
[ -z "$tree" ] && up_to_date webdog "$here/libs.sh" "$here/nsfb-sdl2.c" "$here"/patches/*.patch "$here"/quickjs/* "$here"/shadow/* "$here"/css/* "$here"/input/* "$here"/paint/* "$here"/state/* "$here"/img/* "$here"/text/* "$here"/media/* "$here"/embed/* "$here"/visited/* "$here"/resources/* "$sjlj_c" \
  "$repo/toolchains/ports/common/vdec_lavc.c" "$repo/toolchains/ports/common/vdec_lavc.h" "$repo/packages/c/include/ossys/vdec.h" \
  "$repo/.cache/sysroot-threads/.built-from" "$dev/lib/libSDL2.a" "$sjlj_dev/lib/libpng16.a" "$sjlj_dev/lib/libfreetype.a" \
  "$ports/.openssl-threads.built" "$here"/intl/* "$dev/lib/libicuuc.a" "$dev/lib/libicui18n.a" "$repo/packages/desktop/src/zones.ts" \
  && [ -x "$app/!RunImage" ] && [ -f "$app/Resources/icudt79l.dat" ] && [ -f "$ports/webdog-build$tree/webdog" ] && { finish; exit 0; }

ns_host_tools
work="$ports/webdog-build$tree"
deps="$work/deps"
rm -rf "$work" && mkdir -p "$deps/lib/pkgconfig" "$deps/include" "$work/pc"
export OSSYS_CC_THREADS=1

# curl, threaded, over the threaded OpenSSL and zlib (toolchains/ports/curl's configuration otherwise, less
# its timeout of name lookups by alarm and sigsetjmp, which -ossys-sjlj cannot have: OSSys's lookups are the Net
# module's, through /etc/resolv.conf, and not left hanging).
cs="$(ns_unpack https://curl.se/download/curl-8.23.0.tar.gz e3de77cfa6367083c776a26647fc9f633b538c06c3baa73d931a252ac8f72b49 curl-threads)"
# (And toolchains/ports/curl's one change, to a message: a TLS connection refused for want of the relay helper
# says so, which NetSurf shows on its error page.)
python3 -I - "$cs/lib/cf-socket.c" <<'PATCH'
import sys
p = sys.argv[1]
s = open(p).read()
old = """      failf(data, "Recv failure: %s",
            curlx_strerror(sockerr, buffer, sizeof(buffer)));"""
new = """      failf(data, "Recv failure: %s%s",
            curlx_strerror(sockerr, buffer, sizeof(buffer)),
            sockerr == EOPNOTSUPP ? " (OSSys: this connection needs the ossys-netd helper;"
                                    " see Configure > Network, or run netstatus)" : "");"""
assert s.count(old) == 1
open(p, "w").write(s.replace(old, new))
PATCH
(cd "$cs" && quietly configure.log env ac_cv_header_sys_eventfd_h=no ac_cv_func_eventfd=no ac_cv_func_memset_explicit=no ./configure "${host_args[@]}" \
  --prefix="$deps" --enable-static --disable-shared --disable-docs --disable-manual \
  --with-openssl="$dev" --with-zlib="$dev" \
  --with-ca-bundle=/etc/ssl/certs/ca-certificates.crt --without-ca-path --without-ca-fallback \
  --disable-ftp --disable-ldap --disable-ldaps --disable-rtsp --disable-dict --disable-telnet \
  --disable-tftp --disable-pop3 --disable-imap --disable-smtp --disable-gopher --disable-mqtt \
  --disable-ipfs --disable-websockets --disable-ntlm --disable-kerberos-auth --disable-negotiate-auth \
  --disable-unix-sockets --disable-doh --disable-threaded-resolver --disable-ares --disable-sspi \
  --without-libpsl --without-libidn2 --without-brotli --without-zstd --without-nghttp2 \
  --without-ngtcp2 --without-nghttp3 --without-quiche --without-libssh2 --without-libssh \
  --without-libgsasl --without-zsh-functions-dir --without-fish-functions-dir \
  CFLAGS="-O2 -pthread" CPPFLAGS="-I$dev/include" LDFLAGS="-L$dev/lib -pthread" LIBS="-lcrypto -lz" \
  && { grep -q '^#define HAVE_SIGSETJMP 1' lib/curl_config.h || { echo "port: webdog: curl's configure is not as expected" >&2; exit 1; }; } \
  && sed -i 's|^#define HAVE_SIGSETJMP 1|/* (not with -ossys-sjlj: sigsetjmp is not lowered) */|' lib/curl_config.h \
  && quietly build.log nice make -j"$(nproc)" -C lib && quietly install.log make -C lib install \
  && make -s -C include install >/dev/null && install -m 644 libcurl.pc "$deps/lib/pkgconfig/") || exit 1

# libjpeg 10, threaded (toolchains/ports/libjpeg's configuration otherwise).
js="$(ns_unpack https://www.ijg.org/files/jpegsrc.v10.tar.gz 8b9eaa13242690ebd03e1728ab1edf97a81a78ed6e83624d493655f31ac95ab5 jpeg-threads)"
(cd "$js" && quietly configure.log ./configure "${host_args[@]}" --prefix="$deps" --enable-static --disable-shared CFLAGS="-O2 -pthread" \
  && quietly build.log nice make -j4 libjpeg.la) || exit 1
install -m 644 "$js/.libs/libjpeg.a" "$deps/lib/libjpeg.a"
install -m 644 -t "$deps/include" "$js"/jpeglib.h "$js"/jconfig.h "$js"/jmorecfg.h "$js"/jerror.h

# Brotli 1.1.0's decoder (MIT), for WOFF2 web fonts: the common and decoder sources only, as libbrotlidec.a
# and libbrotlicommon.a. And FreeType 2.15.0 again, as toolchains/ports/sjlj-libs builds it (threaded, -ossys-sjlj,
# over the threaded zlib and that recipe's libpng) but with Brotli, so that it reads WOFF2 as well as WOFF.
bs="$(ns_unpack https://github.com/google/brotli/archive/refs/tags/v1.1.0.tar.gz e720a6ca29428b803f4ad165371771f5398faba397edf6778837a18599ea13ff brotli)"
(cd "$bs/c" && mkdir -p obj && for f in common/*.c dec/*.c; do
   "$CC" -O2 -pthread -ossys-sjlj -Iinclude -c "$f" -o "obj/$(basename "$(dirname "$f")")_$(basename "$f" .c).o" || exit 1
 done && "$AR" rcs "$deps/lib/libbrotlicommon.a" obj/common_*.o && "$AR" rcs "$deps/lib/libbrotlidec.a" obj/dec_*.o \
 && mkdir -p "$deps/include/brotli" && install -m 644 include/brotli/*.h "$deps/include/brotli/") || exit 1
# libwebp 1.6.0's decoder (BSD-3-Clause), for WebP pictures: the decoder's sources (src/dec, the decoding half of
# src/dsp and of src/utils) as libwebp.a; no encoder, no demuxer, no SIMD (wasm has none here), threads as pthreads.
lw="$(ns_unpack https://storage.googleapis.com/downloads.webmproject.org/releases/webp/libwebp-1.6.0.tar.gz e4ab7009bf0629fd11982d4c2aa83964cf244cffba7347ecd39019a9e38c4564 libwebp)"
(cd "$lw" && mkdir -p obj && for f in src/dec/*.c src/dsp/{alpha_processing,cpu,dec,dec_clip_tables,filters,lossless,rescaler,upsampling,yuv}.c \
     src/utils/{bit_reader_utils,color_cache_utils,filters_utils,huffman_utils,palette,quant_levels_dec_utils,random_utils,rescaler_utils,thread_utils,utils}.c; do
   "$CC" -O2 -pthread -ossys-sjlj -I. -Isrc -c "$f" -o "obj/$(basename "$(dirname "$f")")_$(basename "$f" .c).o" || exit 1
 done && "$AR" rcs "$deps/lib/libwebp.a" obj/*.o \
 && mkdir -p "$deps/include/webp" && install -m 644 src/webp/decode.h src/webp/types.h src/webp/format_constants.h "$deps/include/webp/") || exit 1
# dav1d 1.6.0 (VideoLAN's AV1 decoder; BSD-2-Clause), for AV1 video through FFmpeg's libdav1d decoder: its library's
# C sources compiled here as libwebp's are (no Meson), the bit-depth templates once for 8 and once for 16 bits (10- and
# 12-bit video), no assembly (wasm has none of its own), no logging, its DSP functions trimmed as a release build has
# them; threads as pthreads, though media.c gives it one (FFmpeg's own video decoders get more for large pictures). config.h is what dav1d's Meson would write for this machine.
d1s="$(ns_unpack https://downloads.videolan.org/pub/videolan/dav1d/1.6.0/dav1d-1.6.0.tar.xz bf6e056c1260cd0de03bacc41a49c738809750c7c3544ec2629070dc512562b7 dav1d)"
(cd "$d1s" && mkdir -p obj && {
   for d in ARCH_AARCH64 ARCH_ARM ARCH_LOONGARCH ARCH_LOONGARCH32 ARCH_LOONGARCH64 ARCH_PPC64LE ARCH_RISCV ARCH_RV32 ARCH_RV64 \
       ARCH_X86 ARCH_X86_32 ARCH_X86_64 CONFIG_ASM_DEBUG CONFIG_LOG ENDIANNESS_BIG HAVE_ASM HAVE_AS_FUNC HAVE_DLSYM HAVE_ELF_AUX_INFO \
       HAVE_GETAUXVAL HAVE_IO_H HAVE_MEMALIGN HAVE_PTHREAD_GETAFFINITY_NP HAVE_PTHREAD_NP_H HAVE_PTHREAD_SETAFFINITY_NP \
       HAVE_PTHREAD_SETNAME_NP HAVE_PTHREAD_SET_NAME_NP HAVE_SIGACTION; do echo "#define $d 0"; done
   for d in CONFIG_8BPC CONFIG_16BPC HAVE_ALIGNED_ALLOC HAVE_C11_GENERIC HAVE_CLOCK_GETTIME HAVE_POSIX_MEMALIGN HAVE_SYS_TYPES_H \
       HAVE_UNISTD_H TRIM_DSP_FUNCTIONS; do echo "#define $d 1"; done; } > config.h \
 && printf '#define DAV1D_VERSION "1.6.0"\n' > include/vcs_version.h \
 && dflags="-O2 -pthread -std=c99 -D_GNU_SOURCE -I. -Iinclude/dav1d -Iinclude" \
 && for f in cdf cpu ctx data decode dequant_tables getbits intra_edge itx_1d lf_mask lib log mem msac obu pal picture qm ref \
      refmvs scan tables thread_task warpmv wedge; do "$CC" $dflags -c "src/$f.c" -o "obj/$f.o" || exit 1; done \
 && for b in 8 16; do for f in cdef_apply cdef fg_apply filmgrain ipred_prepare ipred itx lf_apply loopfilter looprestoration \
      lr_apply mc recon; do "$CC" $dflags -DBITDEPTH=$b -c "src/${f}_tmpl.c" -o "obj/${f}_$b.o" || exit 1; done; done \
 && "$AR" rcs "$deps/lib/libdav1d.a" obj/*.o \
 && mkdir -p "$deps/include/dav1d" && install -m 644 include/dav1d/*.h "$deps/include/dav1d/" \
 && printf 'prefix=%s\nName: dav1d\nDescription: AV1 decoder\nVersion: 1.6.0\nLibs: -L%s/lib -ldav1d -pthread\nCflags: -I%s/include\n' \
      "$deps" "$deps" "$deps" > "$deps/lib/pkgconfig/dav1d.pc") || exit 1
# FFmpeg 9.1's libraries (the tarball of toolchains/ports/ffmpeg; LGPL-2.1-or-later: no --enable-gpl, version3 or
# nonfree), for the video and audio elements (media/media.c): only what pages' media need, decoders (H.264, MPEG-4
# Part 2, VP8, VP9, Theora, and AV1 by dav1d above; AAC, MP3, Vorbis, Opus, FLAC, PCM), demuxers (MP4/QuickTime,
# Matroska/WebM, Ogg, MP3, WAV, FLAC, ADTS AAC), their parsers, swscale and swresample; no programs, devices, filters,
# network, encoders, assembly or libraries of others but dav1d (found by pkg-config in $deps alone). Threaded, as
# WebDog is; a video decoder is given one thread, or for a large picture two or four (media.c's video_threads). ADR 0120.
ffs="$(ns_unpack https://ffmpeg.org/releases/ffmpeg-9.1.tar.xz 1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433 ffmpeg)"
(cd "$ffs" && PKG_CONFIG_LIBDIR="$deps/lib/pkgconfig" PKG_CONFIG_PATH= quietly configure.log ./configure --prefix="$deps" --enable-cross-compile --target-os=linux --arch=wasm32 --cpu=generic \
    --cc="$CC" --ar="$AR" --ranlib="$RANLIB" --nm="$WASI_SDK_PATH/bin/llvm-nm" --strip=true --host-cc=gcc --pkg-config=/usr/bin/pkg-config \
    --extra-cflags="-pthread" --optflags=-O2 --extra-ldflags="-pthread" \
    --disable-asm --disable-inline-asm --disable-x86asm --disable-runtime-cpudetect --disable-debug --disable-doc \
    --disable-autodetect --disable-programs --disable-avdevice --disable-avfilter --disable-network --enable-pthreads \
    --disable-iconv --disable-zlib --disable-lzma --disable-bzlib --disable-everything \
    --enable-libdav1d --enable-decoder=h264,mpeg4,vp8,vp9,theora,libdav1d,aac,mp3float,mp3,vorbis,opus,flac,pcm_s16le,pcm_s16be,pcm_s24le,pcm_s32le,pcm_f32le,pcm_u8,pcm_alaw,pcm_mulaw \
    --enable-demuxer=mov,matroska,mp3,ogg,wav,flac,aac \
    --enable-parser=h264,mpeg4video,vp8,vp9,av1,aac,mpegaudio,opus,vorbis,flac \
    --enable-bsf=vp9_superframe_split,aac_adtstoasc --enable-swscale --enable-swresample \
  && for define in 'CONFIG_GPL 0' 'CONFIG_NONFREE 0' 'CONFIG_VERSION3 0' 'CONFIG_H264_DECODER 1' 'CONFIG_VP9_DECODER 1' 'CONFIG_LIBDAV1D_DECODER 1' 'CONFIG_MATROSKA_DEMUXER 1'; do
       grep -q "^#define $define\$" config.h config_components.h || { echo "port: webdog: FFmpeg's configure did not give $define" >&2; exit 1; }
     done \
  && quietly build.log nice make -j"$(nproc)" && quietly install.log make install) || exit 1
fts="$(ns_unpack https://download.savannah.gnu.org/releases/freetype/freetype-2.15.0.tar.gz 9186627467a616d9a9e3e574748ac0c45fa77398e6364edef3041a8ba8d92f64 freetype-brotli)"
(cd "$fts" && CC_BUILD=gcc quietly configure.log ./configure "${host_args[@]}" --prefix="$deps" --enable-static --disable-shared \
    --with-zlib=yes --with-png=yes --without-bzip2 --with-brotli=yes --without-harfbuzz --without-librsvg \
    ZLIB_CFLAGS="-I$dev/include" ZLIB_LIBS="-L$dev/lib -lz" LIBPNG_CFLAGS="-I$sjlj_dev/include" LIBPNG_LIBS="-L$sjlj_dev/lib -L$dev/lib -lpng16 -lz" \
    BROTLI_CFLAGS="-I$deps/include" BROTLI_LIBS="-L$deps/lib -lbrotlidec -lbrotlicommon" CFLAGS="-O2 -pthread -ossys-sjlj" \
  && { grep -q "^#define FT_CONFIG_OPTION_USE_BROTLI" builds/unix/ftoption.h || { echo "port: webdog: FreeType's configure left out Brotli" >&2; exit 1; }; } \
  && quietly build.log nice make -j"$(nproc)" && quietly install.log make install \
  && rm -f "$deps/lib/pkgconfig/freetype2.pc") || exit 1
# WebDog's drawing layer (paint/: groups with their own alpha, rounded shapes, shadows, filters and masks) is drawn
# with PlutoVG, and SVG with LunaSVG on it (both by Samuel Ugochukwu, MIT; LunaSVG 3.5.0 carries PlutoVG 1.3 in its
# tarball). PlutoVG's rasteriser and stroker come from FreeType's (FreeType's licence, which offers the GPL-2.0, as
# FreeType itself is used here). No threads, no SIMD, no JIT; its font cache's loading from files is left out.
lsv="$ports/lunasvg-3.5.0.tar.gz"
[ -f "$lsv" ] || curl -fsSL -o "$lsv" https://github.com/sammycage/lunasvg/archive/refs/tags/v3.5.0.tar.gz
lsrc="$(ns_unpack "$lsv" 1abf1472ee6c4d19797916e8cc3c2e4b628e0d81178ffac60bdb0d457e32c690 lunasvg)"
(cd "$lsrc" && mkdir -p obj && for f in plutovg/source/*.c; do
   "$CC" -O2 -pthread -ossys-sjlj -DPLUTOVG_BUILD -DPLUTOVG_BUILD_STATIC -DPLUTOVG_DISABLE_FONT_FACE_CACHE_LOAD -Iplutovg/include \
     -c "$f" -o "obj/$(basename "$f" .c).o" || exit 1
 done && for f in source/*.cpp; do
   "$repo/toolchains/musl/ossys-c++" -O2 -pthread -std=c++17 -DLUNASVG_BUILD -DLUNASVG_BUILD_STATIC -DPLUTOVG_BUILD_STATIC \
     -Iinclude -Iplutovg/include -c "$f" -o "obj/$(basename "$f" .cpp).o" || exit 1
 done && "$AR" rcs "$deps/lib/libplutovg.a" obj/plutovg-*.o \
 && "$AR" rcs "$deps/lib/liblunasvg.a" obj/graphics.o obj/lunasvg.o obj/svg*.o \
 && install -m 644 plutovg/include/plutovg.h include/lunasvg.h "$deps/include/") || exit 1
"$repo/toolchains/musl/ossys-c++" -O2 -pthread -std=c++17 -Wall -Werror -DPLUTOVG_BUILD_STATIC -DLUNASVG_BUILD_STATIC -I"$deps/include" \
  -c "$here/paint/paint_svg.cpp" -o "$work/paint_svg.o" || exit 1
# Text (text/: wd_text.c, OSSys's own) is shaped by HarfBuzz 15.2.0 (the "Old MIT" licence), built here as one unit,
# as small as it goes: its own Unicode functions and OpenType font functions over the tables FreeType reads, no
# ICU, GLib, Graphite or FreeType of its own, no AAT, legacy 'kern' tables, fallback shaping, variations,
# vertical text, colour, drawing or subsetting (HB_LEAN, HB_MINI), and no threads of its own (WebDog shapes on
# one). wd_text.c also has the bidirectional algorithm and the faces characters a face lacks are drawn from.
hbs="$(ns_unpack https://github.com/harfbuzz/harfbuzz/releases/download/15.2.0/harfbuzz-15.2.0.tar.xz e2ec49090744383cdbe7df808c1cedaafba06a97be8dc4211fe546ba585f12cb harfbuzz)"
"$repo/toolchains/musl/ossys-c++" -O2 -pthread -fno-exceptions -fno-rtti -fno-threadsafe-statics -DHB_LEAN -DHB_MINI -DHB_NO_MT \
  -c "$hbs/src/harfbuzz.cc" -o "$work/harfbuzz.o" || exit 1
"$CC" -O2 -pthread -ossys-sjlj -Wall -Werror -I"$deps/include/freetype2" -I"$hbs/src" -c "$here/text/wd_text.c" -o "$work/wd_text.o" || exit 1
# The browser's own video decoder in place of libavcodec's, where WebDog is started with OSSYS_WEBCODECS=1 (ADR 0158),
# or its choice experimental_browser_video_decoder is 1 (not set as shipped: Configure's tick then decides, on unless unticked, as OSSYS_WEBCODECS=auto; patches/web...zvdec.patch, the last of the
# web patches: the option, and in the front end's main, once the Choices and the command line are read, the program
# started again with the variable set, since a process has the decoder only from its start):
# the base's toolchains/ports/common/vdec_lavc.c (BSD-3-Clause; libavcodec's public interface in, ossys/vdec.h out),
# which media.c gives its video packets to. FFmpeg's libraries are not changed.
"$CC" -O2 -pthread -ossys-sjlj -Wall -Werror -I"$deps/include" -I"$repo/packages/c/include" -c "$repo/toolchains/ports/common/vdec_lavc.c" -o "$work/vdec_lavc.o" || exit 1

# What pkg-config finds for NetSurf: these, the libraries built here, and nothing of the build machine's.
pc() { printf 'prefix=%s\nName: %s\nDescription: %s\nVersion: %s\nLibs: %s\nCflags: %s\n' "$2" "$1" "$1" "$3" "$4" "$5" > "$work/pc/$1.pc"; }
pc sdl "$dev" 2.32.10 "-L$dev/lib -lSDL2 -lm" "-I$dev/include/SDL2 -D_REENTRANT"
pc zlib "$dev" 1.4 "-L$dev/lib -lz" "-I$dev/include"
pc openssl "$dev" 3.5.9 "-L$dev/lib -lssl -lcrypto" "-I$dev/include"
pc libpng "$sjlj_dev" 1.6.59 "-L$sjlj_dev/lib -lpng16 -L$dev/lib -lz" "-I$sjlj_dev/include"
pc freetype2 "$deps" 26.4.20 "-L$deps/lib -lfreetype -lbrotlidec -lbrotlicommon -L$sjlj_dev/lib -lpng16 -L$dev/lib -lz" "-I$deps/include/freetype2"
pc libwebp "$deps" 1.6.0 "-L$deps/lib -lwebp -pthread" "-I$deps/include"
cat > "$work/pkg-config" <<EOT
#!/bin/sh
PKG_CONFIG_LIBDIR='$deps/lib/pkgconfig:$work/pc' PKG_CONFIG_PATH= exec /usr/bin/pkg-config "\$@"
EOT
chmod +x "$work/pkg-config"

# The NetSurf libraries (libs.sh), libnsfb with our SDL 2 surface, and nsgenbind for the build machine.
src="$(ns_source webdog)"
cp "$here/nsfb-sdl2.c" "$src/libnsfb/src/surface/sdl.c"
cp "$work/pc/sdl.pc" "$deps/lib/pkgconfig/sdl.pc"
(cd "$src/libdom" && for f in "$here"/patches/libdom-*.patch; do patch -p1 -s < "$f" || exit 1; done) || exit 1
(cd "$src/libcss" && for f in "$here"/patches/libcss-*.patch; do patch -p1 -s < "$f" || exit 1; done) || exit 1
(cd "$src/libsvgtiny" && for f in "$here"/patches/libsvgtiny-*.patch; do patch -p1 -s < "$f" || exit 1; done) || exit 1
(cd "$src/libhubbub" && for f in "$here"/patches/libhubbub-*.patch; do patch -p1 -s < "$f" || exit 1; done) || exit 1
ns_libs "$src" "$deps" "-pthread" libnslog libwapcaplet libparserutils libcss libhubbub libdom libnsbmp libnsgif \
  libnsutils libutf8proc libnspsl libsvgtiny librosprite libnsfb
grep -q 'SDL_GetWindowSurface' "$src/libnsfb/src/surface/sdl.c" && "$WASI_SDK_PATH/bin/llvm-nm" "$deps/lib/libnsfb.a" | grep sdl_register_surface >/dev/null \
  || { echo "port: webdog: libnsfb was built without its SDL surface" >&2; exit 1; }
# (NetSurf links libnsfb whole, for its surfaces' constructors: SDL is named apart, below, not pulled in whole with it.)
sed -i 's/^Requires: sdl$/Requires.private: sdl/' "$deps/lib/pkgconfig/libnsfb.pc"
# QuickJS-ng, threaded, as a library (libqjs.a, quickjs.h).
# (Workers: qjs-regexp-ref.patch, a regular expression counted among the objects read back, applied with qjs-diag.patch;
# qjs-trace.patch: a hook told of every value thrown, for WEBDOG_TRACE.)
cat "$here/patches/qjs-diag.patch" "$here/patches/qjs-regexp-ref.patch" "$here/patches/qjs-trace.patch" > "$deps/qjs.patch"
qsrc="$(ns_quickjs "$deps" "-pthread -DNDEBUG" "$deps/qjs.patch")" || exit 1
# Its qjsc for the build machine (one for each release): ossys.js goes into the program as bytecode, which each
# page reads instead of compiling the source (patches/quickjs.patch).
qjsc="$ns_host/bin/qjsc-$(basename "$ns_qjs_url" .tar.gz)"
[ -x "$qjsc" ] || (cd "$qsrc" && mkdir -p "$ns_host/bin" && quietly "$work/qjsc.log" gcc -O2 -w -D_GNU_SOURCE -DQJS_BUILD_LIBC \
  -o "$qjsc" qjsc.c quickjs.c dtoa.c libregexp.c libunicode.c quickjs-libc.c -lm -lpthread -ldl) || exit 1
# (nsgenbind's generated getters gave a string's length in characters as its length in bytes: text that is not
# ASCII was cut short.)
sed -i 's|"\\t\\t\\tdom_string_length(str));\\n"|"\\t\\t\\tdom_string_byte_length(str));\\n"|' "$src/nsgenbind/src/duk-libdom-generated.c"
grep -q 'dom_string_byte_length(str)' "$src/nsgenbind/src/duk-libdom-generated.c" || { echo "port: webdog: nsgenbind's string lengths were not set" >&2; exit 1; }
(cd "$src/nsgenbind" && quietly build.log make install CC=gcc PREFIX="$ns_host" NSSHARED="$src/buildsystem" Q= VARIANT=release) || exit 1

# Intl: ICU's data for it, as a file (the tools of toolchains/ports/icu's build-machine ICU, over the data sources
# that recipe unpacked), and intl.c, intl_zone.cc and ICU's stub data compiled, linked into the program below.
icusrc="$ports/icu4c-79.1-sources/source" icuhost="$ports/icu-host"
iw="$work/intl"
mkdir -p "$iw/out" "$iw/tmp"
# (genrb compiles each collation tailoring against the root collator, ucadata.icu, which it looks for as
# <-i directory>/icudt79l/coll/: the build machine's own data has no collation, so out/icudt79l is out itself.
# Without it the tailorings come out empty, with a warning, and sv, de-u-co-phonebk and the like sort as root.)
ln -sfn . "$iw/out/icudt79l"
[ -f "$icusrc/data/locales/root.txt" ] && [ -x "$icuhost/bin/pkgdata" ] || { echo "port: webdog: ICU's data sources or tools are missing (toolchains/ports/icu)" >&2; exit 1; }
(cd "$icusrc/python" && LD_LIBRARY_PATH="$icuhost/lib" quietly "$work/icu-data.log" python3 -m icutools.databuilder --mode unix-exec \
  --src_dir "$icusrc/data" --filter_file "$here/intl/icu-filter.json" --out_dir "$iw/out" --tmp_dir "$iw/tmp" --tool_dir "$icuhost/bin") || exit 1
(cd "$iw" && LD_LIBRARY_PATH="$icuhost/lib" quietly "$work/icu-pkgdata.log" "$icuhost/bin/pkgdata" -m common -p icudt79l -c \
  -O "$icuhost/data/icupkg.inc" -s "$iw/out" -d "$iw/tmp" "$iw/tmp/icudata.lst") || exit 1
[ -f "$iw/tmp/icudt79l.dat" ] || { echo "port: webdog: ICU's data file was not made" >&2; exit 1; }
node --input-type=module -e '
const { ZONES } = await import(process.argv[1]);
const rows = Object.entries(ZONES).map(([name, rule]) => `\t{ ${JSON.stringify(rule)}, ${JSON.stringify(name)} },`);
console.log("/* Made by components/webdog/ports/webdog/build.sh from packages/desktop/src/zones.ts: a rule, then its zone. */");
console.log(`static const struct { const char *rule; const char *name; } intl_zones[] = {\n${rows.join("\n")}\n};`);
' "$repo/packages/desktop/src/zones.ts" > "$iw/intl-zones.h" || exit 1
"$qjsc" -C -s -n intl.js -N intl_js -o "$iw/intl.js.inc" "$here/intl/intl.js" || exit 1
"$CC" -O2 -pthread -ossys-sjlj -Wall -Werror -I"$deps/include" -I"$dev/include" -I"$iw" -c "$here/intl/intl.c" -o "$iw/intl.o" || exit 1
"$repo/toolchains/musl/ossys-c++" -O2 -pthread -Wall -Werror -I"$dev/include" -c "$here/intl/intl_zone.cc" -o "$iw/intl_zone.o" || exit 1
"$repo/toolchains/musl/ossys-c++" -O2 -pthread -I"$icusrc/common" -c "$icusrc/stubdata/stubdata.cpp" -o "$iw/stubdata.o" || exit 1

# NetSurf itself.
cd "$src/netsurf"
for f in "$here"/patches/*.patch; do
  case "$f" in */libdom-*|*/libcss-*|*/libsvgtiny-*|*/libhubbub-*|*/qjs-*) continue ;; esac
  patch -p1 -s < "$f" || exit 1
done
cp "$here"/quickjs/* content/handlers/javascript/duktape/
# (binary.js, Blob and what goes with it, is one source for the page and for a worker's scope: it replaces the line
# "//@include binary.js" in each of ossys.js and worker.js.)
inc() { awk -v f="$here/quickjs/binary.js" '$0 == "//@include binary.js" { while ((getline l < f) > 0) print l; next } { print }' "$1" > "$2"; }
inc "$here/quickjs/ossys.js" content/handlers/javascript/duktape/ossys.js
inc "$here/quickjs/worker.js" "$work/worker.js"
# (Workers: worker.js, a worker's global scope, as bytecode for worker.c, which ossys_native.c includes.)
"$qjsc" -C -s -n worker.js -N worker_js -o content/handlers/javascript/duktape/worker.js.inc "$work/worker.js" || exit 1
cp "$here"/shadow/* content/handlers/html/
cp "$here"/css/* content/handlers/html/
cp "$here"/input/* content/handlers/html/
cp "$here"/state/* content/handlers/html/
cp "$here"/paint/fb_paint.c "$here"/paint/fb_paint.h frontends/framebuffer/
cp "$here"/paint/html_paint.c "$here"/paint/html_paint.h "$here"/paint/html_layer.c "$here"/paint/html_layer.h content/handlers/html/
cp "$here"/paint/plot_paint.h "$here"/paint/paint_svg.h include/netsurf/
# (canvas: the 2D context, patches/webzzcanvas.patch)
cp "$here"/paint/canvas2d.c "$here"/paint/canvas_text.c "$here"/paint/image_load.c content/handlers/javascript/duktape/
cp "$here"/paint/canvas2d.h "$here"/paint/image_load.h include/netsurf/
# (responsive images: which picture an img shows, patches/webzzzzsrcset.patch)
cp "$here"/img/* content/handlers/html/
cp "$here"/text/wd_text.h "$here"/text/wd_line.h frontends/framebuffer/
cp "$here"/text/wd_line.h content/handlers/html/
# (video and audio: patches/webzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzmedia.patch, over FFmpeg's libraries built above)
cp "$here"/media/* "$repo/toolchains/ports/common/vdec_lavc.h" content/handlers/html/
# (player pages, about:youtube/<id>: patches/webzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzembed.patch)
cp "$here"/embed/* desktop/
# (the addresses visited and the address bar's list: patches/webzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzvisited.patch)
cp "$here"/visited/* frontends/framebuffer/
# A script (one run of a script, handler or timer) is stopped after 5 s, not upstream's 10: a page whose scripts
# never finish holds the browser up for half as long.
sed -i 's|^#define JS_EXEC_TIMEOUT_MS 10000 .*|#define JS_EXEC_TIMEOUT_MS 5000 /* 5 seconds (OSSys) */|' content/handlers/javascript/duktape/dukky.c
grep -q 'JS_EXEC_TIMEOUT_MS 5000' content/handlers/javascript/duktape/dukky.c || { echo "port: webdog: the script timeout was not set" >&2; exit 1; }
# Cookies are kept in ~/.webdog, where its Choices are looked for (NETSURF_FB_RESPATH below), not ~/.netsurf.
sed -i 's|"~/.netsurf/Cookies"|"~/.webdog/Cookies"|g' frontends/framebuffer/gui.c
[ "$(grep -c '"~/.webdog/Cookies"' frontends/framebuffer/gui.c)" = 2 ] || { echo "port: webdog: the cookie file was not named" >&2; exit 1; }
# The titles of the about: pages the user opens from the home page name WebDog.
sed -i 's|List of NetSurf pages|List of WebDog pages|g' content/fetchers/about/about.c
sed -i 's|NetSurf Browser Certificate Viewer|WebDog Certificate Viewer|' content/fetchers/about/certificate.c
sed -i 's|NetSurf Browser Config|WebDog Config|g' content/fetchers/about/config.c
[ "$(cat content/fetchers/about/about.c content/fetchers/about/certificate.c content/fetchers/about/config.c | grep -c WebDog)" = 5 ] \
  || { echo "port: webdog: the about: pages' titles were not set" >&2; exit 1; }
appdir='/apps/Internet/!WebDog'
cat > Makefile.config <<EOT
# Written by components/webdog/ports/webdog/build.sh.
override NETSURF_FB_FRONTEND := sdl
override NETSURF_FB_FONTLIB := freetype
override NETSURF_USE_DUKTAPE := NO
override NETSURF_USE_QUICKJS := YES
override NETSURF_USE_CURL := YES
override NETSURF_USE_OPENSSL := YES
override NETSURF_USE_JPEG := YES
override NETSURF_USE_PNG := YES
override NETSURF_USE_NSSVG := YES
override NETSURF_USE_ROSPRITE := YES
override NETSURF_USE_WEBP := YES
override NETSURF_USE_JPEGXL := NO
override NETSURF_USE_VIDEO := NO
override NETSURF_USE_HARU_PDF := NO
override NETSURF_STRIP_BINARY := NO
override NETSURF_HOMEPAGE := "file://$appdir/Resources/home.html"
override NETSURF_FB_RESPATH := \$\${HOME}/.webdog/:\$\${APP}/Resources:$appdir/Resources
override NETSURF_FB_FONTPATH := /usr/share/fonts/dejavu:\$\${APP}/Fonts:$appdir/Fonts
override NETSURF_FB_FONT_SERIF := DejaVuSerif.ttf
override NETSURF_FB_FONT_SERIF_BOLD := DejaVuSerif-Bold.ttf
override NETSURF_FB_FONT_CURSIVE := DejaVuSans.ttf
override NETSURF_FB_FONT_FANTASY := DejaVuSans.ttf
override NETSURF_FRAMEBUFFER_RESOURCES := $appdir/Resources
# The User-Agent: NetSurf's, with WebDog's token after it.
override NETSURF_UA_FORMAT_STRING := "Mozilla/5.0 (%s) NetSurf/%d.%d WebDog/$webdog_version"
EOT
cat > "$work/cc" <<EOT
#!/bin/sh
exec $CC -pthread -ossys-sjlj "\$@"
EOT
chmod +x "$work/cc"
# (CFLAGS and LDFLAGS from the environment, which NetSurf's Makefile adds to its own.)
CFLAGS="-I$deps/include -I$repo/packages/c/include ${WEBDOG_VALIDATE:+-DWEBDOG_VALIDATE=1}" LDFLAGS="$iw/intl.o $iw/intl_zone.o $iw/stubdata.o $work/paint_svg.o $work/wd_text.o $work/vdec_lavc.o $work/harfbuzz.o -L$deps/lib -L$sjlj_dev/lib -L$dev/lib -lavformat -lavcodec -ldav1d -lswscale -lswresample -lavutil -lSDL2 -llunasvg -lplutovg -licui18n -licuuc -lc++ -lc++abi" \
quietly "$work/netsurf.log" nice make -j"$(nproc)" TARGET=framebuffer CC="$work/cc" BUILD_CC=gcc \
  BUILD_CFLAGS="-O2 -w -I$ns_host/include" BUILD_LDFLAGS="-L$ns_host/lib" BUILD_LIBPNG_LDFLAGS="-lpng16 -lz -lm" \
  PKG_CONFIG="$work/pkg-config" QJSC="$qjsc" Q= V=1
[ -f nsfb ] || { echo "port: webdog: no program was made" >&2; exit 1; }

# The application: the program, NetSurf's resources (Messages and its style sheets and pages), ours (the home
# page and the Choices), and the fonts the image lacks.
rm -rf "$app" && mkdir -p "$app/Resources" "$app/Fonts"
cp nsfb "$work/webdog"
finish
res=frontends/framebuffer/res
for f in adblock.css credits.html default.css internal.css licence.html netsurf.png quirks.css welcome.html favicon.png; do
  install -m 644 "$(readlink -f "$res/$f")" "$app/Resources/$f"
done
install -m 644 "$(readlink -f "$res/en/Messages" 2>/dev/null || readlink -f "$res/Messages")" "$app/Resources/Messages"
# What it says to the user in its own name (its error page, running out of memory, a certificate refused, an
# option needing a restart) names WebDog; the Messages file is gzipped, a key:value a line.
python3 -I - "$app/Resources/Messages" <<'MSG'
import gzip, sys
path = sys.argv[1]
with open(path, "rb") as f:
    data = f.read()
packed = data[:2] == b"\x1f\x8b"
lines = (gzip.decompress(data) if packed else data).split(b"\n")
keys = {b"ErrorPage", b"NoMemory", b"URIError", b"SSLError", b"NeedRestart"}
done = set()
for i, line in enumerate(lines):
    key, sep, value = line.partition(b":")
    if sep and key in keys and b"NetSurf" in value:
        lines[i] = key + b":" + value.replace(b"NetSurf", b"WebDog")
        done.add(key)
if done != keys:
    sys.exit(f"port: webdog: Messages is not as expected (missing {sorted(keys - done)})")
out = b"\n".join(lines)
with open(path, "wb") as f:
    f.write(gzip.compress(out, mtime=0) if packed else out)
MSG
# (A template's children are its content, never shown: ossys.js moves them out of the tree when a script asks for
# them, and this keeps those no script asked for from being shown.)
printf '\n/* OSSys */\ntemplate { display: none; }\n' >> "$app/Resources/default.css"
install -m 644 -t "$app/Resources" "$here"/resources/*
install -m 644 "$iw/tmp/icudt79l.dat" "$app/Resources/icudt79l.dat"
sed -i "s|@WEBDOG_VERSION@|$webdog_version|g" "$app/Resources/home.html"
# The About page (about:credits) says first what WebDog is, then gives NetSurf's own credits as they are.
python3 -I - "$app/Resources/credits.html" "$webdog_version" "$ns_version" <<'PY'
import sys
path, version, ns = sys.argv[1:]
with open(path, "rb") as f:
    page = f.read()
title, body = b"<title>NetSurf | About Credits</title>", b'<body class="ns-even-bg ns-even-fg ns-border">\n'
if page.count(title) != 1 or page.count(body) != 1:
    sys.exit("port: webdog: credits.html is not as expected")
about = f"""
<h1 class="ns-border">About WebDog</h1>

<p>WebDog {version}, the web browser of OSSys.</p>

<p>WebDog is based on NetSurf {ns}, (c) the NetSurf developers, GPL-2.0. It is NetSurf with OSSys's changes
(JavaScript on QuickJS-ng, custom elements and shadow trees, CSS Grid, transforms, web fonts, transitions and
animations, and more), which the NetSurf developers have neither made nor seen: please report WebDog's faults
to OSSys, not to them.</p>

<p>WebDog is free software: you can redistribute it and/or modify it under the terms of the GNU General
Public License, version 2 (<a href="about:licence">the licence</a>). The licences of the libraries in it, the
list of the files OSSys changed and where the complete source is are in
<a href="file:///usr/share/doc/webdog/">/usr/share/doc/webdog</a>.</p>

<p>The NetSurf developers' own credits follow.</p>
""".encode()
page = page.replace(title, b"<title>WebDog | About</title>").replace(body, body + about)
with open(path, "wb") as f:
    f.write(page)
PY
font="$ports/dejavu-fonts-ttf-2.37.tar.bz2"
[ -f "$font" ] || curl -fsSL -o "$font" https://github.com/dejavu-fonts/dejavu-fonts/releases/download/version_2_37/dejavu-fonts-ttf-2.37.tar.bz2
echo "fa9ca4d13871dd122f61258a80d01751d603b4d3ee14095d65453b4e846e17d7  $font" | sha256sum -c - >/dev/null
python3 -I - "$font" "$app/Fonts" <<'PY'
import sys, tarfile, os
names = {"DejaVuSerif.ttf", "DejaVuSerif-Bold.ttf", "DejaVuSans-Oblique.ttf", "DejaVuSans-BoldOblique.ttf", "LICENSE"}
with tarfile.open(sys.argv[1]) as t:
    for m in t.getmembers():
        if os.path.basename(m.name) in names and m.isfile():
            with open(os.path.join(sys.argv[2], os.path.basename(m.name)), "wb") as f:
                f.write(t.extractfile(m).read())
PY
[ -f "$app/Fonts/DejaVuSerif.ttf" ] || { echo "port: webdog: the DejaVu fonts are not in the tarball as expected" >&2; exit 1; }

# The licences, and where the source is.
rm -rf "$doc" && mkdir -p "$doc/ossys" "$doc/libraries"
install -m 644 COPYING "$doc/COPYING"
install -m 644 -t "$doc/ossys" "$here/nsfb-sdl2.c" "$here"/patches/*.patch "$here"/quickjs/* "$here"/shadow/* "$here"/css/* "$here"/input/* "$here"/paint/* "$here"/state/* "$here"/img/* "$here"/text/* "$here"/media/* "$here"/embed/* "$here"/visited/* "$here"/intl/* "$sjlj_c" "$repo/toolchains/ports/common/vdec_lavc.c" "$repo/toolchains/ports/common/vdec_lavc.h"
for l in libnslog libwapcaplet libparserutils libcss libhubbub libdom libnsbmp libnsgif libnsutils libutf8proc libnspsl \
  libsvgtiny librosprite libnsfb; do
  [ -f "$src/$l/COPYING" ] && install -m 644 "$src/$l/COPYING" "$doc/libraries/$l.COPYING"
  [ -f "$src/$l/LICENSE.md" ] && install -m 644 "$src/$l/LICENSE.md" "$doc/libraries/$l.LICENSE.md"
done
install -m 644 "$deps/share/expat.COPYING" "$doc/libraries/expat.COPYING"
install -m 644 "$cs/COPYING" "$doc/libraries/curl.COPYING"
install -m 644 "$js/README" "$doc/libraries/libjpeg.README"
install -m 644 "$qsrc/LICENSE" "$doc/libraries/quickjs-ng.LICENSE"
install -m 644 "$bs/LICENSE" "$doc/libraries/brotli.LICENSE"
install -m 644 "$lw/COPYING" "$doc/libraries/libwebp.COPYING"
install -m 644 "$fts/LICENSE.TXT" "$doc/libraries/freetype.LICENSE.TXT"
install -m 644 "$fts/docs/FTL.TXT" "$doc/libraries/freetype.FTL.TXT"
install -m 644 "$lsrc/LICENSE" "$doc/libraries/lunasvg.LICENSE"
install -m 644 "$hbs/COPYING" "$doc/libraries/harfbuzz.COPYING"
install -m 644 "$ffs/COPYING.LGPLv2.1" "$doc/libraries/ffmpeg.COPYING.LGPLv2.1"
install -m 644 "$ffs/LICENSE.md" "$doc/libraries/ffmpeg.LICENSE.md"
install -m 644 "$d1s/COPYING" "$doc/libraries/dav1d.COPYING"
install -m 644 "$lsrc/plutovg/LICENSE" "$doc/libraries/plutovg.LICENSE"
install -m 644 "$lsrc/plutovg/source/FTL.TXT" "$doc/libraries/plutovg.FTL.TXT"
install -m 644 "$dev/share/doc/icu/LICENSE" "$doc/libraries/icu.LICENSE"
install -m 644 "$ports/llvm-project-23.1.0.src/LICENSE.TXT" "$doc/libraries/libcxx.LICENSE.TXT"
cat > "$doc/SOURCE" <<EOT
WebDog $webdog_version, OSSys's web browser: /apps/Internet/!WebDog/!RunImage (NetSurf's framebuffer
front end). WebDog is NetSurf $ns_version (https://www.netsurf-browser.org/, (c) the NetSurf developers)
with the changes listed below, made for OSSys; the NetSurf developers have neither made nor seen them.
CHANGES here lists every file they change.

WebDog is free software under the GNU General Public License, version 2 (COPYING here), as NetSurf is;
its libraries are under the MIT licence (libraries/). You may have the complete source of this program:

  NetSurf's release:  $ns_url
                      SHA-256 $ns_sha
                      (the browser and its libraries, released together)
  OSSys's changes:    ossys/framebuffer-ossys.patch (applied with patch -p1 in netsurf/): the
                      desktop's pointer shapes and clipboard, downloads, a log file, and the
                      console of pages' scripts written to it;
                      ossys/framebuffer-urlbar.patch (in netsurf/): the address bar's
                      text has a selection (a double or triple click or Ctrl-A selects
                      it all; typing or Ctrl-V replaces it, Backspace or Delete clears
                      it, Ctrl-C and Ctrl-X copy it to the desktop's clipboard), drawn
                      in the desktop theme's highlight colours;
                      ossys/quickjs.patch (in netsurf/): JavaScript on QuickJS-ng under the
                      existing bindings (NETSURF_USE_QUICKJS), with the new files
                      ossys/duk_quickjs.c and .h (Duktape's API on QuickJS), ossys/ossys.js and
                      ossys/ossys_native.c and .h (what pages need that the bindings lack),
                      copied into content/handlers/javascript/duktape/ (ossys.js goes into the
                      program as bytecode, made by QuickJS-ng's own qjsc of the same release);
                      ossys/worker.c and ossys/worker.js, dedicated workers (each a QuickJS
                      runtime on a thread of its own; worker.js as bytecode), included by
                      ossys_native.c and copied with it;
                      ossys/dom-changes.patch (in netsurf/): the box tree built again when
                      scripts change the DOM, a page's iframes and a frameset's frames
                      kept across it, pictures arriving for the new tree while it is built
                      given no place until it is laid out, and DOMContentLoaded fired;
                      ossys/libdom-class-cache.patch (in libdom/): the class cache follows a
                      changed class attribute;
                      ossys/libdom-event-dispatch.patch (in libdom/): a target's listeners
                      called once, and events that do not bubble kept from its ancestors;
                      ossys/scripts-modules.patch (in netsurf/): module scripts (with the
                      module loader in ossys_native.c), import maps, nomodule, load and error
                      events at script elements, document.currentScript, the order of
                      scripts made by scripts, DOMContentLoaded fired once (ossys/
                      ossys_scripts.h is their interface);
                      ossys/scripts-geometry.patch (in netsurf/): the layout brought up to
                      date when a script asks where things are, and the window's scroll as
                      a script set it;
                      ossys/webcomponents.patch (in netsurf/): custom elements told of as they
                      are put into the tree, taken out and changed, and shadow trees shown
                      and styled (with the new files ossys/shadow.c and .h, copied into
                      content/handlers/html/);
                      ossys/libcss-defined.patch (in libcss/): the :defined pseudo-class;
                      ossys/libdom-parser-names.patch (in libdom/): attributes the HTML
                      parser makes kept whatever their names (as "@click");
                      ossys/libcss-webcss.patch (in libcss/): custom properties and var(),
                      gradients, row-gap and gap, :is(), :where(), :not() with lists,
                      :has(), calc() and its relatives (with the new file src/select/
                      calc.c for those of mixed units), aspect-ratio, object-fit,
                      transform, transform-origin, font-display, unicode-range and
                      weight ranges in @font-face, vh and vw, and the flex shorthand;
                      ossys/libcss-webgrid.patch (in libcss/): CSS Grid's properties
                      (grid-template-columns, -rows and -areas, grid-auto-columns,
                      -rows and -flow, grid-row-start and the other lines,
                      justify-items, justify-self, and the shorthands grid,
                      grid-template, grid-area, grid-row, grid-column, place-items,
                      place-self, place-content, grid-gap), start and end among
                      align-* and justify-content's values, and the text values of
                      transform and grid let go with their style;
                      ossys/webcss.patch (in netsurf/): gradients drawn, flexbox's gaps,
                      justify-content and align-content, position: sticky, :has()'s look
                      at an element's descendants, calc() of mixed units at layout,
                      aspect-ratio, object-fit, transforms (drawn, and what is under the
                      pointer), and web fonts (with the new files ossys/gradient.c and
                      .h, ossys/transform.c and .h and ossys/webfont.c and .h, copied
                      into content/handlers/html/);
                      ossys/webgrid.patch (in netsurf/): grid containers laid out (with
                      the new files ossys/layout_grid.c and .h, copied into
                      content/handlers/html/);
                      ossys/webstrings.patch (in netsurf/): the bindings give scripts a
                      string's length in bytes, not characters (text that is not ASCII was
                      cut short), as nsgenbind's generated getters now do too (the recipe
                      changes nsgenbind's src/duk-libdom-generated.c, a build tool);
                      ossys/webstyles.patch (in netsurf/): style sheets changed, added or
                      removed by scripts after the page was laid out take effect;
                      ossys/websubresources.patch (in netsurf/): a link element hears load
                      or error when its style sheet has come or failed, and an element's
                      onerror is set and read as its other event handlers are;
                      ossys/libcss-webtransitions.patch (in libcss/): transition-* and
                      animation-* and their shorthands, @keyframes (and
                      @-webkit-keyframes), the prefers-reduced-motion media feature,
                      and styles of the caller's own for animated values;
                      ossys/webtransitions.patch (in netsurf/): transitions and
                      animations run (with the new files ossys/anim.c and .h, copied
                      into content/handlers/html/), and opacity drawn;
                      ossys/webrequests.patch (in netsurf/): the curl fetcher makes
                      requests of any method (PUT, DELETE, PATCH, OPTIONS, HEAD), for
                      scripts' requests and their CORS preflights;
                      ossys/webwhatchanged.patch (in netsurf/): after a script changes the
                      DOM, only the part of the box tree the change touches built again
                      where it can be told apart (an element's boxes and what is under
                      them), laid out with the page and drawn again where it was and is
                      (with the new files ossys/restyle.c and .h, copied into
                      content/handlers/html/); an empty text node no longer stops
                      :empty from matching;
                      ossys/libcss-webwhatchanged.patch (in libcss/): what selectors
                      with a sibling combinator test before it, and what :has()'s
                      selectors test, kept with each sheet and told to the program;
                      ossys/webdrawing.patch (in netsurf/): paths drawn (SVG), filled and
                      stroked with smoothed edges, colours with alpha mixed with what is
                      under them, and an SVG's shapes drawn once at each reformat;
                      ossys/libsvgtiny-paint.patch (in libsvgtiny/): fill-rule,
                      stroke-linecap, the opacities, color and currentColor, colours with
                      alpha, unrounded stroke widths, preserveAspectRatio, and what has a
                      mask, a clipping path or a filter left out;
                      ossys/webpages.patch (in netsurf/): inline SVG drawn as a picture of
                      its own, a block picture's width from its height and proportions,
                      and a page no longer "Fetching" for ever after its box tree was built
                      again;
                      ossys/libcss-webxrules.patch (in libcss/): @layer, @supports,
                      @property, at-rules inside @media and one another, inset and its
                      logical forms, and pseudo-classes and pseudo-elements that never
                      match here kept from making a rule invalid;
                      ossys/webuserinput.patch (in netsurf/): the user's pointer and
                      keyboard as DOM events (MouseEvent, PointerEvent, KeyboardEvent,
                      InputEvent, change, focus and blur; keyup from the front end),
                      a script's preventDefault honoured, a text field keeping the
                      keyboard when the box tree is built again, and a text field's
                      value attribute no longer having it built again and again (with
                      the new files ossys/webinput.c and .h, copied into
                      content/handlers/html/);
                      ossys/webxmotion.patch (in netsurf/): pages' prefers-reduced-motion
                      follows the desktop's setting (read through OSSys's C bindings,
                      packages/c, BSD-3-Clause, whose runtime is in SDL's library), at the
                      start and whenever the window takes the keyboard, styles then
                      selected again and matchMedia's lists told;
                      ossys/webxscale.patch (in netsurf/): on a dense screen pages are
                      drawn at the screen's density (laid out as before, drawn finer)
                      and the toolbar, scroll bars and their pictures made as much larger;
                      ossys/webzpaint.patch (in netsurf/): a drawing layer under the
                      painter (the new files ossys/fb_paint.c and .h, copied into
                      frontends/framebuffer/, ossys/html_paint.c and .h into
                      content/handlers/html/, ossys/plot_paint.h and paint_svg.h into
                      include/netsurf/, and ossys/paint_svg.cpp, compiled and linked in):
                      opacity, transforms, filter, mask-image and clip-path drawn as groups
                      of their own (which undoes webcss.patch's and webtransitions.patch's
                      drawing of transformed and translucent boxes twice, on black and on
                      white), rounded corners, box and text shadows, object-position, and
                      SVG drawn by LunaSVG in place of libsvgtiny;
                      ossys/libcss-webzpaint.patch (in libcss/): border-radius and its
                      longhands, box-shadow, text-shadow, filter, mask-image, mask-size,
                      mask-position, mask-repeat and mask (and their -webkit- forms),
                      clip-path and object-position;
                      ossys/webztext.patch (in netsurf/): text shaped by HarfBuzz, put in
                      order by the bidirectional algorithm (a line's boxes too), and
                      characters a face lacks drawn from another installed face (the new
                      file ossys/wd_text.c, compiled and linked in, with ossys/wd_text.h and
                      wd_line.h, copied into frontends/framebuffer/ and content/handlers/html/),
                      the direction of dir="rtl" and dir="ltr";
                      ossys/webzzlayer.patch (in netsurf/): the painting order of stacking
                      contexts, the top layer and ::backdrop, and what is under the pointer
                      found in the same order (the new files ossys/html_layer.c and .h,
                      copied into content/handlers/html/);
                      ossys/libcss-webzzlayer.patch (in libcss/): the ::backdrop pseudo-element;
                      ossys/intl.c, ossys/intl_zone.cc and ossys/intl.js, ECMAScript's Intl on
                      ICU (new files, compiled and linked into it, intl.js as bytecode;
                      ossys_native.c installs it), with ossys/icu-filter.json, the filter
                      Resources/icudt79l.dat is made with from ICU's data sources;
                      ossys/nsfb-sdl2.c, libnsfb's SDL surface rewritten for SDL 2 (it replaces
                      libnsfb/src/surface/sdl.c); ossys/sjlj.c, setjmp and longjmp on WebAssembly
                      exceptions, compiled and linked into it. All are copied here and are in
                      OSSys's source tree: components/webdog/ports/webdog, with the recipe (build.sh,
                      libs.sh), and sjlj.c in toolchains/musl/dl.
  Linked in:          SDL 2 (toolchains/ports/sdl2, zlib licence), curl 8.23.0 (curl licence),
                      OpenSSL 3.5.9 (Apache-2.0), libpng 1.6.59, zlib 1.4, FreeType 2.15.0 (FTL),
                      IJG libjpeg 10, Expat 2.11.0 (MIT), QuickJS-ng 0.18.0 (MIT,
                      $ns_qjs_url), LunaSVG 3.5.0 with the PlutoVG 1.3.3 in its tarball
                      (MIT, libraries/lunasvg.LICENSE and plutovg.LICENSE; PlutoVG's
                      rasteriser and stroker are FreeType's, under the FTL,
                      libraries/plutovg.FTL.TXT; https://github.com/sammycage/lunasvg/
                      archive/refs/tags/v3.5.0.tar.gz), HarfBuzz 15.2.0 (the "Old MIT"
                      licence, libraries/harfbuzz.COPYING; https://github.com/harfbuzz/harfbuzz/
                      releases/download/15.2.0/harfbuzz-15.2.0.tar.xz), libwebp 1.6.0's decoder (BSD-3-Clause, libraries/libwebp.COPYING; https://storage.googleapis.com/downloads.webmproject.org/releases/webp/libwebp-1.6.0.tar.gz), Brotli 1.1.0's decoder (MIT,
                      https://github.com/google/brotli/archive/refs/tags/v1.1.0.tar.gz),
                      ICU 79.1 (Unicode licence, libraries/icu.LICENSE; its code, and its data
                      as Resources/icudt79l.dat: https://github.com/unicode-org/icu/releases/
                      download/release-79.1/icu4c-79.1-sources.tgz and icu4c-79.1-data.zip),
                      and the C++ runtime ICU needs, LLVM 23.1.0's libc++ and libc++abi
                      (Apache-2.0 WITH LLVM-exception, libraries/libcxx.LICENSE.TXT),
                      and FFmpeg 9.1's libavformat, libavcodec, libswscale, libswresample and
                      libavutil, unmodified (LGPL-2.1-or-later, libraries/ffmpeg.COPYING.LGPLv2.1
                      and ffmpeg.LICENSE.md; no GPL, version 3 or non-free parts; configured
                      with only the decoders, demuxers and parsers build.sh names:
                      https://ffmpeg.org/releases/ffmpeg-9.1.tar.xz, SHA-256
                      1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433). The
                      LGPL-2.1's section 3 lets them be used under the GPL-2.0, as here: they
                      are linked into WebDog statically, and the whole is under the GPL-2.0.
                      AV1 is decoded by dav1d 1.6.0's library (BSD-2-Clause, libraries/
                      dav1d.COPYING), unmodified, through FFmpeg's libdav1d decoder:
                      https://downloads.videolan.org/pub/videolan/dav1d/1.6.0/dav1d-1.6.0.tar.xz,
                      SHA-256 bf6e056c1260cd0de03bacc41a49c738809750c7c3544ec2629070dc512562b7.
                      This software is based in part on the work of the Independent JPEG Group.
EOT
# GPL-2.0 section 2a: which files were changed, by whom and when (each patch names its files; the files
# copied in are new). The patches are against NetSurf 3.11 as released, and are themselves the notice.
{
  echo "WebDog $webdog_version: the files of NetSurf $ns_version that OSSys changed (GPL-2.0 section 2a)."
  echo
  echo "WebDog is a modified version of NetSurf $ns_version. Every change below was made for OSSys, in 2026"
  echo "(the latest on 31 December 2026), and none is the NetSurf developers'. Each patch in ossys/ is against"
  echo "the release tarball named in SOURCE, applied with patch -p1 in the directory named; it changes:"
  for f in "$here"/patches/*.patch; do
    case "$(basename "$f")" in libdom-*) d=libdom ;; libcss-*) d=libcss ;; libsvgtiny-*) d=libsvgtiny ;; libhubbub-*) d=libhubbub ;; *) d=netsurf ;; esac
    echo
    echo "  ossys/$(basename "$f") (in $d/):"
    grep '^+++ ' "$f" | awk '{print $2}' | sed 's|^b/||' | sort -u | sed 's|^|    |'
  done
  echo
  echo "Also changed by the recipe (build.sh): nsgenbind/src/duk-libdom-generated.c (the build tool that writes the"
  echo "bindings: a string's length in bytes), netsurf/content/handlers/javascript/duktape/dukky.c (a script"
  echo "is stopped after 5 seconds), netsurf/frontends/framebuffer/gui.c (the cookie file in ~/.webdog),"
  echo "netsurf/content/fetchers/about/about.c, certificate.c and config.c (their pages' titles name WebDog),"
  echo "netsurf/Makefile.config (written by the recipe: the build's settings,"
  echo "WebDog's token in the User-Agent among them),"
  echo "libnsfb/src/surface/sdl.c (replaced by ossys/nsfb-sdl2.c), and in the application's Resources"
  echo "credits.html (WebDog's About text put first), default.css (templates hidden) and Messages (what it"
  echo "says in its own name names WebDog)."
  echo
  echo "New files, OSSys's own, copied into the tree: ossys/duk_quickjs.c and .h, ossys/ossys.js,"
  echo "ossys/ossys_native.c and .h, ossys/ossys_scripts.h, ossys/worker.c and ossys/worker.js, ossys/blobs.c and ossys/binary.js (content/handlers/javascript/duktape/),"
  echo "ossys/shadow.c and .h, ossys/gradient.c and .h, ossys/transform.c and .h, ossys/webfont.c and .h,"
  echo "ossys/layout_grid.c and .h, ossys/anim.c and .h, ossys/webinput.c and .h, ossys/restyle.c and .h, ossys/img_choose.c and .h"
  echo "and ossys/media.c and .h with ossys/picture.h (the video and audio elements, over FFmpeg's libraries) with ossys/mse.c (Media Source Extensions)"
  echo "and ossys/vdec_lavc.c and .h (OSSys's own, BSD-3-Clause: the browser's video decoder in place of libavcodec's, where asked for)"
  echo "(content/handlers/html/); ossys/embed.c and .h (player pages; desktop/); ossys/visited.c and .h, addresses.c and .h (the addresses visited; frontends/framebuffer/); ossys/wd_text.h and wd_line.h (frontends/framebuffer/, and wd_line.h"
  echo "content/handlers/html/); ossys/wd_text.c (text, compiled and linked in); ossys/intl.c,"
  echo "ossys/intl_zone.cc and ossys/intl.js (Intl, compiled by the recipe and linked in); and the application's"
  echo "Resources/home.html, Resources/Choices and Resources/icudt79l.dat (ICU's data, made with ossys/icu-filter.json)."
} > "$doc/CHANGES"
[ -n "$tree" ] || mark_built webdog
echo "port: webdog $webdog_version (NetSurf $ns_version) -> $app/!RunImage ($(( $(stat -c %s "$app/!RunImage") / 1024 )) KiB)"
