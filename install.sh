#!/bin/bash
# install.sh - system-wide install of the XeSS XMX package for the current user (SteamOS / any systemd user session):
#   1. compiler bundle (igc/) fetched if missing            -> run-time kernel compilation for any XeSS version;
#      Intel's XeSS SDK libraries (xess/) fetched if missing -> for games with XESS=auto (or XESS=latest) in their
#      launch options
#      AMD's FidelityFX loader + providers (ffx/) fetched if missing -> FSR=xess / FSR_FG=xess with FSR 3.1.0-3.1.3
#   2. ~/.config/environment.d/50-xess-xmx.conf               -> every process of the user session (Steam, gamescope, games)
#      gets the package's ANV as its Vulkan ICD (the session's driver, below) and the kernel path; no per-game launch
#      options needed any more
#   3. the shim igdext64.dll goes into every Proton that bundles its own igdext (Proton Experimental copies that file
#      into the prefix at each launch), into the igd_faux driver store folder of every existing prefix, which is
#      made here where no Proton made one (Proton 11.0 makes none), and into its system32, where GE-Proton points XeSS;
#      ControlLib.dll (XESS_FG) goes into every prefix, and the launch-option hook (user_settings.py, which runs
#      tools/proton-hook.py) into every Proton
#   4. a user path unit re-installs them whenever a Proton update replaces its bundled copy or a new prefix appears
#   5. a user unit checks before each graphical session that the driver still loads (tools/session-check.sh)
# Re-run after Steam installs a new Proton or after a game created a new prefix. uninstall.sh reverts everything.
# Environment: XMX_NO_ENV=1 skips step 2 and the session check (keep using enable.sh / launch options per game).
#   XMX_WAIT_PREFIX=<seconds> is how the watcher (step 4) runs this script: no downloads, the shim pass repeated cheaply
#   for that long (a new prefix gets its driver store a few seconds after it appears, Steam may still be writing a
#   Proton update), nothing else touched.
#   The session's driver: on Xe3 (Panther Lake, Wildcat Lake) the package's Mesa 26.3 ANV with the performance
#   series (lib/mesa-perf-<version>/, picked with MESA=perf-<version>: Mesa without the XMX patches and with
#   patches/mesa-26.3-perf/, which compiles the shaders of D3D12 games differently) and the Vulkan layer
#   VK_LAYER_XESS_xmx (layer/) for the XMX kernels ("perf"); on Xe2 (Lunar Lake, Battlemage) the package's unpatched
#   Mesa 26.3 ANV (lib/mesa-stock-<version>/, MESA=stock-<version>) with the same layer ("stock": the series was
#   measured on Xe3 only). The layer compiles every kernel for 128 GRF: on Xe2 the register count these two drivers
#   give their threads, on Xe3 the faster choice. On every other GPU (Xe-HPG: the layer does not serve it, its kernels
#   need patches/0003's Large GRF mode) the patched driver lib/active names ("patched").
#   XMX_DRIVER=perf, XMX_DRIVER=stock or XMX_DRIVER=patched chooses instead and is kept in run/driver-mode for later
#   runs (stock on Xe3: the driver without the series; patched on Xe2: the kernels run at their own 256 GRF);
#   XMX_DRIVER=auto goes back to the choice by GPU.
set -u
PKG="$(cd "$(dirname "$0")" && pwd)"
# The package folder's path goes into the session's environment file and into systemd units, escaped for each (below).
# Two kinds of characters fit neither: a control character (a line break ends the line), and ':' in the session
# environment, where it separates the entries of VK_DRIVER_FILES and VK_ADD_LAYER_PATH
case "$PKG" in
  *[[:cntrl:]]*) printf 'the path of the package folder has a control character in it (%q): move the package to a folder without one\n' "$PKG"; exit 1 ;;
  *:*) if [ "${XMX_NO_ENV:-0}" != 1 ]; then
         echo "the path of the package folder has a ':' in it ($PKG), which the session's list of Vulkan drivers cannot hold: move the package to a folder without one"
         exit 1
       fi ;;
esac
. "$PKG/tools/steam-libraries.sh"
STEAM="$(steam_root)"
LIBS=$(steam_libraries "$STEAM")   # every library root (SD card, second disk): Protons and prefixes live under each steamapps/
ENVD="$HOME/.config/environment.d"
UNITD="$HOME/.config/systemd/user"
CFGD="$HOME/.config/xess-xmx"   # the session check's copy (step 5)
SHIM="$PKG/igdext64.dll"
case "${XMX_WAIT_PREFIX:-0}" in 0|"") MANUAL=1 ;; *) MANUAL=0 ;; esac
for f in "$SHIM" "$PKG/lib/libvulkan_intel.so" "$PKG/tools/cm-compile.sh"; do
  [ -f "$f" ] || { echo "missing $f - run this from the unpacked package"; exit 1; }
