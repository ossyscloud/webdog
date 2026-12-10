#!/usr/bin/env bash
# ELinks 0.20.0 (GPL-2.0-only), the text-mode web browser, as /usr/bin/elinks. A separate program, shipped with its
# licence and those of the libraries in it in /usr/share/doc/elinks, with SOURCE there naming exactly what it was
# built from. Two patches (patches/quickjs-ng-interrupt.patch and patches/gnutls.patch; see below).
#
#   - JavaScript: QuickJS-ng, which ELinks 0.20 supports (meson's dependency 'quickjs-ng'; it uses the
#     quickjs-ng API, JS_NewClassID with the runtime), but as it was before quickjs-ng changed the interrupt
#     handler to take the context, not the runtime: patches/quickjs-ng-interrupt.patch changes ELinks's one
#     handler, which uses neither. The engine is built here as a library, libqjs.a, from the
#     same release as /bin/qjs (toolchains/ports/quickjs, 0.18.0), which is not touched. ELinks's scripting
#     needs libdom and libcss (the NetSurf project's, from the netsurf-all 3.11 tarball, built by
#     components/webdog/ports/webdog/libs.sh with libhubbub, libparserutils, libwapcaplet and Expat) and SQLite (its
#     localStorage; toolchains/ports/sqlite). Upstream leaves scripts off; /etc/elinks.conf (written here) turns
#     them on (ecmascript.enable); off with `-eval 'set ecmascript.enable = 0'`, in ~/.config/elinks/elinks.conf,
#     or Setup > Options manager. A dump (-dump) runs none, as upstream has it.
#   - Fetching: ELinks's own HTTP, with GnuTLS 3.8.14 for https; libcurl (toolchains/ports/curl, over Mbed
#     TLS) for scripts' XMLHttpRequest and fetch, ftpes, and http when protocol.http.use_curl is set. https needs the
#     relay helper (ossys-netd). Not OpenSSL: ELinks is GPL-2.0-only with no exception for OpenSSL's licence
#     (Apache-2.0), which GPL-2.0 cannot be combined with (licence audit of 9 Dec 2026). GnuTLS (LGPL-2.1-or-
#     later) and what it stands on, Nettle 3.10.2 and GMP 6.3.0 (each LGPL-3.0-or-later or GPL-2.0-or-later:
#     here the latter) and libtasn1 4.21.0 (LGPL-2.1-or-later), are built here, unthreaded, into the recipe's
#     own prefix, from the tarballs and with the options of toolchains/ports/{gmp,nettle,libtasn1,gnutls}
#     (which build them threaded, for the GTK stack, and are not touched). patches/gnutls.patch: no libgcrypt
#     (ELinks wanted it for one nonce, which gnutls_rnd gives), certificates verified by default (upstream's
#     GnuTLS build leaves connection.ssl.cert_verify off; its OpenSSL build has it on), and the handshake
#     waits for the socket rather than spinning. Trust: GnuTLS's system trust, its default trust file being
#     /etc/ssl/certs/ca-certificates.crt (the CA bundle the curl recipe installs); SNI is sent (ELinks's own).
#   - The terminal: ELinks's own handling (no ncurses), 256 colours and true colour built in; mouse through
#     xterm's reporting (no GPM).
#   - ELinks forks (name lookups in a child, ui.sessions.fork_on_start, running external programs and
#     mailcap handlers): built with Asyncify, as every program that forks is.
#   - Off: NLS, documentation, GPM, IDN (no libidn2), TRE, BitTorrent, Lua, Python and the other scripting
#     languages, X, Brotli, bzip2, lzma, zstd, Gemini, SMB, FSP, NNTP, CGI.
source "${OSSYS_ROOT:?the base checkout: pnpm ports sets it}/toolchains/ports/lib.sh"
here="$(port elinks)"
source "$(port webdog)/libs.sh"
"$(port sqlite)/build.sh"
"$(port curl)/build.sh"

