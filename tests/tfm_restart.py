"""Checks on QEMU that applets survive a restart of the device (vm/execution-model.md VEX-43), on a firmware that holds
the projects' images (ports/tfm/README.md).

    python tests/tfm_restart.py <build folder of ports/tfm/upstream/build.sh> examples/device-vault examples/fido2 examples/piv

On any build, with the applets built in:
- an applet that was installed is installed after a restart, with its data and keys and no session, and the others
  aren't;
- an installed applet refuses to be installed again, before and after a restart, and keeps its key.

- a security reset ends every applet's session, and keeps their data and keys.

On a test build too:
- a fatal failure in one applet restarts the device: none of the applets is in a session, and all are installed;
- a power cut at any commit of an install leaves the applet not installed, and it then installs;
- a new version of an applet that stores the same data takes it over;
- one whose data has another shape, and the same size, isn't available, and the first version still has its data after
  that.

Not a row of run_checks: it runs in the TF-M workflow, on Linux.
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

PUBLIC_KEY = [0x02]                      # the vault's getPublicKey

SET_BACKEND_KEY = bytes.fromhex(         # a command that commits
    "30a1015841046b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c2964fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce"
    "33576b315ececbb6406837bf51f5")

PROGRAM = """
persistent count: u32;
persistent other: u32;

