#!/bin/sh
# Exercise the exact curl | sh entry point with a local, disposable test release.
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
trap 'exit 1' HUP INT TERM
export HOME="$tmp/home" TMPDIR="$tmp/scratch" FIXTURE="$tmp/files" XDG_RUNTIME_DIR="$tmp/run"
mkdir -p "$HOME" "$TMPDIR" "$FIXTURE" "$tmp/bin" "$XDG_RUNTIME_DIR"
asset=frame-passtrue-frame.tar.gz
cp "$root/release/$asset" "$FIXTURE/"
cd "$FIXTURE"
# Git Bash writes a '*' before binary filenames; match package.py's format.
sha256sum "$asset" | sed 's/ \*/  /' > SHA256SUMS.txt

cat > "$tmp/bin/curl" <<'EOF'
#!/bin/sh
set -eu
while [ "$1" != -o ]; do shift; done
case "$3" in https://raw.githubusercontent.com/kekkodance/frame-passtrue/builds/*) ;; *) exit 1 ;; esac
url=${3%%\?*}
cp "$FIXTURE/${url##*/}" "$2"
EOF
printf '#!/bin/sh\necho aarch64\n' > "$tmp/bin/uname"
printf '#!/bin/sh\nexit 1\n' > "$tmp/bin/pgrep"
printf '#!/bin/sh\nexit 0\n' > "$tmp/bin/sleep"
cat > "$tmp/bin/systemctl" <<'EOF'
#!/bin/sh
if [ "$2" = restart ]; then
    echo restart >> "$FIXTURE/restarts"
    exit "$RESTART_RESULT"
fi
exit 0
EOF
# Git Bash lacks flock. Linux CI uses the real lock.
if ! command -v flock >/dev/null; then
    printf '#!/bin/sh\nexit 0\n' > "$tmp/bin/flock"
fi
chmod +x "$tmp/bin/"*
export PATH="$tmp/bin:$PATH"
dir="$HOME/.local/share/frame-passtrue"
json="$HOME/.local/share/vulkan/implicit_layer.d/VkLayer_frame_passtrue.json"
bootstrap() { sh -s -- --no-restart < "$root/install.sh"; }
bootstrap
test -x "$dir/status.sh"
grep -Fq "$dir/libVkLayer_frame_passtrue.so" "$json"
bootstrap
lib="$dir/libVkLayer_frame_passtrue.so"
printf 'unrelated\n' > "$lib"
if bootstrap; then echo "Unrelated library overwritten" >&2; exit 1; fi
grep -Fxq unrelated "$lib"
for RESTART_RESULT in 0 1; do
    export RESTART_RESULT
    : > restarts
    printf 'frame-passtrue-vk-layer:previous\n' > "$lib"
    if sh -s < "$root/install.sh"; then echo "Unverified restart accepted" >&2; exit 1; fi
    grep -Fxq 'frame-passtrue-vk-layer:previous' "$lib"
    test "$(wc -l < restarts)" -eq 2
done
bootstrap
mkdir -p "$XDG_RUNTIME_DIR/frame-passtrue"
echo 'pid=999' > "$XDG_RUNTIME_DIR/frame-passtrue/state"
sh "$dir/status.sh" | grep -q 'stale'
printf 'tampered\n' >> "$asset"
if bootstrap; then echo "Corrupted archive accepted" >&2; exit 1; fi
cp "$root/release/$asset" "$asset"
cp SHA256SUMS.txt duplicate
cat duplicate >> SHA256SUMS.txt
if bootstrap; then echo "Duplicate checksum accepted" >&2; exit 1; fi
sh "$dir/uninstall.sh" --no-restart
test ! -e "$dir"
test ! -e "$json"
test ! -e "$HOME/.local/state/frame-passtrue"
test ! -e "$XDG_RUNTIME_DIR/frame-passtrue"
test -z "$(ls -A "$TMPDIR")"
echo "Frame package checks passed"
