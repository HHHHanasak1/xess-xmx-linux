#!/bin/bash
# install-sandbox.sh - runs the package's install scripts in a sandbox and checks what they do: install.sh (patched,
# stock, the retired perf mode, the choice by GPU, again, as the watcher), tools/switch-driver.sh,
# tools/session-check.sh and its copy outside the package,
# enable.sh / disable.sh / xmx-launch.sh, xmx-stock.sh, tools/fsr-fg.sh and uninstall.sh, the watcher and fsr-fg.sh also
# on a full disk; then install.sh with paths
# that systemd's files treat specially, and tools/get-igc.sh against made-up GitHub releases.
# The sandbox is a temporary folder with a made-up HOME, a Steam tree (two libraries, three Protons, prefixes as Proton
# Experimental, proton-cachyos and Proton 11.0 leave them, two games) and a package made of this tree's scripts plus
# stand-ins for the binaries. systemctl, vulkaninfo, pgrep and
# curl are stubs that log their calls: nothing outside the folder is changed, and no network, GPU or root is needed
# (a C compiler is: the stand-in drivers are real, empty shared objects, so that the driver check can load them).
# At the end the Steam libraries must be, file for file, what they would be had the package never been installed.
# Where they are there, systemd's environment.d generator and systemd-analyze read what install.sh wrote.
# Run: bash tools/tests/install-sandbox.sh     (KEEP=1 keeps the sandbox and prints its path)
set -u
TREE="$(cd "$(dirname "$0")/../.." && pwd)"
CC_BIN=${CC:-cc}
command -v "$CC_BIN" >/dev/null || { echo "install-sandbox: needs a C compiler (cc)"; exit 2; }
S=$(mktemp -d "${TMPDIR:-/tmp}/xmx-sandbox.XXXXXX")
if [ -n "${KEEP:-}" ]; then echo "sandbox: $S"; else trap 'rm -rf "$S"' EXIT; fi
export HOME="$S/home"
PKG="$S/pkg dir"            # a space in the path: the scripts quote
ST="$HOME/.local/share/Steam"
L2="$S/lib2"
CALLS="$S/calls.log"
unset XDG_CACHE_HOME XDG_DATA_HOME STEAM_DIR MESA VK_DRIVER_FILES VK_ICD_FILENAMES VK_ADD_LAYER_PATH \
  VK_LOADER_LAYERS_ENABLE VKD3D_DISABLE_EXTENSIONS XMX_LAYER_HELPER XMX_IGC_DIR XMX_DRIVER XMX_NO_ENV XMX_WAIT_PREFIX \
  XMX_APPID XMX_PREFIX XMX_CONF XMX_GAME XMX_STOCK_ICD XMX_ICD_DIRS XMX_CHECK_LIB XMX_CHECK_ICD force_vk_vendor \
  INTC_ALT_DRIVER_EXTENSIONS_PATH XESS_HEAP DRIRC_CONFIGDIR XMX_TEST_SYS_MESA XMX_LAYER_FSR 2>/dev/null
# the GPUs install.sh finds: made-up folders in place of /sys/bus/pci/devices, so that the machine's own GPU has no
# say. None of the layer's unless a case names one
pci() { # <name> <device id>...: one Intel display device per id
  local d="$S/pci/$1" i=0 id; shift
  mkdir -p "$d"
  for id in "$@"; do
    mkdir -p "$d/0000:0$i:02.0"
    echo 0x8086 > "$d/0000:0$i:02.0/vendor"; echo 0x030000 > "$d/0000:0$i:02.0/class"; echo "$id" > "$d/0000:0$i:02.0/device"
    i=$((i + 1))
  done
}
pci none; pci xe3 0xb080; pci xe2 0xe20b; pci both 0xb080 0xe20b; pci hpg 0x56a0
export XMX_PCI_DEVICES="$S/pci/none"

checks=0; fails=0
ok() { # <what> <command...>: the command must succeed
  local what=$1; shift; checks=$((checks + 1))
  "$@" >/dev/null 2>&1 || { echo "FAIL: $what"; fails=$((fails + 1)); }
}
no() { # <what> <command...>: the command must fail
  local what=$1; shift; checks=$((checks + 1))
  if "$@" >/dev/null 2>&1; then echo "FAIL: $what"; fails=$((fails + 1)); fi
}
has() { grep -qF -- "$2" "$1"; }          # <file> <text>
line() { grep -qxF -- "$2" "$1"; }        # <file> <whole line>
is() { [ "$(cat "$1" 2>/dev/null)" = "$2" ]; }   # <file> <content>
run() { # <output file> <command...>: stdout and stderr into the file, the status returned
  local out=$1; shift
  "$@" > "$out" 2>&1 < /dev/null
}