done
mkdir -p "$PKG/run"
MODEF="$PKG/run/driver-mode"   # XMX_DRIVER of an earlier run, if one was given
# the newest driver of the package of each kind that goes with the layer: unpatched (stock-<version>) and with the
# performance series (perf-<version>)
newest() { # <kind> -> <kind>-<version>, or nothing
  local best="" d v
  for d in "$PKG"/lib/mesa-"$1"-*/; do
    [ -f "$d/libvulkan_intel.so" ] || continue
    v=$(basename "$d"); v=${v#mesa-}
    { [ -z "$best" ] || [ "$(printf '%s\n%s\n' "$best" "$v" | sort -V | tail -1)" = "$v" ]; } && best=$v
  done
  printf '%s' "$best"
}
STOCKV=$(newest stock)
PERFV=$(newest perf)
# the GPUs the layer serves: layer/gpu-ids.txt, the list compiled into the layer ("<xe3|xe2> <id>": Mesa 26.3's Panther
# Lake, Wildcat Lake, Lunar Lake and Battlemage ids; the layer compiles every kernel for 128 GRF)
# (XMX_PCI_DEVICES: a folder to read in place of /sys/bus/pci/devices; tests only)
served=""
for dev in "${XMX_PCI_DEVICES:-/sys/bus/pci/devices}"/*; do
  [ "$(cat "$dev/vendor" 2>/dev/null)" = 0x8086 ] || continue
  case "$(cat "$dev/class" 2>/dev/null)" in 0x03*) ;; *) continue ;; esac
  id=$(cat "$dev/device" 2>/dev/null) || continue
  g=$(awk -v id="$id" '{ sub(/\r$/, ""); sub(/#.*/, "") } NF == 2 && tolower($2) == tolower(id) { print $1; exit }' \
        "$PKG/layer/gpu-ids.txt" 2>/dev/null)
  [ -n "$g" ] && served="$served $g"
done
case "${XMX_DRIVER:-}" in
  "") MODE=$(cat "$MODEF" 2>/dev/null) ;;
  auto) MODE=""; [ "$MANUAL" = 1 ] && rm -f "$MODEF" ;;
  patched|stock|perf) MODE=$XMX_DRIVER; [ "$MANUAL" = 1 ] && echo "$MODE" > "$MODEF" ;;
  *) echo "XMX_DRIVER=$XMX_DRIVER: unknown (auto, perf, stock, patched)"; exit 1 ;;
esac
case "$MODE" in ""|patched|stock|perf) ;; *) MODE="" ;; esac   # a run/driver-mode this version does not know
if [ -z "$MODE" ]; then
  MODE=patched
  if [ -n "$served" ] && [ -f "$PKG/layer/libVkLayer_xess_xmx.so" ]; then
    # the performance series where it was measured: Xe3. With an Xe2 GPU in the machine (alone, or next to an Xe3
    # one: the session has one driver for both) the unpatched driver
    case "$served" in
      *xe2*) [ -n "$STOCKV" ] && MODE=stock ;;
      *) if [ -n "$PERFV" ]; then MODE=perf; elif [ -n "$STOCKV" ]; then MODE=stock; fi ;;
    esac
  fi
fi
# LAYERV: the driver of a mode in which the layer has the kernels (the session's MESA), empty in patched mode
LAYERV=""
if [ "$MODE" = stock ]; then
  [ -n "$STOCKV" ] || { echo "XMX_DRIVER=stock needs an unpatched driver in $PKG/lib/mesa-stock-<version>/"; exit 1; }
  LAYERV=$STOCKV
elif [ "$MODE" = perf ]; then
  [ -n "$PERFV" ] || { echo "XMX_DRIVER=perf needs a driver with the performance series in $PKG/lib/mesa-perf-<version>/"; exit 1; }
  LAYERV=$PERFV
fi
if [ -n "$LAYERV" ]; then
  [ -f "$PKG/layer/libVkLayer_xess_xmx.so" ] || { echo "XMX_DRIVER=$MODE needs $PKG/layer/libVkLayer_xess_xmx.so"; exit 1; }
