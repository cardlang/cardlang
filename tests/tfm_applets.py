"""Applets in the CARDLANG partition on QEMU (ports/tfm/README.md): compiles their images for the firmware, then runs
their scenarios.

    python tests/tfm_applets.py images <folder> examples/device-vault examples/fido2 ...
    python tests/tfm_applets.py run <build folder of ports/tfm/upstream/build.sh> examples/device-vault examples/fido2 ...

`images` writes <folder>/<project>.clvm for each project, and prints their paths as CARDLANG_TFM_IMAGES takes them.
`run` starts a firmware that holds those images, and runs every *.scenario of each project on it, each on a newly
started device. The images have no debug information, as a device's shouldn't. The runner finds an applet by its image's
SHA-256, so the firmware must be built from the same sources.

Standard library only. Not a row of run_checks: it runs in the TF-M workflow, on Linux.
"""
import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "src"))
from cardlang.compiler import compiler                    # noqa: E402
from cardlang.front import project                        # noqa: E402
from cardlang.harness.scenario import run_scenario        # noqa: E402
from cardlang.harness.tfm_bridge import Bridge, TfmCard   # noqa: E402


def image(d):
    return compiler.compile_files(project.program_files(d), (project.load(d) or {}).get("binding"), debug=False).image


def images(args):
    args.folder.mkdir(parents=True, exist_ok=True)
    paths = []
    for d in args.projects:
        path = args.folder.resolve() / (d.resolve().name + ".clvm")
        path.write_bytes(image(d))
        paths.append(str(path))
    print(";".join(paths))
    return 0


def run(args):
    failures = ran = 0
    for d in args.projects:
        code = image(d)
        for path in sorted(d.glob("*.scenario")):
            with Bridge(args.build / "spe" / "bin" / "bl2.axf", args.build / "ns" / "bin" / "tfm_s_ns_signed.bin",
                        qemu=args.qemu) as bridge:
                problem = run_scenario(TfmCard(bridge, code), path.read_text(encoding="utf-8"))
            name = f"{d.name}/{path.name}"
            print(f"[ok    ] {name}" if problem is None else f"[FAILED] {name}: {problem}")
            failures += problem is not None
            ran += 1
    print("ALL PASS" if ran and not failures else f"{failures} FAILED of {ran}")
    return 0 if ran and not failures else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(required=True)
    p = sub.add_parser("images")
    p.add_argument("folder", type=Path)
    p.add_argument("projects", type=Path, nargs="+")
    p.set_defaults(main=images)
    p = sub.add_parser("run")
    p.add_argument("build", type=Path)
    p.add_argument("projects", type=Path, nargs="+")
    p.add_argument("--qemu", default="qemu-system-arm")
    p.set_defaults(main=run)
    args = ap.parse_args()
    return args.main(args)


if __name__ == "__main__":
    sys.exit(main())