# ---- the package: this tree's scripts, stand-ins for the binaries
mkdir -p "$PKG/lib/bundled" "$PKG/igc/neo/bin" "$PKG/igc/igc/local/lib" "$PKG/xess" "$PKG/ffx" "$PKG/ffxfg" "$PKG/layer" "$S/bin" "$S/icd"
cp "$TREE"/install.sh "$TREE"/uninstall.sh "$TREE"/enable.sh "$TREE"/disable.sh "$TREE"/xmx-launch.sh "$TREE"/xmx-stock.sh "$PKG/"
mkdir "$PKG/tools" && cp "$TREE"/tools/*.sh "$TREE"/tools/*.py "$PKG/tools/"
cp "$TREE/layer/gpu-ids.txt" "$TREE/layer/VkLayer_xess_xmx.json" "$PKG/layer/"
printf 'MZ the shim, IGDEXT_TRACE\n' > "$PKG/igdext64.dll"
printf 'MZ the stand-in for the Control Library, XESS_FG\n' > "$PKG/ControlLib.dll"
driver() { # <file> <text> [<linker options>]: a shared object that loads and holds the text the scripts look for in a
  # driver
  local f=$1 t=$2; shift 2
  printf 'const char xmx_test_driver[] = "%s";\n' "$t" |
    "$CC_BIN" -shared -fPIC -Wl,--build-id -x c - -x none -o "$f" "$@"
}
# the fallback SPIRV-Tools build (lib/bundled/), which the stand-ins link as the drivers do, with their run path lib/deps
printf 'int xmx_test_spirv;\n' | "$CC_BIN" -shared -fPIC -x c - -Wl,-soname,libSPIRV-Tools.so -o "$PKG/lib/bundled/libSPIRV-Tools.so" ||
  { echo "install-sandbox: the C compiler failed"; exit 2; }
for v in 26.1.2 26.3.2 stock-26.3.2; do
  mkdir -p "$PKG/lib/mesa-$v"
  m=${v#stock-}
  # "vkd3d|DXVK": what a driver with Mesa's driconf defaults compiled in holds (tools/session-check.sh, driver_facts)
  driver "$PKG/lib/mesa-$v/libvulkan_intel.so" "Mesa $m vkd3d|DXVK cmk2-c1" -L"$PKG/lib/bundled" -Wl,--no-as-needed \
    -lSPIRV-Tools -Wl,-rpath,'$ORIGIN/../deps' || { echo "install-sandbox: the C compiler failed"; exit 2; }
done
driver "$PKG/lib/libvulkan_intel.so" "xess-xmx: using the Mesa"
echo 26.3.2 > "$PKG/lib/active"
printf '#!/bin/sh\nexit 0\n' > "$PKG/igc/neo/bin/ocloc-25.18.1"; chmod +x "$PKG/igc/neo/bin/ocloc-25.18.1"
touch "$PKG/igc/igc/local/lib/libigc.so.2"
for f in libxess.dll libxess_fg.dll libxell.dll libxess_dx11.dll; do echo "the SDK's $f" > "$PKG/xess/$f"; done
for f in amd_fidelityfx_loader_dx12.dll amd_fidelityfx_upscaler_dx12.dll amd_fidelityfx_framegeneration_dx12.dll; do echo "AMD's $f" > "$PKG/ffx/$f"; done
for f in amd_fidelityfx_framegeneration_dx12.dll amd_fidelityfx_upscaler_dx12.dll dxgi.dll; do echo "the package's $f" > "$PKG/ffxfg/$f"; done
echo layer > "$PKG/layer/libVkLayer_xess_xmx.so"

# ---- stubs: every call is logged; curl must never be called (no downloads: the package has everything)
cat > "$S/bin/systemctl" <<EOF
#!/bin/sh
echo "systemctl \$*" >> "$CALLS"
exit 0
EOF
# vulkaninfo: the system's own Intel driver (the session check asks it for the system's Mesa version) answers with
# XMX_TEST_SYS_MESA when that is set
cat > "$S/bin/vulkaninfo" <<EOF
#!/bin/sh
echo "vulkaninfo \$*" >> "$CALLS"
v=26.3.2
case "\$VK_DRIVER_FILES" in /usr/share/vulkan/icd.d/*) v=\${XMX_TEST_SYS_MESA:-26.3.2} ;; esac
printf 'deviceName = Intel(R) Graphics (PTL)\ndriverInfo = Mesa %s\n' "\$v"
EOF
for c in curl pgrep; do printf '#!/bin/sh\necho "%s $*" >> "%s"\nexit 1\n' "$c" "$CALLS" > "$S/bin/$c"; done
chmod +x "$S/bin"/*
export PATH="$S/bin:$PATH"
: > "$CALLS"
full_disk() { # <on|off>: with "on", cp writes the first bytes of the file and fails
  rm -f "$S/bin/cp"
  [ "$1" = on ] || return 0
  cat > "$S/bin/cp" <<'EOF'
#!/bin/bash
args=("$@"); to=${args[-1]}
head -c 5 "${args[-2]}" > "$to"
echo "cp: error writing '$to': No space left on device" >&2
exit 1
EOF
  chmod +x "$S/bin/cp"
}

# ---- Steam: the main library and a second one. Protons: one with its own igdext64.dll, one without (and with the
# user's own user_settings.py), one in compatibilitytools.d. Prefixes: 111 with a stock igdext64.dll, 222 (second
# library) with "DriverStore" and somebody else's ControlLib.dll, 333 as Proton 11.0 leaves one (the driver store of
# Proton's template, with Wine's own drivers, and no igd_faux.inf_1 folder), 444 still being made (no driver store yet),
# 999 as GE-Proton leaves one, with somebody else's igdext64.dll in system32 (GE-Proton points XeSS at system32)
IGD=files/lib/wine/igdext/x86_64-windows
FAUX=drive_c/windows/system32/driverstore/filerepository/igd_faux.inf_1
WINEINF=drive_c/windows/system32/driverstore/filerepository/winebus.inf_1
MARK=.made-by-xess-xmx
mkdir -p "$ST/steamapps/common/Proton 10.0/$IGD" "$ST/steamapps/common/Proton 11.0" "$ST/compatibilitytools.d/GE-Proton10-20/$IGD" \
  "$ST/steamapps/compatdata/111/pfx/$FAUX" "$ST/steamapps/compatdata/111/pfx/drive_c/igdext_kernels" \
  "$L2/steamapps/compatdata/222/pfx/drive_c/windows/system32/DriverStore/FileRepository/igd_faux.inf_1" \
  "$ST/steamapps/compatdata/333/pfx/$WINEINF" "$ST/steamapps/compatdata/444/pfx/drive_c/windows/system32" \
  "$L2/steamapps/common/Game Two/bin" "$L2/steamapps/common/Game [3] x*y/bin"
echo "Wine's winebus.inf" > "$ST/steamapps/compatdata/333/pfx/$WINEINF/winebus.inf"
printf '"libraryfolders"\n{\n\t"0"\n\t{\n\t\t"path"\t\t"%s"\n\t}\n\t"1"\n\t{\n\t\t"path"\t\t"%s"\n\t}\n}\n' "$ST" "$L2" > "$ST/steamapps/libraryfolders.vdf"
touch "$ST/steam.sh" "$ST/steamapps/common/Proton 10.0/proton" "$ST/steamapps/common/Proton 11.0/proton" "$ST/compatibilitytools.d/GE-Proton10-20/proton"
echo "stock igdext of Proton 10" > "$ST/steamapps/common/Proton 10.0/$IGD/igdext64.dll"
echo "stock igdext of GE-Proton" > "$ST/compatibilitytools.d/GE-Proton10-20/$IGD/igdext64.dll"
echo 'user_settings = {"WINEDEBUG": "+timestamp"}' > "$ST/steamapps/common/Proton 11.0/user_settings.py"
echo "stock igdext in prefix 111" > "$ST/steamapps/compatdata/111/pfx/$FAUX/igdext64.dll"
echo failed > "$ST/steamapps/compatdata/111/pfx/drive_c/igdext_kernels/compile_failed.txt"
echo "-1 0123456789abcdef heap" > "$ST/steamapps/compatdata/111/pfx/drive_c/igdext_kernels/compile_failed_heap.txt"
echo "somebody else's ControlLib" > "$L2/steamapps/compatdata/222/pfx/drive_c/windows/system32/ControlLib.dll"
mkdir -p "$ST/steamapps/compatdata/999/pfx/$FAUX"
echo "stock igdext of GE-Proton in prefix 999" > "$ST/steamapps/compatdata/999/pfx/$FAUX/igdext64.dll"
echo "somebody else's igdext in system32" > "$ST/steamapps/compatdata/999/pfx/drive_c/windows/system32/igdext64.dll"
printf '"AppState"\n{\n\t"appid"\t"222"\n\t"installdir"\t"Game Two"\n}\n' > "$L2/steamapps/appmanifest_222.acf"
for g in "Game Two" "Game [3] x*y"; do
  echo "the game's frame generation" > "$L2/steamapps/common/$g/bin/amd_fidelityfx_framegeneration_dx12.dll"
  echo "the game's upscaler" > "$L2/steamapps/common/$g/bin/amd_fidelityfx_upscaler_dx12.dll"
done
# 777: both spellings of the driver store, as a prefix of Proton's template has them after proton-cachyos ran in it
# ("DriverStore" with proton-cachyos' own igdext64.dll next to the template's "driverstore"). Only where the file
# system does not fold case (SteamOS's prefixes do: there the two names are one folder)
UP=drive_c/windows/system32/DriverStore/FileRepository/igd_faux.inf_1
mkdir "$S/cs" && mkdir "$S/CS" 2>/dev/null && CASES=1 || CASES=0
rm -rf "$S/cs" "$S/CS"
if [ "$CASES" = 1 ]; then
  mkdir -p "$ST/steamapps/compatdata/777/pfx/$WINEINF" "$ST/steamapps/compatdata/777/pfx/$UP"
  echo "Wine's winebus.inf" > "$ST/steamapps/compatdata/777/pfx/$WINEINF/winebus.inf"
  echo "proton-cachyos' igdext in prefix 777" > "$ST/steamapps/compatdata/777/pfx/$UP/igdext64.dll"
else
  echo "note: this file system folds case: no checks of a prefix with both spellings of the driver store"
fi
# the reference: the libraries as they are without the package. What the test itself changes below (a Proton update, a
# new prefix folder) is done to the reference too; uninstall.sh deletes the prefixes' igdext_kernels folders
mkdir "$S/ref" && cp -a "$ST" "$S/ref/Steam" && cp -a "$L2" "$S/ref/lib2"
rm -rf "$S/ref/Steam/steamapps/compatdata/111/pfx/drive_c/igdext_kernels"
P10="$ST/steamapps/common/Proton 10.0"; GE="$ST/compatibilitytools.d/GE-Proton10-20"
P111="$ST/steamapps/compatdata/111/pfx"; P222="$L2/steamapps/compatdata/222/pfx"; P333="$ST/steamapps/compatdata/333/pfx"
P444="$ST/steamapps/compatdata/444/pfx"; P555="$L2/steamapps/compatdata/555/pfx"; P777="$ST/steamapps/compatdata/777/pfx"
P999="$ST/steamapps/compatdata/999/pfx"; S32=drive_c/windows/system32
ENVF="$HOME/.config/environment.d/50-xess-xmx.conf"; UNITS="$HOME/.config/systemd/user"; O="$S/out"; mkdir "$O"
tree_state() { ( cd "$S" && find home/.local home/.config lib2 \( -type f -o -type l \) -exec sha256sum {} + 2>/dev/null | sort -k2 ); }

# ---- 1. install.sh, the patched driver
# a copy in lib/deps that no driver links any more (libdisplay-info.so.3 of an older driver)
mkdir -p "$PKG/lib/deps" && echo "an old copy" > "$PKG/lib/deps/libdisplay-info.so.3"
ok "install.sh runs" run "$O/install" env XMX_DRIVER=patched bash "$PKG/install.sh"
ok "lib/deps: SPIRV-Tools for the drivers" test -f "$PKG/lib/deps/libSPIRV-Tools.so"
ok "lib/deps: a copy no driver links any more goes" test ! -e "$PKG/lib/deps/libdisplay-info.so.3"
ok "environment file" test -f "$ENVF"
ok "environment: the package's ICD first" grep -q "^VK_DRIVER_FILES=$PKG/run/intel_icd.json\(:\|\$\)" "$ENVF"
ok "environment: vkd3d-proton extensions" line "$ENVF" "VKD3D_DISABLE_EXTENSIONS=VK_EXT_descriptor_buffer,VK_EXT_descriptor_heap,VK_KHR_present_wait2"
ok "environment: kernel folder" line "$ENVF" "ANV_CM_KERNEL_DIR=$PKG/kernels"
ok "environment: compile script" line "$ENVF" "ANV_CM_HELPER=$PKG/tools/cm-compile.sh"
ok "environment: vendor id" line "$ENVF" "force_vk_vendor=0"
ok "environment: the shim's folder" line "$ENVF" "INTC_ALT_DRIVER_EXTENSIONS_PATH='C:\\windows\\system32\\driverstore\\filerepository\\igd_faux.inf_1'"
no "environment: no stock-mode variables" grep -q "^MESA=\|^VK_ADD_LAYER_PATH=\|^XMX_LAYER_HELPER=" "$ENVF"
ok "ICD file names the package's library" has "$PKG/run/intel_icd.json" "\"library_path\": \"$PKG/lib/libvulkan_intel.so\""
ok "mode kept for later runs" is "$PKG/run/driver-mode" patched
ok "Proton 10: shim in" cmp "$PKG/igdext64.dll" "$P10/$IGD/igdext64.dll"
ok "Proton 10: original kept" is "$P10/$IGD/igdext64.dll.stock" "stock igdext of Proton 10"
ok "GE-Proton: shim in" cmp "$PKG/igdext64.dll" "$GE/$IGD/igdext64.dll"
ok "prefix 111: shim in" cmp "$PKG/igdext64.dll" "$P111/$FAUX/igdext64.dll"
ok "prefix 111: original kept" is "$P111/$FAUX/igdext64.dll.stock" "stock igdext in prefix 111"
ok "prefix 111: ControlLib.dll in" cmp "$PKG/ControlLib.dll" "$P111/drive_c/windows/system32/ControlLib.dll"
ok "prefix 111: failed-compile marker gone" test ! -e "$P111/drive_c/igdext_kernels/compile_failed.txt"
ok "prefix 111: the marker set aside for XESS_HEAP=1 gone" test ! -e "$P111/drive_c/igdext_kernels/compile_failed_heap.txt"
ok "prefix 222 (DriverStore): shim in" cmp "$PKG/igdext64.dll" "$P222/drive_c/windows/system32/DriverStore/FileRepository/igd_faux.inf_1/igdext64.dll"
ok "prefix 222: no second driver store folder made" test ! -e "$P222/drive_c/windows/system32/driverstore"
ok "prefix 222: somebody else's ControlLib.dll stays" is "$P222/drive_c/windows/system32/ControlLib.dll" "somebody else's ControlLib"
ok "prefix 111: Proton's folder not marked as the package's" test ! -e "$P111/$FAUX/$MARK"
ok "prefix 222: Proton's folder not marked as the package's" test ! -e "$P222/drive_c/windows/system32/DriverStore/FileRepository/igd_faux.inf_1/$MARK"
ok "prefix 333 (Proton 11.0): folder made, shim in" cmp "$PKG/igdext64.dll" "$P333/$FAUX/igdext64.dll"
ok "prefix 333: the folder marked as the package's" test -f "$P333/$FAUX/$MARK"
ok "prefix 333: ControlLib.dll in" cmp "$PKG/ControlLib.dll" "$P333/drive_c/windows/system32/ControlLib.dll"
ok "prefix 333: Wine's drivers stay" is "$P333/$WINEINF/winebus.inf" "Wine's winebus.inf"
ok "prefix 444 (still being made): no driver store made" test ! -e "$P444/drive_c/windows/system32/driverstore"
ok "prefix 444: no ControlLib.dll yet" test ! -e "$P444/drive_c/windows/system32/ControlLib.dll"
# GE-Proton's INTC_ALT_DRIVER_EXTENSIONS_PATH=C:\Windows\System32: the shim also in the system32 of every prefix that
# has its driver store
for p in "$P111" "$P222" "$P333"; do
  id=${p%/pfx}; id=${id##*/}
  ok "prefix $id: shim in system32" cmp "$PKG/igdext64.dll" "$p/$S32/igdext64.dll"
