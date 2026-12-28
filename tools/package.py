"""Package only runtime files from local builds or the two CI build jobs."""
import argparse
import hashlib
import os
from pathlib import Path
import re
import tarfile
import zipfile


ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "release"
VERSION = re.search(r'PASSTRUE_VERSION_STR "(\d+\.\d+\.\d+)"',
                    (ROOT / "version.h").read_text()).group(1)
FRAME = "frame-passtrue-frame.tar.gz"
PC = "frame-passtrue-windows.zip"


def verify(path, marker):
    if (marker + VERSION + "\0").encode() not in path.read_bytes():
        raise SystemExit(f"Rebuild {path} for v{VERSION} before packaging")


def frame():
    base = ROOT / "frame"
    lib = "dist/libVkLayer_frame_passtrue.so"
    verify(base / lib, "frame-passtrue-vk-layer:")
    with tarfile.open(OUT / FRAME, "w:gz") as archive:
        for name in (lib, "install.sh", "status.sh", "uninstall.sh", "VkLayer_frame_passtrue.json.in"):
            archive.add(base / name, arcname=name)
        archive.add(ROOT / "LICENSE", arcname="LICENSE")


def pc():
    base = ROOT / "pc"
    lib = "dist/d3d11.dll"
    verify(base / lib, "frame-passtrue-d3d11-proxy:")
    with zipfile.ZipFile(OUT / PC, "w", zipfile.ZIP_DEFLATED) as archive:
        for name in (lib, "install.ps1", "status.ps1", "toggle.ps1", "uninstall.ps1"):
            archive.write(base / name, arcname=name)
        archive.write(ROOT / "LICENSE", arcname="LICENSE")


def manifest():
    with (OUT / "SHA256SUMS.txt").open("w", encoding="ascii", newline="\n") as f:
        f.write(f"# frame-passtrue {os.environ.get('GITHUB_SHA', 'local')}\n")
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
