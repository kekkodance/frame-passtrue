"""Package only runtime files from local builds or the two CI build jobs."""
import argparse
import hashlib
import os
from pathlib import Path
import re
import struct
import tarfile
import zipfile


ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "release"
VERSION = re.search(r'PASSTRUE_VERSION_STR "(\d+\.\d+\.\d+)"',
                    (ROOT / "version.h").read_text()).group(1)
FRAME = "frame-passtrue-frame.tar.gz"
PC = "frame-passtrue-windows.zip"
LAYER = "dist/libVkLayer_frame_passtrue.so"
DLL = "dist/d3d11.dll"


def verify(name, data):
    if name == LAYER:
        # ELF64 little-endian shared object, EM_AARCH64.
        if (len(data) < 64 or data[:7] != b"\x7fELF\x02\x01\x01" or
                struct.unpack_from("<HH", data, 16) != (3, 183)):
            raise SystemExit(f"{name}: expected an ARM64 Linux shared object")
        marker = "frame-passtrue-vk-layer:"
    else:
        # PE32+ AMD64 DLL.
        pe = int.from_bytes(data[60:64], "little")
        if (data[:2] != b"MZ" or pe < 64 or pe + 26 > len(data) or
                data[pe:pe+6] != b"PE\0\0\x64\x86" or
                not struct.unpack_from("<H", data, pe+22)[0] & 0x2000 or
                data[pe+24:pe+26] != b"\x0b\x02"):
            raise SystemExit(f"{name}: expected an x64 Windows DLL")
        marker = "frame-passtrue-d3d11-proxy:"
    match = re.search(re.escape((marker + VERSION + "+").encode()) + rb"(local|[0-9a-f]{12,40})\0", data)
    if not match:
        raise SystemExit(f"Rebuild {name} for v{VERSION} before packaging")
    revision = match[1].decode()
    if os.getenv("GITHUB_SHA") and not os.environ["GITHUB_SHA"].startswith(revision):
        raise SystemExit(f"{name} does not match the workflow commit")
    return revision


def frame():
    base = ROOT / "frame"
    verify(LAYER, (base / LAYER).read_bytes())
    with tarfile.open(OUT / FRAME, "w:gz") as archive:
        for name in (LAYER, "install.sh", "status.sh", "uninstall.sh", "VkLayer_frame_passtrue.json.in"):
            info = archive.gettarinfo(str(base / name), arcname=name)
            info.mode = 0o755 if name.endswith((".so", ".sh")) else 0o644
            with (base / name).open("rb") as src:
                archive.addfile(info, src)
        archive.add(ROOT / "LICENSE", arcname="LICENSE")


def pc():
    base = ROOT / "pc"
    verify(DLL, (base / DLL).read_bytes())
    with zipfile.ZipFile(OUT / PC, "w", zipfile.ZIP_DEFLATED) as archive:
        for name in (DLL, "common.ps1", "install.ps1", "status.ps1", "toggle.ps1", "uninstall.ps1"):
            archive.write(base / name, arcname=name)
        archive.write(ROOT / "LICENSE", arcname="LICENSE")


def manifest():
    with tarfile.open(OUT / FRAME) as arm, zipfile.ZipFile(OUT / PC) as win:
        revision = verify(LAYER, arm.extractfile(LAYER).read())
        if verify(DLL, win.read(DLL)) != revision:
            raise SystemExit("Frame and Windows packages are from different builds")
    with (OUT / "SHA256SUMS.txt").open("w", encoding="ascii", newline="\n") as f:
        f.write(f"# frame-passtrue {os.environ.get('GITHUB_SHA', revision)}\n")
        for name in (FRAME, PC):
            digest = hashlib.sha256((OUT / name).read_bytes()).hexdigest()
            f.write(f"{digest}  {name}\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("target", nargs="?", choices=("frame", "pc", "manifest", "all"), default="all")
    args = parser.parse_args()
    OUT.mkdir(exist_ok=True)
    for action in (frame, pc, manifest):
        if args.target in ("all", action.__name__):
            action()
            print(f"Packaged {action.__name__} in {OUT}")