done
ok "prefix 444: no shim in system32 yet" test ! -e "$P444/$S32/igdext64.dll"
ok "prefix 999 (GE-Proton): shim in the driver store" cmp "$PKG/igdext64.dll" "$P999/$FAUX/igdext64.dll"
ok "prefix 999: shim in system32" cmp "$PKG/igdext64.dll" "$P999/$S32/igdext64.dll"
ok "prefix 999: the igdext64.dll that was in system32 kept" is "$P999/$S32/igdext64.dll.stock" "somebody else's igdext in system32"
if [ "$CASES" = 1 ]; then
  # Wine takes "driverstore" as it is written when it looks up the lower-case path, and never looks into "DriverStore"
  ok "prefix 777 (both spellings): shim in DriverStore" cmp "$PKG/igdext64.dll" "$P777/$UP/igdext64.dll"
  ok "prefix 777: proton-cachyos' file kept" is "$P777/$UP/igdext64.dll.stock" "proton-cachyos' igdext in prefix 777"
  ok "prefix 777: the folder made in driverstore as well, shim in" cmp "$PKG/igdext64.dll" "$P777/$FAUX/igdext64.dll"
  ok "prefix 777: that folder marked as the package's" test -f "$P777/$FAUX/$MARK"
  ok "prefix 777: proton-cachyos' folder not marked" test ! -e "$P777/$UP/$MARK"
fi
for p in "$P10" "$ST/steamapps/common/Proton 11.0" "$GE"; do
  ok "hook in ${p##*/}" has "$p/user_settings.py" "xess-xmx proton hook"
done
ok "Proton 11: the user's settings kept" is "$ST/steamapps/common/Proton 11.0/user_settings.user.py" 'user_settings = {"WINEDEBUG": "+timestamp"}'
ok "Proton 11: the hook file runs and hands on the user's settings" python3 -c '
import runpy, sys
d = runpy.run_path(sys.argv[1])
assert d["user_settings"].get("WINEDEBUG") == "+timestamp", d["user_settings"]' "$ST/steamapps/common/Proton 11.0/user_settings.py"
ok "watcher: Proton 10's igdext64.dll" line "$UNITS/xess-xmx-shim.path" "PathChanged=$P10/$IGD/igdext64.dll"
ok "watcher: prefixes of the second library" line "$UNITS/xess-xmx-shim.path" "PathModified=$L2/steamapps/compatdata"
ok "watcher: compatibilitytools.d" line "$UNITS/xess-xmx-shim.path" "PathModified=$ST/compatibilitytools.d"
ok "watcher: runs install.sh" line "$UNITS/xess-xmx-shim.service" "ExecStart=/bin/bash \"$PKG/install.sh\""
ok "watcher: without downloads and environment" line "$UNITS/xess-xmx-shim.service" "Environment=XMX_NO_ENV=1 XMX_WAIT_PREFIX=90"
ok "session check: unit" line "$UNITS/xess-xmx-check.service" "ExecStart=/bin/bash \"$HOME/.config/xess-xmx/session-check.sh\""
ok "session check: its copy outside the package" test -f "$HOME/.config/xess-xmx/session-check.sh"
ok "driver check passed" has "$O/install" "== driver check: loads fine"
ok "driver status" grep -q "^ok .*Mesa 26.3.2" "$HOME/.cache/xess-xmx/driver-status"
ok "systemd: session environment set" grep -q "^systemctl --user set-environment VK_DRIVER_FILES=$PKG/run/intel_icd.json" "$CALLS"
ok "systemd: watcher enabled" line "$CALLS" "systemctl --user enable xess-xmx-shim.path"
ok "systemd: session check enabled" line "$CALLS" "systemctl --user enable xess-xmx-check.service"
no "nothing downloaded" grep -q "^curl" "$CALLS"

# ---- 2. again: nothing to do, nothing changed
tree_state > "$O/state1"; cp "$ENVF" "$O/env1"
ok "install.sh again" run "$O/install2" bash "$PKG/install.sh"
ok "again: no file updated" has "$O/install2" "== shim: 0 file(s) updated"
tree_state > "$O/state2"
ok "again: every file as it was" cmp "$O/state1" "$O/state2"
ok "again: prefix 999: system32's own igdext64.dll still kept" is "$P999/$S32/igdext64.dll.stock" "somebody else's igdext in system32"

# ---- 3. the default among the patched drivers (lib/active), by prefix
ok "switch-driver.sh 26.1" run "$O/switch" bash "$PKG/tools/switch-driver.sh" 26.1
ok "switch: lib/active" is "$PKG/lib/active" 26.1.2
ok "switch: list" run "$O/list" bash "$PKG/tools/switch-driver.sh"
ok "switch: the default is marked" line "$O/list" "* 26.1.2 (default)"
ok "switch: the unpatched driver is listed" line "$O/list" "  stock-26.3.2"
no "switch: no such driver" run "$O/switch2" bash "$PKG/tools/switch-driver.sh" 99
ok "switch: lib/active stays" is "$PKG/lib/active" 26.1.2
ok "switch-driver.sh 26.3" run "$O/switch3" bash "$PKG/tools/switch-driver.sh" 26.3
ok "switch: back" is "$PKG/lib/active" 26.3.2
no "switch: the unpatched driver cannot be the default" run "$O/switch4" bash "$PKG/tools/switch-driver.sh" stock
ok "switch: says how that one is chosen" has "$O/switch4" "XMX_DRIVER=stock ./install.sh"
# the driver of the retired perf mode, as an older release left it in lib/ (a new release unpacked over it): not one
# of the package's drivers any more. The next run of install.sh removes it (4)
mkdir -p "$PKG/lib/mesa-perf-26.3.2"
driver "$PKG/lib/mesa-perf-26.3.2/libvulkan_intel.so" "Mesa 26.3.2 xess-xmx-perf vkd3d|DXVK cmk2-c1"
# and a link under such a name, to a folder of the user's own
mkdir "$S/own-build" && echo "the user's build log" > "$S/own-build/build.log"
driver "$S/own-build/libvulkan_intel.so" "Mesa 26.3.1 xess-xmx-perf"
ln -s "$S/own-build" "$PKG/lib/mesa-perf-26.3.1"
ok "switch: list, next to a perf driver an older release left" run "$O/list2" bash "$PKG/tools/switch-driver.sh"
no "switch: that driver is not listed" grep -q perf "$O/list2"
no "switch: nor chosen" run "$O/switch5" bash "$PKG/tools/switch-driver.sh" perf
ok "switch: lib/active stays" is "$PKG/lib/active" 26.3.2

# ---- 4. stock mode: the unpatched driver and the layer
ok "install.sh, stock mode" run "$O/install3" env XMX_DRIVER=stock bash "$PKG/install.sh"
ok "stock: unpatched Mesa" line "$ENVF" "MESA=stock-26.3.2"
ok "stock: layer folder" line "$ENVF" "VK_ADD_LAYER_PATH=$PKG/layer"
ok "stock: layer on" line "$ENVF" "VK_LOADER_LAYERS_ENABLE=VK_LAYER_XESS_xmx"
ok "stock: compile script" line "$ENVF" "XMX_LAYER_HELPER=$PKG/tools/cm-compile.sh"
ok "stock: compiler" line "$ENVF" "XMX_IGC_DIR=$PKG/igc"
ok "stock: mode kept" is "$PKG/run/driver-mode" stock
ok "stock: what the session check tests" is "$PKG/run/session-driver" stock
ok "stock: the driver check tested the unpatched driver" has "$HOME/.cache/xess-xmx/driver-status" "$PKG/lib/mesa-stock-26.3.2/libvulkan_intel.so"
ok "stock: the perf driver an older release left is gone" test ! -e "$PKG/lib/mesa-perf-26.3.2"
ok "stock: and said so" has "$O/install3" "lib/mesa-perf-26.3.2 (perf mode was retired)"
ok "stock: a link under such a name goes, the files it leads to stay" \
  test ! -L "$PKG/lib/mesa-perf-26.3.1" -a -f "$S/own-build/libvulkan_intel.so" -a -f "$S/own-build/build.log"
ok "stock: the other drivers stay" test -f "$PKG/lib/mesa-stock-26.3.2/libvulkan_intel.so" -a -f "$PKG/lib/mesa-26.3.2/libvulkan_intel.so"

# ---- 4b. the retired perf mode: XMX_DRIVER=perf, the choice of it that an older release kept, and a session still
# set to it are stock mode, and said so
: > "$CALLS"
ok "install.sh, XMX_DRIVER=perf" run "$O/perf" env XMX_DRIVER=perf bash "$PKG/install.sh"
ok "perf: says that perf mode was retired" has "$O/perf" "perf mode was retired"
ok "perf: the unpatched Mesa" line "$ENVF" "MESA=stock-26.3.2"
ok "perf: layer on" line "$ENVF" "VK_LOADER_LAYERS_ENABLE=VK_LAYER_XESS_xmx"
ok "perf: kept as stock" is "$PKG/run/driver-mode" stock
ok "perf: what the session check tests" is "$PKG/run/session-driver" stock
ok "perf: the driver check tested the unpatched driver" \
  has "$HOME/.cache/xess-xmx/driver-status" "$PKG/lib/mesa-stock-26.3.2/libvulkan_intel.so"
ok "perf: the session gets the unpatched driver" grep -q "^systemctl --user set-environment MESA=stock-26.3.2 " "$CALLS"
echo perf > "$PKG/run/driver-mode"   # the choice as an older release kept it
ok "install.sh with perf kept by an older release" run "$O/perf2" bash "$PKG/install.sh"
ok "perf kept: says that perf mode was retired" has "$O/perf2" "perf mode was retired"
ok "perf kept: the unpatched Mesa" line "$ENVF" "MESA=stock-26.3.2"
ok "perf kept: kept as stock from now on" is "$PKG/run/driver-mode" stock
ok "install.sh again" run "$O/perf3" bash "$PKG/install.sh"
no "again: no word of perf mode any more" has "$O/perf3" "perf mode was retired"
no "an unknown mode is refused" run "$O/bad" env XMX_DRIVER=fast bash "$PKG/install.sh"
ok "refused: the modes named" has "$O/bad" "(auto, stock, patched)"
ok "refused: the mode stays" is "$PKG/run/driver-mode" stock
# a session that install.sh of an older release set to perf mode, a new release unpacked over it and install.sh not
# run again (MESA=perf-26.3.2, which the package's ICD replaces by the unpatched driver)
echo perf > "$PKG/run/session-driver"
ok "session check, a perf session: fine" run "$O/pcheck" env MESA=perf-26.3.2 bash "$PKG/tools/session-check.sh"
ok "session check, a perf session: stock mode, the unpatched driver" \
  has "$O/pcheck" "stock mode, stock-26.3.2: the package's ANV loads"
