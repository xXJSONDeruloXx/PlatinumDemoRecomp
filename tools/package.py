"""Pack a release for Windows out of build-release/ into dist/.

    python tools/package.py v0.1.0

The archive never holds files of the game, nor NVIDIA's DLSS library: its license doesn't allow it.
"""
import os
import re
import subprocess
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build-release"
FORBIDDEN = re.compile(r"nvngx|\.(pkg|prx|sprx|earc|self|sfo|pdb|map)$|eboot", re.I)
LICENSE_NAMES = re.compile(r"^(licen[sc]e|copying|copyright|notice)([.\-_].*)?$", re.I)

READ_ME = """Platinum Demo: Final Fantasy XV, PC port {version}

You need your own copy of the demo (CUSA04568), extracted into a folder that holds eboot.bin and
sce_sys. Start PlatinumDemoRecomp.exe and choose that folder.

F1, or View and Menu on a controller, opens the settings.

FSR comes with the port. DLSS doesn't, as NVIDIA's license doesn't allow it: with a GeForce RTX card,
the settings offer to download it from NVIDIA.

{site}
"""


def runtime_libraries():
    """The folder with Microsoft's redistributable C++ libraries."""
    program_files = os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")
    finder = Path(program_files) / "Microsoft Visual Studio/Installer/vswhere.exe"
    place = subprocess.run([str(finder), "-latest", "-products", "*", "-property", "installationPath"],
                           capture_output=True, text=True, check=True).stdout.strip()
    folders = sorted(Path(place).glob("VC/Redist/MSVC/*/x64/Microsoft.VC14*.CRT"))
    if not folders:
        sys.exit("Microsoft's C++ libraries were not found")
    return folders[-1]


def contents():
    """Yields every file with its name in the archive."""
    for name in ("PlatinumDemoRecomp.exe", "pipelines.bin", "dlss_bridge.dll", "amd_fidelityfx_vk.dll"):
        yield BUILD / name, name
    for name in ("msvcp140.dll", "msvcp140_atomic_wait.dll", "vcruntime140.dll", "vcruntime140_1.dll"):
        yield runtime_libraries() / name, name
    yield ROOT / "recomplauncher.json", "recomplauncher.json"
    yield ROOT / "LICENSE", "licenses/LICENSE.txt"
    yield ROOT / "deps/fsr/LICENSE.txt", "licenses/AMD FidelityFX.txt"
    yield ROOT / "deps/fsr/docs/license.md", "licenses/AMD FidelityFX SDK.md"
    yield ROOT / "deps/dlss/LICENSE.txt", "licenses/NVIDIA DLSS (used by dlss_bridge.dll).txt"
    for file in sorted((ROOT / "runtime/LICENSES").iterdir()):
        yield file, f"licenses/texts/{file.name}"
    for folder in (ROOT / "runtime/externals", BUILD / "_deps"):
        for file in sorted(folder.rglob("*")):
            parts = file.relative_to(folder).parts
            if len(parts) <= 3 and file.is_file() and LICENSE_NAMES.match(file.name):
                name = " ".join(parts[:-1]) or folder.name
                yield file, f"licenses/libraries/{name}/{file.name}"


def main():
    if len(sys.argv) != 2 or not re.fullmatch(r"v\d+\.\d+\.\d+(-[\w.]+)?", sys.argv[1]):
        sys.exit(__doc__)
    version = sys.argv[1]
    cmake = (ROOT / "runtime/CMakeLists.txt").read_text(encoding="utf-8")
    built = ".".join(re.findall('set[(]PORT_VERSION_[A-Z]+ "([0-9]+)"', cmake))
    if version.lstrip("v").split("-")[0] != built:
        sys.exit(f"runtime/CMakeLists.txt says {built}")
    name = f"PlatinumDemoRecomp-{version}-Windows-x64"
    out = ROOT / "dist" / f"{name}.zip"
    out.parent.mkdir(exist_ok=True)
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
        for file, inside in contents():
            if FORBIDDEN.search(inside):
                sys.exit(f"{inside} must not be in a release")
            archive.write(file, inside)
        archive.writestr("README.txt", READ_ME.format(
            version=version, site="https://github.com/xXJSONDeruloXx/PlatinumDemoRecomp").replace("\n", "\r\n"))
        count = len(archive.namelist())
    print(f"{out}: {count} files, {out.stat().st_size / 1e6:.1f} MB")


if __name__ == "__main__":
    main()
