"""Run the native fixture viewer with the bundled cadmpeg."""

import os
from pathlib import Path
import subprocess
import sys


ROOT = Path(__file__).resolve().parent.parent


def main(smoke_path, viewer_path):
    smoke = Path(smoke_path).resolve()
    name = "cadmpeg.exe" if sys.platform == "win32" else "cadmpeg"
    cadmpeg = Path(viewer_path).resolve().with_name(name)
    if not cadmpeg.is_file():
        raise RuntimeError(f"Bundled cadmpeg is missing at {cadmpeg}.")
    env = dict(os.environ, APIUM_CADMPEG_EXECUTABLE=str(cadmpeg))
    return subprocess.run([str(smoke), str(ROOT / "tests" / "3dmodels")], env=env).returncode


if __name__ == "__main__":
    try:
        sys.exit(main(*sys.argv[1:]))
    except (OSError, RuntimeError) as error:
        sys.exit(f"Model smoke run: {error}")
    except KeyboardInterrupt:
        sys.exit(130)