ok "session check, a perf session: says that perf mode was retired" has "$O/pcheck" "perf mode was retired"
ok "session check, a perf session: the driver checked" \
  has "$HOME/.cache/xess-xmx/driver-status" "$PKG/lib/mesa-stock-26.3.2/libvulkan_intel.so"
cp "$PKG/lib/mesa-stock-26.3.2/libvulkan_intel.so" "$S/goods.so"
echo "not a library" > "$PKG/lib/mesa-stock-26.3.2/libvulkan_intel.so"
ok "session check, a perf session, the driver does not load: the session goes on" \
  run "$O/pcheck2" env MESA=perf-26.3.2 bash "$PKG/tools/session-check.sh"
ok "session check, a perf session: the system's drivers, the layer off" \
  grep -q "^systemctl --user set-environment MESA= VK_ADD_LAYER_PATH= VK_LOADER_LAYERS_ENABLE=\$" "$CALLS"
ok "session check, a perf session: no patched driver takes over" is "$PKG/lib/active" 26.3.2
cp "$S/goods.so" "$PKG/lib/mesa-stock-26.3.2/libvulkan_intel.so"
echo stock > "$PKG/run/session-driver"

# ---- 4c. the choice by GPU (XMX_DRIVER=auto, or no choice made before)
auto() { # <case> <pci folder> -> what the session runs after XMX_DRIVER=auto ./install.sh on that machine
  run "$O/auto-$1" env XMX_DRIVER=auto XMX_PCI_DEVICES="$S/pci/$2" bash "$PKG/install.sh" || return 1
  cat "$PKG/run/session-driver"
}
ok "by GPU, Xe3: stock" test "$(auto xe3 xe3)" = stock
ok "by GPU, Xe3: no mode kept" test ! -e "$PKG/run/driver-mode"
ok "by GPU, Xe3: the environment" line "$ENVF" "MESA=stock-26.3.2"
ok "by GPU, Xe2: stock" test "$(auto xe2 xe2)" = stock
ok "by GPU, Xe2: the environment" line "$ENVF" "MESA=stock-26.3.2"
ok "by GPU, Xe3 and Xe2 in one machine: stock" test "$(auto both both)" = stock
ok "by GPU, Xe-HPG: patched" test "$(auto hpg hpg)" = patched
ok "by GPU, none of the layer's GPUs: patched" test "$(auto none none)" = patched
mv "$PKG/lib/mesa-stock-26.3.2" "$S/stock.away"
ok "by GPU, Xe3, a package without the unpatched driver (the perf driver left): patched" \
  test "$(auto xe3-nostock xe3)" = patched
mkdir "$PKG/lib/mesa-perf-26.3.2" && touch "$PKG/lib/mesa-perf-26.3.2/libvulkan_intel.so"
no "stock mode without that driver is refused" run "$O/stock3" env XMX_DRIVER=stock bash "$PKG/install.sh"
no "so is XMX_DRIVER=perf" run "$O/perf4" env XMX_DRIVER=perf bash "$PKG/install.sh"
ok "... and nothing is removed then" test -f "$PKG/lib/mesa-perf-26.3.2/libvulkan_intel.so"
mv "$S/stock.away" "$PKG/lib/mesa-stock-26.3.2"
# a mode chosen once stays: patched chosen on Xe3 is not replaced by that GPU's default
ok "install.sh, patched chosen on Xe3" \
  run "$O/keep" env XMX_DRIVER=patched XMX_PCI_DEVICES="$S/pci/xe3" bash "$PKG/install.sh"
ok "install.sh again on Xe3" run "$O/keep2" env XMX_PCI_DEVICES="$S/pci/xe3" bash "$PKG/install.sh"
ok "a mode chosen earlier stays" is "$PKG/run/session-driver" patched
echo future > "$PKG/run/driver-mode"
ok "install.sh with a mode in run/driver-mode that this version does not know" run "$O/keep3" env XMX_PCI_DEVICES="$S/pci/xe3" bash "$PKG/install.sh"
ok "an unknown kept mode: the choice by GPU" is "$PKG/run/session-driver" stock
ok "install.sh, mode by GPU again" run "$O/install4" env XMX_DRIVER=auto bash "$PKG/install.sh"
ok "auto: the kept mode is gone" test ! -e "$PKG/run/driver-mode"
ok "install.sh, patched again" run "$O/install5" env XMX_DRIVER=patched bash "$PKG/install.sh"
ok "patched again: the environment file as in the first run" cmp "$O/env1" "$ENVF"

# ---- 5. the session check, when a driver stops loading
: > "$CALLS"
ok "session check: fine" run "$O/check" bash "$PKG/tools/session-check.sh"
no "session check: fine, the session is left alone" grep -q "set-environment" "$CALLS"
# lib/deps when objdump and readelf are there but fail, at the first login after the drivers changed: the copies stay,
# nothing of that is kept, and the next login reads the drivers again
DEPS="$PKG/lib/deps"
drivers() { local so; for so in "$PKG"/lib/mesa-*/libvulkan_intel.so; do "$1" "$so"; done; }   # <function>, for each
renew() { cp -p "$1" "$1.x" && mv -f "$1.x" "$1"; }   # the same driver with another inode
echo "an old copy" > "$DEPS/libdisplay-info.so.3"; echo "put there by hand" > "$DEPS/libother.so.1"
drivers renew
for c in objdump readelf; do printf '#!/bin/sh\nexit 1\n' > "$S/bin/$c"; chmod +x "$S/bin/$c"; done
ok "lib/deps: session check, objdump fails" run "$O/deps1" bash "$PKG/tools/session-check.sh"
ok "lib/deps: ... every copy stays" test -f "$DEPS/libSPIRV-Tools.so" -a -f "$DEPS/libdisplay-info.so.3"
rm "$S/bin/objdump" "$S/bin/readelf"
ok "lib/deps: session check, objdump works again" run "$O/deps2" bash "$PKG/tools/session-check.sh"
ok "lib/deps: ... the drivers' library stays, the old copy goes" \
  test -f "$DEPS/libSPIRV-Tools.so" -a ! -e "$DEPS/libdisplay-info.so.3"
