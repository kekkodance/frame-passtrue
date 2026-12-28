#!/bin/sh
# frame-passtrue: Steam Frame Vulkan implicit layer installer
# Installs strictly to $HOME (~/.local/share/), never modifies /opt/steamvr or rootfs,
# and never touches LD_PRELOAD or steamvr.service.d drop-ins.
set -eu

NO_RESTART=0
while [ "$#" -gt 0 ]; do
    case "$1" in
        --no-restart) NO_RESTART=1 ;;
        -h|--help)
            echo "Usage: sh install.sh [--no-restart]"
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
LAYER_DIR="${HOME}/.local/share/vulkan/implicit_layer.d"
LAYER_JSON="${LAYER_DIR}/VkLayer_frame_passtrue.json"
LAYER_SO="${INSTALL_DIR}/libVkLayer_frame_passtrue.so"
LOCK_PATH="${HOME}/.local/state/frame-passtrue/operation.lock"

if [ -z "${NO_COLOR:-}" ] && [ -t 1 ]; then
    C_RESET="$(printf '\033[0m')"
    C_BOLD="$(printf '\033[1m')"
    C_RED="$(printf '\033[31m')"
    C_GREEN="$(printf '\033[32m')"
    C_YELLOW="$(printf '\033[33m')"
    C_CYAN="$(printf '\033[36m')"
else
    C_RESET=""; C_BOLD=""; C_RED=""; C_GREEN=""; C_YELLOW=""; C_CYAN=""
fi

log()  { printf '%s[frame-passtrue]%s %s\n' "${C_CYAN}${C_BOLD}" "$C_RESET" "$1"; }
ok()   { printf '%s[frame-passtrue]%s %s%s%s\n' "${C_GREEN}${C_BOLD}" "$C_RESET" "$C_GREEN" "$1" "$C_RESET"; }
warn() { printf '%s[frame-passtrue]%s %s%s%s\n' "${C_YELLOW}${C_BOLD}" "$C_RESET" "$C_YELLOW" "$1" "$C_RESET"; }
die()  { printf '%s[frame-passtrue] ERROR:%s %s\n' "${C_RED}${C_BOLD}" "$C_RESET" "$1" >&2; exit 1; }

if [ "$(id -u)" -eq 0 ]; then
    die "Do not run as root or with sudo; run as your regular steamos user."
fi

ARCH="$(uname -m)"
if [ "$ARCH" != "aarch64" ] && [ "${FRAME_PASSTRUE_ALLOW_NON_AARCH64:-0}" != "1" ]; then
    die "Steam Frame is aarch64, detected '${ARCH}'. Set FRAME_PASSTRUE_ALLOW_NON_AARCH64=1 to override."
fi

command -v flock >/dev/null 2>&1 || die "flock is required."
(umask 077; mkdir -p "$(dirname "$LOCK_PATH")")
exec 9>>"$LOCK_PATH"
flock -n 9 || die "Another frame-passtrue install or uninstall is in progress."

SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
SRC_SO="${SCRIPT_DIR}/dist/libVkLayer_frame_passtrue.so"
SRC_JSON_IN="${SCRIPT_DIR}/VkLayer_frame_passtrue.json.in"
SRC_STATUS="${SCRIPT_DIR}/status.sh"
SRC_UNINSTALL="${SCRIPT_DIR}/uninstall.sh"

[ -f "$SRC_SO" ] || die "Missing prebuilt layer binary: $SRC_SO"
[ -f "$SRC_JSON_IN" ] || die "Missing layer manifest template: $SRC_JSON_IN"
[ -f "$SRC_STATUS" ] || die "Missing status.sh"
[ -f "$SRC_UNINSTALL" ] || die "Missing uninstall.sh"
grep -aFq "frame-passtrue-vk-layer:" "$SRC_SO" || die "Layer binary missing frame-passtrue ownership marker."

# Refuse unexpected destinations before staging any replacements.
for path in "$LAYER_SO" "$LAYER_JSON" "$INSTALL_DIR/status.sh" "$INSTALL_DIR/uninstall.sh"; do
    if [ -L "$path" ] || { [ -e "$path" ] && [ ! -f "$path" ]; }; then
        die "Unexpected installation path: $path"
    fi
    if [ -e "$path.new" ] || [ -L "$path.new" ]; then
        die "Staging path already exists: $path.new"
    fi
done
if [ -f "$LAYER_SO" ]; then
    grep -aFq 'frame-passtrue-vk-layer:' "$LAYER_SO" || die "Refusing to overwrite unrelated file: $LAYER_SO"
fi
if [ -f "$LAYER_JSON" ]; then
    grep -Fq 'VK_LAYER_FRAME_passtrue' "$LAYER_JSON" || die "Refusing to overwrite unrelated file: $LAYER_JSON"
fi
for path in "$INSTALL_DIR/status.sh" "$INSTALL_DIR/uninstall.sh"; do
    if [ -f "$path" ]; then
        grep -Fq 'frame-passtrue:' "$path" || die "Refusing to overwrite unrelated file: $path"
    fi
