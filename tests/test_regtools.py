#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Host tests for tools/regdump.py and tools/regcmp.py using a fake inicctl."""
import contextlib
import io
import json
import os
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(ROOT, "tools"))

import regcmp   # noqa: E402
import regdump  # noqa: E402


def check(cond, msg):
    if not cond:
        print("FAIL: " + msg, file=sys.stderr)
        sys.exit(1)


def dump(state_path, out_path, extra=()):
    os.environ["FAKE_STATE"] = state_path
    fake = "%s %s" % (sys.executable, os.path.join(HERE, "fake_inicctl.py"))
    with contextlib.redirect_stderr(io.StringIO()):
        rc = regdump.main(["--inicctl", fake, "-o", out_path] + list(extra))
    check(rc == 0, "regdump returned %d" % rc)


def compare(a, b, extra=()):
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        rc = regcmp.main([a, b, "--src", os.path.join(ROOT, "firmware", "src")] + list(extra))
    return rc, buf.getvalue()


def main():
    tmp = tempfile.mkdtemp()
    sa, sb = os.path.join(tmp, "a.json"), os.path.join(tmp, "b.json")
    da, db = os.path.join(tmp, "a.txt"), os.path.join(tmp, "b.txt")

    state = {"mac": {"4904": 0x32050F0A, "4380": 0x12345678, "4356": 0x209},
             "bbp": [0] * 256, "rf": [0] * 64,
             "soc": {str(0x1000064c): 1, str(0x1000002c): 0xfffffeff}}
    state["bbp"][66] = 0x38
    state["bbp"][105] = 0x34
    state["rf"][6] = 0x40
    state["rf"][17] = 0x19
    with open(sa, "w") as f:
        json.dump(state, f)
    # "ours": different TX_PIN_CFG, BBP66, RF17, GPIO dir; volatile TSF differs.
    state2 = json.loads(json.dumps(state))
    state2["mac"]["4904"] = 0x31050F05
    state2["mac"]["4380"] = 0x1       # 0x111c: TSF timer, ignored
    state2["mac"]["4356"] = 0x109     # 0x1104: BKOFF_SLOT_CFG, a real difference
    state2["bbp"][66] = 0x48
    state2["rf"][17] = 0x11
    state2["soc"][str(0x1000064c)] = 0
    with open(sb, "w") as f:
        json.dump(state2, f)

    dump(sa, da)
    dump(sb, db)

    # The dump has the expected content and covers everything.
    with open(da) as f:
        text = f.read()
    lines = [l for l in text.splitlines() if not l.startswith("#")]
    check(sum(l.startswith("mac ") for l in lines) == (0x1700 - 0x1000) // 4, "mac count")
    check(sum(l.startswith("bbp ") for l in lines) == 256, "bbp count")
    check(sum(l.startswith("rf ") for l in lines) == 64, "rf count")
    check("mac 0x1328 0x32050f0a" in lines, "mac TX_PIN_CFG value")
    check("bbp 66 0x38" in lines and "bbp 105 0x34" in lines, "bbp values")
    check("rf 6 0x40" in lines and "rf 17 0x19" in lines, "rf values")
    check("soc 0x1000064c 0x00000001" in lines, "soc value")
    check("soc 0x1000002c 0xfffffeff" in lines, "soc 2c value")

    # Comparison finds exactly the real differences, not the TSF timer.
    rc, out = compare(da, db)
    check(rc == 1, "regcmp should report differences")
    check("0x111c" not in out, "volatile TSF register must be ignored")
    check("mac 0x1104 (BKOFF_SLOT_CFG)" in out, out)
    check("mac 0x1328 (TX_PIN_CFG)" in out and "0x32050f0a -> 0x31050f05" in out, out)
    check("bbp 66" in out and "0x38 -> 0x48" in out, out)
    check("rf 17" in out and "0x19 -> 0x11" in out, out)
    check("soc 0x1000064c" in out and "0x00000001 -> 0x00000000" in out, out)
    check("5 difference(s)" in out, out)

    # Same file: no differences, exit 0.
    rc, out = compare(da, da)
    check(rc == 0 and "0 difference(s)" in out, out)
    # --only filters by kind; --no-default-ignore shows the timer again.
    rc, out = compare(da, db, ["--only", "rf"])
    check("rf 17" in out and "bbp" not in out and "1 difference(s)" in out, out)
    rc, out = compare(da, db, ["--no-default-ignore", "--only", "mac"])
    check("0x111c" in out and "3 difference(s)" in out, out)

    # Bad input is rejected.
    bad = os.path.join(tmp, "bad.txt")
    with open(bad, "w") as f:
        f.write("mac 0x1000\n")
    try:
        compare(bad, da)
    except ValueError:
        pass
    else:
        check(False, "bad dump accepted")

    print("test_regtools: ok")


if __name__ == "__main__":
    main()