ok "lib/deps: ... a file of another name is not the script's to remove" is "$DEPS/libother.so.1" "put there by hand"
rm "$DEPS/libother.so.1"
# what the session check of a release up to 20261222 kept of such a failure: the drirc line alone
half() { local d=${1%/*}; printf '%s\ndrirc builtin\n' "$(stat -c '%s %.Y %i' "$1")" > "$HOME/.cache/xess-xmx/driver-facts-${d##*/}"; }
drivers half
ok "lib/deps: session check, half an answer kept by an older release" run "$O/deps3" bash "$PKG/tools/session-check.sh"
ok "lib/deps: ... the drivers' library stays" test -f "$DEPS/libSPIRV-Tools.so"
# another build of the same size in a driver's place, with its time and inode (a release unpacked over an older one)
so="$PKG/lib/mesa-26.3.2/libvulkan_intel.so"; cp -p "$so" "$S/keep.so"; same=$(stat -c '%s %.Y %i' "$so")
driver "$S/another.so" "Mesa 26.3.2 vkd3x|DXVK cmk2-c1" -L"$PKG/lib/bundled" -Wl,--no-as-needed -lSPIRV-Tools \
  -Wl,-rpath,'$ORIGIN/../deps'
cat "$S/another.so" > "$so"; touch -r "$S/keep.so" "$so"
ok "another build in a driver's place: the same size, time and inode" test "$(stat -c '%s %.Y %i' "$so")" = "$same"
ok "another build in a driver's place: session check" run "$O/deps4" bash "$PKG/tools/session-check.sh" --dry-run
ok "another build in a driver's place: it is read again" \
  has "$HOME/.cache/xess-xmx/driver-status" "this driver has no driconf defaults"
cat "$S/keep.so" > "$so"
: > "$CALLS"
# the layer's kernels of an older generation go, once one of the generation the package's layer computes now is there;
# that file's name comes from the layer's own code (layer/src/compile.c)
K="$HOME/.cache/xess-xmx/kernels"
printf 'the layer, packer version cml1-l1\n' > "$PKG/layer/libVkLayer_xess_xmx.so"
"$CC_BIN" -std=c11 -Wno-format-truncation -o "$S/cmlname" "$TREE/layer/tests/test_compile.c" "$TREE/layer/src/compile.c" \
  "$TREE/layer/src/cmk.c" "$TREE/layer/src/placeholder.c" -lpthread || { echo "install-sandbox: the C compiler failed"; exit 2; }
cur=$(ANV_CM_HELPER="$PKG/tools/cm-compile.sh" "$S/cmlname" name 0xb080 xe3 128 0)
curbl=$(ANV_CM_HELPER="$PKG/tools/cm-compile.sh" "$S/cmlname" name 0xb080 xe3 128 1)
mkdir -p "$K"
old="$K/0123456789abcdef_b080_xe3-g128_0badc0de.cml"
touch "$old" "$K/0123456789abcdef_b080_0badc0de.cmk" "$K/notes.txt"
ok "kernel cache: the layer's file names" test "${cur%/*}" = "$K" -a "${curbl%/*}" = "$K" -a "$cur" != "$curbl"
ok "kernel cache: session check" run "$O/kc1" bash "$PKG/tools/session-check.sh"
ok "kernel cache: an older generation of the layer stays while none of the current one is there" test -e "$old"
touch "$cur" "$curbl"
ok "kernel cache: session check again" run "$O/kc2" bash "$PKG/tools/session-check.sh"
ok "kernel cache: then it goes" test ! -e "$old"
ok "kernel cache: the current generation stays" test -e "$cur" -a -e "$curbl"
ok "kernel cache: the driver's files and other files are not the layer's to remove" test -e "$K/0123456789abcdef_b080_0badc0de.cmk" -a -e "$K/notes.txt"
# where a driver takes Mesa's driconf defaults from: the package's carry their own (no note); one that reads the
# system's /usr/share/drirc.d is reported when the system's Mesa is another version or unknown; one without any, always
STATUS="$HOME/.cache/xess-xmx/driver-status"
no "driconf: no note for a driver with its own defaults" grep -q "note: this driver" "$STATUS"
mkdir "$S/drv-system" "$S/drv-none"
driver "$S/drv-system/libvulkan_intel.so" "Mesa 26.3.2 /usr/share/drirc.d cmk2-c1"
driver "$S/drv-none/libvulkan_intel.so" "Mesa 26.3.2 /usr/local/share/drirc.d cmk2-c1"
check_lib() { # <driver> [variable=value ...]: the session check's dry run on that driver
  local lib=$1; shift
  rm -f "$HOME/.cache/xess-xmx/system-mesa"   # the system's Mesa version is asked again (XMX_TEST_SYS_MESA)
  # (not in $S/icd: that is the system's ICD folder of the xmx-stock.sh checks below)
  printf '{ "ICD": { "api_version": "1.4.348", "library_path": "%s" }, "file_format_version": "1.0.1" }\n' "$lib" > "$S/check-icd.json"
  env "$@" XMX_CHECK_LIB="$lib" XMX_CHECK_ICD="$S/check-icd.json" bash "$PKG/tools/session-check.sh" --dry-run
}
ok "driconf: a driver on the system's files, another Mesa there" run "$O/drirc1" check_lib "$S/drv-system/libvulkan_intel.so" XMX_TEST_SYS_MESA=26.1.2
ok "driconf: ... is reported with the system's version" has "$STATUS" "takes Mesa's per-game defaults from the system's /usr/share/drirc.d, which belongs to Mesa 26.1.2"
ok "driconf: a driver on the system's files, the same Mesa there" run "$O/drirc1b" check_lib "$S/drv-system/libvulkan_intel.so" XMX_TEST_SYS_MESA=26.3.2
no "driconf: ... is not reported" grep -q "note: this driver" "$STATUS"
ok "driconf: a driver without defaults" run "$O/drirc2" check_lib "$S/drv-none/libvulkan_intel.so"
ok "driconf: ... is reported" has "$STATUS" "this driver has no driconf defaults"
ok "driconf: DRIRC_CONFIGDIR in the session" run "$O/drirc3" check_lib "$PKG/lib/mesa-26.3.2/libvulkan_intel.so" DRIRC_CONFIGDIR=/somewhere
ok "driconf: ... is reported as ignored by a driver with its own defaults" has "$STATUS" "DRIRC_CONFIGDIR is set: this driver ignores it"
ok "driconf: DRIRC_CONFIGDIR and a driver on the system's files" run "$O/drirc4" check_lib "$S/drv-system/libvulkan_intel.so" DRIRC_CONFIGDIR=/somewhere XMX_TEST_SYS_MESA=26.3.2
ok "driconf: ... is reported as read by that driver" has "$STATUS" "DRIRC_CONFIGDIR is set: this driver and the system's Mesa drivers read that folder"
rm -f "$HOME/.cache/xess-xmx/system-mesa"
ok "driconf: the status of the session's driver again" run "$O/check1b" bash "$PKG/tools/session-check.sh" --dry-run
no "driconf: ... without a note" grep -q "note: this driver\|DRIRC_CONFIGDIR is set" "$STATUS"
cp "$PKG/lib/mesa-26.3.2/libvulkan_intel.so" "$S/good.so"
echo "not a library" > "$PKG/lib/mesa-26.3.2/libvulkan_intel.so"
no "session check, dry run: the broken driver fails" run "$O/check2" bash "$PKG/tools/session-check.sh" --dry-run
ok "session check, dry run: status" grep -q "^FAILED " "$HOME/.cache/xess-xmx/driver-status"
ok "session check, dry run: nothing switched" is "$PKG/lib/active" 26.3.2
ok "session check: another driver of the package takes over" run "$O/check3" bash "$PKG/tools/session-check.sh"
ok "session check: lib/active" is "$PKG/lib/active" 26.1.2
ok "session check: says so" has "$O/check3" "switched to the package's Mesa 26.1.2 driver"
no "session check: the session keeps the package's driver" grep -q "set-environment" "$CALLS"
cp "$PKG/lib/mesa-26.1.2/libvulkan_intel.so" "$S/good2.so"
echo "not a library" > "$PKG/lib/mesa-26.1.2/libvulkan_intel.so"
ok "session check: no driver loads, the session goes on" run "$O/check4" bash "$PKG/tools/session-check.sh"
ok "session check: the session gets the system's drivers back" grep -q "^systemctl --user set-environment VK_DRIVER_FILES=.* VKD3D_DISABLE_EXTENSIONS= ANV_CM_KERNEL_DIR= ANV_CM_HELPER=\$" "$CALLS"
no "session check: the package's ICD is not in that list" grep -q "set-environment VK_DRIVER_FILES=[^ ]*$PKG" "$CALLS"
cp "$S/good.so" "$PKG/lib/mesa-26.3.2/libvulkan_intel.so"; cp "$S/good2.so" "$PKG/lib/mesa-26.1.2/libvulkan_intel.so"
echo 26.3.2 > "$PKG/lib/active"
# the copy outside the package: runs the package's check, and without the package folder points the session back
ok "session check copy: runs the package's" run "$O/stub" bash "$HOME/.config/xess-xmx/session-check.sh" --dry-run
mv "$PKG" "$PKG.gone"; : > "$CALLS"
no "session check copy, package gone, dry run" run "$O/stub2" bash "$HOME/.config/xess-xmx/session-check.sh" --dry-run
ok "session check copy, package gone: says so" has "$O/stub2" "package folder $PKG not found"
ok "session check copy, package gone: the session goes on" run "$O/stub3" bash "$HOME/.config/xess-xmx/session-check.sh"
ok "session check copy, package gone: the system's drivers" grep -q "^systemctl --user set-environment VK_DRIVER_FILES=.* MESA= VK_ADD_LAYER_PATH= VK_LOADER_LAYERS_ENABLE=\$" "$CALLS"
mv "$PKG.gone" "$PKG"

# ---- 6. the watcher's run: a Proton update brought its own igdext64.dll back, prefix 444 has its driver store now
# (made by Proton 11.0: no igd_faux.inf_1 folder), and a new prefix 555 of the second library has the folder (made by
# Proton Experimental: the folder without the file)
wine_inf() { mkdir -p "$1/$WINEINF" && echo "Wine's winebus.inf" > "$1/$WINEINF/winebus.inf"; }   # <pfx>: Proton's template
for t in "$ST" "$S/ref/Steam"; do
  echo "stock igdext of Proton 10, updated" > "$t/steamapps/common/Proton 10.0/$IGD/igdext64.dll"
  wine_inf "$t/steamapps/compatdata/444/pfx"
done
mkdir -p "$P555/$FAUX" "$S/ref/lib2/steamapps/compatdata/555/pfx/$FAUX"
ok "install.sh as the watcher" run "$O/watch" env XMX_NO_ENV=1 XMX_WAIT_PREFIX=1 bash "$PKG/install.sh"
ok "watcher: shim back in Proton 10" cmp "$PKG/igdext64.dll" "$P10/$IGD/igdext64.dll"
ok "watcher: the new original kept" is "$P10/$IGD/igdext64.dll.stock" "stock igdext of Proton 10, updated"
ok "watcher: prefix 444 (Proton 11.0): folder made, shim in" cmp "$PKG/igdext64.dll" "$P444/$FAUX/igdext64.dll"
ok "watcher: prefix 444: the folder marked as the package's" test -f "$P444/$FAUX/$MARK"
ok "watcher: prefix 444: ControlLib.dll in" cmp "$PKG/ControlLib.dll" "$P444/drive_c/windows/system32/ControlLib.dll"
ok "watcher: prefix 444: shim in system32" cmp "$PKG/igdext64.dll" "$P444/$S32/igdext64.dll"
ok "watcher: prefix 555 (Proton's folder): shim in" cmp "$PKG/igdext64.dll" "$P555/$FAUX/igdext64.dll"
ok "watcher: prefix 555: Proton's folder not marked" test ! -e "$P555/$FAUX/$MARK"
ok "watcher: prefix 555: ControlLib.dll in" cmp "$PKG/ControlLib.dll" "$P555/drive_c/windows/system32/ControlLib.dll"
ok "watcher: prefix 555: shim in system32" cmp "$PKG/igdext64.dll" "$P555/$S32/igdext64.dll"
ok "watcher: the environment file is not written" cmp "$O/env1" "$ENVF"
# the watcher waiting: a prefix whose driver store appears after the first pass gets the folder from the poll
P666="$ST/steamapps/compatdata/666/pfx"
mkdir -p "$P666/drive_c/windows/system32" "$S/ref/Steam/steamapps/compatdata/666/pfx/drive_c/windows/system32"
env XMX_NO_ENV=1 XMX_WAIT_PREFIX=4 bash "$PKG/install.sh" > "$O/watch2" 2>&1 < /dev/null &
sleep 1
wine_inf "$P666"; wine_inf "$S/ref/Steam/steamapps/compatdata/666/pfx"
ok "install.sh as the watcher, waiting" wait $!
ok "watcher, waiting: folder made in the new prefix, shim in" cmp "$PKG/igdext64.dll" "$P666/$FAUX/igdext64.dll"
ok "watcher, waiting: the folder marked as the package's" test -f "$P666/$FAUX/$MARK"
ok "watcher, waiting: ControlLib.dll in" cmp "$PKG/ControlLib.dll" "$P666/drive_c/windows/system32/ControlLib.dll"
ok "watcher, waiting: shim in system32 of the new prefix" cmp "$PKG/igdext64.dll" "$P666/$S32/igdext64.dll"

# a full disk while the watcher runs, after another Proton update and with another new prefix: what a copy was to
# replace stays, however often the watcher comes by, and no half file is left; with room again everything goes in
P1000="$ST/steamapps/compatdata/1000/pfx"
for t in "$ST" "$S/ref/Steam"; do
  echo "stock igdext of Proton 10, updated twice" > "$t/steamapps/common/Proton 10.0/$IGD/igdext64.dll"
  wine_inf "$t/steamapps/compatdata/1000/pfx"
done
full_disk on
ok "install.sh as the watcher, the disk full" run "$O/full" env XMX_NO_ENV=1 XMX_WAIT_PREFIX=4 bash "$PKG/install.sh"
full_disk off
ok "full disk: cp failed" has "$O/full" "No space left on device"
ok "full disk: Proton 10's new file stays" is "$P10/$IGD/igdext64.dll" "stock igdext of Proton 10, updated twice"
ok "full disk: the original kept before stays" is "$P10/$IGD/igdext64.dll.stock" "stock igdext of Proton 10, updated"
ok "full disk: no half file in the new prefix" \
  test ! -e "$P1000/$FAUX/igdext64.dll" -a ! -e "$P1000/$S32/igdext64.dll" -a ! -e "$P1000/$S32/ControlLib.dll"
ok "full disk: nor anywhere else" test -z "$(find "$ST" "$L2" -name '*.xmx-new')"
ok "install.sh as the watcher, room again" run "$O/full2" env XMX_NO_ENV=1 XMX_WAIT_PREFIX=1 bash "$PKG/install.sh"
ok "room again: shim in Proton 10" cmp "$PKG/igdext64.dll" "$P10/$IGD/igdext64.dll"
ok "room again: the new original kept" is "$P10/$IGD/igdext64.dll.stock" "stock igdext of Proton 10, updated twice"
ok "room again: shim in the new prefix" cmp "$PKG/igdext64.dll" "$P1000/$FAUX/igdext64.dll"
ok "room again: ControlLib.dll in the new prefix" cmp "$PKG/ControlLib.dll" "$P1000/$S32/ControlLib.dll"

# ---- 7. per game: enable.sh, xmx-launch.sh, disable.sh, on a prefix of another launcher
OTHER="$S/other/pfx"; CONF="$S/other/launch.conf"; mkdir -p "$OTHER/drive_c/windows/system32"
echo "# the user's own line" > "$CONF"
mkdir "$OTHER/drive_c/igdext_kernels"
echo failed > "$OTHER/drive_c/igdext_kernels/compile_failed.txt"
echo "-1 0123456789abcdef heap" > "$OTHER/drive_c/igdext_kernels/compile_failed_heap.txt"
ok "enable.sh" run "$O/enable" env XMX_PREFIX="$OTHER" XMX_CONF="$CONF" XMX_GAME=game.exe bash "$PKG/enable.sh"
ok "enable.sh again (its own shim is no original to keep: disable.sh below)" \
  run "$O/enable1b" env XMX_PREFIX="$OTHER" XMX_CONF="$CONF" bash "$PKG/enable.sh"
ok "enable: both failed-compile markers gone" test -z "$(ls "$OTHER/drive_c/igdext_kernels")"
ok "enable: shim in" cmp "$PKG/igdext64.dll" "$OTHER/$FAUX/igdext64.dll"
ok "enable: ControlLib.dll in" cmp "$PKG/ControlLib.dll" "$OTHER/drive_c/windows/system32/ControlLib.dll"
ok "enable: the user's line stays" line "$CONF" "# the user's own line"
ok "enable: block" line "$CONF" "export VKD3D_DISABLE_EXTENSIONS=VK_EXT_descriptor_buffer,VK_EXT_descriptor_heap,VK_KHR_present_wait2"
ok "xmx-launch.sh" run "$O/launch" env XMX_CONF="$CONF" bash "$PKG/xmx-launch.sh" env
ok "launch: the package's ICD first" grep -q "^VK_DRIVER_FILES=$PKG/run/intel_icd.json\(:\|\$\)" "$O/launch"
ok "launch: kernel folder (a path with a space)" line "$O/launch" "ANV_CM_KERNEL_DIR=$PKG/kernels"
ok "launch: compile script" line "$O/launch" "ANV_CM_HELPER=$PKG/tools/cm-compile.sh"
ok "launch: the shim's folder" line "$O/launch" 'INTC_ALT_DRIVER_EXTENSIONS_PATH=C:\windows\system32\driverstore\filerepository\igd_faux.inf_1'
ok "launch: the Intel vendor id" line "$O/launch" "force_vk_vendor=0"
ok "xmx-launch.sh after force_vk_vendor=-1" run "$O/launch2" env XMX_CONF="$CONF" force_vk_vendor=-1 bash "$PKG/xmx-launch.sh" env
ok "launch: a force_vk_vendor given before the wrapper wins over the block" line "$O/launch2" "force_vk_vendor=-1"
no "enable.sh without a game" run "$O/enable2" bash "$PKG/enable.sh"
ok "disable.sh" run "$O/disable" env XMX_PREFIX="$OTHER" XMX_CONF="$CONF" bash "$PKG/disable.sh"
ok "disable: shim gone" test ! -e "$OTHER/$FAUX/igdext64.dll"
ok "disable: ControlLib.dll gone" test ! -e "$OTHER/drive_c/windows/system32/ControlLib.dll"
ok "disable: only the user's line is left" is "$CONF" "# the user's own line"
if [ "$CASES" = 1 ]; then
  O2="$S/other2/pfx"; mkdir -p "$O2/$UP" "$O2/$WINEINF"; echo "proton-cachyos' igdext" > "$O2/$UP/igdext64.dll"
  ok "enable.sh, both spellings of the driver store" run "$O/enable3" env XMX_PREFIX="$O2" XMX_CONF="$S/other2/launch.conf" bash "$PKG/enable.sh"
  ok "enable, both spellings: shim in DriverStore" cmp "$PKG/igdext64.dll" "$O2/$UP/igdext64.dll"
  ok "enable, both spellings: and in driverstore" cmp "$PKG/igdext64.dll" "$O2/$FAUX/igdext64.dll"
  ok "disable.sh, both spellings" run "$O/disable3" env XMX_PREFIX="$O2" XMX_CONF="$S/other2/launch.conf" bash "$PKG/disable.sh"
  ok "disable, both spellings: proton-cachyos' file back" is "$O2/$UP/igdext64.dll" "proton-cachyos' igdext"
  ok "disable, both spellings: no shim left in driverstore" test ! -e "$O2/$FAUX/igdext64.dll"
fi

# ---- 8. xmx-stock.sh: the system's driver and the layer for one game
printf '{ "ICD": { "library_path": "/usr/lib/libvulkan_intel.so" } }\n' > "$S/icd/intel_icd.x86_64.json"
printf '{ "ICD": { "library_path": "/usr/lib32/libvulkan_intel.so" } }\n' > "$S/icd/intel_icd.i686.json"
printf '{ "ICD": { "library_path": "/usr/lib/libvulkan_radeon.so" } }\n' > "$S/icd/radeon_icd.x86_64.json"
ok "xmx-stock.sh" run "$O/stock" env XMX_ICD_DIRS="$S/icd" bash "$PKG/xmx-stock.sh" env
ok "stock wrapper: Intel first, then the others" line "$O/stock" "VK_DRIVER_FILES=$S/icd/intel_icd.x86_64.json:$S/icd/intel_icd.i686.json:$S/icd/radeon_icd.x86_64.json"
ok "stock wrapper: layer" line "$O/stock" "VK_LOADER_LAYERS_ENABLE=VK_LAYER_XESS_xmx"
ok "stock wrapper: extensions" line "$O/stock" "VKD3D_DISABLE_EXTENSIONS=VK_EXT_descriptor_buffer,VK_EXT_descriptor_heap,VK_KHR_present_wait2"
# XMX_LAYER_FSR is the layer's to decide by the driver while it is unset; the line says whether it is set
no "stock wrapper: XMX_LAYER_FSR not set" grep -q "^XMX_LAYER_FSR=" "$O/stock"
ok "stock wrapper: the layer decides the fixed shading rate" has "$O/stock" "/layer, XMX_LAYER_FSR unset: the layer's fixed shading rate only if it knows this driver to be safe with it"
ok "xmx-stock.sh with XMX_LAYER_FSR=fixed" run "$O/stock8" env XMX_ICD_DIRS="$S/icd" XMX_LAYER_FSR=fixed bash "$PKG/xmx-stock.sh" env
ok "stock wrapper, XMX_LAYER_FSR=fixed: kept" line "$O/stock8" "XMX_LAYER_FSR=fixed"
ok "stock wrapper, XMX_LAYER_FSR=fixed: says so" has "$O/stock8" "/layer, XMX_LAYER_FSR=fixed"
ok "xmx-stock.sh in a session of the package" run "$O/stock2" env XMX_ICD_DIRS="$S/icd" VKD3D_DISABLE_EXTENSIONS=VK_EXT_foo \
  VK_DRIVER_FILES="$PKG/run/intel_icd.json:$S/icd/radeon_icd.x86_64.json" bash "$PKG/xmx-stock.sh" env
ok "stock wrapper: the package's ICD left out" line "$O/stock2" "VK_DRIVER_FILES=$S/icd/intel_icd.x86_64.json:$S/icd/intel_icd.i686.json:$S/icd/radeon_icd.x86_64.json"
ok "stock wrapper: the user's extensions kept" line "$O/stock2" "VKD3D_DISABLE_EXTENSIONS=VK_EXT_foo,VK_EXT_descriptor_buffer,VK_EXT_descriptor_heap,VK_KHR_present_wait2"
# XESS_HEAP=1 in front of the wrapper: vkd3d-proton's descriptor heap mode, also on a Proton without the launch hook
ok "xmx-stock.sh with XESS_HEAP=1" run "$O/stock4" env XMX_ICD_DIRS="$S/icd" XESS_HEAP=1 bash "$PKG/xmx-stock.sh" env
ok "stock wrapper, XESS_HEAP=1: the descriptor heap not turned off" line "$O/stock4" "VKD3D_DISABLE_EXTENSIONS=VK_EXT_descriptor_buffer,VK_KHR_present_wait2"
ok "stock wrapper, XESS_HEAP=1: says so" has "$O/stock4" "XESS_HEAP=1: vkd3d-proton in its descriptor heap mode"
ok "xmx-stock.sh with XESS_HEAP=1 and a list" run "$O/stock5" env XMX_ICD_DIRS="$S/icd" XESS_HEAP=1 "VKD3D_DISABLE_EXTENSIONS=VK_EXT_foo;VK_EXT_descriptor_buffer, VK_EXT_descriptor_heap,VK_KHR_present_wait2" bash "$PKG/xmx-stock.sh" env
ok "stock wrapper, XESS_HEAP=1: taken out of a list, the other entries kept" line "$O/stock5" "VKD3D_DISABLE_EXTENSIONS=VK_EXT_foo,VK_EXT_descriptor_buffer,VK_KHR_present_wait2"
ok "xmx-stock.sh with XESS_HEAP=0" run "$O/stock6" env XMX_ICD_DIRS="$S/icd" XESS_HEAP=0 bash "$PKG/xmx-stock.sh" env
ok "stock wrapper, XESS_HEAP=0: as without it" line "$O/stock6" "VKD3D_DISABLE_EXTENSIONS=VK_EXT_descriptor_buffer,VK_EXT_descriptor_heap,VK_KHR_present_wait2"
ok "xmx-stock.sh with XESS_HEAP=yes" run "$O/stock7" env XMX_ICD_DIRS="$S/icd" XESS_HEAP=yes bash "$PKG/xmx-stock.sh" env
ok "stock wrapper, XESS_HEAP=yes: as without it" line "$O/stock7" "VKD3D_DISABLE_EXTENSIONS=VK_EXT_descriptor_buffer,VK_EXT_descriptor_heap,VK_KHR_present_wait2"
ok "stock wrapper, XESS_HEAP=yes: named as unknown" has "$O/stock7" "XESS_HEAP=yes: unknown value"
ok "xmx-stock.sh without a system driver: the game still starts" run "$O/stock3" env XMX_ICD_DIRS="$S/none" bash "$PKG/xmx-stock.sh" echo started
ok "stock wrapper: started unchanged" line "$O/stock3" started

# ---- 9. fsr-fg.sh: by app id, and by a folder whose name has pattern characters
full_disk on
run "$O/fsr0" bash "$PKG/tools/fsr-fg.sh" all 222
full_disk off
ok "fsr-fg, the disk full: the game's own files stay" \
  is "$L2/steamapps/common/Game Two/bin/amd_fidelityfx_framegeneration_dx12.dll" "the game's frame generation"
ok "fsr-fg, the disk full: says so" has "$O/fsr0" "bin/amd_fidelityfx_framegeneration_dx12.dll stays"
ok "fsr-fg, the disk full: no half file" \
  test -z "$(find "$L2/steamapps/common/Game Two" -name '*.dll*' ! -name 'amd_fidelityfx_*_dx12.dll')"
for g in 222 "$L2/steamapps/common/Game [3] x*y"; do
  case "$g" in 222) G="$L2/steamapps/common/Game Two" ;; *) G=$g ;; esac
  n=${G##*/}
  ok "fsr-fg all ($n)" run "$O/fsr" bash "$PKG/tools/fsr-fg.sh" all "$g"
  ok "fsr-fg ($n): names inside the game folder" line "$O/fsr" "   bin/amd_fidelityfx_framegeneration_dx12.dll <- XeSS-FG"
  ok "fsr-fg ($n): frame generation swapped" cmp "$PKG/ffxfg/amd_fidelityfx_framegeneration_dx12.dll" "$G/bin/amd_fidelityfx_framegeneration_dx12.dll"
  ok "fsr-fg ($n): upscaler swapped" cmp "$PKG/ffxfg/amd_fidelityfx_upscaler_dx12.dll" "$G/bin/amd_fidelityfx_upscaler_dx12.dll"
  ok "fsr-fg ($n): original kept" is "$G/bin/amd_fidelityfx_framegeneration_dx12.dll.ffxfg-orig" "the game's frame generation"
  ok "fsr-fg ($n): XeSS libraries added" cmp "$PKG/xess/libxess_fg.dll" "$G/bin/libxess_fg.dll"
  ok "fsr-fg status ($n)" run "$O/fsr2" bash "$PKG/tools/fsr-fg.sh" status "$g"
  ok "fsr-fg ($n): status" line "$O/fsr2" "bin/amd_fidelityfx_framegeneration_dx12.dll: XeSS-FG (fsr-fg.sh on)"
done
ok "fsr-fg off" run "$O/fsr3" bash "$PKG/tools/fsr-fg.sh" off 222
ok "fsr-fg off: names inside the game folder" line "$O/fsr3" "   restored bin/amd_fidelityfx_framegeneration_dx12.dll"
ok "fsr-fg off: the game's own files" diff -r "$L2/steamapps/common/Game Two" "$S/ref/lib2/steamapps/common/Game Two"
no "fsr-fg without arguments" run "$O/fsr4" bash "$PKG/tools/fsr-fg.sh"
ok "fsr-fg: usage to its last line" has "$O/fsr4" 'uninstall.sh runs "off" for every game.'
# the other game stays switched: uninstall.sh has to put it back

# ---- 10. uninstall.sh: the libraries as if the package had never been there
chmod a-w "$P10/$IGD/igdext64.dll"   # as Proton does with its own files at its first start after an update
ok "uninstall.sh" run "$O/uninstall" bash "$PKG/uninstall.sh"
ok "uninstall: environment file gone" test ! -e "$ENVF"
ok "uninstall: units gone" test -z "$(ls "$UNITS" 2>/dev/null)"
ok "uninstall: session check copy gone" test ! -e "$HOME/.config/xess-xmx"
ok "uninstall: session variables dropped" grep -q "^systemctl --user unset-environment VK_DRIVER_FILES " "$CALLS"
ok "uninstall: Proton 10 has its own file back, though the shim was read-only" is "$P10/$IGD/igdext64.dll" "stock igdext of Proton 10, updated twice"
for id in 333 444 666 1000; do
  p="$ST/steamapps/compatdata/$id/pfx"
  ok "uninstall: the folder made in prefix $id gone, Wine's drivers there" test ! -e "$p/$FAUX" -a -f "$p/$WINEINF/winebus.inf"
done
ok "uninstall: Proton's folders stay (prefixes 111, 222, 555)" test -d "$P111/$FAUX" -a -d "$P222/drive_c/windows/system32/DriverStore/FileRepository/igd_faux.inf_1" -a -d "$P555/$FAUX"
[ "$CASES" = 1 ] && ok "uninstall: prefix 777's folder in driverstore gone, proton-cachyos' file back" \
  test ! -e "$P777/$FAUX" -a "$(cat "$P777/$UP/igdext64.dll")" = "proton-cachyos' igdext in prefix 777"
ok "uninstall: prefix 999: system32's own igdext64.dll back" is "$P999/$S32/igdext64.dll" "somebody else's igdext in system32"
ok "uninstall: no shim left in system32 (prefixes 111, 444, 555)" test ! -e "$P111/$S32/igdext64.dll" -a ! -e "$P444/$S32/igdext64.dll" -a ! -e "$P555/$S32/igdext64.dll"
ok "uninstall: main library untouched by the package" diff -r "$ST" "$S/ref/Steam"
ok "uninstall: second library untouched by the package" diff -r "$L2" "$S/ref/lib2"
ok "uninstall.sh again" run "$O/uninstall2" bash "$PKG/uninstall.sh"
ok "uninstall again: libraries as before" diff -r "$ST" "$S/ref/Steam"

# ---- 11. paths that systemd's files read specially: a package folder, the home folder and a Steam library.
# environment.d expands "$" and takes "\" as an escape; a unit expands specifiers ("%"), and in ExecStart= variables
# ("$") too. A ':' (it separates the entries of the session's driver list) and a line break are refused
H2="$S"'/home 100%z $USER'
P2="$S"'/pkg $HOME a\b"c'"'"'d%h#;&ゲーム'
ST2="$H2"'/Steam 100%g ${HOME}'
mkdir -p "$ST2/steamapps/common" "$ST2/steamapps/compatdata/888/pfx/$WINEINF"
touch "$ST2/steam.sh"
echo "Wine's winebus.inf" > "$ST2/steamapps/compatdata/888/pfx/$WINEINF/winebus.inf"
cp -a "$ST2" "$S/ref-steam2"
cp -a "$PKG" "$P2" && rm -rf "$P2/run" "$P2/kernels"
ENV2="$H2/.config/environment.d/50-xess-xmx.conf"; U2="$H2/.config/systemd/user"
special() { local out=$1; shift; run "$out" env HOME="$H2" STEAM_DIR="$ST2" "$@"; }   # <output file> [variable=value ...] <command...>
ok "special paths: install.sh, stock mode" special "$O/special" XMX_DRIVER=stock bash "$P2/install.sh"
ok "special paths: the driver check reads the ICD file back" has "$O/special" "== driver check: loads fine"
ok "special paths: the ICD file is JSON and names the library" python3 -c '
import json, sys
assert json.load(open(sys.argv[1], encoding="utf-8"))["ICD"]["library_path"] == sys.argv[2]' "$P2/run/intel_icd.json" "$P2/lib/libvulkan_intel.so"
# the files as written: "$$" and "\\" (and "\'", '\"') in the environment file, "%%" in a unit, and an argument of
# ExecStart= quoted, with "$$" as well
P2E="$S"'/pkg $$HOME a\\b\"c\'"'"'d%h#;&ゲーム'
P2U="$S"'/pkg $HOME a\b"c'"'"'d%%h#;&ゲーム'
P2A="$S"'/pkg $$HOME a\\b\"c'"'"'d%%h#;&ゲーム'
ok "special paths: environment file, kernel folder" line "$ENV2" "ANV_CM_KERNEL_DIR=$P2E/kernels"
ok "special paths: environment file, layer folder" line "$ENV2" "VK_ADD_LAYER_PATH=$P2E/layer"
ok "special paths: watcher's condition" line "$U2/xess-xmx-shim.service" "ConditionPathExists=$P2U/install.sh"
ok "special paths: watcher's command" line "$U2/xess-xmx-shim.service" "ExecStart=/bin/bash \"$P2A/install.sh\""
ok "special paths: watched library" line "$U2/xess-xmx-shim.path" "PathModified=$S"'/home 100%%z $USER/Steam 100%%g ${HOME}/steamapps/compatdata'
ok "special paths: session check's command" line "$U2/xess-xmx-check.service" "ExecStart=/bin/bash \"$S"'/home 100%%z $$USER/.config/xess-xmx/session-check.sh"'
GEN=/usr/lib/systemd/user-environment-generators/30-systemd-environment-d-generator
if [ -x "$GEN" ]; then
  # what the session gets: systemd's generator prints each value quoted as a shell reads it, and so does the manager
  XDG_CONFIG_HOME="$H2/.config" "$GEN" 2>/dev/null | grep -E '^(VK_DRIVER_FILES|ANV_CM_KERNEL_DIR|ANV_CM_HELPER|MESA|VK_ADD_LAYER_PATH|XMX_LAYER_HELPER|XMX_IGC_DIR|INTC_ALT_DRIVER_EXTENSIONS_PATH)=' > "$O/special.env"
  sess() { env -i bash -c 'set -a; . "$1"; printf "%s" "${!2}"' _ "$O/special.env" "$1"; }   # <variable>: its value in the session
  ok "session environment: the package's ICD first" test "$(sess VK_DRIVER_FILES | cut -d: -f1)" = "$P2/run/intel_icd.json"
  ok "session environment: kernel folder" test "$(sess ANV_CM_KERNEL_DIR)" = "$P2/kernels"
  ok "session environment: compile script" test "$(sess ANV_CM_HELPER)" = "$P2/tools/cm-compile.sh"
  ok "session environment: unpatched Mesa" test "$(sess MESA)" = stock-26.3.2
  ok "session environment: layer folder" test "$(sess VK_ADD_LAYER_PATH)" = "$P2/layer"
  ok "session environment: the layer's compile script" test "$(sess XMX_LAYER_HELPER)" = "$P2/tools/cm-compile.sh"
  ok "session environment: compiler" test "$(sess XMX_IGC_DIR)" = "$P2/igc"
  ok "session environment: the shim's folder" test "$(sess INTC_ALT_DRIVER_EXTENSIONS_PATH)" = 'C:\windows\system32\driverstore\filerepository\igd_faux.inf_1'
else
  echo "note: no systemd environment generator ($GEN): the session's values checked as text only"
fi
if command -v systemd-analyze >/dev/null; then
  # an unknown specifier ("%z", left unescaped) is an error there; first a unit with one, to see that verify works here
  mkdir "$S/vbad" && printf '[Unit]\nDescription=x\n[Path]\nPathModified=/x/%%z\n' > "$S/vbad/xmx-bad.path"
  if systemd-analyze verify "$S/vbad/xmx-bad.path" 2>&1 | grep -q "xmx-bad.path:4:"; then
    systemd-analyze verify "$U2/xess-xmx-shim.path" "$U2/xess-xmx-shim.service" "$U2/xess-xmx-check.service" > "$O/verify" 2>&1
    no "special paths: systemd-analyze verify finds nothing wrong in the units" \
      grep -qE "xess-xmx-[a-z]+\.(path|service):[0-9]+:|bad unit file setting" "$O/verify"
  else
    echo "note: systemd-analyze verify does not work here: the units checked as text only"
  fi
fi
P3="$S/pkg a:b"; P4="$S/pkg"$'\n'"line"
cp -a "$P2" "$P3" && cp -a "$P2" "$P4" && rm -rf "$P3/run" "$P4/run"
before=$(cat "$ENV2" "$U2"/* | sha256sum)
no "a ':' in the package folder's path is refused" special "$O/colon" bash "$P3/install.sh"
ok "... saying why" has "$O/colon" "which the session's list of Vulkan drivers cannot hold"
no "a line break in the package folder's path is refused" special "$O/newline" bash "$P4/install.sh"
ok "... saying why" has "$O/newline" "has a control character in it"
ok "refused: nothing written" test ! -e "$P3/run" -a ! -e "$P4/run" -a "$(cat "$ENV2" "$U2"/* | sha256sum)" = "$before"
# the per-game ways: enable.sh refuses as install.sh does, xmx-stock.sh starts the game unchanged
no "enable.sh: a ':' in the package folder's path is refused" special "$O/colon-enable" XMX_PREFIX="$OTHER" XMX_CONF="$S/colon.conf" bash "$P3/enable.sh"
ok "... saying why" has "$O/colon-enable" "which the list of Vulkan drivers (VK_DRIVER_FILES) cannot hold"
ok "... nothing written" test ! -e "$P3/run" -a ! -e "$S/colon.conf"
ok "xmx-stock.sh: a ':' in the package folder's path" special "$O/colon-stock" XMX_ICD_DIRS="$S/icd" bash "$P3/xmx-stock.sh" echo started
ok "... the game starts unchanged" line "$O/colon-stock" started
ok "... saying why" has "$O/colon-stock" "which VK_ADD_LAYER_PATH cannot hold"
rm -rf "$P3" "$P4"
ok "special paths: uninstall.sh" special "$O/special-un" bash "$P2/uninstall.sh"
ok "special paths, uninstalled: environment file and units gone" test ! -e "$ENV2" -a -z "$(ls "$U2" 2>/dev/null)"
ok "special paths, uninstalled: the library as before" diff -r "$ST2" "$S/ref-steam2"
no "nothing downloaded in any run" grep -q "^curl" "$CALLS"

# ---- 12. tools/get-igc.sh against made-up GitHub releases (a stand-in for curl serves them): every package it takes
# must have the sha256 pinned for its release, so one that a release gained later is refused as a changed one is, and
# so is another release without a sum. A refused run changes nothing
if command -v ar >/dev/null; then
  G="$S/gh"; GI="$S/igc pkg"; mkdir -p "$G/api" "$G/files" "$S/ghbin" "$GI"
  cat > "$S/ghbin/curl" <<'EOF'
#!/bin/bash
# curl's stand-in: a release as the GitHub API answers from $FAKE_GH/api/<owner>_<repo>_<tag>.json (nothing if there is
# none), a download from $FAKE_GH/files/<tag>/<name>
out="" url=""
while [ $# -gt 0 ]; do case "$1" in -o) out=$2; shift 2 ;; -*) shift ;; *) url=$1; shift ;; esac; done
case "$url" in
  https://api.github.com/repos/*/releases/tags/*)
    r=${url#https://api.github.com/repos/}; r=${r%%/releases/tags/*}_${url##*/}; r="$FAKE_GH/api/${r//\//_}.json"
    [ -f "$r" ] && cat "$r"; exit 0 ;;
  https://github.com/*/releases/download/*)
    r="$FAKE_GH/files/${url#*/releases/download/}"
    [ -f "$r" ] || exit 22
    cp "$r" "$out" ;;
  *) exit 6 ;;
