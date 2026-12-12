# Shared by the WebDog and ELinks recipes (components/webdog/ports/webdog/build.sh, components/webdog/ports/elinks/build.sh).
# (Its caches keep NetSurf's name, as they hold the NetSurf project's code and tools: .cache/ports/netsurf-host and
# .cache/ports/netsurf-src.)
# Source it after lib.sh; do not run it.
#
# It provides:
#   - the build machine's tools NetSurf's build wants and the build environment lacks: GNU bison 3.8.2, flex 2.6.4
#     (nsgenbind's and libnslog's parsers) and gperf 3.3 (libsvgtiny's colour table), built with gcc from their
#     release tarballs into .cache/ports/netsurf-host/bin (nothing of them reaches the image);
#   - ns_source <name>: the netsurf-all 3.11 release tarball (the browser and every library of the NetSurf
#     project, at the versions released together), unpacked afresh into a directory of that name;
#   - ns_libs <prefix> <compiler flags> <library>...: builds the NetSurf libraries named, with the project's
#     own buildsystem, as static libraries with headers and .pc files under <prefix>;
#   - ns_quickjs <prefix> <compiler flags>: QuickJS-ng as a library, libqjs.a (both browsers' JavaScript).
#
# The libraries are MIT-licensed (libcss, libdom, libhubbub, libparserutils, libwapcaplet, libnsbmp, libnsgif,
# libnsutils, libnslog, libnspsl, libsvgtiny, librosprite, libnsfb), libutf8proc is MIT too (with Unicode data
# under the Unicode licence); nsgenbind (a build tool, never shipped) is MIT.
ns_version=3.11
ns_url="https://download.netsurf-browser.org/netsurf/releases/source-full/netsurf-all-$ns_version.tar.gz"
ns_sha=4dea880ff3c2f698bfd62c982b259340f9abcd7f67e6c8eb2b32c61f71644b7b
ns_host="$ports/netsurf-host"

# ns_unpack <url> <sha256> <name>: as lib.sh's fetch, but into .cache/ports/netsurf-src/<name> (netsurf-src-<tree>
# for WebDog's recipe run with WEBDOG_TREE=<tree>, below there), so that no other
# recipe's directory of the same tarball is touched; prints the directory.
ns_unpack() {
  local file="$ports/$(basename "$1")" dir="$ports/netsurf-src${WEBDOG_TREE:+-$WEBDOG_TREE}/$3"
  [ -f "$file" ] || curl -fsSL -o "$file" "$1"
  echo "$2  $file" | sha256sum -c - >/dev/null
  rm -rf "$dir" && mkdir -p "$dir"
  tar -xf "$file" -C "$dir" --strip-components=1
  echo "$dir"
}

# The build machine's bison, flex and gperf (each once; a stamp names its version).
ns_host_tools() {
  mkdir -p "$ns_host/bin"
  local m4dir="$ports/autotools/bin"
  [ -x "$m4dir/m4" ] || "$(port autotools)/build.sh"
  export M4="$m4dir/m4"
  local t url sha dir
  for t in "bison 3.8.2 https://ftp.gnu.org/gnu/bison/bison-3.8.2.tar.xz 9bba0214ccf7f1079c5d59210045227bcf619519840ebfa80cd3849cff5a5bf2" \
           "flex 2.6.4 https://github.com/westes/flex/releases/download/v2.6.4/flex-2.6.4.tar.gz e87aae032bf07c26f85ac0ed3250998c37621d95f8bd748b31f15b33c45ee995" \
           "gperf 3.3 https://ftp.gnu.org/gnu/gperf/gperf-3.3.tar.gz fd87e0aba7e43ae054837afd6cd4db03a3f2693deb3619085e6ed9d8d9604ad8"; do
    set -- $t
    [ "$(cat "$ns_host/.$1" 2>/dev/null)" = "$2" ] && [ -x "$ns_host/bin/$1" ] && continue
    dir="$(ns_unpack "$3" "$4" "host-$1")"
    (cd "$dir" && unset CC AR RANLIB STRIP CFLAGS LDFLAGS \
      && quietly configure.log ./configure --prefix="$ns_host" --disable-nls \
      && quietly build.log make -j"$(nproc)" && quietly install.log make install) || exit 1
    echo "$2" > "$ns_host/.$1"
  done
  # zlib and libpng for the build machine (the same tarballs as toolchains/ports/zlib and libpng): NetSurf's
  # convert_image and split-messages, which turn its pictures and messages into C at build time.
  if [ "$(cat "$ns_host/.png" 2>/dev/null)" != 1.6.59 ] || [ ! -f "$ns_host/lib/libpng16.a" ]; then
    dir="$(ns_unpack https://github.com/madler/zlib/releases/download/v1.4/zlib-1.4.tar.gz 02dd159783677a749c04adbdd02b55b8a2bcc7e054f51b76b549199a916ad584 host-zlib)"
    (cd "$dir" && unset CC AR RANLIB STRIP CFLAGS LDFLAGS && quietly configure.log ./configure --prefix="$ns_host" --static \
      && quietly build.log make -j"$(nproc)" && quietly install.log make install) || exit 1
    dir="$(ns_unpack https://download.sourceforge.net/libpng/libpng-1.6.59.tar.gz 86a3e4b501f7f50e392c4e456ea158893e9a595b1c63eb88c7bb9f6cf8772dad host-libpng)"
    (cd "$dir" && unset CC AR RANLIB STRIP CFLAGS LDFLAGS && quietly configure.log ./configure --prefix="$ns_host" --disable-shared \
        --disable-tools CPPFLAGS="-I$ns_host/include" LDFLAGS="-L$ns_host/lib" \
      && quietly build.log make -j"$(nproc)" && quietly install.log make install) || exit 1
    echo 1.6.59 > "$ns_host/.png"
  fi
  export PATH="$ns_host/bin:$PATH"
}

