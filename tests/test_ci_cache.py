"""Test the release cache without any registry credentials or network access."""

import importlib.util
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from unittest.mock import Mock, patch
import zipfile


ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("ci_cache", ROOT / "scripts/ci-cache.py")
cache = importlib.util.module_from_spec(spec)
spec.loader.exec_module(cache)


class CacheTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.addCleanup(os.chdir, Path.cwd())
        os.chdir(temp.name)
        self.ports = Path("out/ports")
        self.status = Path("out/vcpkg-installed/vcpkg/status")
        self.status.parent.mkdir(parents=True)
        self.status.write_text(f"Abi: {'a' * 64}\n", encoding="utf-8")
        env = patch.dict(os.environ, GITHUB_REPOSITORY="Example/Viewer", GITHUB_SHA="0" * 40,
                         CACHE_PLATFORM="macos-15-intel-x64-osx-dynamic", CADMPEG_KEY="1" * 64,
                         VCPKG_DEFAULT_BINARY_CACHE=str(self.ports.resolve()), GITHUB_OUTPUT="outputs",
                         BUILD_PRESET="test-release")
        env.start()
        self.addCleanup(env.stop)

    def make_archive(self, letter):
        name = f"{letter * 2}/{letter * 64}.zip"
        (self.ports / name).parent.mkdir(parents=True)
        with zipfile.ZipFile(self.ports / name, "w") as archive:
            archive.writestr("CONTROL", "fixture")
        return name

    def test_only_publish_active_abis_and_skip_unchanged(self):
        active = self.make_archive("a")
        stale = self.make_archive("b")
        oras = Mock()
        cache.exchange("save-ports", oras)
        args = oras.call_args.args
        self.assertIn(active + ":application/octet-stream", args)
        self.assertNotIn(stale + ":application/octet-stream", args)
        cache.RESTORED.write_text(active)
        cache.exchange("save-ports", oras)
        oras.assert_called_once()

    def test_incomplete_cache_cannot_replace_previous_snapshot(self):
        oras = Mock()
        self.make_archive("b")
        with self.assertRaises(ValueError):
            cache.exchange("save-ports", oras)
        oras.assert_not_called()

    def test_partial_or_invalid_pull_does_not_reach_build(self):
        def partial(command, ref, flag, folder):
            Path(folder).mkdir()
            (Path(folder) / "unfinished").touch()
            if "vcpkg" in ref:
                raise subprocess.CalledProcessError(1, command)

        with patch("builtins.print"):
            cache.exchange("restore", partial)
        self.assertFalse(self.ports.exists())
        self.assertFalse(Path("out/cadmpeg-prebuilt").exists())
        self.assertFalse(Path("outputs").exists())

    @unittest.skipUnless(shutil.which("oras"), "install ORAS for the local OCI round trip")
    def test_native_oci_round_trip(self):
        layout = Path("registry").resolve()

        def oras(command, *args, cwd=None):
            subprocess.run(["oras", command, "--oci-layout-path", str(layout), *args],
                           cwd=cwd, check=True, stdout=subprocess.DEVNULL)

        name = self.make_archive("a")
        stamp = Path("out/build/test-release/cadmpeg-Release.stamp")
        binary = stamp.parent / "_deps/cadmpeg-version/target" / cache.CONVERTER
        binary.parent.mkdir(parents=True)
        binary.write_bytes(b"fixture")
        license_file = binary.parent.parent / "src/LICENSE"
        license_file.parent.mkdir()
        license_file.write_text("test license")
        stamp.write_text(binary.resolve().as_posix())
        cache.exchange("save-ports", oras)
        cache.exchange("save-cadmpeg", oras)
        self.ports.rename("original")
        cache.exchange("restore", oras)
        self.assertEqual((self.ports / name).read_bytes(), (Path("original") / name).read_bytes())
        prebuilt = Path("out/cadmpeg-prebuilt")
        self.assertEqual((prebuilt / cache.CONVERTER).read_bytes(), binary.read_bytes())
        self.assertEqual((prebuilt / "LICENSE").read_text(), "test license")
        self.assertIn("prebuilt=out/cadmpeg-prebuilt", Path("outputs").read_text())


if __name__ == "__main__":
    unittest.main()
