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
    "win32": ("windows", ("exe", "msi")),
    "darwin": ("macos", ("app", "dmg")),
    "linux": ("linux", ("appimage", "snap")),
}
ARCHITECTURES = {"amd64": "amd64", "x86_64": "amd64", "arm64": "arm64", "aarch64": "arm64"}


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


def version_setting(key, pattern=r"[0-9A-Za-z.+-]+"):
    match = re.search(
        rf'^set\({key} "({pattern})"\)$',
        (ROOT / "version.inc").read_text(encoding="utf-8"),
        re.MULTILINE,
    )
    if match is None:
        raise RuntimeError(f"Missing or invalid {key} in version.inc.")
    return match[1]


def build(preset, os_name, arch):
    vcpkg_arch = "x64" if arch == "amd64" else "arm64"
    platform_name = "osx" if os_name == "macos" else os_name
    host = f"{vcpkg_arch}-{platform_name}"
    target = host if os_name == "windows" else f"{host}-dynamic"
    if os_name == "macos":
        host = target
    options = [f"-DVCPKG_TARGET_TRIPLET={target}", f"-DVCPKG_HOST_TRIPLET={host}"]
    if os_name == "macos":
        options.append(f"-DCMAKE_OSX_ARCHITECTURES={'x86_64' if arch == 'amd64' else 'arm64'}")
    elif arch == "arm64":
        options.append("-DVCPKG_INSTALL_OPTIONS=--allow-unsupported")
    cmake_tool("cmake", "-P", "scripts/setup.cmake")
    cmake_tool(
        "cmake", "--preset", preset,
        "-DCMAKE_INSTALL_BINDIR=bin", "-DCMAKE_INSTALL_LIBDIR=lib",
        "-DCMAKE_INSTALL_DATADIR=share", *options,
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
        f"/DNUMERIC_VERSION={version_setting('A3DV_NUMERIC_VERSION')}",
        f"/DVERSION={version}",
        PACKAGING / "windows/portable.nsi",
    )


def macos_bundle(preset, staging, formats, stem, app_name):
    image_root = staging / "image"
    install(preset, image_root)
    bundle = image_root / f"{app_name}.app"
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
        run("hdiutil", "create", "-volname", app_name,
            "-format", "UDZO", "-srcfolder", image_root, image)
        if identity != "-":
            run("codesign", "--sign", identity, "--timestamp", image)
    if "app" in formats:
        bundle.rename(staging / bundle.name)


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


def snap(preset, staging, filename, snapcraft, version, arch, from_build):
    source = staging / "snap-source"
    source.mkdir()
    if from_build:
        install(preset, source / "release-payload/usr")
        icon = Path("packaging/linux/apium-3d-viewer.png")
        (source / icon.parent).mkdir(parents=True)
        shutil.copyfile(ROOT / icon, source / icon)
    else:
        for name in ("CMakeLists.txt", "CMakePresets.json", "LICENSE", "version.inc", "vcpkg.json"):
            shutil.copyfile(ROOT / name, source / name)
        for name in ("cmake", "doc", "packaging", "resources", "scripts", "src"):
            shutil.copytree(ROOT / name, source / name, ignore=shutil.ignore_patterns(".DS_Store", "__pycache__"))
    recipe = (PACKAGING / "linux/snapcraft.yaml").read_text(encoding="utf-8")
    recipe = recipe.replace("@A3DV_VERSION@", version).replace("@A3DV_ARCH@", arch)
    (source / "snap").mkdir()
    (source / "snap/snapcraft.yaml").write_text(recipe, encoding="utf-8")
    output = staging / "snap-output"
    output.mkdir()
    if from_build:
        try:
            run("sudo", snapcraft, "pack", "--destructive-mode", "--output", output, cwd=source)
        finally:
            run("sudo", "chown", "-R", f"{os.getuid()}:{os.getgid()}", source, output)
    else:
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
    os_name, host_formats = HOSTS[sys.platform]
    arch = ARCHITECTURES.get(platform.machine().lower())
    if arch is None:
        raise RuntimeError(f"Unsupported host architecture: {platform.machine()}.")
    if os_name == "linux" and arch == "arm64":
        host_formats = ("snap",)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--from-build", action="store_true", help="Package the already built native release preset in CI.")
    parser.add_argument("formats", nargs="*", metavar="FORMAT", help=f"Choose from {', '.join(host_formats)}. Default: all.")
    args = parser.parse_args()
    formats = tuple(dict.fromkeys(args.formats or host_formats))
    for item in formats:
        if item not in host_formats:
            parser.error(f"{item} is unavailable on {os_name}. Choose from {', '.join(host_formats)}.")
    tools = {}
    if "exe" in formats:
        tools["exe"] = require_tool("makensis", "MAKENSIS")
    if "appimage" in formats:
        tools["appimage"] = require_tool("appimagetool", "APPIMAGETOOL")
    if "snap" in formats:
        tools["snap"] = require_tool("snapcraft")

    version = version_setting("A3DV_VERSION")
    preset = f"{os_name}-release"
    stem = f"apium_3d_viewer_{version}_{os_name}_{arch}"
    filenames = {item: f"{stem}.{item if item != 'appimage' else 'AppImage'}" for item in formats}
    if os_name == "macos":
        app_name = version_setting("A3DV_APP_NAME", r"[0-9A-Za-z .+-]+")
        if "app" in formats:
            filenames["app"] = f"{app_name}.app"
    if not args.from_build and any(item != "snap" for item in formats):
        build(preset, os_name, arch)

    DIST.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".packaging-", dir=DIST) as temp:
        staging = Path(temp)
        if os_name == "macos":
            macos_bundle(preset, staging, formats, stem, app_name)
        if "exe" in formats:
            portable_exe(preset, staging, filenames["exe"], tools["exe"], version)
        if "msi" in formats:
            try:
                cmake_tool("cpack", "--preset", preset, "-B", staging, "-D", f"CPACK_PACKAGE_FILE_NAME={stem}")
            except subprocess.CalledProcessError:
                # CPack only prints the path. TemporaryDirectory removes it on exit.
                for log in staging.glob("_CPack_Packages/*/WIX/wix.log"):
                    print(log.read_text(encoding="utf-8", errors="replace"), file=sys.stderr)
                raise
        if "appimage" in formats:
            appimage(preset, staging, filenames["appimage"], tools["appimage"])
        if "snap" in formats:
            snap(preset, staging, filenames["snap"], tools["snap"], version, arch, args.from_build)
        for filename in filenames.values():
            publish(staging, filename)


if __name__ == "__main__":
    try:
        main()
    except (OSError, RuntimeError, subprocess.CalledProcessError) as error:
        sys.exit(f"Packaging: {error}")