done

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
    uid_runtime="/run/user/$(id -u)"
    tracker="${uid_runtime}/steamvr-short-session-tracker"
    if [ ! -f "$tracker" ] && [ -n "${XDG_RUNTIME_DIR:-}" ]; then
        tracker="${XDG_RUNTIME_DIR}/steamvr-short-session-tracker"
    fi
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

TMP_DIR="$(mktemp -d)"
ROLLBACK=0
RESTARTED=0

backup_if_exists() {
    if [ -e "$1" ] || [ -L "$1" ]; then
        cp -a -- "$1" "$TMP_DIR/prev_$2"
    fi
}

restore_or_rm() {
    if [ -e "$TMP_DIR/prev_$2" ] || [ -L "$TMP_DIR/prev_$2" ]; then
        cp -a -- "$TMP_DIR/prev_$2" "$1.new" && mv -f -- "$1.new" "$1"
    else
        rm -f -- "$1"
    fi
}

cleanup() {
    if [ "$ROLLBACK" -eq 1 ]; then
        warn "Install failed; rolling back previous frame-passtrue files..."
        failed=0
        for path in "$LAYER_SO" "$LAYER_JSON" "$INSTALL_DIR/status.sh" "$INSTALL_DIR/uninstall.sh"; do
            rm -f -- "$path.new" || failed=1
        done
        restore_or_rm "$LAYER_SO" so || failed=1
        restore_or_rm "$LAYER_JSON" json || failed=1
        restore_or_rm "${INSTALL_DIR}/status.sh" status || failed=1
        restore_or_rm "${INSTALL_DIR}/uninstall.sh" uninstall || failed=1
        rmdir "$INSTALL_DIR" 2>/dev/null || true
        if [ "$failed" -ne 0 ]; then
            warn "Rollback incomplete. Previous files saved in $TMP_DIR"
            return
        fi
        if [ "$RESTARTED" -eq 1 ]; then
            wait_for_steamvr_health_window
            systemctl_user restart steamvr.service || warn "Could not restart SteamVR after rollback."
        fi
    fi
    rm -rf -- "$TMP_DIR" || true
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

backup_if_exists "$LAYER_SO" so
backup_if_exists "$LAYER_JSON" json
backup_if_exists "${INSTALL_DIR}/status.sh" status
backup_if_exists "${INSTALL_DIR}/uninstall.sh" uninstall

# Render manifest with exact absolute library path
ESCAPED_SO="$(printf '%s' "$LAYER_SO" | sed 's/[&|\\]/\\&/g')"
sed "s|@LIBRARY_PATH@|${ESCAPED_SO}|g" "$SRC_JSON_IN" > "${TMP_DIR}/VkLayer_frame_passtrue.json"

ROLLBACK=1
mkdir -p "$INSTALL_DIR" "$LAYER_DIR"

# Atomic replacements
install -m 0755 "$SRC_SO" "${LAYER_SO}.new"
mv -f -- "${LAYER_SO}.new" "$LAYER_SO"

install -m 0755 "$SRC_STATUS" "${INSTALL_DIR}/status.sh.new"
mv -f -- "${INSTALL_DIR}/status.sh.new" "${INSTALL_DIR}/status.sh"

install -m 0755 "$SRC_UNINSTALL" "${INSTALL_DIR}/uninstall.sh.new"
mv -f -- "${INSTALL_DIR}/uninstall.sh.new" "${INSTALL_DIR}/uninstall.sh"

install -m 0644 "${TMP_DIR}/VkLayer_frame_passtrue.json" "${LAYER_JSON}.new"
mv -f -- "${LAYER_JSON}.new" "$LAYER_JSON"

if [ "$NO_RESTART" -eq 0 ]; then
    if systemctl_user is-active --quiet steamvr.service 2>/dev/null; then
        wait_for_steamvr_health_window
        log "Restarting steamvr.service to load Vulkan implicit layer..."
        RESTARTED=1
        systemctl_user restart steamvr.service || die "SteamVR restart failed."
        # Wait briefly for vrcompositor to initialize
        i=0
        while [ "$i" -lt 15 ]; do
            pid="$(pgrep -x vrcompositor | head -n1 || true)"
            if [ -n "$pid" ] && grep -q 'libVkLayer_frame_passtrue\.so$' "/proc/${pid}/maps" 2>/dev/null; then
                ok "vrcompositor (PID ${pid}) loaded libVkLayer_frame_passtrue.so!"
                break
            fi
            sleep 1
            i=$((i + 1))
        done
        [ "$i" -lt 15 ] || die "SteamVR did not load the layer within 15 seconds. Do not enable the PC component."
    else
        warn "SteamVR is inactive. Start it and verify the layer with status.sh before installing on the PC."
    fi
fi

ROLLBACK=0
ok "Installed Vulkan implicit layer to ${INSTALL_DIR}"
log "Run ${INSTALL_DIR}/status.sh anytime to inspect live shader status."
