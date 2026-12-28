#!/bin/sh
# Exercise the exact curl | sh entry point with a local, disposable test release.
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
trap 'exit 1' HUP INT TERM
export HOME="$tmp/home" TMPDIR="$tmp/scratch" FIXTURE="$tmp/files"
mkdir -p "$HOME" "$TMPDIR" "$FIXTURE" "$tmp/bin"
asset=frame-passtrue-frame.tar.gz
cp "$root/release/$asset" "$FIXTURE/"
cd "$FIXTURE"
ssh-keygen -q -t ed25519 -N '' -f "$tmp/test-key"
cp "$tmp/test-key.pub" release-signing.pub
# Git Bash writes a '*' before binary filenames; match package.py's format.
sha256sum "$asset" | sed 's/ \*/  /' > SHA256SUMS.txt
ssh-keygen -Y sign -f "$tmp/test-key" -n frame-passtrue-release SHA256SUMS.txt

cat > "$tmp/bin/curl" <<'EOF'
#!/bin/sh
set -eu
while [ "$1" != -o ]; do shift; done
cp "$FIXTURE/${3##*/}" "$2"
EOF
printf '#!/bin/sh\necho aarch64\n' > "$tmp/bin/uname"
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
printf 'tampered\n' >> "$asset"
if bootstrap; then echo "Corrupted archive accepted" >&2; exit 1; fi
cp "$root/release/$asset" "$asset"
printf 'tampered\n' >> SHA256SUMS.txt
if bootstrap; then echo "Unsigned manifest change accepted" >&2; exit 1; fi
sh "$dir/uninstall.sh" --no-restart
test ! -e "$dir"
test ! -e "$json"
test -z "$(ls -A "$TMPDIR")"
echo "Frame package checks passed"
