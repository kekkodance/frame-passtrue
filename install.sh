#!/bin/sh
# Bootstrap the prebuilt Steam Frame installer from the latest stable release.
set -eu

fail() { printf '[frame-passtrue] %s\n' "$1" >&2; exit 1; }
[ "$(id -u)" != 0 ] || fail "Run as your regular user without sudo."
[ "$(uname -m)" = aarch64 ] || fail "Run this command on Steam Frame."
for tool in curl ssh-keygen sha256sum tar flock; do
    command -v "$tool" >/dev/null || fail "Missing required command: $tool"
done

umask 077
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
trap 'exit 1' HUP INT TERM
cd "$tmp"
repo=kekkodance/frame-passtrue
base="https://github.com/$repo/releases/latest/download"
asset=frame-passtrue-frame.tar.gz
fetch() {
    curl --proto '=https' --proto-redir '=https' -fsSL --retry 2 -o "$2" "$1" ||
        fail "Download failed: $1"
}

fetch "https://raw.githubusercontent.com/$repo/main/.github/release-signing.pub" signing.pub
awk 'NR == 1 && $1 == "ssh-ed25519" && NF >= 2 { print "frame-passtrue", $1, $2; ok=1 }
     END { if (!ok || NR != 1) exit 1 }' signing.pub > allowed_signers || fail "Invalid release key."
fetch "$base/SHA256SUMS.txt" SHA256SUMS.txt
fetch "$base/SHA256SUMS.txt.sig" SHA256SUMS.txt.sig
ssh-keygen -Y verify -f allowed_signers -I frame-passtrue -n frame-passtrue-release \
    -s SHA256SUMS.txt.sig < SHA256SUMS.txt || fail "Release signature verification failed."
awk -v file="$asset" '$2 == file && NF == 2 {print $1 " *" file; n++}
    END {if (n != 1) exit 1}' SHA256SUMS.txt > checksum || fail "Missing or ambiguous Frame checksum."
fetch "$base/$asset" "$asset"
sha256sum -c checksum || fail "Frame download failed verification."
tar -xzf "$asset"
sh ./install.sh "$@"