# QuickJS-ng 0.18.0 (MIT), the release /bin/qjs is built from (toolchains/ports/quickjs), as a library for the
# browsers: ns_quickjs <prefix> <compiler flags> builds the engine's files, as that recipe compiles them into
# /bin/qjs, into <prefix>/lib/libqjs.a with <prefix>/include/quickjs.h, and prints the source directory (for its
# LICENSE). ELinks's recipe calls it with no flags, WebDog's with -pthread and a patch (a third argument: a file of
# changes to quickjs.c and quickjs.h, applied before the build).
ns_qjs_url=https://github.com/quickjs-ng/quickjs/archive/refs/tags/v0.18.0.tar.gz
ns_qjs_sha=28bcd89aa3683fd2a946537e5ce3f11cc46b5cbf3383c7561aaef3df5ff9f1dd
ns_quickjs() {
  local prefix="$1" flags="$2" patchfile="${3:-}" qsrc f
  qsrc="$(ns_unpack "$ns_qjs_url" "$ns_qjs_sha" "quickjs-$(printf %s "$prefix" | sha256sum | cut -c1-8)")"
  mkdir -p "$prefix/lib" "$prefix/include"
  [ -z "$patchfile" ] || (cd "$qsrc" && patch -p1 -s < "$patchfile") >&2 || exit 1
  (cd "$qsrc" && for f in quickjs dtoa libregexp libunicode; do
     "$CC" -O2 -w -D_GNU_SOURCE $flags -c "$f.c" -o "$f.o" || exit 1
   done && "$AR" rcs "$prefix/lib/libqjs.a" quickjs.o dtoa.o libregexp.o libunicode.o) >&2 || exit 1
  install -m 644 "$qsrc/quickjs.h" "$prefix/include/quickjs.h"
  echo "$qsrc"
}

# ns_source: unpacks the release afresh; prints its directory.
ns_source() { ns_unpack "$ns_url" "$ns_sha" "netsurf-all-$1"; }

# ns_libs <src> <prefix> <flags> <library>...: each library's own Makefile, installing into <prefix>. The
# compiler is a wrapper script (the buildsystem looks the compiler up by name, so it must be one word).
ns_libs() {
  local src="$1" prefix="$2" flags="$3"; shift 3
  local wrap="$prefix/.cc"
  mkdir -p "$prefix/lib/pkgconfig" "$prefix/include"
  printf '#!/bin/sh\nexec %s %s "$@"\n' "$CC" "$flags" > "$wrap"
  chmod +x "$wrap"
  local lib
  # Expat 2.11.0 (MIT), for libdom's XML parser (SVG, XHTML), with its own configure.
  if [ ! -f "$prefix/lib/libexpat.a" ]; then
    local ex
    ex="$(ns_unpack https://github.com/libexpat/libexpat/releases/download/R_2_11_0/expat-2.11.0.tar.xz 61e7614b602201c28a189dafee78f5bceaee192bbde46a930752ff09cf5542fa "expat-$(printf %s "$prefix" | sha256sum | cut -c1-8)")"
    (cd "$ex" && quietly configure.log ./configure "${host_args[@]}" --prefix="$prefix" --enable-static --disable-shared \
        --without-docbook --without-examples --without-tests --without-xmlwf CC="$wrap" CFLAGS="-O2" \
      && quietly build.log make -j"$(nproc)" && quietly install.log make install \
      && install -D -m 644 COPYING "$prefix/share/expat.COPYING") || exit 1
  fi
  for lib in "$@"; do
    PKG_CONFIG_LIBDIR="$prefix/lib/pkgconfig" PKG_CONFIG_PATH= \
    quietly "$src/$lib/ossys-build.log" nice make -C "$src/$lib" install -j"$(nproc)" \
      HOST=wasm32-unknown-linux-musl BUILD="$(gcc -dumpmachine)" BUILD_CC=gcc CC="$wrap" AR="$AR" \
      PREFIX="$prefix" DESTDIR= NSSHARED="$src/buildsystem" Q= VARIANT=release COMPONENT_TYPE=lib-static \
      WARNFLAGS="-w" PKGCONFIG=/usr/bin/pkg-config OPTCFLAGS="-O2 -DNDEBUG ${WEBDOG_VALIDATE:+-DWEBDOG_VALIDATE=1}"
  done
}
