#!/usr/bin/env bash
# Builds QEMU 11.2.0 for WebAssembly, with only the MPS2 boards, to run the shell in a browser (README.md).
#
#   ports/tfm/shell/browser/build_qemu.sh <work folder> <output folder>
#
# It downloads the sources and Emscripten into the work folder, 540 MB, checks their SHA-256, and ends with
# qemu-system-arm.js, qemu-system-arm.wasm and licences-qemu.txt in the output folder. The sources it used are then in
# <work folder>/sources, for a release (README.md). It follows QEMU's own recipe,
# tests/docker/dockerfiles/emsdk-wasm64-cross.docker, without Docker, and differs from it in three ways:
# - qemu-wait.patch, without which nothing typed arrives;
# - the interpreter and the processor's helpers can't be suspended (NOT_SUSPENDED), which makes them a third faster;
# - 512 MB of memory, not 2 GB, since a phone may refuse more.
#
# On Linux (x86-64), with curl, Git, Make, Ninja, pkg-config, Python 3.12 with venv, a C compiler and Node.js 22.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
work=$(mkdir -p "${1:?name the work folder}" && cd "$1" && pwd)
out=$(mkdir -p "${2:?name the output folder}" && cd "$2" && pwd)

QEMU=11.2.0
EMSCRIPTEN_RELEASE=0a320d2395858e63288b3632b81535444ca2c59d     # Emscripten 5.0.2
DTC=b6910bec11614980a21e46fbccc35934b671bd81                   # as qemu/subprojects/dtc.wrap has it
MEMORY=512MB
NOT_SUSPENDED='tcg_*,tci_*,tb_*,helper_*,cpu_exec*,cpu_loop*,cpu_ld*,cpu_st*,cpu_tb*,tlb_*,mmu_lookup*,do_ld*,do_st*,'
NOT_SUSPENDED+='arm_*,armv7m_*,v7m_*,pmsav*,regime_*,get_phys_addr*,disas_*,trans*,gen_*,rebuild_hflags*,curr_insn*,'
NOT_SUSPENDED+='probe_access*,store_helper*,load_helper*,float*,vfp_*,mttcg_*,rr_*'

target=$work/target
cd "$work"
rm -rf sources
mkdir -p downloads sources "$target/lib"

# fetch <folder> <SHA-256> <address>: downloads an archive once, checks it, and unpacks it into the folder.
fetch() {
    local file=downloads/$1.tar
    if ! echo "$2  $file" | sha256sum -c --status 2>/dev/null; then
        curl -fsSL --retry 3 -o "$file" "$3"
        echo "$2  $file" | sha256sum -c -
    fi
    [ "$1" = emscripten ] || cp "$file" "sources/$(basename "$3")"
    rm -rf "${work:?}/$1"
    mkdir "$1"
    tar -xf "$file" -C "$1" --strip-components=1
}
fetch emscripten e4982d48f5e7796526fbdeb719b2e437991cb41f7d658e6c29e333394d17a681 \
    "https://storage.googleapis.com/webassembly/emscripten-releases-builds/linux/$EMSCRIPTEN_RELEASE/wasm-binaries.tar.xz"
fetch qemu baae6eac4a6dbeffaff194e23f0fe7f72514480071bb2d0f0e9b70c3b4aaded5 \
    "https://download.qemu.org/qemu-$QEMU.tar.xz"
fetch glib f8823600cb85425e2815cfad82ea20fdaa538482ab74e7293d58b3f64a5aff6a \
    https://download.gnome.org/sources/glib/2.84/glib-2.84.0.tar.xz
fetch libffi f3a3082a23b37c293a4fcd1053147b371f2ff91fa7ea1b2a52e335676bac82dc \
    https://github.com/libffi/libffi/releases/download/v3.5.2/libffi-3.5.2.tar.gz
fetch pixman 6349061ce1a338ab6952b92194d1b0377472244208d47ff25bef86fc71973466 \
    https://www.cairographics.org/releases/pixman-0.44.2.tar.gz
fetch zlib d7a0654783a4da529d1bb793b7ad9c3318020af77667bcae35f95d0e42a792f3 \
    https://github.com/madler/zlib/releases/download/v1.3.2/zlib-1.3.2.tar.xz
git init -q qemu/subprojects/dtc
git -C qemu/subprojects/dtc fetch -q --depth 1 https://gitlab.com/qemu-project/dtc.git "$DTC"
git -C qemu/subprojects/dtc checkout -q FETCH_HEAD
git -C qemu/subprojects/dtc archive --prefix=dtc/ -o "$work/sources/dtc-$DTC.tar.gz" FETCH_HEAD

# Emscripten, and the Meson that comes with QEMU.
[ -d venv ] || python3 -m venv venv
venv/bin/pip -q install --no-index --force-reinstall qemu/python/wheels/meson-*.whl
export EM_CONFIG=$work/emscripten.cfg EM_CACHE=$work/emscripten-cache
printf "LLVM_ROOT='%s'\nBINARYEN_ROOT='%s'\nNODE_JS='%s'\n" "$work/emscripten/bin" "$work/emscripten" "$(command -v node)" \
    > "$EM_CONFIG"
export PATH=$work/venv/bin:$work/emscripten/emscripten:$PATH
export CPATH=$target/include PKG_CONFIG_LIBDIR=$target/lib/pkgconfig EM_PKG_CONFIG_PATH=$target/lib/pkgconfig

compile="-O3 -pthread -DWASM_BIGINT"
link="-sWASM_BIGINT -sASYNCIFY=1 -L$target/lib"