esac
EOF
  chmod +x "$S/ghbin/curl"
  release() { # <owner/repo> <tag> <package>...: the API's answer for that release, one key per line as GitHub writes it
    local repo=$1 tag=$2 n sep=""; shift 2
    { printf '{\n  "tag_name": "%s",\n  "assets": [' "$tag"
      for n in "$@"; do
        printf '%s\n    {\n      "name": "%s",\n      "browser_download_url": "https://github.com/%s/releases/download/%s/%s"\n    }' \
          "$sep" "$n" "$repo" "$tag" "$n"
        sep=","
      done
      printf '\n  ]\n}\n'; } > "$G/api/${repo//\//_}_$tag.json"
  }
  deb() { # <tag> <package> <file in it>: a .deb (debian-binary, control.tar.gz, data.tar.gz) with one stand-in file
    local d="$S/deb.tmp"
    rm -rf "$d"; mkdir -p "$d/data/${3%/*}" "$G/files/$1"
    echo "$2: $3" > "$d/data/$3"; echo 2.0 > "$d/debian-binary"
    tar -czf "$d/control.tar.gz" -T /dev/null && tar -czf "$d/data.tar.gz" -C "$d/data" . &&
      (cd "$d" && ar rc "$G/files/$1/$2" debian-binary control.tar.gz data.tar.gz)
  }
  CORE=intel-igc-core-2_2.10.10+18926_amd64.deb; OCLOC=intel-ocloc_25.18.33578.6-0_amd64.deb; NEW=intel-igc-core-2_9.9.9_amd64.deb
  deb v2.10.10 "$CORE" usr/local/lib/libigc.so.2
  deb v2.10.10 intel-igc-core-2_2.10.10+18926_arm64.deb usr/local/lib/libigc.so.2
  deb 25.18.33578.6 "$OCLOC" usr/bin/ocloc-25.18.1
  deb v9.9.9 "$NEW" usr/local/lib/libigc.so.2
  # the two releases as they are (2026-12): the package get-igc.sh takes from each, and the others it leaves
  release intel/intel-graphics-compiler v2.10.10 "$CORE" intel-igc-opencl-2_2.10.10+18926_amd64.deb intel-igc-opencl-devel_2.10.10+18926_amd64.deb
  release intel/compute-runtime 25.18.33578.6 intel-ocloc-dbgsym_25.18.33578.6-0_amd64.ddeb "$OCLOC" \
    intel-opencl-icd_25.18.33578.6-0_amd64.deb libigdgmm12_22.7.0_amd64.deb ww18.sum
  release intel/intel-graphics-compiler v9.9.9 "$NEW"
  sha() { sha256sum "$G/files/$1" | cut -d' ' -f1; }
  PIN=(IGC_SHA256="$(sha "v2.10.10/$CORE")" NEO_SHA256="$(sha "25.18.33578.6/$OCLOC")")   # the stand-ins' sums
  igc() { env PATH="$S/ghbin:$PATH" FAKE_GH="$G" "$@" bash "$PKG/tools/get-igc.sh" "$GI"; }   # [variable=value ...]
  compiler() { ( cd "$GI" && find . -type f -exec sha256sum {} + | sort ); }
  ok "get-igc: the two packages with their sums" run "$O/igc1" igc "${PIN[@]}"
  ok "get-igc: IGC unpacked" is "$GI/igc/igc/local/lib/libigc.so.2" "$CORE: usr/local/lib/libigc.so.2"
  ok "get-igc: ocloc unpacked" is "$GI/igc/neo/bin/ocloc-25.18.1" "$OCLOC: usr/bin/ocloc-25.18.1"
  compiler > "$O/igc-state"
  release intel/intel-graphics-compiler v2.10.10 "$CORE" intel-igc-core-2_2.10.10+18926_arm64.deb intel-igc-opencl-2_2.10.10+18926_amd64.deb
  no "get-igc: a package that the release gained is refused" run "$O/igc2" igc "${PIN[@]}"
  ok "... by name" has "$O/igc2" "intel-igc-core-2_2.10.10+18926_arm64.deb has sha256"
  ok "... and the compiler stays" test "$(compiler)" = "$(cat "$O/igc-state")"
  release intel/intel-graphics-compiler v2.10.10 "$CORE" intel-igc-opencl-2_2.10.10+18926_amd64.deb intel-igc-opencl-devel_2.10.10+18926_amd64.deb
  no "get-igc: with no sum given, the pinned one counts (a stand-in is not Intel's package)" run "$O/igc3" igc
  ok "... saying so" has "$O/igc3" "has sha256 $(sha "v2.10.10/$CORE"), not the one pinned for intel/intel-graphics-compiler v2.10.10"
  no "get-igc: another release without a sum is refused" run "$O/igc4" igc IGC_TAG=v9.9.9 "${PIN[1]}"
  ok "... with the sum to check" has "$O/igc4" "$NEW has $(sha "v9.9.9/$NEW") - check it, then run again with IGC_SHA256=<sum>"
  ok "... and the compiler stays" test "$(compiler)" = "$(cat "$O/igc-state")"
  ok "get-igc: another release with its sum" run "$O/igc5" igc IGC_TAG=v9.9.9 IGC_SHA256="$(sha "v9.9.9/$NEW")" "${PIN[1]}"
  ok "... unpacked" is "$GI/igc/igc/local/lib/libigc.so.2" "$NEW: usr/local/lib/libigc.so.2"
  no "get-igc: no answer from GitHub" run "$O/igc6" igc IGC_TAG=v0.0.0 "${PIN[@]}"
  ok "... says so" has "$O/igc6" "IGC v0.0.0 not downloaded"
else
  echo "note: no ar (binutils): tools/get-igc.sh not checked"
fi

if [ "$fails" = 0 ]; then echo "install-sandbox: all $checks checks passed"; else echo "install-sandbox: $fails of $checks checks FAILED (KEEP=1 keeps the sandbox)"; fi
[ "$fails" = 0 ]
