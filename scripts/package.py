"""Build player downloads from explicit inputs, never from a directory walk."""
from hashlib import sha256
from pathlib import Path
import gzip
import shutil
import sys
import tarfile
import zipfile

root = "vive-pro-eye-linux"
dist = Path("dist")
dist.mkdir(exist_ok=True)
archive = dist / f"{root}-1.0.0-rc.1-x86_64.tar.gz"
module = Path("VPE-VRCFT.zip")
parts = [Path("vrcft/module.json"), Path("vrcft/build/VpeBridgeModule.dll")]
with zipfile.ZipFile(module) as z:
    if sorted(z.namelist()) != sorted(p.name for p in parts):
        raise SystemExit("Unexpected module ZIP contents")
    for p in parts:
        if z.read(p.name) != p.read_bytes():
            raise SystemExit(f"Stale module ZIP entry for {p}")

docs = "START-HERE.txt VRCFT-GUIDE.txt THIRD-PARTY.md".split()
launchers = """Install-VRCFT.sh Start-Headset.sh Start-Live-Test.sh Start-Setup.sh
Start-VRCFT.sh Start-VRChat.sh Start-Eye-Tracking.sh Start-Wine-Test.sh""".split()
helpers = """70-vpe-compat.rules calibration device-status environment-report
host-opencl host_wine_cl.py htc-report install-vrcft-module live-check osc-listen
proton-opencl session-events vpe vrcft-feed""".split()
files = [module, *parts, *map(Path, docs + launchers + sys.argv[1:])]
files.extend(Path("scripts") / name for name in helpers)
with archive.open("wb") as raw, gzip.GzipFile("", "wb", fileobj=raw, mtime=0) as gz:
    with tarfile.open(fileobj=gz, mode="w") as tar:
        for p in sorted(files):
            if p.resolve() != Path.cwd() / p or not p.is_file() or p.is_absolute() or ".." in p.parts:
                raise SystemExit(f"Invalid release input {p}")
            info = tarfile.TarInfo(f"{root}/{p.as_posix()}")
            info.size = p.stat().st_size
            info.mode = 0o755 if p.name in launchers or p.name == "usb-bridge" or (
                p.parent == Path("scripts") and p.suffix != ".rules") else 0o644
            with p.open("rb") as src:
                tar.addfile(info, src)
shutil.copyfile(module, dist / module.name)
with (dist / "SHA256SUMS").open("w") as out:
    for p in (archive, dist / module.name):
        print(sha256(p.read_bytes()).hexdigest(), p.name, sep="  ", file=out)
print(f"Player archive and module ready in {dist}/")