command process(request: ref u8[], response: inout u8[]) -> u32 {
    count += 1;
    if request.length == 1 {
        attempt card.key.generate(1, KeySpec { type: KeyType.EcP256Private, storage: KeyStorage.Persistent });
    }
    response[0] = truncate<u8>(count);
    var length: u32 = attempt card.key.export_public(1, inout response[1..66]);
    return Ok(length + 1);
}
"""
FIXED = PROGRAM.replace("count += 1;", "count += 16;")                                   # the same stored data
OTHER = PROGRAM.replace("persistent other: u32;", "persistent other: i32;")              # another shape, the same size


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("build", type=Path)
    ap.add_argument("projects", type=Path, nargs="+", help="the vault first")
    ap.add_argument("--qemu", default="qemu-system-arm")
    args = ap.parse_args()
    failures = 0

    def check(name, ok, detail=""):
        nonlocal failures
        print(f"[ok    ] {name}" if ok else f"[FAILED] {name}: {detail}", flush=True)
        failures += not ok

    def start():
        return tfm.Bridge(args.build / "spe" / "bin" / "bl2.axf", args.build / "ns" / "bin" / "tfm_s_ns_signed.bin",
                          qemu=args.qemu, new_device=True)

    def states(bridge):
        return [state for _, _, _, state in tfm.applets(bridge)]

    def refused(card):
        status, _ = card.bridge.call(tfm.INSTALL, bytes([card.index]))
        return status == tfm.ALREADY_EXISTS

    def lifecycle_error(fn):
        try:
            fn()
        except RuntimeError:
            return True
        return False

    def image(d):
        return compiler.compile_files(project.program_files(d), (project.load(d) or {}).get("binding"), debug=False).image

    count = len(args.projects)
    with start() as bridge:
        vault, *others = [tfm.TfmCard(bridge, image(d)) for d in args.projects]
        check("on a new device, no applet is installed", states(bridge) == [tfm.NOT_INSTALLED] * count, states(bridge))
        installed = vault.install()
        vault.session_start()
        key = vault.command(PUBLIC_KEY, 256)
        check("the vault installs and has a key", installed[0] == key[0] == "ok" and len(key[1]) > 64, (installed, key))
        check("it refuses to be installed again", refused(vault) and vault.command(PUBLIC_KEY, 256) == key)
        bridge.restart()
        want = [tfm.INSTALLED if i == vault.index else tfm.NOT_INSTALLED for i in range(count)]
        check("after a restart, the vault alone is installed", states(bridge) == want, states(bridge))
        check("it has no session", lifecycle_error(lambda: vault.command(PUBLIC_KEY, 256)))
        check("an applet that isn't installed starts no session", all(lifecycle_error(c.session_start) for c in others))
        vault.session_start()
        after = vault.command(PUBLIC_KEY, 256)
        check("it has the same key", after == key, after)
        check("it still refuses to be installed again", refused(vault) and vault.command(PUBLIC_KEY, 256) == key)
        results = [c.install() for c in others]
        check("the other applets install after the restart", all(r[0] == "ok" for r in results), results)
        bridge.restart()
        check("after another restart, every applet is installed", states(bridge) == [tfm.INSTALLED] * count, states(bridge))
        results = [c.session_start() for c in (vault, *others)]
        check("each starts a session", all(r[0] == "ok" for r in results), results)
        after = vault.command(PUBLIC_KEY, 256)
        check("the vault has the same key", after == key, after)
        vault.reset()
        check("a security reset ends every applet's session",
              all(lifecycle_error(lambda c=c: c.command([0, 0, 0, 0], 256)) for c in (vault, *others)))
        check("every applet is still installed", states(bridge) == [tfm.INSTALLED] * count, states(bridge))
        vault.session_start()
        after = vault.command(PUBLIC_KEY, 256)
        check("the vault has the same key after it", after == key, after)

    with start() as bridge:
        status, _ = bridge.call(tfm.STACK)
        if status == 0:                                        # a test build
            vault, *others = cards = [tfm.TfmCard(bridge, image(d)) for d in args.projects]
            for c in cards:
                c.install()
                c.session_start()
            key = vault.command(PUBLIC_KEY, 256)
            vault.interrupt_next_commit()
            got = vault.command(SET_BACKEND_KEY, 256)
            check("a fatal failure gives no result", got == ("none",), got)
            check("no applet is in a session", all(lifecycle_error(lambda c=c: c.command([0, 0, 0, 0], 256)) for c in cards))
            check("every applet is installed", states(bridge) == [tfm.INSTALLED] * count, states(bridge))
            vault.session_start()
            got = [vault.command(PUBLIC_KEY, 256), vault.command(SET_BACKEND_KEY, 256)]
            check("the vault has its key, and the interrupted command works", got == [key, ("ok", [])], got)

    with start() as bridge:
        if bridge.call(tfm.STACK)[0] == 0:
            vault = tfm.TfmCard(bridge, image(args.projects[0]))
            cuts, bad = 0, []
            while cuts < 50:
                vault.interrupt_next_commit(cuts + 1)
                got = vault.install()
                if got != ("none",):
                    break
                cuts += 1
                state = states(bridge)[vault.index]
                if state != tfm.NOT_INSTALLED:
                    bad.append((cuts, state))
            check(f"a power cut at any of the {cuts} commits of an install leaves the applet not installed",
                  cuts >= 3 and not bad, (cuts, bad))
            bridge.restart()
            vault.session_start()
            key = vault.command(PUBLIC_KEY, 256)
            check("it then installs, and has a key after a restart", got == ("ok", []) and len(key[1]) > 64, (got, key))

    with start() as bridge:
        if bridge.call(tfm.STACK)[0] == 0:
            folder = Path(tempfile.mkdtemp())

            def build(text):
                path = folder / "program.card"
                path.write_text(text, encoding="utf-8")
                return compiler.compile_files([path], "raw", debug=False).image

            first, fixed, other = build(PROGRAM), build(FIXED), build(OTHER)
            card = tfm.TfmCard(bridge, first, loaded=True)
            card.install()
            card.session_start()
            made = card.command([0], 66)
            check("a loaded applet installs and makes a key", made[0] == "ok" and made[1][0] == 1, made)
            tfm.load(bridge, fixed, keep=True)
            check("a new version with the same stored data is installed", states(bridge) == [tfm.INSTALLED], states(bridge))
            card.session_start()
            got = card.command([], 66)
            check("it has the data and the key", got == ("ok", [17] + made[1][1:]), got)
            tfm.load(bridge, other, keep=True)
            check("a version with other stored data isn't available", states(bridge) == [tfm.OTHER_DATA], states(bridge))
            statuses = [bridge.call(op, b"\0")[0] for op in (tfm.INSTALL, tfm.SESSION_START)]
            check("it can't be installed or started", all(s != 0 for s in statuses), statuses)
            tfm.load(bridge, first, keep=True)
            card.session_start()
            got = card.command([], 66)
            check("the first version still has the data and the key", got == ("ok", [18] + made[1][1:]), got)

    print("ALL PASS" if not failures else f"{failures} FAILED")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
