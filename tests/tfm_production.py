"""Checks a firmware built without the test calls (CARDLANG_TFM_TEST off, ports/tfm/README.md) on QEMU, from blank flash.

    python tests/tfm_production.py <build folder of ports/tfm/upstream/build.sh> examples/device-vault examples/fido2 examples/piv

- every test call is refused;
- storage that holds a journal for other partitions isn't used: no applet starts (JNL-24);
- from blank flash, every scenario of each project passes;
- the keys the HAL generates are not those of the test hooks' generator.

The projects must be those the firmware holds. Not a row of run_checks: it runs in the TF-M workflow, on Linux.
On a board (src/cardlang/harness/tfm_bridge.py), each start makes it a new device, which CARDLANG_TFM_NEW_DEVICE does.
"""
import argparse
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "src"))
from cardlang.compiler import compiler                    # noqa: E402
from cardlang.front import project                        # noqa: E402
from cardlang.harness import tfm_bridge as tfm            # noqa: E402
from cardlang.harness.scenario import run_scenario        # noqa: E402
from cardlang.journal.flash import Flash                  # noqa: E402
from cardlang.journal.journal import Journal, Layout      # noqa: E402

PSA_ERROR_NOT_SUPPORTED = -134
TEST_CALLS = {"HAL_CHECK": 1, "SEED": tfm.SEED, "INTERRUPT": tfm.INTERRUPT, "BUDGET": tfm.BUDGET, "LOAD": tfm.LOAD,
              "START": tfm.START, "STACK": tfm.STACK}


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("build", type=Path)
    ap.add_argument("projects", type=Path, nargs="+")
    ap.add_argument("--qemu", default="qemu-system-arm")
    args = ap.parse_args()
    blank = Path(tempfile.mkdtemp()) / "blank.bin"
    blank.write_bytes(b"\xFF" * tfm.FLASH_SIZE)
    other = blank.with_name("other.bin")                       # a valid journal for other partitions, from the model
    layout = Layout([100, 64], 4096, 8, 8, 1, 256, 128, 64)
    flash = Flash(4096, layout.sectors, 8)
    Journal(flash, layout)
    other.write_bytes(bytes(flash.mem).ljust(tfm.FLASH_SIZE, b"\xFF"))

    def start(flash=blank):
        return tfm.Bridge(args.build / "spe" / "bin" / "bl2.axf", args.build / "ns" / "bin" / "tfm_s_ns_signed.bin",
                          qemu=args.qemu, flash=flash)

    failures = 0

    def check(name, ok, detail=""):
        nonlocal failures
        print(f"[ok    ] {name}" if ok else f"[FAILED] {name}: {detail}")
        failures += not ok

    with start() as bridge:
        for name, op in TEST_CALLS.items():
            status, _ = bridge.call(op, bytes(8))
            check(f"{name} is refused", status == PSA_ERROR_NOT_SUPPORTED, f"status {status}")
        table = tfm.applets(bridge)
        check("every applet starts from blank flash", len(table) == len(args.projects) and all(b for _, b, _, _ in table), table)

    with start(flash=other) as bridge:
        table = tfm.applets(bridge)
        check("no applet starts on a journal for other partitions",all(b == 0 for _, b, _, _ in table), table)

    for d in args.projects:
        files, binding = project.program_files(d), (project.load(d) or {}).get("binding")
        image = compiler.compile_files(files, binding, debug=False).image
        for path in sorted(d.glob("*.scenario")):
            with start() as bridge:
                problem = run_scenario(tfm.TfmCard(bridge, image), path.read_text(encoding="utf-8"))
            check(f"{d.name}/{path.name}", problem is None, problem)
        if d.name == "device-vault":                           # getPublicKey: the key on_install generated
            from cardlang.harness import backends
            test = backends.build("pyvm", files, binding)
            with start() as bridge:
                keys = []
                for card in (tfm.TfmCard(bridge, image), test):
                    card.install(); card.session_start()
                    keys.append(card.command([0x02], 256))
            check("the vault's key is not the test generator's",
                  all(k[0] == "ok" and len(k[1]) == 69 for k in keys) and keys[0] != keys[1], keys)
    print("ALL PASS" if not failures else f"{failures} FAILED")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