fi
# what the session runs, for the session check (tools/session-check.sh); PREV: what it ran before this run
PREV=$(cat "$PKG/run/session-driver" 2>/dev/null)
[ "$MANUAL" = 1 ] && echo "$MODE" > "$PKG/run/session-driver"
icd=$(xmx_icd_json "$PKG/lib/libvulkan_intel.so")
[ "$(cat "$PKG/run/intel_icd.json" 2>/dev/null)" = "$icd" ] || printf '%s\n' "$icd" > "$PKG/run/intel_icd.json"
# The two files systemd reads, each with its own escapes. environment.d: "$" starts a variable and "\" escapes, so they
# are written "$$" and "\\", and a quote as "\'" / "\"" (which would start a quoted value). A unit: "%" starts a
# specifier ("%%"); an argument of ExecStart= is quoted, and systemd expands variables in it as well ("$$")
envd_value() { local b='\' d='$' q="'" w='"' v=$1; v=${v//"$b"/"$b$b"}; v=${v//"$d"/"$d$d"}; v=${v//"$q"/"$b$q"}; v=${v//"$w"/"$b$w"}; printf '%s' "$v"; }
unit_path() { local p='%'; printf '%s' "${1//"$p"/"$p$p"}"; }
unit_arg() { local b='\' d='$' p='%' w='"' v=$1; v=${v//"$b"/"$b$b"}; v=${v//"$w"/"$b$w"}; v=${v//"$p"/"$p$p"}; v=${v//"$d"/"$d$d"}; printf '"%s"' "$v"; }
# every igdext64.dll this package installed gets this file's modification time (an even whole second, so that any file
# system keeps it exactly): the watcher's poll then tells a file Steam wrote apart from ours without reading it
STAMP="$PKG/run/shim-stamp"
[ -f "$STAMP" ] || touch -d "@$(( $(date +%s) / 2 * 2 ))" "$STAMP"
# a manual run must not start a background one through the watcher (every shim copy is an event for it): the path
# unit is stopped while this runs and started again at the end (also when this run is interrupted)
if [ "$MANUAL" = 1 ] && systemctl --user stop xess-xmx-shim.path 2>/dev/null; then
  trap 'systemctl --user start xess-xmx-shim.path 2>/dev/null' EXIT
fi

# 1. compiler bundle (the watcher, which runs this script in the background, downloads nothing)
if [ "$MANUAL" = 1 ] && ! xmx_have_compiler "$PKG"; then
  echo "== fetching the compiler bundle (IGC 2.10.10 + ocloc, ~95 MB)"
  bash "$PKG/tools/get-igc.sh" "$PKG" || { echo "compiler download failed - the run-time kernel path will be unavailable"; }
fi
# Intel's XeSS SDK libraries, used only by games whose launch options ask for them (XESS=auto, tools/proton-hook.py)
if [ "$MANUAL" = 1 ] && [ ! -f "$PKG/xess/libxess.dll" ]; then
  echo "== fetching Intel's XeSS SDK libraries (~77 MB, for XESS=auto)"
  bash "$PKG/tools/get-xess.sh" "$PKG" || echo "XeSS SDK download failed - XESS=auto and XESS=latest will use the games' own libraries"
fi
# AMD's FidelityFX loader and providers: FSR=xess / FSR_FG=xess in games with FSR 3.1.0-3.1.3 (one amd_fidelityfx_dx12.dll)
if [ "$MANUAL" = 1 ] && { [ ! -f "$PKG/ffx/amd_fidelityfx_loader_dx12.dll" ] || [ ! -f "$PKG/ffx/amd_fidelityfx_framegeneration_dx12.dll" ]; }; then
  echo "== fetching AMD's FidelityFX loader, upscaler and frame generation (~87 MB, for FSR_FG / FSR with FSR 3.1.0-3.1.3)"
  bash "$PKG/tools/get-ffx.sh" "$PKG" || echo "FidelityFX download failed - FSR=xess / FSR_FG=xess work only with FSR 3.1.4 and newer"
fi
chmod +x "$PKG"/tools/*.sh "$PKG"/tools/*.py 2>/dev/null

# 2. session environment
if [ "${XMX_NO_ENV:-0}" != 1 ]; then
  # VK_DRIVER_FILES replaces the loader's driver list: every other GPU's driver stays in it (hybrid laptops, eGPUs),
  # only the stock 64-bit Intel ANV is left out so that a game cannot pick it instead of the package's
  drivers=$(xmx_driver_files "$PKG/run/intel_icd.json")
  mkdir -p "$ENVD"
  {
    echo "# XeSS XMX (xess-xmx-linux): the package's ANV as the Intel Vulkan driver + native CM kernels for every game of this session"
    echo "VK_DRIVER_FILES=$(envd_value "$drivers")"
    echo "# vkd3d-proton: the classic descriptor heap (the kernel binding code needs it) and present wait 1 (with present wait 2,"
    echo "# frame generation's high present rate crashed Cyberpunk 2077 in vkWaitForPresent2KHR within minutes)"
    echo "VKD3D_DISABLE_EXTENSIONS=$XMX_VKD3D_OFF"
    echo "ANV_CM_KERNEL_DIR=$(envd_value "$PKG/kernels")"
    echo "ANV_CM_HELPER=$(envd_value "$PKG/tools/cm-compile.sh")"
    echo "# Mesa hides the Intel vendor id from some games (force_vk_vendor=-1 profiles), which keeps XeSS on DP4a there;"
    echo "# an option set in the environment overrides the profile. One game back to Mesa's default: force_vk_vendor=-1 %command%"
    echo "force_vk_vendor=0"
    echo "# Protons without Intel's driver store (Proton 11.0) never load the shim from the prefix; XeSS looks here first"
    echo "INTC_ALT_DRIVER_EXTENSIONS_PATH='$XMX_ALT_EXT'"
    if [ -n "$LAYERV" ]; then
      if [ "$MODE" = perf ]; then
        echo "# perf mode (the default on Xe3; XMX_DRIVER=stock ./install.sh for the driver without the series): the package's"
        echo "# Mesa with the performance series, the XMX kernels from VK_LAYER_XESS_xmx"
      else
        echo "# stock mode (the default on Xe2; XMX_DRIVER=patched ./install.sh for the patched driver): the package's"
        echo "# unpatched Mesa, the XMX kernels from VK_LAYER_XESS_xmx"
      fi
      echo "MESA=$(envd_value "$LAYERV")"
      echo "VK_ADD_LAYER_PATH=$(envd_value "$PKG/layer")"
      echo "VK_LOADER_LAYERS_ENABLE=VK_LAYER_XESS_xmx"
      echo "XMX_LAYER_HELPER=$(envd_value "$PKG/tools/cm-compile.sh")"
      echo "XMX_IGC_DIR=$(envd_value "$PKG/igc")"
    fi
  } > "$ENVD/50-xess-xmx.conf"
  systemctl --user set-environment "VK_DRIVER_FILES=$drivers" \
    "VKD3D_DISABLE_EXTENSIONS=$XMX_VKD3D_OFF" "ANV_CM_KERNEL_DIR=$PKG/kernels" \
    "ANV_CM_HELPER=$PKG/tools/cm-compile.sh" "force_vk_vendor=0" "INTC_ALT_DRIVER_EXTENSIONS_PATH=$XMX_ALT_EXT" 2>/dev/null
  if [ -n "$LAYERV" ]; then
    systemctl --user set-environment "MESA=$LAYERV" "VK_ADD_LAYER_PATH=$PKG/layer" \
      "VK_LOADER_LAYERS_ENABLE=VK_LAYER_XESS_xmx" "XMX_LAYER_HELPER=$PKG/tools/cm-compile.sh" "XMX_IGC_DIR=$PKG/igc" 2>/dev/null
  else
    systemctl --user unset-environment MESA VK_ADD_LAYER_PATH VK_LOADER_LAYERS_ENABLE XMX_LAYER_HELPER XMX_IGC_DIR 2>/dev/null
  fi
  echo "== environment: $ENVD/50-xess-xmx.conf (applies to Steam after a reboot / re-login)"
  echo "   Vulkan drivers: $(echo "$drivers" | tr ':' ' ')"
  if [ "$MODE" = perf ]; then
    echo "   driver: Mesa ${PERFV#perf-} with the performance series ($PKG/lib/mesa-$PERFV) + VK_LAYER_XESS_xmx (perf mode, kernels at 128 GRF)"
    if [ "$PREV" != perf ] && [ "$MANUAL" = 1 ]; then
      echo "   This driver is new for the session: it compiles every game's shaders again, so a game's first start on it"
      echo "   loads longer or stutters once. The driver without the series: XMX_DRIVER=stock ./install.sh; for one"
      echo "   game: MESA=${STOCKV:-stock-<version>} %command% (docs/drivers.md)"
    fi
  elif [ "$MODE" = stock ]; then
    echo "   driver: Mesa ${STOCKV#stock-} unpatched ($PKG/lib/mesa-$STOCKV) + VK_LAYER_XESS_xmx (stock mode, kernels at 128 GRF)"
  else
    echo "   driver: the patched Mesa $(cat "$PKG/lib/active" 2>/dev/null) (patched mode)"
  fi
fi
mkdir -p "$PKG/kernels" "${XDG_CACHE_HOME:-$HOME/.cache}/xess-xmx/kernels"
# a failed run-time compile makes the shim fall back to DP4a in that prefix; with a compiler present, a manual run
# tries again (not the watcher: it would retry a compile that keeps failing at every Proton update).
# compile_failed_heap.txt: a marker that only counts for XESS_HEAP=1, which the layer keeps there while the game runs
# without that option
if [ "$MANUAL" = 1 ] && xmx_have_compiler "$PKG"; then
  while IFS= read -r lib; do
    rm -f "$lib"/steamapps/compatdata/*/pfx/drive_c/igdext_kernels/compile_failed.txt \
      "$lib"/steamapps/compatdata/*/pfx/drive_c/igdext_kernels/compile_failed_heap.txt
  done <<< "$LIBS"
fi
if [ -d "$HOME/.var/app/com.valvesoftware.Steam" ]; then
  echo "!! Flatpak Steam found: its games see neither ~/.config/environment.d nor this folder (sandbox)."
  echo "   install.sh only covers the native Steam (SteamOS, distribution package)."
fi

# 3. shim
n=0
READONLY=""   # Protons this user cannot write to (a distribution package): reported at the end
changed() { # <igdext64.dll>: a file of the user's whose modification time is not the stamp's, i.e. one this package did
  # not write (Steam's copy, new or updated). Bash builtins only: the watcher's poll asks this every few seconds
  [ -f "$1" ] && [ -O "$1" ] && { [ "$1" -nt "$STAMP" ] || [ "$1" -ot "$STAMP" ]; }
}
put_shim() { # <igdext64.dll path>: the shim, stamped
  cp "$SHIM" "$1" || return
  touch -r "$STAMP" "$1" 2>/dev/null
  n=$((n + 1))
  echo "   shim -> $1"
}
install_shim() { # <igdext64.dll path>
  local f=$1
  [ -f "$f" ] || return
  if cmp -s "$f" "$SHIM"; then
    changed "$f" && touch -r "$STAMP" "$f" 2>/dev/null   # installed before the stamp existed
    return
  fi
  if [ ! -w "$f" ] && ! chmod u+w "$f" 2>/dev/null; then
    case "$READONLY" in *"$f"*) ;; *) READONLY="$READONLY
$f";; esac
    return
  fi
  # keep the original as .stock. A file that is not the package's shim (xmx_is_shim) is a stock one, also a newer one
  # that a Proton update just brought (then the old .stock is out of date and is replaced)
  if ! xmx_is_shim "$f"; then
    if [ ! -f "$f.stock" ] || ! cmp -s "$f" "$f.stock"; then
      chmod u+w "$f.stock" 2>/dev/null
      cp -p "$f" "$f.stock"
    fi
  fi
  chmod u+w "$f" 2>/dev/null
  put_shim "$f"
}
# the hook's path as a Python string literal (a package folder with quotes or backslashes in its name); without python3
# only " and \ are escaped
HOOK_LIT=$(python3 -c 'import json, sys; print(json.dumps(sys.argv[1]))' "$PKG/tools/proton-hook.py" 2>/dev/null) || {
  HOOK_LIT=${PKG//\\/\\\\}/tools/proton-hook.py; HOOK_LIT="\"${HOOK_LIT//\"/\\\"}\""; }
install_hook() { # <Proton folder>: user_settings.py that runs tools/proton-hook.py (XESS=auto and the other options)
  local p=$1 u="$1/user_settings.py"
  [ -f "$p/proton" ] && [ -w "$p" ] || return
  # a user_settings.py of the user's own (Proton's debug settings) keeps working: it becomes user_settings.user.py
  if [ -f "$u" ] && ! grep -q 'xess-xmx proton hook' "$u"; then mv -f "$u" "$p/user_settings.user.py"; fi
  cat > "$u.new" <<EOF
# xess-xmx proton hook - written by $PKG/install.sh, removed by uninstall.sh. Runs tools/proton-hook.py at every game
# start (XESS=auto and the other launch options of docs/launch-options.md). Your own Proton settings go into
# user_settings.user.py.
import os as _os
user_settings = {}
try:
    _h = $HOOK_LIT
    if _os.path.isfile(_h):
        exec(compile(open(_h).read(), _h, "exec"), {"__file__": _h, "__name__": "xess_xmx_hook", "SETTINGS": user_settings})
except Exception as _e:
    import sys as _sys
    _sys.stderr.write("xess-xmx: proton hook: %s\n" % _e)
_u = _os.path.join(_os.path.dirname(_os.path.abspath(__file__)), "user_settings.user.py")
if _os.path.isfile(_u):
    _g = {"__file__": _u}
    exec(compile(open(_u).read(), _u, "exec"), _g)
    user_settings.update(_g.get("user_settings", {}))
EOF
  if cmp -s "$u.new" "$u"; then rm -f "$u.new"; else mv -f "$u.new" "$u" && echo "   XESS hook -> $u"; fi
}
install_controllib() { # <prefix system32>: ControlLib.dll, the stand-in for Intel's Control Library (XESS_FG)
  local s="$1/ControlLib.dll"
  [ -f "$PKG/ControlLib.dll" ] || return
  [ -f "$s" ] && ! xmx_is_controllib "$s" && return   # a ControlLib.dll that is not ours stays
  cmp -s "$PKG/ControlLib.dll" "$s" && return
  cp "$PKG/ControlLib.dll" "$s" && n=$((n + 1)) && echo "   ControlLib.dll -> $s"
}
shim_pass() { # every Proton that bundles the library, and every prefix.
  # With "poll": the same places, but each file is read (cmp) or written only when a bash test says it must be - the
  # watcher's loop below asks this every few seconds, and a full pass forks several times per Proton and prefix
  local poll=${1:-} f d lib s r
  local -a dirs faux
  # Protons: Valve's in every library, the user's own (compatibilitytools.d), a distribution's (XMX_SYSTOOLS). The hook goes
  # into every Proton, also one without its own igdext (Proton 11.0): the launch options work the same there
  while IFS= read -r lib; do
    for f in "$lib"/steamapps/common/Proton*/files/lib/wine/igdext/x86_64-windows/igdext64.dll; do
      [ -z "$poll" ] || changed "$f" && install_shim "$f"
    done
    for d in "$lib"/steamapps/common/Proton*/; do
      [ -z "$poll" ] || [ ! -f "$d/user_settings.py" ] && install_hook "${d%/}"   # a new Proton (hook not yet there)
    done
  done <<< "$LIBS"
  for s in "$STEAM/compatibilitytools.d" $XMX_SYSTOOLS; do
    for f in "$s"/*/files/lib/wine/igdext/x86_64-windows/igdext64.dll; do
      [ -z "$poll" ] || changed "$f" && install_shim "$f"
    done
    for d in "$s"/*/; do
      [ -z "$poll" ] || [ ! -f "$d/user_settings.py" ] && install_hook "${d%/}"
    done
  done
  # prefixes in every library: the shim into the driver store folder igd_faux.inf_1 and into system32, ControlLib.dll
  # into system32.
  # Any case: a prefix can hold both "driverstore" and "DriverStore" (proton-cachyos makes the latter, with its own
  # igdext64.dll, next to the former of Proton's template; two folders where the file system does not fold case).
  # Wine looks a path up one folder at a time and takes a name as it is written wherever that exists, so every driver
  # store gets the folder and the shim, whichever spelling XeSS asks for. The brackets make bash glob those
  # components, nocaseglob applies only to globbed ones.
  # Proton Experimental makes the folder at each launch (a new prefix has it a few seconds after compatdata/<id>
  # appears, without the file) and copies its own igdext64.dll over ours. Proton 11.0 has no Intel driver store and
  # makes none: the folder is made here, in the driverstore/filerepository that every prefix has from Proton's
  # template (Wine's own drivers are there), with the mark that tells uninstall.sh to remove it again; XeSS finds the
  # shim there through INTC_ALT_DRIVER_EXTENSIONS_PATH. A prefix without that folder yet is still being made.
  # GE-Proton sets INTC_ALT_DRIVER_EXTENSIONS_PATH=C:\Windows\System32 for every game, so XeSS 2.0 and newer loads
  # the shim from system32 there, not from the driver store: system32 gets it as well (an igdext64.dll that is not
  # the package's is kept as .stock, as everywhere else)
  shopt -s nocaseglob nullglob
  while IFS= read -r lib; do
    for s in "$lib"/steamapps/compatdata/*/pfx/drive_c/windows/system32; do
      dirs=()
      for r in "$s"/[d]riverstore/[f]ilerepository; do
        faux=("$r"/[i]gd_faux.inf_1)
        if [ ${#faux[@]} = 0 ]; then
          mkdir "$r/igd_faux.inf_1" 2>/dev/null || continue
          : > "$r/igd_faux.inf_1/$XMX_FAUX_MARK"
          faux=("$r/igd_faux.inf_1")
        fi
        dirs+=("${faux[@]}")
      done
      [ ${#dirs[@]} != 0 ] || continue
      for d in "${dirs[@]}" "$s"; do
        if [ ! -f "$d/igdext64.dll" ]; then put_shim "$d/igdext64.dll"
        elif [ -z "$poll" ] || changed "$d/igdext64.dll"; then install_shim "$d/igdext64.dll"; fi
      done
      [ -z "$poll" ] || { [ -f "$PKG/ControlLib.dll" ] && [ ! -f "$s/ControlLib.dll" ]; } && install_controllib "$s"
    done
  done <<< "$LIBS"
  shopt -u nocaseglob nullglob
}
shim_pass
echo "== shim: $n file(s) updated"
if [ -n "$READONLY" ] && [ "$MANUAL" = 1 ]; then
  echo "!! These Protons belong to a distribution package and only root can change them; games that run on them get"
  echo "   no XMX (Proton copies its own igdext64.dll into the prefix). Either use a Proton in"
  echo "   $STEAM/compatibilitytools.d (CachyOS offers its builds there too), or put the shim in as root"
  echo "   (again after every update of that package):"
  printf '%s\n' "${READONLY#?}" | while IFS= read -r f; do echo "     sudo cp '$f' '$f.stock' && sudo cp '$SHIM' '$f'"; done
fi
# started by the watcher: keep looking for a while. A new prefix gets its driver store a few seconds after
# compatdata/<id> appears, and Steam may write a Proton update's files after the event that started this run - the path
# unit does not report changes while its service is running, so they have to be picked up here. The poll costs no
# forks (but where it makes a prefix's folder); there is no telling when Steam is done, so the whole time is waited
if [ "$MANUAL" = 0 ]; then
  end=$(( SECONDS + XMX_WAIT_PREFIX ))
  while [ "$SECONDS" -lt "$end" ]; do
    sleep 3
    shim_pass poll
  done
fi

# 4. watcher: re-install after a Proton update (bundled igdext64.dll replaced), a newly installed Proton, or a new prefix
#    (a game started for the first time)
mkdir -p "$UNITD"
unit_changed=0
put_unit() { # <unit file>: <unit file>.new becomes the file, unless the file already has that content (then systemd need not reload)
  if cmp -s "$1.new" "$1"; then rm -f "$1.new"; else mv -f "$1.new" "$1" && unit_changed=1; fi
}
watch=""
while IFS= read -r lib; do
  for p in "$lib"/steamapps/common/Proton*/files/lib/wine/igdext/x86_64-windows/igdext64.dll; do [ -f "$p" ] && watch="$watch
PathChanged=$(unit_path "$p")"; done
  for p in "$lib/steamapps/compatdata" "$lib/steamapps/common"; do [ -d "$p" ] && watch="$watch
PathModified=$(unit_path "$p")"; done
done <<< "$LIBS"
[ -d "$STEAM/compatibilitytools.d" ] && watch="$watch
PathModified=$(unit_path "$STEAM/compatibilitytools.d")"
if [ -n "$watch" ]; then
  { echo "[Unit]"; echo "Description=Re-install the XeSS XMX shim after a Proton update or for a new prefix"; echo "[Path]";
    printf '%s\n' "${watch#
}"; echo "TriggerLimitIntervalSec=10"; echo "TriggerLimitBurst=20"; echo "[Install]"; echo "WantedBy=default.target"; } > "$UNITD/xess-xmx-shim.path.new"
  put_unit "$UNITD/xess-xmx-shim.path"
  # without the package folder (moved or deleted without uninstall.sh) the watcher's runs are skipped, not failures
  { echo "[Unit]"; echo "Description=XeSS XMX shim re-install"; echo "ConditionPathExists=$(unit_path "$PKG/install.sh")"; echo "[Service]"; echo "Type=oneshot";
    echo "ExecStart=/bin/bash $(unit_arg "$PKG/install.sh")"; echo "Environment=XMX_NO_ENV=1 XMX_WAIT_PREFIX=90"; } > "$UNITD/xess-xmx-shim.service.new"
  put_unit "$UNITD/xess-xmx-shim.service"
  # the watcher itself leaves systemd alone unless a unit changed (a new library or Proton to watch)
  if [ "$unit_changed" = 1 ] || [ "$MANUAL" = 1 ]; then
    [ "$unit_changed" = 1 ] && systemctl --user daemon-reload 2>/dev/null
    systemctl --user enable xess-xmx-shim.path >/dev/null 2>&1
    systemctl --user restart xess-xmx-shim.path >/dev/null 2>&1 && echo "== watcher: xess-xmx-shim.path active"
  fi
fi
# 5. safety net: before each graphical session, check that the package's driver still loads (a system update could break
#    its library dependencies); if not, the session falls back to the stock driver instead of losing the Intel GPU
#    The unit runs a small copy outside the package: if the package folder is deleted or moved, the session environment
#    still names its driver and leaves out the stock one, so without the folder that copy points the session back to the
#    stock drivers
if [ "${XMX_NO_ENV:-0}" != 1 ]; then
  mkdir -p "$UNITD" "$CFGD"
  {
    echo "#!/bin/bash"
    echo "# xess-xmx session check, written by install.sh, removed by uninstall.sh: runs the package's tools/session-check.sh;"
    echo "# without the package folder (deleted or moved) the session gets the stock Vulkan drivers back"
    printf 'PKG=%q\n' "$PKG"
    cat <<'EOF'
[ -f "$PKG/tools/session-check.sh" ] && exec /bin/bash "$PKG/tools/session-check.sh" "$@"
CACHE="${XDG_CACHE_HOME:-$HOME/.cache}/xess-xmx"
mkdir -p "$CACHE"
echo "FAILED $(date '+%F %T') package folder $PKG not found" > "$CACHE/driver-status"
echo "xess-xmx: package folder $PKG not found - using the stock Vulkan drivers; run install.sh again from the package's new place, or uninstall.sh" >&2
[ "${1:-}" = --dry-run ] && exit 1
stock=""
for d in /usr/share/vulkan/icd.d /usr/local/share/vulkan/icd.d /etc/vulkan/icd.d "${XDG_DATA_HOME:-$HOME/.local/share}/vulkan/icd.d"; do
  for j in "$d"/*.json; do [ -f "$j" ] && stock="${stock:+$stock:}$j"; done
done
systemctl --user set-environment "VK_DRIVER_FILES=$stock" "VKD3D_DISABLE_EXTENSIONS=" "ANV_CM_KERNEL_DIR=" "ANV_CM_HELPER=" "MESA=" "VK_ADD_LAYER_PATH=" "VK_LOADER_LAYERS_ENABLE="
exit 0
EOF
  } > "$CFGD/session-check.sh.new" && mv -f "$CFGD/session-check.sh.new" "$CFGD/session-check.sh"
  unit_changed=0
  {
    echo "[Unit]"
    echo "Description=Check that the XeSS XMX Vulkan driver loads (falls back to the stock driver if not)"
    echo "Before=graphical-session-pre.target gamescope-session.service gamescope-session-plus@steam.service steam-launcher.service plasma-workspace.target"
    echo "[Service]"
    echo "Type=oneshot"
    echo "RemainAfterExit=yes"
    echo "ExecStart=/bin/bash $(unit_arg "$CFGD/session-check.sh")"
    echo "[Install]"
    echo "WantedBy=graphical-session-pre.target default.target"
  } > "$UNITD/xess-xmx-check.service.new"
  put_unit "$UNITD/xess-xmx-check.service"
  [ "$unit_changed" = 1 ] && systemctl --user daemon-reload 2>/dev/null
  systemctl --user enable xess-xmx-check.service >/dev/null 2>&1
  bash "$PKG/tools/session-check.sh" --dry-run >/dev/null 2>&1 && echo "== driver check: loads fine (xess-xmx-check.service enabled)" \
    || echo "!! the package's driver does not load on this system - see ~/.cache/xess-xmx/driver-status"
fi
echo "done. Reboot (or log out and in) once so Steam picks up the environment; then any game with XeSS runs on XMX."
if [ "$MANUAL" = 1 ]; then
  echo "   Most games need no launch option. Where XeSS is missing from a game's menu or runs on DP4a: XESS=auto %command%"
  echo "   More than 2x frame generation: add XESS_FG=3 (docs/launch-options.md)"
fi
