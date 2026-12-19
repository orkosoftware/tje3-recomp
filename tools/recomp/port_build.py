"""Build the game from another build of its program (for example a European language program).

Usage (emu-venv): python -I port_build.py <us default.xbe> <other.xbe> <name> [--no-lift] [--no-build]

The runtime's fixes are written against US addresses. match_build.py finds where each of those
is in the other program; this script writes a copy of the runtime with the addresses swapped
(build/<name>/src), lifts the other program (build/<name>/recomp) and builds it (build/<name>/game).
Addresses it could not place are replaced by 0 and listed, so nothing lands on the wrong code.
"""
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
import build_game  # noqa: E402
from match_build import BuildMap  # noqa: E402

LANGUAGES = ["BRITISH", "FRENCH", "GERMAN", "ITALIAN", "SPANISH"]
NOT_ADDRESSES = {0x3fffc, 0x4d014}            # constants in the runtime that only look like addresses


def main():
    us_xbe, other_xbe, name = sys.argv[1:4]
    out = os.path.join(ROOT, "build", name)
    bm = BuildMap(us_xbe, other_xbe)
    lifted_h = os.path.join(out, "recomp", "lifted.h")
    if os.path.exists(lifted_h):                  # a second run knows the other build's functions: pair the changed ones
        bm.fuzzy([int(x, 16) for x in re.findall(r"void f_([0-9a-f]{8})", open(lifted_h).read())])
    data_start = min(va for n, va, *_ in bm.us.sections if n in (".rdata", ".data"))
    image_lo, image_hi = 0x11000, max(va + vs for n, va, vs, *_ in bm.us.sections)
    fmap = os.path.join(out, "function_map.tsv")
    os.makedirs(out, exist_ok=True)
    with open(fmap, "w", encoding="utf-8", newline="\n") as f:
        f.write("address\tsize\tsection\tlabel\tevidence\tname\n")
        seen = set()
        for addr, size, row in bm.funcs:
            if addr in bm.amap and bm.amap[addr] not in seen:
                seen.add(bm.amap[addr])
                f.write("\t".join([f"{bm.amap[addr]:08x}"] + row[1:]) + "\n")

    report = []

    def place(v, where, hook):
        o, how = bm.resolve(v)
        if how == "between" and v < data_start:
            o = None                              # code never moves "like its neighbours"
        if o is None:
            report.append(f"NOT PLACED\t{v:08x}\t{where}")
            return 0
        if how != "seen":
            report.append(f"{how}\t{v:08x} -> {o:08x}\t{where}")
        return o

    src = os.path.join(out, "src")
    shutil.rmtree(os.path.join(src, "runtime"), ignore_errors=True)
    shutil.copytree(os.path.join(ROOT, "runtime"), os.path.join(src, "runtime"))
    shutil.copy(os.path.join(ROOT, "CMakeLists.txt"), os.path.join(src, "CMakeLists.txt"))
    for folder, _dirs, files in os.walk(os.path.join(src, "runtime")):
        for fn in files:
            if not fn.endswith((".cpp", ".h")):
                continue
            path = os.path.join(folder, fn)
            lines = open(path, encoding="utf-8", newline="").read().split("\n")
            for i, line in enumerate(lines):
                code, sep, rest = line.partition("//")
                where = f"{os.path.relpath(path, src)}:{i + 1}"

                def hook(m):
                    return f"{m.group(1)}_{place(int(m.group(2), 16), where, True):08x}"

                def const(m):
                    v = int(m.group(1), 16)
                    if not image_lo <= v < image_hi or v in NOT_ADDRESSES:
                        return m.group(0)
                    return f"0x{place(v, where, False):x}{m.group(2)}"

                code = re.sub(r"\b(hle|wrap)_([0-9a-f]{8})\b", hook, code)
                code = re.sub(r"\b0x([0-9a-fA-F]{5,8})(u?)\b", const, code)
                lines[i] = code + sep + rest
            open(path, "w", encoding="utf-8", newline="").write("\n".join(lines))
    with open(os.path.join(out, "port_report.tsv"), "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(report) + "\n")
    lost = [r for r in report if r.startswith("NOT PLACED")]
    print(f"matched {len(bm.matched)} of {len(bm.funcs)} functions; {len(lost)} address uses in the runtime not placed "
          f"(see {os.path.join(out, 'port_report.tsv')})")

    recomp = os.path.join(out, "recomp")
    lift_anyway = {f"{bm.resolve(int(a, 16))[0]:08x}" for a in build_game.LIFT_ANYWAY}
    with open(os.path.join(out, "lift.log"), "w") as log:
        build_game.generate(os.path.abspath(other_xbe), recomp, "--no-lift" not in sys.argv, log, fmap,
                            os.path.join(src, "runtime", "hle"), lift_anyway)
    if "--no-build" in sys.argv:
        return
    bdir = os.path.join(out, "game")
    # The program's language, for the texts this port adds (runtime/language.h), from the file's name.
    lang = next((i + 1 for i, n in enumerate(LANGUAGES) if n in os.path.basename(other_xbe).upper()), 0)
    subprocess.run(["cmake", "-S", src, "-B", bdir, "-G", "Ninja", "-DCMAKE_CXX_COMPILER=clang++",
                    "-DCMAKE_BUILD_TYPE=RelWithDebInfo", "-DLIFTED_DIR=" + recomp.replace("\\", "/"),
                    f"-DTJE_LANG={lang}"], check=True)
    subprocess.run(["cmake", "--build", bdir], check=True)


if __name__ == "__main__":
    main()
