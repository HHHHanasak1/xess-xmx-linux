#!/bin/bash
# xmx-launch.sh - generic Steam launch wrapper for the XeSS XMX package: sources the config block written by enable.sh
# (XMX_CONF, default ~/.config/xess-xmx.conf) and starts the game. Steam launch options:  /path/to/xess-xmx-linux/xmx-launch.sh %command%
CONF="${XMX_CONF:-$HOME/.config/xess-xmx.conf}"
# The block sets force_vk_vendor=0 (games see the Intel GPU). A value given before the wrapper wins, as it does over
# the session's: force_vk_vendor=-1 /path/to/xess-xmx-linux/xmx-launch.sh %command% gives one game Mesa's profile back
unset _xmx_vendor
[ -n "${force_vk_vendor+set}" ] && _xmx_vendor=$force_vk_vendor
[ -f "$CONF" ] && . "$CONF"
[ -n "${_xmx_vendor+set}" ] && export force_vk_vendor="$_xmx_vendor"
exec "$@"