version=0.20.0
url="https://github.com/rkd77/elinks/releases/download/v$version/elinks-$version.tar.xz"
sha=75af7ba88af99ff5069ec7b4b7a3241d5920f4089764c7297cff3c8484a9e33f
dev="$ports/dev"
doc="$out/usr/share/doc/elinks"
# (Built with Asyncify throughout and C++ exceptions: packages/cli/src/freeze-build.ts --caught adds the section
# ossys.caught, where its calls inside a catch body are, so that a suspended session's freeze is refused there rather
# than ending it. Done in place, on the installed program, and only once.)
caught() { node "$repo/packages/cli/src/freeze-build.ts" "$out/usr/bin/elinks" --caught "$out/usr/bin/elinks"; }
up_to_date elinks "$here"/patches/*.patch "$(port webdog)/libs.sh" "$ports/.sqlite.built" "$ports/.curl.built" \
  && [ -x "$out/usr/bin/elinks" ] && { caught; exit 0; }

work="$ports/elinks-build"
deps="$work/deps"
rm -rf "$work" && mkdir -p "$deps/lib/pkgconfig" "$deps/include" "$work/pc"

# libdom, libcss and what they stand on (NetSurf's), unthreaded. (libhubbub's build wants gperf.)
ns_host_tools
nsrc="$(ns_source elinks)"
ns_libs "$nsrc" "$deps" "" libwapcaplet libparserutils libhubbub libcss libdom

# QuickJS-ng as a library (webdog/libs.sh's ns_quickjs, shared with WebDog's recipe), unthreaded.
qsrc="$(ns_quickjs "$deps" "")" || exit 1

# pkg-config: these, NetSurf's libraries' own .pc files, and nothing of the build machine's.
pc() { printf 'prefix=%s\nName: %s\nDescription: %s\nVersion: %s\nLibs: %s\nCflags: %s\n' "$2" "$1" "$1" "$3" "$4" "$5" > "$work/pc/$1.pc"; }
pc quickjs-ng "$deps" 0.18.0 "-L$deps/lib -lqjs -lm" "-I$deps/include"
pc sqlite3 "$dev" 3.54.1 "-L$dev/lib -lsqlite3 -lm" "-I$dev/include"
pc libcurl "$dev" 8.23.0 "-L$dev/lib -lcurl -lmbedtls -lmbedx509 -lmbedcrypto -lz" "-I$dev/include"
pc zlib "$dev" 1.4 "-L$dev/lib -lz" "-I$dev/include"
cat > "$work/pkg-config" <<EOT
#!/bin/sh
PKG_CONFIG_LIBDIR='$deps/lib/pkgconfig:$work/pc' PKG_CONFIG_PATH= exec /usr/bin/pkg-config --static "\$@"
EOT
chmod +x "$work/pkg-config"

# GnuTLS and what it stands on, unthreaded, into $deps (the same tarballs and options as components/ossys-lgpl/ports/gmp,
# nettle, libtasn1 and gnutls, which build them threaded for the GTK stack). Their sources stay in $work/tls.
tls_urls=(https://ftp.gnu.org/gnu/gmp/gmp-6.3.0.tar.xz https://ftp.gnu.org/gnu/nettle/nettle-3.10.2.tar.gz
  https://ftp.gnu.org/gnu/libtasn1/libtasn1-4.21.0.tar.gz https://www.gnupg.org/ftp/gcrypt/gnutls/v3.8/gnutls-3.8.14.tar.xz)
tls_shas=(a3c2b80201b89e68616f4ad30bc66aee4927c3ce50e33929ca819d5c43538898 fe9ff51cb1f2abb5e65a6b8c10a92da0ab5ab6eaf26e7fc2b675c45f1fb519b5
  1d8a444a223cc5464240777346e125de51d8e6abf0b8bac742ac84609167dc87 7e2d258071f5db9620aa7ff34259331d004f7beafa3eb18560cfaf60acfbf02a)
mkdir -p "$work/tls"
for i in 0 1 2 3; do n="$(basename "${tls_urls[$i]}" | sed -E 's/\.tar\.(gz|xz)$//')"; mv "$(fetch "${tls_urls[$i]}" "${tls_shas[$i]}")" "$work/tls/$n"; done
tls="$work/tls"
(cd "$tls/gmp-6.3.0" && quietly "$work/gmp.log" ./configure --host=none-unknown-linux-musl --build="$(gcc -dumpmachine)" \
  --prefix="$deps" --libdir="$deps/lib" --enable-static --disable-shared --disable-assembly --disable-cxx ABI=standard CFLAGS=-O2 \
  && quietly "$work/gmp-build.log" nice make -j4 && quietly "$work/gmp-install.log" make install-libLTLIBRARIES install-nodist_includeexecHEADERS) || exit 1
(cd "$tls/nettle-3.10.2" && quietly "$work/nettle.log" ./configure "${host_args[@]}" --prefix="$deps" --libdir="$deps/lib" \
  --enable-static --disable-shared --disable-assembler --disable-openssl --disable-documentation --disable-fat --disable-x86-aesni \
  --with-include-path="$deps/include" --with-lib-path="$deps/lib" CFLAGS=-O2 \
  && { grep -q '^#define WITH_HOGWEED 1' config.h || { echo "port: elinks: nettle configured without hogweed" >&2; exit 1; }; } \
  && quietly "$work/nettle-build.log" nice make -j4 libnettle.a libhogweed.a nettle.pc hogweed.pc \
  && quietly "$work/nettle-install.log" make install-headers install-static install-pkgconfig) || exit 1
(cd "$tls/libtasn1-4.21.0" && quietly "$work/tasn1.log" ./configure "${host_args[@]}" --prefix="$deps" --libdir="$deps/lib" \
  --enable-static --disable-shared --disable-doc --disable-valgrind-tests --disable-gcc-warnings CFLAGS=-O2 \
  && quietly "$work/tasn1-build.log" nice make -j4 -C lib && quietly "$work/tasn1-install.log" make -C lib install) || exit 1
# (GnuTLS: its crypto-auditing context, taken from __builtin_return_address, which WebAssembly has not, given as
# the "orphaned" one, as components/ossys-lgpl/ports/gnutls does; no OpenSSL compatibility layer, no p11-kit, no tools.)
(cd "$tls/gnutls-3.8.14" && quietly "$work/gnutls.log" ./configure "${host_args[@]}" --prefix="$deps" --libdir="$deps/lib" \
  --enable-static --disable-shared --with-included-unistring --without-p11-kit --without-idn \
  --without-tpm --without-tpm2 --without-zlib --without-brotli --without-zstd --without-leancrypto \
  --disable-hardware-acceleration --disable-padlock --disable-openssl-compatibility --disable-tools --disable-doc \
  --disable-manpages --disable-tests --disable-full-test-suite --disable-nls --disable-guile --disable-libdane \
  --disable-cxx --disable-ktls --disable-afalg --disable-valgrind-tests \
  --with-default-trust-store-file=/etc/ssl/certs/ca-certificates.crt --with-system-priority-file=/etc/gnutls/config \
  PKG_CONFIG="$work/pkg-config" GMP_CFLAGS="-I$deps/include" GMP_LIBS="-L$deps/lib -lgmp" CFLAGS="-O2 -DCRAU_AUTO_CONTEXT=-1L" \
  && quietly "$work/gnutls-gl.log" nice make -j4 -C gl && quietly "$work/gnutls-build.log" nice make -j4 -C lib \
  && quietly "$work/gnutls-install.log" make -C lib install && quietly "$work/gnutls-install-h.log" make -C lib/includes install) || exit 1
rm -f "$deps"/lib/*.la

# meson (as components/ossys-lgpl/ports/gtk3/meson.sh fetches it: run from its release tarball).
meson="$repo/.cache/meson/bin/meson"
if [ "$(cat "$repo/.cache/meson/version" 2>/dev/null)" != 1.12.1 ]; then
  msrc="$(fetch https://github.com/mesonbuild/meson/releases/download/1.12.1/meson-1.12.1.tar.gz ab0a6ca09f8ef70c564c8241fb5a23957886a0b53fb58412b5e07eaf07dba743)"
  rm -rf "$repo/.cache/meson" && mkdir -p "$repo/.cache/meson/bin"
  mv "$msrc" "$repo/.cache/meson/src"
  printf '#!/bin/sh\nexec python3 "%s" "$@"\n' "$repo/.cache/meson/src/meson.py" > "$meson"
  chmod +x "$meson"
  echo 1.12.1 > "$repo/.cache/meson/version"
fi
# The compilers: ossys-cc, and ossys-c++ with exceptions (ELinks's CSS-to-XPath translation uses std::regex,
# which throws), less the archive groups meson asks GNU ld for (wasm-ld has none, and needs none).
for t in cc:"$CC" c++:"$repo/toolchains/musl/ossys-c++ -fexceptions"; do
  cat > "$work/${t%%:*}" <<EOT
#!/bin/sh
for a; do shift; case "\$a" in -Wl,--start-group|-Wl,--end-group) ;; *) set -- "\$@" "\$a" ;; esac; done
exec ${t#*:} "\$@"
EOT
  chmod +x "$work/${t%%:*}"
done
# xxd -i (ELinks turns a script of its own into C with it): NetSurf's own small one (MIT), for the build machine.
mkdir -p "$work/bin"
gcc -O2 -w -o "$work/bin/xxd" "$nsrc/netsurf/tools/xxd.c"
export PATH="$work/bin:$PATH"
cat > "$work/cross.ini" <<EOT
[binaries]
c = '$work/cc'
cpp = '$work/c++'
ar = '$AR'
ranlib = '$RANLIB'
strip = 'true'
pkg-config = '$work/pkg-config'

[properties]
needs_exe_wrapper = true

[host_machine]
system = 'linux'
kernel = 'linux'
cpu_family = 'wasm32'
cpu = 'wasm32'
endian = 'little'
EOT

src="$(ns_unpack "$url" "$sha" "elinks-$version")"
cd "$src"
for f in "$here"/patches/*.patch; do patch -p1 -s < "$f"; done
# (ELinks's own c_islower, c_isupper, c_tolower and c_toupper (src/util/conv.c) have the names of gnulib's, which
# GnuTLS carries, linked statically here: ELinks's are renamed as they are compiled.)
ctype="$(for f in c_islower c_isupper c_tolower c_toupper; do printf -- '-D%s=elinks_%s ' "$f" "$f"; done)"
# (GIT_CEILING_DIRECTORIES: ELinks names its build by the git repository it is in, which here would be OSSys's.)
OSSYS_CC_NOPOLL=1 GIT_CEILING_DIRECTORIES="$(dirname "$src")" quietly "$work/setup.log" env -u CC -u AR -u RANLIB -u STRIP -u PKG_CONFIG \
  "$meson" setup _ossys \
  --cross-file "$work/cross.ini" --prefix=/usr --sysconfdir=/etc --buildtype=release -Doptimization=2 -Dwrap_mode=nofallback \
  -Dstatic=true -Dquickjs=true -Dlibcurl=true -Dopenssl=false -Dgnutls=true -Dzlib=true -Dlibcss=true \
  -D256-colors=true -Dtrue-color=true -Dnls=false -Dgettext=false -Ddoc=false -Dhtmldoc=false -Dpdfdoc=false \
  -Dapidoc=false -Dgpm=false -Didn=false -Dtre=false -Dbittorrent=false -Dbacktrace=false -Dsftp=false \
  -Dxbel=false -Dcodepoint=false -Dtest=false -Dbrotli=false -Dbzlib=false -Dlzma=false -Dzstd=false -Dx=false -Dperl=false \
  -Dpython=false -Druby=false -Dguile=false -Dluapkg= -Dreproducible=true -Dsource-date-epoch=0 \
  -Dcpp_link_args=-Wl,--strip-all -Dc_args="$ctype" -Dcpp_args="$ctype"
# (TLS is GnuTLS alone, never OpenSSL: see the top.)
grep -q '^#define CONFIG_GNUTLS\b' _ossys/config.h && ! grep -q -E '^#define (CONFIG_OPENSSL|USE_OPENSSL)\b' _ossys/config.h \
  || { echo "port: elinks: not configured for GnuTLS alone" >&2; exit 1; }
# (<sys/kd.h>, the Linux console's, is the C library's but the kernel header it includes is not there: ELinks
# asks the console about its fonts only on a Linux virtual console.)
# (Nor eventfd, which the POSIX layer has not: ELinks wakes itself on a signal with a pipe instead.)
grep -q '^#define HAVE_SYS_KD_H' _ossys/config.h && sed -i '/^#define HAVE_SYS_KD_H/d' _ossys/config.h
grep -q '^#define HAVE_SYS_EVENTFD_H' _ossys/config.h && sed -i '/^#define HAVE_SYS_EVENTFD_H/d' _ossys/config.h
# (Nor shared anonymous memory, which ELinks's cache takes its fragments from when there is mmap: it refuses
# it, as fork copies memory, and every page would load empty. Without, they are ordinary allocations.)
grep -q '^#define HAVE_MMAP' _ossys/config.h && sed -i '/^#define HAVE_MMAP\b/d; /^#define HAVE_MREMAP\b/d' _ossys/config.h
# (OSSYS_CC_FPCAST: ELinks calls many of its handlers through pointers of another type, such as a bottom half
# check_queue(void) called as fn(void *data), which WebAssembly traps on; 32 parameters, as the widest function
# called through a pointer has that many.)
OSSYS_CC_FPCAST=32 quietly "$work/build.log" nice "$meson" compile -C _ossys -j "$(nproc)"
[ -x _ossys/src/elinks ] || { echo "port: elinks: no program was made" >&2; exit 1; }
install -D -m 755 _ossys/src/elinks "$out/usr/bin/elinks"
caught
# The system's settings (ELinks reads /etc/elinks.conf before ~/.config/elinks/elinks.conf): scripts on, as
# they are what QuickJS is here for (upstream's default is off).
install -D -m 644 /dev/stdin "$out/etc/elinks.conf" <<'EOT'
## /etc/elinks.conf: OSSys's settings for ELinks, read before the user's own (~/.config/elinks/elinks.conf).
## Scripts in pages run (QuickJS-ng). To turn them off: Setup > Options manager > ECMAScript, or
## set ecmascript.enable = 0 in your own elinks.conf, or elinks -eval 'set ecmascript.enable = 0'.
set ecmascript.enable = 1
EOT

# The licences, and where the source is: ELinks's COPYING; ossys/, our changes (the patches, and this recipe, whose
# inline edits SOURCE lists); libraries/, the licences of what is linked in.
rm -rf "$doc" && mkdir -p "$doc/ossys" "$doc/libraries"
install -m 644 COPYING "$doc/COPYING"
install -m 644 -t "$doc/ossys" "$here"/patches/*.patch "$here/build.sh"
for l in libwapcaplet libparserutils libhubbub libcss libdom; do
  install -m 644 "$nsrc/$l/COPYING" "$doc/libraries/$l.COPYING"
done
install -m 644 "$qsrc/LICENSE" "$doc/libraries/quickjs-ng.LICENSE"
install -m 644 "$deps/share/expat.COPYING" "$doc/libraries/expat.COPYING"
install -m 644 "$tls/gnutls-3.8.14/COPYING.LESSERv2" "$doc/libraries/gnutls.COPYING.LESSERv2"
install -m 644 "$tls/libtasn1-4.21.0/COPYING.LESSERv2" "$doc/libraries/libtasn1.COPYING.LESSERv2"
install -m 644 "$tls/nettle-3.10.2/COPYINGv2" "$doc/libraries/nettle.COPYINGv2"
install -m 644 "$tls/gmp-6.3.0/COPYINGv2" "$doc/libraries/gmp.COPYINGv2"
tar -xOzf "$ports/curl-8.23.0.tar.gz" curl-8.23.0/COPYING > "$doc/libraries/curl.COPYING"
python3 -I -c 'import bz2, sys, tarfile; sys.stdout.buffer.write(tarfile.open(fileobj=bz2.open(sys.argv[1])).extractfile("mbedtls-3.6.8/LICENSE").read())' \
  "$ports/mbedtls-3.6.8.tar.bz2" > "$doc/libraries/mbedtls.LICENSE"
tar -xOzf "$ports/zlib-1.4.tar.gz" zlib-1.4/LICENSE > "$doc/libraries/zlib.LICENSE"
chmod 644 "$doc"/libraries/*
cat > "$doc/SOURCE" <<EOT
ELinks $version, as built for OSSys: /usr/bin/elinks.

ELinks is free software under the GNU General Public License, version 2 only (COPYING here). You may
have the complete source of this program:

  ELinks's release:   $url
                      SHA-256 $sha
  OSSys's changes:    ossys/quickjs-ng-interrupt.patch (applied with patch -p1): ELinks's script
                      interrupt handler takes the context, as QuickJS-ng 0.18's interrupt
                      handler is called;
                      ossys/gnutls.patch (patch -p1): TLS on GnuTLS without libgcrypt (one
                      nonce from gnutls_rnd), certificates verified by default, and the
                      handshake waiting for the socket rather than spinning;
                      and, in ossys/build.sh (OSSys's components/webdog/ports/elinks/build.sh, which
                      configures it with meson and builds it), three edits of meson's
                      generated _ossys/config.h, each deleting one definition: HAVE_SYS_KD_H,
                      HAVE_SYS_EVENTFD_H, and HAVE_MMAP with HAVE_MREMAP; ELinks's own
                      c_islower, c_isupper, c_tolower and c_toupper renamed elinks_c_* by
                      the compiler's -D options (GnuTLS's gnulib has functions of those
                      names); the file
                      /etc/elinks.conf it writes (scripts on); and, after linking, the
                      section ossys.caught added to the program by OSSys's
                      packages/cli/src/freeze-build.ts --caught (it lists where calls are made
                      inside a catch body; it changes no code).
                      No other change.
  Linked in:          GnuTLS 3.8.14 (LGPL-2.1-or-later; with its own copy of parts of
                      libunistring, LGPL-2.1-or-later):
                        https://www.gnupg.org/ftp/gcrypt/gnutls/v3.8/gnutls-3.8.14.tar.xz
                        SHA-256 ${tls_shas[3]}
                      Nettle 3.10.2 (LGPL-3.0-or-later or GPL-2.0-or-later, here GPL-2.0):
                        https://ftp.gnu.org/gnu/nettle/nettle-3.10.2.tar.gz
                        SHA-256 ${tls_shas[1]}
                      GMP 6.3.0 (LGPL-3.0-or-later or GPL-2.0-or-later, here GPL-2.0):
                        https://ftp.gnu.org/gnu/gmp/gmp-6.3.0.tar.xz
                        SHA-256 ${tls_shas[0]}
                      libtasn1 4.21.0 (LGPL-2.1-or-later):
                        https://ftp.gnu.org/gnu/libtasn1/libtasn1-4.21.0.tar.gz
                        SHA-256 ${tls_shas[2]}
                      (all four unchanged, built as ossys/build.sh says);
                      QuickJS-ng 0.18.0 (MIT): $ns_qjs_url
                      libdom, libcss, libhubbub, libparserutils, libwapcaplet (MIT), from NetSurf's
                      https://download.netsurf-browser.org/netsurf/releases/source-full/netsurf-all-3.11.tar.gz
                      Expat 2.11.0 (MIT), SQLite 3.54.1 (public domain), curl 8.23.0 (curl
                      licence), Mbed TLS 3.6.8 (Apache-2.0 or GPL-2.0-or-later, here GPL-2.0),
                      zlib 1.4 (zlib licence).
                      Their licences are in libraries/.
EOT
mark_built elinks
echo "port: elinks $version -> $out/usr/bin/elinks ($(( $(stat -c %s "$out/usr/bin/elinks") / 1024 )) KiB)"
