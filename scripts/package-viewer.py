"""Build distributable viewer packages on the target operating system."""

import argparse
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parent.parent
PACKAGING = ROOT / "packaging"
DIST = ROOT / "dist"
APP = "apium-3d-viewer"
HOSTS = {
    "win32": ("windows", "x64", ("exe", "msi")),
    "darwin": ("macos", "arm64", ("app", "dmg")),
    "linux": ("linux", "x64", ("appimage", "snap")),
}


def run(*args, cwd=ROOT, env=None):
    subprocess.run(args, cwd=cwd, env=env, check=True)


def cmake_tool(*args):
    command = [sys.executable, "scripts/cmake-tool.py", *args]
    if sys.platform == "win32":
        command[:0] = ["cmd.exe", "/d", "/c", r"scripts\msvc.cmd"]
    run(*command)


def require_tool(name, setting=None):
    tool = shutil.which(os.environ.get(setting, name) if setting else name)
    if tool is None:
        override = f" or set {setting} to its executable path" if setting else ""
        raise RuntimeError(f"Put {name} on PATH{override}.")
    # Snapcraft is launched through the snapcraft symlink to the snap CLI.
    return str(Path(tool).absolute())


def release_version(key):
    match = re.search(
        rf'^set\({key} "([0-9A-Za-z.+-]+)"\)$',
        (ROOT / "version.inc").read_text(encoding="utf-8"),
        re.MULTILINE,
    )
    if match is None:
        raise RuntimeError(f"Missing or invalid {key} in version.inc.")
    return match[1]


def build(preset):
    cmake_tool("cmake", "-P", "scripts/setup.cmake")
    cmake_tool(
        "cmake", "--preset", preset,
        "-DCMAKE_INSTALL_BINDIR=bin", "-DCMAKE_INSTALL_LIBDIR=lib",
        "-DCMAKE_INSTALL_DATADIR=share",
    )
    cmake_tool("cmake", "--build", "--preset", preset, "--target", APP)


def install(preset, prefix):
    cmake_tool("cmake", "--install", f"out/build/{preset}", "--prefix", prefix)


def portable_exe(preset, staging, filename, makensis, version):
    payload = staging / "viewer"
    install(preset, payload)
    run(
        makensis,
        f"/DOUTPUT={staging / filename}",
        f"/DPAYLOAD={payload}",
        f"/DICON_FILE={ROOT / 'resources/icons/logo.ico'}",
        f"/DNUMERIC_VERSION={release_version('A3DV_NUMERIC_VERSION')}",
        f"/DVERSION={version}",
        PACKAGING / "windows/portable.nsi",
    )


def macos_bundle(preset, staging, formats, stem):
    image_root = staging / "image"
    install(preset, image_root)
    bundle = image_root / f"{APP}.app"
    identity = os.environ.get("APIUM_MACOS_SIGN_IDENTITY") or "-"
    signing_flags = ["--force", "--sign", identity]
    if identity != "-":
        signing_flags.extend(("--options", "runtime", "--timestamp"))
    for pattern in ("Frameworks/**/*.dylib", "PlugIns/**/*.dylib", "PlugIns/**/*.so", "MacOS/cadmpeg"):
        for binary in (bundle / "Contents").glob(pattern):
            if binary.is_file() and not binary.is_symlink():
                run("codesign", *signing_flags, binary)
    run("codesign", *signing_flags, bundle)
    run("codesign", "--verify", "--deep", "--strict", bundle)
    if "dmg" in formats:
        (image_root / "Applications").symlink_to("/Applications")
        image = staging / f"{stem}.dmg"
        run("hdiutil", "create", "-volname", "Apium 3D Viewer",
            "-format", "UDZO", "-srcfolder", image_root, image)
        if identity != "-":
            run("codesign", "--sign", identity, "--timestamp", image)
    if "app" in formats:
        bundle.rename(staging / f"{stem}.app")


