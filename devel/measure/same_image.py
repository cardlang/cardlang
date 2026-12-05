"""Whether a change of an applet leaves its image as it was.

    uv run python -I devel/measure/same_image.py [REF] [APPLET ...]

Builds each applet of examples/ (default: all of them) as it is in the commit REF (default: HEAD) and as it is in the
working tree, both with --no-debug, as for a device, and compares the two images byte for byte. Without debug
information, names and comments aren't in the image: a change of names, named constants, comments or layout leaves it
the same. Functions in another order, or an expression written another way, change it.

Exit status 0 means every image is the same.
"""
import argparse
import pathlib
import shutil
import subprocess
import sys
import tarfile
import tempfile

from cardlang import layout

ROOT = layout.at().root
EXAMPLES = layout.at().examples


def build(folder, output):
    """The image of the applet in folder, without debug information."""
    done = subprocess.run([sys.executable, "-m", "cardlang.cli", "build", str(folder), "--no-debug", "-o", str(output)],
                          capture_output=True, text=True)
    if done.returncode != 0:
        raise SystemExit(f"{folder} doesn't build:\n{done.stdout}{done.stderr}")
    return output.read_bytes()


def at_commit(ref, applet, into):
    """The applet's folder as it is in the commit, extracted into a folder of its own."""
    into.mkdir(parents=True)
    archive = into / "applet.tar"
    with archive.open("wb") as out:
        subprocess.run(["git", "-C", str(ROOT), "archive", ref, f"examples/{applet}"], check=True, stdout=out)
    with tarfile.open(archive) as tar:
        tar.extractall(into, filter="data")
    return into / "examples" / applet


def main():
    parser = argparse.ArgumentParser(description="Compare applets' images with those of a commit.")
    parser.add_argument("ref", nargs="?", default="HEAD", help="the commit to compare with (default: HEAD)")
    parser.add_argument("applets", nargs="*", help="applets of examples/ (default: all)")
    args = parser.parse_args()
    applets = args.applets or sorted(p.parent.name for p in EXAMPLES.glob("*/cardlang.json"))
    same = True
    with tempfile.TemporaryDirectory() as scratch:
        scratch = pathlib.Path(scratch)
        for applet in applets:
            before_dir = at_commit(args.ref, applet, scratch / "before" / applet)
            after_dir = scratch / "after" / applet
            shutil.copytree(EXAMPLES / applet, after_dir, ignore=shutil.ignore_patterns("build"))
            before = build(before_dir, scratch / f"{applet}-before.clvm")
            after = build(after_dir, scratch / f"{applet}-after.clvm")
            if before == after:
                print(f"same      {applet}: {len(after)} bytes")
                continue
            same = False
            first = next((i for i, (a, b) in enumerate(zip(before, after)) if a != b), min(len(before), len(after)))
            print(f"DIFFERENT {applet}: {len(before)} and {len(after)} bytes, from byte {first}")
    print("THE SAME IMAGES" if same else "THE IMAGES DIFFER")
    return 0 if same else 1


if __name__ == "__main__":
    sys.exit(main())
