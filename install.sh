#!/bin/sh
# Bootstrap the latest successful Steam Frame build.
set -eu

fail() { printf '[frame-passtrue] %s\n' "$1" >&2; exit 1; }
[ "$(id -u)" != 0 ] || fail "Run as your regular user without sudo."
[ "$(uname -m)" = aarch64 ] || fail "Run this command on Steam Frame."
for tool in curl sha256sum tar flock; do
    command -v "$tool" >/dev/null || fail "Missing required command: $tool"
done

umask 077
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
trap 'exit 1' HUP INT TERM
cd "$tmp"
base=https://raw.githubusercontent.com/kekkodance/frame-passtrue/builds
asset=frame-passtrue-frame.tar.gz
fetch() {
    curl --proto '=https' --proto-redir '=https' -fsSL --retry 2 -o "$2" "$1" ||
        fail "Download failed: $1"
}

fetch "$base/SHA256SUMS.txt" SHA256SUMS.txt
hash=$(awk -v file="$asset" '$2 == file && NF == 2 && length($1) == 64 && $1 ~ /^[0-9a-fA-F]+$/ {print $1; n++}
    END {if (n != 1) exit 1}' SHA256SUMS.txt) || fail "Missing or ambiguous Frame checksum."
fetch "$base/$asset?sha256=$hash" "$asset"
printf '%s *%s\n' "$hash" "$asset" | sha256sum -c - || fail "Frame download failed verification."
tar -xzf "$asset"
sh ./install.sh "$@"
