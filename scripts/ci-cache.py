"""Exchange native vcpkg archives and the patched cadmpeg binary with GHCR."""

import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile


OUT = Path("out")
CONVERTER = "cadmpeg.exe" if sys.platform == "win32" else "cadmpeg"
RESTORED = OUT / "restored-abis.txt"


def output(key, value):
    with open(os.environ["GITHUB_OUTPUT"], "a", encoding="utf-8") as file:
        print(f"{key}={value}", file=file)


def archives(status):
    # vcpkg records the installed package ABI independently of manifest order.
    abis = sorted(set(re.findall(r"^Abi: ([0-9a-f]{64})$", status, re.M)))
    if not abis:
        raise ValueError("No package ABIs in the vcpkg status file")
    return [f"{abi[:2]}/{abi}.zip" for abi in abis]


def validate_ports(folder):
    files = []
    for path in folder.rglob("*"):
        name = path.relative_to(folder).as_posix()
        if path.is_symlink():
            raise ValueError("Unexpected symlink in the vcpkg cache")
        if path.is_dir() and re.fullmatch("[0-9a-f]{2}", name):
            continue
        if not (re.fullmatch(r"([0-9a-f]{2})/\1[0-9a-f]{62}\.zip", name)
                and path.is_file() and zipfile.is_zipfile(path)):
            raise ValueError("Invalid archive in the vcpkg cache")
        files.append(name)
    if not files:
        raise ValueError("Empty vcpkg cache")
    return sorted(files)


def validate_converter(folder):
    files = {path.name for path in folder.iterdir()}
    required = {CONVERTER, "LICENSE"}
    if not required <= files <= required | {"NOTICE"}:
        raise ValueError("Invalid cadmpeg package contents")
    for path in folder.iterdir():
        if path.is_symlink() or not path.is_file() or not path.stat().st_size:
            raise ValueError("Invalid cadmpeg file")
    (folder / CONVERTER).chmod(0o755)
    return sorted(files)


def restore(oras, ref, destination, validate):
    # ORAS checks the layer digests. Never expose a partial pull to CMake.
    with tempfile.TemporaryDirectory(dir=OUT) as directory:
        staging = Path(directory) / "download"
        try:
            oras("pull", ref, "--output", str(staging))
            files = validate(staging)
            staging.rename(destination)
        except (OSError, ValueError, subprocess.SubprocessError) as error:
            print(f"::warning::Cache miss for {ref}. Building from source if needed. {error}")
            return []
    print(f"Restored {len(files)} files from {ref}.")
    return files


def publish(oras, ref, folder, files, kind):
    source = f"https://github.com/{os.environ['GITHUB_REPOSITORY']}"
    # A separate layer per ABI lets the registry reuse unchanged ZIP blobs.
    oras("push", ref, "--artifact-type", f"application/vnd.apium.{kind}.v1",
         "--annotation", f"org.opencontainers.image.source={source}",
         "--annotation", f"org.opencontainers.image.revision={os.environ['GITHUB_SHA']}",
         *[f"{name}:application/octet-stream" for name in files], cwd=folder)


def exchange(action, oras):
    repository = os.environ["GITHUB_REPOSITORY"].lower()
    platform = os.environ["CACHE_PLATFORM"]
    image = f"ghcr.io/{repository}-deps"
    ports = f"{image}:vcpkg-v1-{platform}"
    converter = f"{image}:cadmpeg-v1-{platform}-{os.environ['CADMPEG_KEY']}"
    cache = Path(os.environ["VCPKG_DEFAULT_BINARY_CACHE"])
    if action == "restore":
        files = restore(oras, ports, cache, validate_ports)
        if files:
            RESTORED.write_text("\n".join(files), encoding="utf-8")
            output("ports", "true")
        path = OUT / "cadmpeg-prebuilt"
        if restore(oras, converter, path, validate_converter):
            output("prebuilt", path.as_posix())
    elif action == "save-ports":
        status = OUT / "vcpkg-installed/vcpkg/status"
        files = archives(status.read_text(encoding="utf-8"))
        previous = RESTORED.read_text(encoding="utf-8").splitlines() if RESTORED.exists() else []
        print(f"Reused {len(set(files).intersection(previous))}/{len(files)} installed ABIs from GHCR.")
        if files == previous:
            return
        if not all((cache / name).is_file() for name in files):
            raise ValueError("Incomplete binary cache. Keeping the previous GHCR snapshot.")
        publish(oras, ports, cache, files, "vcpkg")
    else:
        # Use the original build output before any bundle signing changes it.
        stamp = OUT / "build" / os.environ["BUILD_PRESET"] / "cadmpeg-Release.stamp"
        binary = Path(stamp.read_text(encoding="utf-8"))
        source = binary.parent.parent / "src"
        with tempfile.TemporaryDirectory(dir=OUT) as directory:
            folder = Path(directory)
            shutil.copyfile(binary, folder / CONVERTER)
            shutil.copyfile(source / "LICENSE", folder / "LICENSE")
            if (source / "NOTICE").exists():
                shutil.copyfile(source / "NOTICE", folder / "NOTICE")
            publish(oras, converter, folder, validate_converter(folder), "cadmpeg")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["restore", "save-ports", "save-cadmpeg"])
    args = parser.parse_args()
    OUT.mkdir(exist_ok=True)
    # Scope the credential to this step. Neither builds nor packaging inherit it.
    token = os.environ.pop("GHCR_TOKEN")
    with tempfile.TemporaryDirectory() as directory:
        config = str(Path(directory).resolve() / "auth.json")
        subprocess.run(["oras", "login", "ghcr.io", "--registry-config", config,
                        "--username", os.environ["GITHUB_ACTOR"], "--password-stdin"],
                       input=token, text=True, check=True, timeout=60)

        def oras(command, *args, cwd=None):
            subprocess.run(["oras", command, "--registry-config", config, *args],
                           cwd=cwd, check=True, timeout=900)

        exchange(args.action, oras)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(f"Dependency cache unavailable: {error}")
