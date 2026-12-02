"""Run the project's pinned CMake tools and put them on child processes' PATH."""

import argparse
import hashlib
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parent.parent
VERSION = "4.5.1"
# From Kitware's cmake-4.5.1-SHA-256.txt release asset.
ARCHIVES = {
    "macos-universal.tar.gz": "e1fb288543e4eb2a410e385ecebc64323bda51f0205782f2b094ccd5d572ca2d",
    "linux-x86_64.tar.gz": "83b71181fb62b4fe8f26067a9321448572e7a43bd04ff6c7f54a24c33698f16d",
    "linux-aarch64.tar.gz": "3bec208f11ed96c173032eeaf97937c54dd246acefee22acd7794a6b4e70d536",
    "windows-x86_64.zip": "bfe6eadb245dc8213e0d3feea316b520cb2aae92f5667ffd76059ba6b05c430c",
    "windows-arm64.zip": "6782f11382941bb85c406eb3bd32a702222d8956535ae9cec5ee77395be2cc78",
}
TOOLS = ("cmake", "ctest", "cpack")


def archive_for_host():
    if sys.platform == "darwin":
        return "macos-universal", ".tar.gz", Path("CMake.app/Contents/bin"), ""
    machine = platform.machine().lower()
    if machine in ("arm64", "aarch64"):
        if sys.platform == "linux":
            return "linux-aarch64", ".tar.gz", Path("bin"), ""
        if sys.platform == "win32":
            return "windows-arm64", ".zip", Path("bin"), ".exe"
    if machine in ("amd64", "x86_64"):
        if sys.platform == "linux":
            return "linux-x86_64", ".tar.gz", Path("bin"), ""
        if sys.platform == "win32":
            return "windows-x86_64", ".zip", Path("bin"), ".exe"
    raise RuntimeError(f"No pinned CMake archive for {sys.platform} {platform.machine()}.")


def checksum(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def cmake_bin():
    host, extension, bin_path, suffix = archive_for_host()
    name = f"cmake-{VERSION}-{host}"
    cache = ROOT / "out" / "tools"
    install = cache / name

    def ready(folder):
        return all((folder / bin_path / f"{tool}{suffix}").is_file() for tool in TOOLS)

    if not ready(install):
        cache.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix=f"{name}-", dir=cache) as staging:
            staging = Path(staging)
            archive = staging / f"{name}{extension}"
            url = f"https://github.com/Kitware/CMake/releases/download/v{VERSION}/{archive.name}"
            print(f"Downloading CMake {VERSION} for {host}...", file=sys.stderr, flush=True)
            subprocess.run(
                ["curl", "--fail", "--location", "--silent", "--show-error",
                 "--retry", "3", "--output", str(archive), url],
                check=True,
            )
            if checksum(archive) != ARCHIVES[host + extension]:
                raise RuntimeError(f"SHA-256 verification failed for {archive.name}.")

            shutil.unpack_archive(archive, staging)
            extracted = staging / name
            if not ready(extracted):
                raise RuntimeError(f"{archive.name} is missing one or more CMake tools.")
            try:
                extracted.rename(install)
            except OSError:
                # Another task may have published the same verified release.
                if not ready(install):
                    raise

    return install / bin_path, suffix


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command", choices=(*TOOLS, "deps", "clean"))
    parser.add_argument("args", nargs=argparse.REMAINDER)
    args = parser.parse_args()

    if args.command == "clean":
        if (ROOT / "out").exists():
            shutil.rmtree(ROOT / "out")
        return 0

    bin_dir, suffix = cmake_bin()
    env = os.environ.copy()
    inherited_path = env.get("PATH")
    env["PATH"] = f"{bin_dir}{os.pathsep}{inherited_path}" if inherited_path else str(bin_dir)
    if args.command == "deps":
        command = [sys.executable, str(ROOT / "scripts" / "build-deps.py")]
    else:
        command = [str(bin_dir / f"{args.command}{suffix}")]
    return subprocess.run([*command, *args.args], env=env).returncode


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, RuntimeError, subprocess.CalledProcessError) as error:
        sys.exit(f"CMake launcher: {error}")
    except KeyboardInterrupt:
        sys.exit(130)
