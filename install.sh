#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0
#
# Build and install the 7.0" 720x1280 2-lane DSI overlay
# and I2C touch driver on Orange Pi Zero 3W (sun60iw2).
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
KREL="$(uname -r)"
KDIR="${KDIR:-/lib/modules/${KREL}/build}"
OVERLAY_DIR="/boot/overlay-user"
OVERLAY_NAME="dsi-7inch-720x1280"
DTBO="${OVERLAY_NAME}.dtbo"
DTS="${OVERLAY_NAME}-overlay.dts"
MODULE="jadard_touch"
ENV_FILE=""
BUILD_DIR=""

# Conflicting DSI overlays that target the same dsi1/dsi_panel/twi12 connector.
CONFLICT_OVERLAYS=("dsi-4inch-480x800")

say() { printf '%s\n' "$*"; }
die() { printf 'ERROR: %s\n' "$*" >&2; exit 1; }

cleanup() {
	[[ -n "$BUILD_DIR" && -d "$BUILD_DIR" ]] && rm -rf "$BUILD_DIR"
}
trap cleanup EXIT

usage() {
	cat <<EOF
Usage: sudo $0 [--uninstall|--help]

Builds against the running kernel ($KREL) and installs:

  ${MODULE}.ko             Jadard JD9365TX I2C touchscreen driver (0x68)
  ${DTBO}    7.0" 720x1280 2-lane MIPI DSI & touch overlay

The overlay is enabled via user_overlays in /boot/armbianEnv.txt or
/boot/orangepiEnv.txt (whichever exists).

Environment:
  KDIR   kernel build directory (default: /lib/modules/\$(uname -r)/build)
EOF
}

detect_env() {
	if [[ -f /boot/armbianEnv.txt ]]; then
		ENV_FILE=/boot/armbianEnv.txt
	elif [[ -f /boot/orangepiEnv.txt ]]; then
		ENV_FILE=/boot/orangepiEnv.txt
	else
		die "cannot find /boot/armbianEnv.txt or /boot/orangepiEnv.txt"
	fi
}

check_prereqs() {
	[[ ${EUID} -eq 0 ]] || die "run as root: sudo $0"
	[[ -d "$KDIR" ]] || die "kernel build tree not found at $KDIR"
	[[ -f "$KDIR/Module.symvers" ]] || \
		say "WARNING: $KDIR/Module.symvers is missing; modpost warnings may occur."
	command -v make   >/dev/null || die "make is missing"
	command -v gcc    >/dev/null || die "gcc is missing"
	command -v dtc    >/dev/null || die "dtc is missing (install device-tree-compiler)"
	command -v depmod >/dev/null || die "depmod is missing (install kmod)"
	detect_env
}

build() {
	BUILD_DIR="$(mktemp -d)"
	cp -a "$SCRIPT_DIR/jadard_touch" "$BUILD_DIR/"
	cp "$SCRIPT_DIR/Makefile" "$BUILD_DIR/"

	say "==> Building ${MODULE}.ko against $KREL ..."
	make -C "$BUILD_DIR" KDIR="$KDIR" all

	say "==> Building $DTBO ..."
	dtc -@ -I dts -O dtb -o "$BUILD_DIR/$DTBO" "$SCRIPT_DIR/$DTS"
}

backup() {
	local src="$1"
	[[ -e "$src" ]] || return 0
	local dst
	dst="${src}.bak-$(date +%Y%m%d-%H%M%S)"
	cp -a "$src" "$dst"
	say "    backup: $dst"
}

remove_overlay_entries() {
	local target_env="$1"
	shift
	local remove_list="$*"
	awk -v rem="$remove_list" '
		BEGIN {
			m = split(rem, r, /[ \t]+/)
			for (j = 1; j <= m; j++)
				if (r[j] != "") drop[r[j]] = 1
		}
		/^user_overlays=/ {
			n = split(substr($0, 15), a, /[ \t]+/)
			out = "user_overlays="
			for (i = 1; i <= n; i++)
				if (a[i] != "" && !(a[i] in drop))
					out = out (out == "user_overlays=" ? "" : " ") a[i]
			print out
			next
		}
		{ print }
	' "$target_env" > "${target_env}.tmp"
	mv "${target_env}.tmp" "$target_env"
}

enable_overlay() {
	backup "$ENV_FILE"
	if grep -q '^user_overlays=' "$ENV_FILE"; then
		remove_overlay_entries "$ENV_FILE" "${CONFLICT_OVERLAYS[*]}"
		if grep -qE "(^|[[:space:]])${OVERLAY_NAME}([[:space:]]|\$)" "$ENV_FILE"; then
			say "==> $ENV_FILE already loads ${OVERLAY_NAME}"
		else
			sed -i "s/^user_overlays=.*/& ${OVERLAY_NAME}/" "$ENV_FILE"
			sed -i 's/^user_overlays=[[:space:]]\+/user_overlays=/' "$ENV_FILE"
			say "==> Enabled ${OVERLAY_NAME} in user_overlays"
		fi
	else
		printf 'user_overlays=%s\n' "$OVERLAY_NAME" >> "$ENV_FILE"
		say "==> Added user_overlays=${OVERLAY_NAME}"
	fi
}

disable_overlay() {
	[[ -f "$ENV_FILE" ]] || return 0
	backup "$ENV_FILE"
	remove_overlay_entries "$ENV_FILE" "$OVERLAY_NAME"
	say "==> Removed ${OVERLAY_NAME} from user_overlays"
}

install_all() {
	local kextra="/lib/modules/${KREL}/extra"

	say "==> Installing ${MODULE}.ko into $kextra ..."
	install -d "$kextra"
	backup "$kextra/${MODULE}.ko"
	install -m 644 "$BUILD_DIR/${MODULE}.ko" "$kextra/${MODULE}.ko"
	depmod -a

	say "==> Installing $DTBO into $OVERLAY_DIR ..."
	install -d "$OVERLAY_DIR"
	backup "$OVERLAY_DIR/$DTBO"
	install -m 644 "$BUILD_DIR/$DTBO" "$OVERLAY_DIR/$DTBO"

	enable_overlay
	sync

	say ""
	say "Done. Connect the 7.0\" DSI panel and reboot to apply:"
	say "  sudo reboot"
	say ""
	say "Verification commands after reboot:"
	say "  cat /sys/class/drm/card0-DSI-1/status"
	say "  cat /sys/class/drm/card0-DSI-1/modes"
	say "  dmesg | grep -iE 'JDTP|jadard|DSI'"
	say "  cat /proc/bus/input/devices | grep -A4 jadard"
}

uninstall_all() {
	local kextra="/lib/modules/${KREL}/extra"

	detect_env

	say "==> Unloading ${MODULE} ..."
	rmmod "$MODULE" 2>/dev/null || true

	say "==> Removing module and overlay ..."
	rm -f "$kextra/${MODULE}.ko"
	depmod -a
	rm -f "$OVERLAY_DIR/$DTBO"
	disable_overlay

	say "Done. Reboot to drop the overlay."
}

case "${1:-}" in
	"")          check_prereqs; build; install_all ;;
	--uninstall) detect_env; uninstall_all ;;
	--help|-h)   usage ;;
	*)           usage; exit 1 ;;
esac
