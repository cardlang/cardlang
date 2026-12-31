"""Checks on QEMU that the normal world can't reset an applet whose session the secure side runs
(CARDLANG_TFM_BOOT_SESSIONS, ports/tfm/README.md), on a firmware built with it for the first project's applet.

    python tests/tfm_boot_session.py <build folder of ports/tfm/upstream/build.sh> examples/device-vault examples/piv

The first project is the device vault, whose PCRs are session state: a new session would set them to zero.

- on a new device, the vault is installed and in a session before any call;
- the calls that would install it, or start or end its session, are refused, and a security reset leaves it alone: after
  each of them, and all in a row, a PCR has the value it was extended to;
- the other applet is still the normal world's: it installs, starts a session, and loses it to a security reset;
- a restart of the device starts a new session: the PCR is zero, and the vault has its key and is still locked.

Not a row of run_checks: it runs in the TF-M workflow, on Linux.
On a board (src/cardlang/harness/tfm_bridge.py), each start makes it a new device, which CARDLANG_TFM_NEW_DEVICE does.
"""
import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "src"))
from cardlang.compiler import compiler                    # noqa: E402
from cardlang.front import project                        # noqa: E402
from cardlang.harness import tfm_bridge as tfm            # noqa: E402

PSA_ERROR_NOT_PERMITTED = -133

# The vault's messages (examples/device-vault/README.md).
GET_PUBLIC_KEY = [0x02]
SET_BACKEND_KEY = bytes.fromhex(         # the curve's generator stands in for a backend key
    "30a1015841046b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c2964fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce"
    "33576b315ececbb6406837bf51f5")
LOCK = [0x31]
READ_PCR = bytes.fromhex("40a10101")
EXTEND_PCR = bytes.fromhex("41a20101025820") + b"\x11" * 32
ZERO_PCR = ("ok", [0xA1, 0x01, 0x58, 0x20] + [0] * 32)
LOCKED = ("err", "app", 4)


def image(d):
    return compiler.compile_files(project.program_files(d), (project.load(d) or {}).get("binding"), debug=False).image


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("build", type=Path)
    ap.add_argument("projects", type=Path, nargs=2, help="the vault first")
    ap.add_argument("--qemu", default="qemu-system-arm")
    args = ap.parse_args()
    failures = 0

    def check(name, ok, detail=""):
        nonlocal failures
        print(f"[ok    ] {name}" if ok else f"[FAILED] {name}: {detail}", flush=True)
        failures += not ok

    def in_session(card):
        try:
            card.command([0, 0, 0, 0], 256)
        except RuntimeError:                                   # a call in the wrong lifecycle state
            return False
        return True

    with tfm.Bridge(args.build / "spe" / "bin" / "bl2.axf", args.build / "ns" / "bin" / "tfm_s_ns_signed.bin",
                    qemu=args.qemu, new_device=True) as bridge:
        vault, other = (tfm.TfmCard(bridge, image(d)) for d in args.projects)
        states = [state for _, _, _, state in tfm.applets(bridge)]
        check("on a new device, the vault alone is installed", states[vault.index] == tfm.INSTALLED and
              states[other.index] == tfm.NOT_INSTALLED, states)
        key = vault.command(GET_PUBLIC_KEY, 256)
        check("it answers without a session being started", key[0] == "ok" and len(key[1]) > 64, key)

        vault.command(SET_BACKEND_KEY, 256)
        vault.command(LOCK, 256)
        check("a PCR starts at zero", vault.command(READ_PCR, 256) == ZERO_PCR, vault.command(READ_PCR, 256))
        vault.command(EXTEND_PCR, 256)
        measured = vault.command(READ_PCR, 256)
        check("it can be extended", measured[0] == "ok" and measured != ZERO_PCR, measured)

        attacks = {"INSTALL": tfm.INSTALL, "SESSION_START": tfm.SESSION_START, "SESSION_END": tfm.SESSION_END,
                   "DESELECT": tfm.DESELECT}
        for name, op in attacks.items():
            status, _ = bridge.call(op, bytes([vault.index]))
            now = vault.command(READ_PCR, 256)
            check(f"{name} is refused, and the PCR stays", status == PSA_ERROR_NOT_PERMITTED and now == measured,
                  (status, now))
        vault.reset()
        now = vault.command(READ_PCR, 256)
        check("the PCR stays after a security reset", now == measured, now)
        for op in (tfm.DESELECT, tfm.SELECT, tfm.SESSION_END, tfm.SESSION_START):
            bridge.call(op, bytes([vault.index]))
        bridge.call(tfm.RESET)
        now = vault.command(READ_PCR, 256)
        check("and after all of them in a row, with a select", now == measured, now)

        results = [other.install(), other.session_start()]
        check("the other applet installs and starts a session", all(r[0] == "ok" for r in results) and in_session(other),
              results)
        other.reset()
        check("a security reset ends its session", not in_session(other))
        check("and not the vault's", vault.command(READ_PCR, 256) == measured)

        bridge.restart()
        now = vault.command(READ_PCR, 256)
        check("after a restart, the vault is in a new session, with the PCR at zero", now == ZERO_PCR, now)
        got = vault.command(GET_PUBLIC_KEY, 256), vault.command(LOCK, 256)
        check("it has the same key, and is still locked", got == (key, LOCKED), got)

    print("ALL PASS" if not failures else f"{failures} FAILED")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
