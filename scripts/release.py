"""Build, test, sign and push a stable Apium 3D Viewer release."""

import os
from pathlib import Path
import re
import subprocess
import sys


VERSION_FILE = Path("version.inc")
VERSION_LINE = re.compile(r'^set\((A3DV_VERSION|A3DV_NUMERIC_VERSION) "([^"]*)"\)(?=\r?$)', re.M)


def git(*args):
    return subprocess.check_output(["git", *args], text=True).strip()


def checkout():
    if git("status", "--porcelain", "--untracked-files=all", "--ignore-submodules=none"):
        raise ValueError("Commit or stash all Git changes before running the release task.")
    branch = git("branch", "--show-current")
    if not branch:
        raise ValueError("Check out a branch before running the release task.")
    head = git("rev-parse", "HEAD")
    destinations = git("remote", "get-url", "--push", "--all", "origin").splitlines()
    if not destinations:
        raise ValueError("Configure a push destination for origin.")
    return branch, head, destinations


def version_parts(version):
    if not re.fullmatch(r"(?:0|[1-9][0-9]*)(?:\.(?:0|[1-9][0-9]*)){2}", version):
        raise ValueError("Expected a stable version in the form X.Y.Z or vX.Y.Z.")
    return tuple(map(int, version.split(".")))


def current_version(manifest):
    fields = VERSION_LINE.findall(manifest)
    if len(fields) != 2 or fields[0][0] == fields[1][0] or fields[0][1] != fields[1][1]:
        raise ValueError("Expected matching A3DV_VERSION and A3DV_NUMERIC_VERSION in version.inc.")
    return fields[0][1]


def check_tag(tag, destinations):
    if git("tag", "--list", tag):
        raise ValueError(f"Tag {tag} already exists locally.")
    for url in destinations:
        result = subprocess.run(
            ["git", "ls-remote", "--exit-code", "--refs", "--tags", "--", url, f"refs/tags/{tag}"],
            stdout=subprocess.DEVNULL,
        )
        if result.returncode == 0:
            raise ValueError(f"Tag {tag} already exists on an origin push destination.")
        if result.returncode != 2:
            raise ValueError("Could not check tags on an origin push destination.")


def release():
    os.chdir(Path(__file__).resolve().parent.parent)
    branch, head, destinations = checkout()
    original = VERSION_FILE.read_bytes()
    manifest = original.decode("utf-8")
    current = current_version(manifest)
    previous = version_parts(current)

    subprocess.run(["task", "build"], check=True)
    subprocess.run(["task", "test"], check=True)

    version = input(f"New release version to push (current v{current}): ").strip().removeprefix("v")
    if version_parts(version) <= previous:
        raise ValueError(f"The new release version must be newer than v{current}.")
    tag = f"v{version}"
    check_tag(tag, destinations)
    if checkout() != (branch, head, destinations) or VERSION_FILE.read_bytes() != original:
        raise ValueError("The checkout or origin changed during validation. Run the release task again.")

    # The GitHub release workflow checks both the exact subject and the tag.
    subject = f"Apium-3D-Viewer {version}"
    updated = VERSION_LINE.sub(rf'set(\1 "{version}")', manifest).encode("utf-8")
    try:
        VERSION_FILE.write_bytes(updated)
        subprocess.run(["git", "commit", "-S", "--only", "-m", subject, "--", str(VERSION_FILE)], check=True)
    except (OSError, subprocess.CalledProcessError, KeyboardInterrupt):
        if git("rev-parse", "HEAD") == head and VERSION_FILE.read_bytes() == updated:
            VERSION_FILE.write_bytes(original)
        raise

    commit = git("rev-parse", "HEAD")
    branch_ref = f"refs/heads/{branch}"
    tag_ref = f"refs/tags/{tag}"
    try:
        subprocess.run(["git", "tag", "-s", tag, "-m", subject, commit], check=True)
        subprocess.run(
            ["git", "push", "--atomic", "--no-follow-tags", "origin",
             f"{commit}:{branch_ref}", f"{tag_ref}:{tag_ref}"],
            check=True,
        )
    except (OSError, subprocess.CalledProcessError, KeyboardInterrupt):
        print(
            f"Release commit {commit} is saved locally. Check tag {tag} and the origin destinations "
            "before retrying the push.",
            file=sys.stderr,
        )
        raise
    print(f"Pushed {tag} and {branch} to origin.")


if __name__ == "__main__":
    try:
        release()
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        sys.exit(f"Release stopped. {error}")
    except (EOFError, KeyboardInterrupt):
        sys.exit("Release cancelled.")
