#!/bin/sh
# frame-passtrue: Steam Frame status checker
set -eu

INSTALL_DIR="${HOME}/.local/share/frame-passtrue"
LAYER_JSON="${HOME}/.local/share/vulkan/implicit_layer.d/VkLayer_frame_passtrue.json"
LAYER_SO="${INSTALL_DIR}/libVkLayer_frame_passtrue.so"
STATE_FILE="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/frame-passtrue/state"

printf '=== frame-passtrue (Steam Frame Vulkan Layer) ===\n'

if [ -f "$LAYER_SO" ]; then
    marker="$(LC_ALL=C grep -aoE -m1 'frame-passtrue-vk-layer:[[:alnum:].+-]+' "$LAYER_SO" || echo 'missing')"
    printf 'Layer binary  : INSTALLED (%s) [%s]\n' "$LAYER_SO" "$marker"
else
    printf 'Layer binary  : NOT INSTALLED\n'
fi

if [ -f "$LAYER_JSON" ]; then
    printf 'Layer manifest: INSTALLED (%s)\n' "$LAYER_JSON"
else
    printf 'Layer manifest: NOT INSTALLED\n'
fi

pid="$(pgrep -x vrcompositor | head -n1 || true)"
loaded=0
if [ -n "$pid" ]; then
    if grep -q 'libVkLayer_frame_passtrue\.so$' "/proc/${pid}/maps" 2>/dev/null; then
        loaded=1
        printf 'vrcompositor  : RUNNING (PID %s) - layer LOADED\n' "$pid"
    else
        printf 'vrcompositor  : RUNNING (PID %s) - layer NOT LOADED (restart steamvr.service?)\n' "$pid"
    fi
else
    printf 'vrcompositor  : NOT RUNNING\n'
fi

if [ "$loaded" -eq 1 ] && grep -Fxq "pid=$pid" "$STATE_FILE" 2>/dev/null; then
    printf '\n--- Runtime State (%s) ---\n' "$STATE_FILE"
    cat "$STATE_FILE"
elif [ -f "$STATE_FILE" ]; then
    printf '\nRuntime state : stale (does not match the running compositor)\n'
else
    printf '\nRuntime state : none yet (no shaders loaded since last restart)\n'
fi

if [ -d "${HOME}/.config/systemd/user/steamvr.service.d" ]; then
    dropins="$(ls "${HOME}/.config/systemd/user/steamvr.service.d" 2>/dev/null | tr '\n' ' ')"
    printf '\nsteamvr.service.d (untouched): %s\n' "${dropins:-none}"
fi