# quoted <options>: a list of options, as Meson writes them.
quoted() { printf "'%s', " $1 | sed 's/, $//'; }
# cross_file <compile options> <link options>
cross_file() {
    cat <<EOT
[host_machine]
system = 'emscripten'
cpu_family = 'wasm64'
cpu = 'wasm64'
endian = 'little'
[binaries]
c = 'emcc'
cpp = 'em++'
ar = 'emar'
ranlib = 'emranlib'
pkgconfig = ['pkg-config', '--static']
[built-in options]
c_args = [$(quoted "$1")]
cpp_args = [$(quoted "$1")]
objc_args = [$(quoted "$1")]
c_link_args = [$(quoted "$2")]
cpp_link_args = [$(quoted "$2")]
EOT
}

# The libraries. GLib needs a resolver function that Emscripten doesn't have.
cross_file "$compile -sMEMORY64=1" "$link -sMEMORY64=1" > cross.meson
cross_file "$compile -sMEMORY64=1 -Wno-incompatible-function-pointer-types" "$link -sMEMORY64=1" > cross-glib.meson
library_env=(env CFLAGS="$compile -sMEMORY64=1" CXXFLAGS="$compile -sMEMORY64=1" LDFLAGS="$link -sMEMORY64=1")
(cd zlib && "${library_env[@]}" emconfigure ./configure --prefix="$target" --static && emmake make install)
(cd libffi && "${library_env[@]}" emconfigure ./configure --host=wasm64-unknown-linux --prefix="$target" --enable-static \
    --disable-shared --disable-dependency-tracking --disable-builddir --disable-multi-os-directory --disable-raw-api \
    --disable-docs && emmake make install SUBDIRS=include)
(cd pixman && meson setup build --prefix="$target" --cross-file="$work/cross.meson" --default-library=static \
    --buildtype=release -Dtests=disabled -Ddemos=disabled && meson install -C build)
mkdir -p stub
cat > stub/resolver.c <<'EOT'
#include <netdb.h>
int res_query(const char *name, int class, int type, unsigned char *answer, int length)
{
    h_errno = HOST_NOT_FOUND;
    return -1;
}
EOT
emcc $compile -sMEMORY64=1 -fPIC -c stub/resolver.c -o stub/resolver.o
emar rcs "$target/lib/libresolv.a" stub/resolver.o
(cd glib && meson setup build --prefix="$target" --cross-file="$work/cross-glib.meson" --default-library=static \
    --buildtype=release --force-fallback-for=pcre2 -Dselinux=disabled -Dxattr=false -Dlibmount=disabled \
    -Dlibelf=disabled -Dintrospection=disabled -Dnls=disabled -Dtests=false -Dglib_debug=disabled -Dglib_assert=false \
    -Dglib_checks=false
# Emscripten declares these two, and has neither.
sed -i -E '/#define HAVE_(POSIX_SPAWN|PTHREAD_GETNAME_NP) 1/d' build/config.h
meson install -C build)
cp glib/subprojects/packagecache/pcre2* sources/          # Meson fetches it for GLib, and checks it

# QEMU itself, for engines without 64-bit memory too.
patch -d qemu -p1 < "$here/qemu-wait.patch"
cp "$here/qemu_devices.mak" qemu/configs/devices/arm-softmmu/shell.mak
sed -i "s/-sTOTAL_MEMORY=2GB/-sTOTAL_MEMORY=$MEMORY/g" qemu/configs/meson/emscripten.txt
rm -rf build && mkdir build && cd build
CFLAGS=$compile CXXFLAGS=$compile LDFLAGS=$link emconfigure ../qemu/configure --static --cpu=wasm64 \
    --wasm64-32bit-address-limit --target-list=arm-softmmu --without-default-features --without-default-devices \
    --with-devices-arm=shell --enable-system --enable-tcg --enable-tcg-interpreter --enable-pixman \
    --enable-fdt=internal --disable-tools --disable-docs --disable-werror
# Meson's own checks would warn about names that their small programs don't have, so this comes after them.
sed -i "s/-sASYNCIFY=1 /-sASYNCIFY=1 -sASYNCIFY_REMOVE=$NOT_SUSPENDED /" build.ninja
grep -q ASYNCIFY_REMOVE build.ninja
ninja qemu-system-arm.js

cp qemu-system-arm.js "$out/"
"$work/emscripten/bin/llvm-strip" -o "$out/qemu-system-arm.wasm" qemu-system-arm.wasm

# licence <name> <file>...
licence() {
    printf '\n======== %s ========\n\n' "$1"
    cat "${@:2}"
}
cd "$work"
{
    echo "qemu-system-arm.js and qemu-system-arm.wasm are QEMU $QEMU, changed by qemu-wait.patch, with the libraries below."
    licence "QEMU" qemu/LICENSE qemu/COPYING qemu/COPYING.LIB
    licence "GLib" glib/COPYING
    licence "PCRE2" glib/subprojects/pcre2-*/LICENCE
    licence "libffi" libffi/LICENSE
    licence "Pixman" pixman/COPYING
    licence "zlib" zlib/LICENSE
    licence "libfdt" qemu/subprojects/dtc/README.license qemu/subprojects/dtc/BSD-2-Clause
    licence "Emscripten" emscripten/emscripten/LICENSE
    licence "musl, from Emscripten" emscripten/emscripten/system/lib/libc/musl/COPYRIGHT
    licence "compiler-rt, from Emscripten" emscripten/emscripten/system/lib/compiler-rt/LICENSE.TXT
} > "$out/licences-qemu.txt"
