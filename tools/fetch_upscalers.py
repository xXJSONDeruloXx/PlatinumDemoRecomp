"""Fetch the libraries behind FSR and DLSS into deps/, where the build looks for them.

    python tools/fetch_upscalers.py

FSR is the library AMD built and signed (MIT licence). DLSS is the SDK of NVIDIA, under the licence
in deps/dlss/LICENSE.txt. The port also builds and runs without them.
"""
import subprocess
from pathlib import Path

DEPS = Path(__file__).resolve().parents[1] / "deps"
SOURCES = {
    "fsr": ("https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK.git", "v1.1.4",
            ["PrebuiltSignedDLL", "docs/license.md"]),
    "dlss": ("https://github.com/NVIDIA/DLSS.git", "v310.9.16",
             ["include", "lib/Windows_x86_64/rel", "lib/Windows_x86_64/x64"]),
}


def main():
    DEPS.mkdir(exist_ok=True)
    for name, (url, tag, paths) in SOURCES.items():
        folder = DEPS / name
        if folder.exists():
            print(f"{name}: already there")
            continue
        subprocess.run(["git", "-c", "advice.detachedHead=false", "clone", "--quiet", "--depth", "1", "--branch", tag,
                        "--filter=blob:none", "--sparse", url, str(folder)], check=True)
        subprocess.run(["git", "-C", str(folder), "sparse-checkout", "set", "--no-cone",
                        "/LICENSE*", *(f"/{path}" for path in paths)], check=True)
        print(f"{name}: {tag}")


if __name__ == "__main__":
    main()
