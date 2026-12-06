"""Write the SHA-256 manifest for the six packaged release assets."""

import argparse
import hashlib
import json
from pathlib import Path
import re


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("version")
    parser.add_argument("directory", type=Path)
    args = parser.parse_args()
    if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", args.version):
        parser.error("Expected an X.Y.Z version.")

    expected = {
        f"apium_3d_viewer_{args.version}_{platform}_{arch}.{extension}"
        for platform, extension in (("windows", "msi"), ("macos", "dmg"), ("linux", "snap"))
        for arch in ("amd64", "arm64")
    }
    actual = {path.name for path in args.directory.iterdir()}
    actual.discard("checkson.json")
    if actual != expected:
        parser.error(f"Missing packages: {sorted(expected - actual)}. Unexpected files: {sorted(actual - expected)}.")

    artifacts = {}
    for name in sorted(expected):
        path = args.directory / name
        if not path.is_file() or path.stat().st_size == 0:
            parser.error(f"Expected a non-empty package file: {path}.")
        with path.open("rb") as package:
            artifacts[name] = hashlib.file_digest(package, "sha256").hexdigest()

    manifest = {"version": args.version, "algorithm": "sha256", "artifacts": artifacts}
    (args.directory / "checkson.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
