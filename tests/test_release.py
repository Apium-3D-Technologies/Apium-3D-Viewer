"""Exercise task release with disposable repositories and an SSH signing key."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]


class ReleaseTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.repo = self.root / "viewer"
        self.repo.mkdir()
        self.env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
        self.env.update(GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1", GIT_ALLOW_PROTOCOL="file")
        self.git("init", "-q", "-b", "main")
        self.git("config", "user.name", "Release Test")
        self.git("config", "user.email", "test@example.invalid")
        self.git("init", "-q", "--bare", "../origin.git")
        self.git("remote", "add", "origin", "../origin.git")
        (self.repo / "scripts").mkdir()
        shutil.copy(ROOT / "scripts/release.py", self.repo / "scripts")
        self.manifest = self.repo / "version.inc"
        self.original = (ROOT / "version.inc").read_bytes()
        self.manifest.write_bytes(self.original)
        # Exercise the actual task and prompt, replacing only the native build and test commands.
        taskfile = (ROOT / "Taskfile.yml").read_text(encoding="utf-8")
        self.tasks = self.repo / "Taskfile.yml"
        self.tasks.write_text(
            taskfile.split("tasks:\n")[0] + "tasks:\n"
            "  build:\n    cmds: ['echo build >> ../steps']\n"
            "  test:\n    cmds: ['echo test >> ../steps']\n"
            "  release:\n" + taskfile.split("  release:\n", 1)[1], encoding="utf-8",
        )
        self.git("add", ".")
        self.git("commit", "-qm", "Initial")
        self.head = self.git("rev-parse", "HEAD")

    def git(self, *args):
        return subprocess.check_output(["git", *args], cwd=self.repo, env=self.env, text=True).strip()

    def release(self, version, expected, *, success=False, committed=False):
        result = subprocess.run(
            ["task", "release"], input=version + "\n", cwd=self.repo, env=self.env,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=60,
        )
        self.assertIn(expected, result.stdout)
        self.assertEqual(result.returncode == 0, success, result.stdout)
        if not success and not committed:
            self.assertEqual(self.git("rev-parse", "HEAD"), self.head)
            self.assertEqual(self.manifest.read_bytes(), self.original)

    def configure_signing(self):
        key = self.root / "key"
        subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", str(key)], check=True)
        self.git("config", "gpg.format", "ssh")
        self.git("config", "user.signingkey", key.as_posix())

    def test_signed_release(self):
        self.configure_signing()
        self.release("v9.10.11", "Pushed v9.10.11 and main to origin.", success=True)
        self.assertEqual((self.root / "steps").read_text().split(), ["build", "test"])
        self.assertEqual(self.git("status", "--porcelain"), "")
        self.assertEqual(self.git("log", "-1", "--format=%s"), "Apium-3D-Viewer 9.10.11")
        self.assertIn('set(A3DV_VERSION "9.10.11")', self.manifest.read_text())
        self.assertIn('set(A3DV_NUMERIC_VERSION "9.10.11")', self.manifest.read_text())
        for ref in ("main", "v9.10.11"):
            self.assertIn("BEGIN SSH SIGNATURE", self.git("cat-file", "-p", ref))
            self.assertEqual(self.git("--git-dir=../origin.git", "rev-parse", ref + "^{commit}"),
                             self.git("rev-parse", "HEAD"))

    def test_rejected_branch_leaves_tag_local(self):
        self.configure_signing()
        # A divergent remote branch must reject the entire push, including the new tag.
        other = self.git("commit-tree", "HEAD^{tree}", "-m", "Divergent history")
        self.git("push", "-q", "origin", f"{other}:refs/heads/main")
        self.release("9.10.11", "is saved locally", committed=True)
        self.assertEqual(self.git("rev-parse", "v9.10.11^{commit}"), self.git("rev-parse", "HEAD"))
        self.assertEqual(self.git("ls-remote", "--tags", "origin"), "")
        self.assertEqual(self.git("--git-dir=../origin.git", "rev-parse", "main"), other)

    def test_failed_checks_stop_before_version_change(self):
        self.tasks.write_text(self.tasks.read_text().replace("echo test >> ../steps", "exit 1"))
        self.git("commit", "-qam", "Fail the test task")
        self.head = self.git("rev-parse", "HEAD")
        self.release("9.10.11", "Release stopped.")
        self.assertEqual(self.git("tag"), "")
        self.assertEqual(self.git("ls-remote", "origin"), "")

    def test_preflight_guards(self):
        (self.repo / "untracked").touch()
        self.release("9.10.11", "Commit or stash")
        self.assertFalse((self.root / "steps").exists())
        (self.repo / "untracked").unlink()
        self.release("09.0.0", "stable version")
        self.release("0.0.1", "must be newer")
        self.git("tag", "v9.10.11")
        self.release("9.10.11", "already exists locally")
        self.git("push", "-q", "origin", "HEAD:refs/tags/v9.10.12")
        self.release("9.10.12", "already exists on an origin push destination")

    def test_failed_signing_restores_manifest(self):
        self.git("config", "gpg.program", "missing-signing-program")
        self.release("9.10.11", "Release stopped.")
        self.assertEqual(self.git("status", "--porcelain"), "")
        self.assertEqual(self.git("tag"), "")
        self.assertEqual(self.git("ls-remote", "origin"), "")


if __name__ == "__main__":
    unittest.main()
