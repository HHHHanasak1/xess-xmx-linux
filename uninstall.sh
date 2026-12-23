#!/bin/bash
# uninstall.sh - undo install.sh: remove the session environment file, the shim watcher and the session check, put every
# stock igdext64.dll back (Proton bundles and prefixes), remove the driver store folders install.sh made in prefixes,
# ControlLib.dll and the Proton launch hook, undo the XESS / FSR file swaps and tools/fsr-fg.sh changes left in game
# folders, and delete the run-time kernel folders inside the prefixes. The package folder, the compiler bundle and
# per-game enable.sh blocks are left alone (use disable.sh for those).
set -u
PKG="$(cd "$(dirname "$0")" && pwd)"
rm -f "$HOME/.config/environment.d/50-xess-xmx.conf"
systemctl --user unset-environment VK_DRIVER_FILES VKD3D_DISABLE_EXTENSIONS ANV_CM_KERNEL_DIR ANV_CM_HELPER force_vk_vendor \
  INTC_ALT_DRIVER_EXTENSIONS_PATH MESA VK_ADD_LAYER_PATH VK_LOADER_LAYERS_ENABLE XMX_LAYER_HELPER XMX_IGC_DIR 2>/dev/null
systemctl --user disable --now xess-xmx-shim.path >/dev/null 2>&1
systemctl --user disable xess-xmx-check.service >/dev/null 2>&1
rm -f "$HOME/.config/systemd/user/xess-xmx-shim.path" "$HOME/.config/systemd/user/xess-xmx-shim.service" "$HOME/.config/systemd/user/xess-xmx-check.service"
rm -f "$HOME/.config/xess-xmx/session-check.sh"; rmdir "$HOME/.config/xess-xmx" 2>/dev/null
systemctl --user daemon-reload 2>/dev/null
. "$PKG/tools/steam-libraries.sh"
STEAM="$(steam_root)"
LIBS=$(steam_libraries "$STEAM")   # every library root (SD card, second disk)
n=0
restore_shim() { # <igdext64.dll path>
  local f=$1
  rm -f "$f.xmx-new" "$f.stock.xmx-new"   # of an install.sh that was killed in the middle of a copy
  # (the folder: Proton makes its own files read-only at its first start after an update)
  [ -f "$f" ] && [ -w "${f%/*}" ] || return
  if [ -f "$f.stock" ]; then mv -f "$f.stock" "$f" && n=$((n + 1)); elif xmx_is_shim "$f"; then rm -f "$f" && n=$((n + 1)); fi
}
remove_hook() { # <Proton folder>: the XESS hook; the user's own Proton settings back under their name
  local u="$1/user_settings.py"
  [ -f "$u" ] && [ -w "$1" ] && grep -q 'xess-xmx proton hook' "$u" || return
  rm -f "$u"
  [ -f "${u%.py}.user.py" ] && mv -f "${u%.py}.user.py" "$u"
}
for s in "$STEAM/compatibilitytools.d" $XMX_SYSTOOLS; do
  for f in "$s"/*/files/lib/wine/igdext/x86_64-windows/igdext64.dll; do restore_shim "$f"; done
  for d in "$s"/*/; do remove_hook "${d%/}"; done
done
while IFS= read -r lib; do
  for f in "$lib"/steamapps/common/Proton*/files/lib/wine/igdext/x86_64-windows/igdext64.dll; do restore_shim "$f"; done
  # the driver store in any case (install.sh: a prefix can hold both driverstore and DriverStore), and system32
  # (install.sh: GE-Proton points XeSS there)
  shopt -s nocaseglob
  for f in "$lib"/steamapps/compatdata/*/pfx/drive_c/windows/system32/[d]riverstore/[f]ilerepository/[i]gd_faux.inf_1/igdext64.dll \
           "$lib"/steamapps/compatdata/*/pfx/drive_c/windows/system32/igdext64.dll; do
    restore_shim "$f"
  done
  # the folders install.sh made where no Proton had made one (Proton 11.0): gone again, unless something else is in them
  for m in "$lib"/steamapps/compatdata/*/pfx/drive_c/windows/system32/[d]riverstore/[f]ilerepository/[i]gd_faux.inf_1/"$XMX_FAUX_MARK"; do
    [ -f "$m" ] && rm -f "$m" && rmdir "${m%/*}" 2>/dev/null
  done
  shopt -u nocaseglob
  for d in "$lib"/steamapps/common/Proton*/; do remove_hook "${d%/}"; done
  rm -rf "$lib"/steamapps/compatdata/*/pfx/drive_c/igdext_kernels
  for c in "$lib"/steamapps/compatdata/*/pfx/drive_c/windows/system32/ControlLib.dll; do
    [ -f "$c" ] && xmx_is_controllib "$c" && rm -f "$c" "$c.xmx-new"
  done
  # one walk over the game folders for both: files a killed XESS=latest / FSR_FG=xess run left as links into this
  # package or one in another folder (tools/proton-hook.py), and the markers of games switched with tools/fsr-fg.sh on
  declare -A ffxfg=()   # game folders with such markers
  while IFS= read -r -d '' f; do
    case "$f" in
      *.ffxfg-orig|*/.ffxfg-added)
        g=${f#"$lib"/steamapps/common/}; ffxfg["$lib/steamapps/common/${g%%/*}"]=1
        continue ;;
    esac
    # a link of the user's own that merely looks alike stays: ours has an original beside it, a lock file listing it, or
    # a package at its target. Originals back, each in one rename over the link; links to files the game never had go
    t=$(readlink "$f"); p=${t%/*/*}
    if [ ! -f "$f.xmx-orig" ] && [ ! -f "$p/tools/proton-hook.py" ] && case "$t" in */xess-swap/*.d/*) false ;; *) true ;; esac &&
       ! grep -qsxF "$f" "${XDG_CACHE_HOME:-$HOME/.cache}"/xess-xmx/xess-swap/*; then continue; fi
    if [ -f "$f.xmx-orig" ]; then mv -f "$f.xmx-orig" "$f" && echo "   restored $f"; else rm -f "$f" && echo "   removed $f"; fi
  done < <(find "$lib"/steamapps/common -maxdepth 12 \( -type l \( -lname "*/xess/lib*.dll" -o -lname "*/ffxfg/*.dll" -o -lname "*/ffx/amd_fidelityfx*.dll" \
             -o -lname "*/dx11bridge/*.dll" -o -lname "*/vkwrap/*.dll" -o -lname "*/xess-swap/*.d/*" \) \
             -o -name '*.ffxfg-orig' -o -name .ffxfg-added \) -print0 2>/dev/null)
  for d in "${!ffxfg[@]}"; do bash "$PKG/tools/fsr-fg.sh" off "$d"; done
  unset ffxfg
done <<< "$LIBS"
rm -rf "${XDG_CACHE_HOME:-$HOME/.cache}/xess-xmx/xess-swap"
echo "restored $n igdext64.dll file(s); environment and watcher removed. Reboot or re-login to drop the variables from Steam."
echo "Compiled kernels stay in ${XDG_CACHE_HOME:-$HOME/.cache}/xess-xmx (delete that folder to remove them)."