def appimage(preset, staging, filename, appimagetool):
    appdir = staging / f"{APP}.AppDir"
    install(preset, appdir / "usr")
    share = appdir / "usr/share"
    desktop = share / f"applications/{APP}.desktop"
    icon = share / f"icons/hicolor/256x256/apps/{APP}.png"
    shutil.copyfile(desktop, appdir / desktop.name)
    shutil.copyfile(icon, appdir / icon.name)
    (appdir / ".DirIcon").symlink_to(icon.name)
    launcher = appdir / "AppRun"
    shutil.copyfile(PACKAGING / "linux/AppRun", launcher)
    launcher.chmod(0o755)
    env = dict(os.environ, ARCH="x86_64", APPIMAGE_EXTRACT_AND_RUN="1")
    run(appimagetool, appdir, staging / filename, env=env)


def snap(staging, filename, snapcraft, version):
    source = staging / "snap-source"
    source.mkdir()
    for name in ("CMakeLists.txt", "CMakePresets.json", "LICENSE", "version.inc", "vcpkg.json"):
        shutil.copyfile(ROOT / name, source / name)
    for name in ("cmake", "doc", "packaging", "resources", "scripts", "src"):
        shutil.copytree(ROOT / name, source / name, ignore=shutil.ignore_patterns(".DS_Store", "__pycache__"))
    recipe = (PACKAGING / "linux/snapcraft.yaml").read_text(encoding="utf-8")
    (source / "snap").mkdir()
    (source / "snap/snapcraft.yaml").write_text(recipe.replace("@A3DV_VERSION@", version), encoding="utf-8")
    output = staging / "snap-output"
    output.mkdir()
    run(snapcraft, "pack", "--output", output, cwd=source)
    packages = list(output.glob("*.snap"))
    if len(packages) != 1:
        raise RuntimeError(f"Expected one Snap package, found {len(packages)}.")
    packages[0].rename(staging / filename)


def publish(staging, filename):
    artifact = staging / filename
    output = DIST / filename
    previous = staging / "previous.app"
    if artifact.is_dir() and output.is_dir() and not output.is_symlink():
        output.rename(previous)
    try:
        artifact.replace(output)
    except OSError:
        if previous.exists():
            previous.rename(output)
        raise
    print(output, flush=True)


def main():
    if sys.platform not in HOSTS:
        raise RuntimeError(f"Packaging is unavailable on {sys.platform}.")
    os_name, arch, host_formats = HOSTS[sys.platform]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("formats", nargs="*", metavar="FORMAT", help=f"Choose from {', '.join(host_formats)}. Default: all.")
    formats = tuple(dict.fromkeys(parser.parse_args().formats or host_formats))
    for item in formats:
        if item not in host_formats:
            parser.error(f"{item} is unavailable on {os_name}. Choose from {', '.join(host_formats)}.")
    supported_machines = {"x64": {"amd64", "x86_64"}, "arm64": {"arm64", "aarch64"}}
    if platform.machine().lower() not in supported_machines[arch]:
        raise RuntimeError(f"Use a native {os_name} {arch} build host.")

    tools = {}
    if "exe" in formats:
        tools["exe"] = require_tool("makensis", "MAKENSIS")
    if "appimage" in formats:
        tools["appimage"] = require_tool("appimagetool", "APPIMAGETOOL")
    if "snap" in formats:
        tools["snap"] = require_tool("snapcraft")

    version = release_version("A3DV_VERSION")
    preset = f"{os_name}-release"
    stem = f"{APP}-{version}-{os_name}-{arch}"
    filenames = {item: f"{stem}.{item if item != 'appimage' else 'AppImage'}" for item in formats}
    if any(item != "snap" for item in formats):
        build(preset)

    DIST.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".packaging-", dir=DIST) as temp:
        staging = Path(temp)
        if os_name == "macos":
            macos_bundle(preset, staging, formats, stem)
        if "exe" in formats:
            portable_exe(preset, staging, filenames["exe"], tools["exe"], version)
        if "msi" in formats:
            cmake_tool("cpack", "--preset", preset, "-B", staging, "-D", f"CPACK_PACKAGE_FILE_NAME={stem}")
        if "appimage" in formats:
            appimage(preset, staging, filenames["appimage"], tools["appimage"])
        if "snap" in formats:
            snap(staging, filenames["snap"], tools["snap"], version)
        for filename in filenames.values():
            publish(staging, filename)


if __name__ == "__main__":
    try:
        main()
    except (OSError, RuntimeError, subprocess.CalledProcessError) as error:
        sys.exit(f"Packaging: {error}")
