"""Build the host dependencies and report activity from vcpkg's port logs."""

import argparse
import json
from pathlib import Path
import re
import subprocess
import sys
from threading import Event, Thread
from time import monotonic


def log_snapshot(buildtrees):
    logs = {}
    for path in buildtrees.glob("*/*.log"):
        if not re.search(r"-(out|err)(-\d+)?\.log$", path.name):
            continue
        try:
            info = path.stat()
            logs[path] = (info.st_mtime_ns, info.st_size)
        except OSError:
            continue
    return logs


def report_progress(buildtrees, stop, previous):
    last_update = last_report = monotonic()
    while not stop.wait(2):
        current = log_snapshot(buildtrees)
        changed = [path for path, state in current.items() if state != previous.get(path)]
        previous = current
        now = monotonic()
        if changed:
            path = max(changed, key=lambda log: current[log][0])
            size = current[path][1]
            count = ""
            try:
                with path.open("rb") as log:
                    log.seek(max(size - 16384, 0))
                    counts = re.findall(rb"(?m)^\[(\d+/\d+)\]", log.read(16384))
                    if counts:
                        count = f" [{counts[-1].decode('ascii')}]"
            except OSError:
                pass
            print(f"[vcpkg] {path.parent.name}/{path.name}{count} ({size:,} bytes)", flush=True)
            last_update = last_report = now
        elif now - last_report >= 30:
            print(f"[vcpkg] No new port log output for {int(now - last_update)} seconds.", flush=True)
            last_report = now


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--watch", action="store_true", help="Watch an existing build without starting vcpkg")
    args = parser.parse_args()

    root = Path(__file__).resolve().parent.parent
    vcpkg = root / "out/vcpkg"
    buildtrees = vcpkg / "buildtrees"
    stop = Event()
    previous = log_snapshot(buildtrees)
    print(f"[vcpkg] Watching port logs in {buildtrees}", flush=True)
    if args.watch:
        report_progress(buildtrees, stop, previous)
        return 0

    preset_name = {"win32": "windows", "darwin": "macos", "linux": "linux"}.get(sys.platform)
    if preset_name is None:
        parser.error(f"Unsupported host platform {sys.platform}")
    presets = json.loads((root / "CMakePresets.json").read_text(encoding="utf-8"))
    preset = next(preset for preset in presets["configurePresets"] if preset["name"] == preset_name)
    triplet = preset["cacheVariables"]["VCPKG_TARGET_TRIPLET"]
    host_triplet = preset["cacheVariables"]["VCPKG_HOST_TRIPLET"]
    exe = vcpkg / ("vcpkg.exe" if sys.platform == "win32" else "vcpkg")
    if not exe.is_file():
        parser.error("Run task deps to bootstrap vcpkg and build the dependencies")

    monitor = Thread(target=report_progress, args=(buildtrees, stop, previous))
    monitor.start()
    try:
        return subprocess.run(
            [str(exe), "install", f"--triplet={triplet}", f"--host-triplet={host_triplet}",
             "--overlay-triplets=cmake/triplets",
             "--overlay-ports=out/vcpkg-ports",
             "--x-install-root=out/vcpkg-installed", "--x-wait-for-lock"],
            cwd=root,
        ).returncode
    finally:
        stop.set()
        monitor.join()


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(130)
