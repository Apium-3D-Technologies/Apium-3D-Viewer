"""Run the native fixture viewer with cadmpeg available."""

import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parent.parent
VERSION = "0.6.12"
# SHA-256 digests published with the cadmpeg release assets.
ARCHIVES = {
    "darwin": ("aarch64-apple-darwin.tar.xz", "235051dd5a8a519abcf380b022837dd42ab043f819193fab92750783089aaa98"),
    "linux": ("x86_64-unknown-linux-gnu.tar.xz", "88366e96420481830911f7d390575fd871d8ee2488bf430b3700f46a67343305"),
    "win32": ("x86_64-pc-windows-msvc.zip", "0fe7ed27af4bf289b309c2a1a22bc707bbb0be6b8dbd1d58773a0a71c00b99e2"),
}


def cadmpeg(viewer):
    name = "cadmpeg.exe" if sys.platform == "win32" else "cadmpeg"
    configured = os.environ.get("APIUM_CADMPEG_EXECUTABLE")
    if configured:
        return Path(configured).resolve()
    bundled = viewer.with_name(name)
    if bundled.is_file():
        return bundled
    installed = shutil.which(name)
    if installed:
        return Path(installed).resolve()

    asset, digest = ARCHIVES[sys.platform]
    cache = ROOT / "out" / "tools"
    target = cache / f"cadmpeg-{VERSION}-{sys.platform}"
    executable = target / name
    if executable.is_file():
        return executable

    cache.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="cadmpeg-", dir=cache) as scratch:
        archive = Path(scratch) / f"cadmpeg-{asset}"
        url = f"https://github.com/cadmpeg/cadmpeg/releases/download/v{VERSION}/{archive.name}"
        print(f"Downloading cadmpeg {VERSION} for the model smoke run...", flush=True)
        subprocess.run(["curl", "--fail", "--location", "--silent", "--show-error", "--retry", "3",
                        "--output", str(archive), url], check=True)
        if hashlib.sha256(archive.read_bytes()).hexdigest() != digest:
            raise RuntimeError(f"SHA-256 verification failed for {archive.name}.")
        extracted = Path(scratch) / "release"
        shutil.unpack_archive(archive, extracted)
        matches = list(extracted.rglob(name))
        if len(matches) != 1 or not matches[0].is_file():
            raise RuntimeError(f"{archive.name} does not contain a single {name} executable.")
        try:
            matches[0].parent.rename(target)
        except OSError:
            if not executable.is_file():
                raise
    return executable


def main(smoke_path, viewer_path):
    smoke = Path(smoke_path).resolve()
    viewer = Path(viewer_path).resolve()
    env = dict(os.environ, APIUM_CADMPEG_EXECUTABLE=str(cadmpeg(viewer)))
    return subprocess.run([str(smoke), str(ROOT / "tests" / "3dmodels")], env=env).returncode


if __name__ == "__main__":
    try:
        sys.exit(main(*sys.argv[1:]))
    except (OSError, RuntimeError, subprocess.CalledProcessError) as error:
        sys.exit(f"Model smoke run: {error}")
    except KeyboardInterrupt:
        sys.exit(130)
