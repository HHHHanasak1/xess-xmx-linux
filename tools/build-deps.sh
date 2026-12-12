#!/bin/bash
# build-deps.sh <out dir> - builds the library the release bundles in lib/bundled/: SPIRV-Tools (the shared library,
# renamed to the libSPIRV-Tools.so the drivers link against), plus its license. tools/session-check.sh uses it only
# when the system has no library of that name (Debian and Ubuntu have no shared SPIRV-Tools). Same version the release
# drivers are built against. Build on an old system so the library runs on newer ones: the release uses Debian 12
# (glibc 2.36), e.g.
#     docker run --rm -v "$PWD":/src -w /src debian:bookworm tools/build-deps.sh lib/bundled
# (libdisplay-info is not bundled any more: the drivers are built with -Ddisplay-info=disabled and do not link it.)
set -eu
OUT="$(mkdir -p "$1" && cd "$1" && pwd)"
SPIRV_TAG=vulkan-sdk-1.4.350.1
# the commits that tag names (a tag can move): a checkout that is not this commit is refused
SPIRV_TOOLS_COMMIT=0539c81f69a3daeb706fd3477dca61435b475156
SPIRV_HEADERS_COMMIT=ad9184e76a66b1001c29db9b0a3e87f646c64de0
if command -v apt-get >/dev/null && [ "$(id -u)" = 0 ]; then
  export DEBIAN_FRONTEND=noninteractive
  apt-get update -qq && apt-get install -y -qq build-essential cmake ninja-build pkg-config python3 git \
    ca-certificates >/dev/null
fi
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT; cd "$W"
get() { # <git url> <tag> <commit> <dir>
  git -c advice.detachedHead=false clone -q --depth 1 --branch "$2" "$1" "$4"
  [ "$(git -C "$4" rev-parse 'HEAD^{commit}')" = "$3" ] || { echo "!! $1 tag $2 is not commit $3" >&2; exit 1; }
}
get https://github.com/KhronosGroup/SPIRV-Tools.git "$SPIRV_TAG" "$SPIRV_TOOLS_COMMIT" spirv-tools
get https://github.com/KhronosGroup/SPIRV-Headers.git "$SPIRV_TAG" "$SPIRV_HEADERS_COMMIT" spirv-headers

cmake -S spirv-tools -B spirv-tools/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSPIRV-Headers_SOURCE_DIR="$W/spirv-headers" \
  -DSPIRV_SKIP_TESTS=ON -DSPIRV_SKIP_EXECUTABLES=ON -DSPIRV_WERROR=OFF >/dev/null
ninja -C spirv-tools/build SPIRV-Tools-shared >/dev/null

install -m 755 spirv-tools/build/source/libSPIRV-Tools-shared.so "$OUT/libSPIRV-Tools.so"
strip --strip-unneeded "$OUT/libSPIRV-Tools.so"
install -m 644 spirv-tools/LICENSE "$OUT/LICENSE.SPIRV-Tools"
printf 'SPIRV-Tools %s (https://github.com/KhronosGroup/SPIRV-Tools, Apache-2.0)\nbuilt with tools/build-deps.sh on %s, glibc %s\n' \
  "$SPIRV_TAG" "$(. /etc/os-release; echo "$PRETTY_NAME")" "$(getconf GNU_LIBC_VERSION | cut -d' ' -f2)" > "$OUT/SOURCES.txt"
for f in "$OUT"/*.so*; do
  echo "$(basename "$f"): $(objdump -T "$f" | grep -o 'GLIBC_2\.[0-9]*' | sort -t. -k2 -n -u | tail -1)" \
    "$(objdump -T "$f" | grep -o 'GLIBCXX_3\.4\.[0-9]*' | sort -t. -k3 -n -u | tail -1)"
done
