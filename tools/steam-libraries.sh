#!/bin/bash
# shellcheck disable=SC2034   # the XMX_* variables at the end are for the scripts that source this file
# steam-libraries.sh - print every Steam library root (the folder that holds steamapps/), one per line: the main
# install plus the libraries listed in steamapps/libraryfolders.vdf (SD card, second disk). Sourced or executed.
#   steam_libraries [steam dir]      default: steam_root
# Sourced, it also provides what the scripts of the package share: steam_root, steam_prefix_of, prefix_shim_dirs,
# xmx_icd_json, xmx_driver_files, xmx_put_file, and the constants and tests at the end (XMX_VKD3D_OFF, XMX_ALT_EXT,
# XMX_FAUX_MARK, XMX_SYSTOOLS, xmx_have_compiler, xmx_is_shim, xmx_is_controllib).
# The Steam install folder: $STEAM_DIR, else the first that exists of ~/.local/share/Steam (Valve's installer,
# SteamOS, Arch), ~/.steam/steam and ~/.steam/root (links every Steam client keeps; Debian's and Ubuntu's steam package
# installs to ~/.steam/debian-installation), with links resolved, so it matches the paths in libraryfolders.vdf
steam_root() {
  [ -n "${STEAM_DIR:-}" ] && { printf '%s\n' "$STEAM_DIR"; return 0; }
  local d
  for d in "$HOME/.local/share/Steam" "$HOME/.steam/steam" "$HOME/.steam/root" "$HOME/.steam/debian-installation"; do
    if [ -d "$d/steamapps" ] || [ -f "$d/steam.sh" ]; then readlink -f "$d"; return 0; fi
  done
  printf '%s\n' "$HOME/.local/share/Steam"
}
steam_libraries() {
  local steam="${1:-$(steam_root)}" vdf p
  printf '%s\n' "$steam"
  vdf="$steam/steamapps/libraryfolders.vdf"
  [ -f "$vdf" ] || vdf="$steam/config/libraryfolders.vdf"
  [ -f "$vdf" ] || return 0
  # lines like:   "path"   "/run/media/deck/CARD"   (backslash-escaped in the file)
  grep -a '"path"' "$vdf" | sed 's/.*"path"[[:space:]]*"\(.*\)".*/\1/; s/\\\\/\//g' | while IFS= read -r p; do
    [ -n "$p" ] && [ -d "$p/steamapps" ] && [ "$p" != "$steam" ] && printf '%s\n' "$p"
  done
}
# every igd_faux.inf_1 folder of a prefix's driver store, in any case (Wine finds files case-insensitively, and
# proton-cachyos makes "DriverStore" next to the "driverstore" of other Protons), one per line; none: nothing
#   prefix_shim_dirs <pfx folder>
prefix_shim_dirs() {
  ( shopt -s nocaseglob nullglob
    for d in "$1"/drive_c/windows/system32/[d]riverstore/[f]ilerepository/[i]gd_faux.inf_1; do
      [ -d "$d" ] && printf '%s\n' "$d"
    done )
}
# find the compatdata prefix of an app id across all libraries
steam_prefix_of() {
  local id="$1" lib
  while IFS= read -r lib; do
    [ -d "$lib/steamapps/compatdata/$id/pfx" ] && { printf '%s\n' "$lib/steamapps/compatdata/$id/pfx"; return 0; }
  done < <(steam_libraries)
  return 1
}
# the Vulkan ICD manifest for a driver of the package, on stdout ("\" and '"' in the path escaped, as JSON has them;
# tools/session-check.sh reads them back)
#   xmx_icd_json <libvulkan_intel.so path>
xmx_icd_json() {
  local b='\' q='"' p=$1
  p=${p//"$b"/"$b$b"}; p=${p//"$q"/"$b$q"}
  printf '{ "ICD": { "api_version": "1.4.348", "library_arch": "64", "library_path": "%s" }, "file_format_version": "1.0.1" }\n' "$p"
}
# the VK_DRIVER_FILES list for a session on the package's driver: the package's ICD, then every other driver of the
# system (hybrid laptops, eGPUs) - only the stock 64-bit Intel ANV is left out so that a game cannot pick it instead of
# the package's; the 32-bit Intel ICD stays (32-bit games). Arch and CachyOS have one intel_icd.json for both
# architectures (a bare library name, no library_arch; lib32-vulkan-intel adds no manifest of its own): leaving it out
# took the 32-bit driver away too, and every 32-bit Vulkan game (DX9 through DXVK) found no GPU. For such a manifest a
# copy marked 32-bit only is written next to the package's ICD (intel_icd.32.json) and goes in instead.
#   xmx_driver_files <package ICD json>
xmx_driver_files() {
  local drivers="$1" d j lp av
  for d in /usr/share/vulkan/icd.d /usr/local/share/vulkan/icd.d /etc/vulkan/icd.d "${XDG_DATA_HOME:-$HOME/.local/share}/vulkan/icd.d"; do
    for j in "$d"/*.json; do
      [ -f "$j" ] || continue
      case "${j##*/}" in
        intel_icd.x86_64.json) continue ;;
        intel_icd.json)
          grep -q '"library_arch"[[:space:]]*:[[:space:]]*"32"' "$j" && { drivers="$drivers:$j"; continue; }
          grep -q '"library_arch"' "$j" && continue
          lp=$(sed -n 's/.*"library_path"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' "$j" | head -n 1)
          case "$lp" in ""|*/*) continue ;; esac   # an absolute path is one architecture's library: the 64-bit one here
          av=$(sed -n 's/.*"api_version"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' "$j" | head -n 1)
          printf '{ "ICD": { "api_version": "%s", "library_arch": "32", "library_path": "%s" }, "file_format_version": "1.0.1" }\n' \
            "${av:-1.4.0}" "$lp" > "${1%/*}/intel_icd.32.json" && drivers="$drivers:${1%/*}/intel_icd.32.json"
          continue ;;
      esac
      drivers="$drivers:$j"
    done
  done
  printf '%s\n' "$drivers"
}
# copy a file over another one, or to a new name, in one step: written beside it first (<file>.xmx-new), compared, then
# renamed. Where the copy fails (a full disk; cp says why), what was there stays as it is and the status is 1
#   xmx_put_file <source> <file> [<option for cp>]
xmx_put_file() {
  local new="$2.xmx-new"
  rm -f "$new"
  cp ${3:+"$3"} "$1" "$new" || :   # (-p fails on a file system without modes, with the file whole: cmp decides)
  if cmp -s "$1" "$new" && mv -f "$new" "$2"; then return 0; fi
  rm -f "$new"
  return 1
}
# The vkd3d-proton extensions the package turns off (VKD3D_DISABLE_EXTENSIONS): the descriptor buffer and the descriptor
# heap of vkd3d-proton 3.1+ (XeSS' kernels are bound through vkd3d-proton's classic descriptor heap: the patched driver
# knows no other; the layer serves the descriptor heap mode as well, which stays off unless a game has XESS_HEAP=1 in
# its launch options) and present wait 2 (with it, frame generation's high present rate crashed Cyberpunk 2077 in
# vkWaitForPresent2KHR within minutes).
# xmx-stock.sh and tools/proton-hook.py (VKD3D_OFF) add the same three to a list that is already set (with XESS_HEAP=1
# they leave VK_EXT_descriptor_heap out and take it out of the list).
XMX_VKD3D_OFF=VK_EXT_descriptor_buffer,VK_EXT_descriptor_heap,VK_KHR_present_wait2
# the prefix folder that holds the shim, as XeSS sees it (INTC_ALT_DRIVER_EXTENSIONS_PATH)
XMX_ALT_EXT='C:\windows\system32\driverstore\filerepository\igd_faux.inf_1'
# the mark install.sh leaves in that folder where it made the folder itself (no Proton made one: Proton 11.0), so that
# uninstall.sh removes it again
XMX_FAUX_MARK=.made-by-xess-xmx
# Protons installed by a distribution package (CachyOS: proton-cachyos) - usually only root can write there
XMX_SYSTOOLS="/usr/share/steam/compatibilitytools.d /usr/local/share/steam/compatibilitytools.d"
# true when the package folder has its compiler bundle (tools/get-igc.sh)
#   xmx_have_compiler <package folder>
xmx_have_compiler() { [ -x "$(ls "$1"/igc/neo/bin/ocloc* 2>/dev/null | head -1)" ]; }
# true for an igdext64.dll of this package: every build of the shim names its IGDEXT_* switches, a stock one does not;
# and for the package's ControlLib.dll, which names XESS_FG
#   xmx_is_shim <igdext64.dll>, xmx_is_controllib <ControlLib.dll>
xmx_is_shim() { grep -aq 'IGDEXT_' "$1"; }
xmx_is_controllib() { grep -aq 'XESS_FG' "$1"; }
# run directly: list the libraries. Sourced (enable.sh and rebuild-driver.sh run with set -e): the status must be 0,
# which the if below gives when its condition is false
if [ "${BASH_SOURCE[0]}" = "$0" ]; then steam_libraries "$@"; fi
