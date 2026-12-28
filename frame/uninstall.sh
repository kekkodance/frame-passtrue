#!/bin/sh
# frame-passtrue: Steam Frame Vulkan implicit layer uninstaller
set -eu

NO_RESTART=0
while [ "$#" -gt 0 ]; do
    case "$1" in
        --no-restart) NO_RESTART=1 ;;
        -h|--help)
            echo "Usage: sh uninstall.sh [--no-restart]"
            exit 0
            ;;
        *)
            echo "Unknown option: $1" >&2
            exit 1
            ;;
    esac
    shift
done

INSTALL_DIR="${HOME}/.local/share/frame-passtrue"
LAYER_JSON="${HOME}/.local/share/vulkan/implicit_layer.d/VkLayer_frame_passtrue.json"
LAYER_SO="${INSTALL_DIR}/libVkLayer_frame_passtrue.so"
STATE_DIR="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/frame-passtrue"
LOCK_PATH="${HOME}/.local/state/frame-passtrue/operation.lock"

log()  { printf '[frame-passtrue] %s\n' "$1"; }
warn() { printf '[frame-passtrue] WARNING: %s\n' "$1" >&2; }
die()  { printf '[frame-passtrue] ERROR: %s\n' "$1" >&2; exit 1; }

if [ "$(id -u)" -eq 0 ]; then
    die "Do not run as root or with sudo; run as your regular steamos user."
fi

command -v flock >/dev/null 2>&1 || die "flock is required."
(umask 077; mkdir -p "$(dirname "$LOCK_PATH")")
exec 9>>"$LOCK_PATH"
flock -n 9 || die "Another frame-passtrue operation is in progress."

systemctl_user() {
    USER_RUNTIME_DIR="/run/user/$(id -u)"
    USER_BUS_ADDR="unix:path=${USER_RUNTIME_DIR}/bus"
    if [ -S "${USER_RUNTIME_DIR}/bus" ] && { [ "${XDG_RUNTIME_DIR:-}" != "$USER_RUNTIME_DIR" ] || [ "${DBUS_SESSION_BUS_ADDRESS:-}" != "$USER_BUS_ADDR" ]; }; then
        XDG_RUNTIME_DIR="$USER_RUNTIME_DIR" DBUS_SESSION_BUS_ADDRESS="$USER_BUS_ADDR" systemctl --user "$@"
    else
        systemctl --user "$@"
    fi
}

wait_for_steamvr_health_window() {
    tracker="/run/user/$(id -u)/steamvr-short-session-tracker"
    if [ -f "$tracker" ]; then
        now="$(date +%s 2>/dev/null || printf '0')"
        mtime="$(date +%s -r "$tracker" 2>/dev/null || printf '0')"
        if [ "$now" -gt 0 ] && [ "$mtime" -gt 0 ]; then
            age=$((now - mtime))
            if [ "$age" -ge 0 ] && [ "$age" -lt 11 ]; then
                wait_sec=$((11 - age))
                log "Waiting ${wait_sec}s before restarting SteamVR (health-check guard)..."
                sleep "$wait_sec"
            fi
        fi
    fi
}

if [ -f "$LAYER_JSON" ]; then
    if grep -Fq "VK_LAYER_FRAME_passtrue" "$LAYER_JSON"; then
        rm -f -- "$LAYER_JSON"
        log "Removed ${LAYER_JSON}"
    else
        warn "Leaving ${LAYER_JSON} untouched (ownership not verified)."
    fi
fi

if [ -f "$LAYER_SO" ]; then
    if grep -aFq "frame-passtrue-vk-layer:" "$LAYER_SO"; then
        rm -f -- "$LAYER_SO"
        log "Removed ${LAYER_SO}"
    else
        warn "Leaving ${LAYER_SO} untouched (ownership marker missing)."
    fi
fi

for path in "$INSTALL_DIR/status.sh" "$INSTALL_DIR/uninstall.sh"; do
    if [ -f "$path" ] && grep -Fq 'frame-passtrue:' "$path"; then
        rm -f -- "$path"
    fi
done
rmdir -- "$INSTALL_DIR" 2>/dev/null || true
rm -f -- "$STATE_DIR/state" "$STATE_DIR"/state.*.tmp
rmdir -- "$STATE_DIR" 2>/dev/null || true

if [ "$NO_RESTART" -eq 0 ]; then
    if systemctl_user is-active --quiet steamvr.service 2>/dev/null; then
        wait_for_steamvr_health_window
        log "Restarting steamvr.service to return to stock shaders..."
        systemctl_user restart steamvr.service
    fi
fi

rm -f -- "$LOCK_PATH"
rmdir -- "$(dirname "$LOCK_PATH")" 2>/dev/null || true
log "Uninstall complete."
