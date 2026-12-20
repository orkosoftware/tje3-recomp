"""Assemble a release: the public source folder, the Windows zip and the Android app.

Usage: python make_release.py --out <dir> --vulkan <Vulkan SDK dir> --android-sdk <dir> --shaderc <dir>
                              --lifted <build/recomp_all> [--european <folder>] [--version v2.1.1] [--no-zip]

The Windows program and the Android app hold the game's program in translated
form, and none of the game's files: each asks for the player's own copy on
first start. The source folder holds neither.

Only files named here are copied, so nothing else in a working copy can get in.
Afterwards every file is scanned for the game's bytes and for private names,
and any hit stops the release. Private names come from this PC (git identity,
Windows user, and optionally userdata/private_names.txt, one per line), so
they never appear in this script.
"""
import argparse
import concurrent.futures
import fnmatch
import getpass
import glob
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import zipfile

REPO = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
GAME_DATA = os.path.join(REPO, "original", "xiso_extracted")
EUROPEAN_DATA = os.path.join(REPO, "extracted", "pal")       # the European disc, extracted (--european)
EUROPEAN = ("BRITISH", "FRENCH", "GERMAN", "ITALIAN", "SPANISH")
# US addresses that need no place in the other languages: English sentences the runtime rewords
# after checking their fingerprint (the ending message). There the game's own sentence stays.
ENGLISH_ONLY = {"001ca118"}

TOOLS = ["tools/recomp/build_game.py", "tools/recomp/lift.py", "tools/recomp/gen_hle_stubs.py",
         "tools/recomp/match_build.py", "tools/recomp/port_build.py", "tools/recomp/build_all.py",
         "tools/emu/xbe_image.py", "tools/xdvdfs_extract.py", "tools/xbox_texture.py",
         "tools/android/android_build.py", "tools/android/build_apk.py", "tools/android/AndroidManifest.xml"]
RELEASE_TOOLS = ["make_release.py", "README_PUBLIC.md"]
SYSTEM_LIBS = ("winmm", "kernel32", "user32", "gdi32", "shell32", "ole32", "oleaut32", "uuid", "advapi32", "comctl32", "comdlg32")
NEVER_ANYWHERE = ["*.xbe", "*.iso", "*.xbx", "*.dmp", "lifted_*", "hle_libs_generated*"]
NEVER_OURS = ["*.o", "*.obj", "*.pdb"]      # the compiler's own start-up objects are fine


def copy(src, dst):
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    shutil.copyfile(src, dst)


def tracked(prefix):
    out = subprocess.run(["git", "ls-files", "-z", "--cached", "--others", "--exclude-standard", prefix],
                         cwd=REPO, capture_output=True, check=True).stdout
    return [p.decode() for p in out.split(b"\0") if p]


def public_function_map(dst):
    """Addresses and labels only; the lifter needs no names, and the level
    generator's call graph is folded in as extra function starts."""
    lines = open(os.path.join(REPO, "analysis", "function_map.tsv"), encoding="utf-8").read().splitlines()
    rows = ["\t".join(lines[0].split("\t")[:5] + ["name"])]
    rows += ["\t".join(line.split("\t")[:5] + [""]) for line in lines[1:]]
    starts = set()
    for line in open(os.path.join(REPO, "analysis", "decomp", "levelgen_callgraph.tsv")).read().splitlines():
        parts = line.split("\t")
        starts.add(int(parts[0], 16))
        starts.update(int(x, 16) for x in parts[2].split())
    rows += [f"{a:08x}\t0\t.text\tSTART\tcallgraph\t" for a in sorted(starts)]
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    with open(dst, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(rows) + "\n")


def source_tree(dst):
    for p in tracked("runtime") + TOOLS:
        copy(os.path.join(REPO, p), os.path.join(dst, p))
    public_function_map(os.path.join(dst, "analysis", "function_map.tsv"))


def public_repo(dst):
    source_tree(dst)
    copy(os.path.join(REPO, "CMakeLists.txt"), os.path.join(dst, "CMakeLists.txt"))
    for f in RELEASE_TOOLS:
        copy(os.path.join(REPO, "tools", "release", f), os.path.join(dst, "tools", "release", f))
    copy(os.path.join(REPO, "tools", "release", "README_PUBLIC.md"), os.path.join(dst, "README.md"))
    with open(os.path.join(dst, ".gitignore"), "w", newline="\n") as f:
        f.write("/build/\n/original/\n/userdata/\n*.iso\n*.xbe\n*.xbx\n__pycache__/\n")


def title_icon(path):
    """The program's icon: the game's own title image, read from the disc at release time (as for
    the Android app). It isn't kept in the source, whose tje3.ico is the project's own drawing."""
    sys.path[:0] = [os.path.join(REPO, "tools"), os.path.join(REPO, "tools", "emu")]
    import xbox_texture
    from xbe_image import XbeImage
    size, rgba = xbox_texture.title_image(XbeImage(os.path.join(GAME_DATA, "default.xbe")))

    def halve(rgba, size):      # each pixel averages four, ignoring transparent ones' colour
        out = bytearray()
        for y in range(0, size, 2):
            for x in range(0, size, 2):
                px = [rgba[(y + j) * size * 4 + (x + i) * 4:(y + j) * size * 4 + (x + i) * 4 + 4] for j in (0, 1) for i in (0, 1)]
                alpha = sum(p[3] for p in px)
                out += bytes(sum(p[c] * p[3] for p in px) // alpha if alpha else 0 for c in range(3))
                out.append(alpha // 4)
        return bytes(out)
    images = []
    while size >= 16:
        xbox_texture.write_png(path + ".png", size, size, rgba)
        with open(path + ".png", "rb") as f:
            images.append((size, f.read()))
        rgba = halve(rgba, size)
        size //= 2
    os.remove(path + ".png")
    offset = 6 + 16 * len(images)
    with open(path, "wb") as f:
        f.write(struct.pack("<HHH", 0, 1, len(images)))
        for s, png in images:
            f.write(struct.pack("<BBBBHHII", s & 0xff, s & 0xff, 0, 0, 1, 32, len(png), offset))
            offset += len(png)
        for _s, png in images:
            f.write(png)


def wraps_in(runtime):
    """The wrap_XXXXXXXX hooks a runtime folder defines."""
    found = set()
    for folder, _dirs, files in os.walk(runtime):
        for fn in files:
            if fn.endswith(".cpp"):
                found |= set(re.findall(r"void wrap_([0-9a-f]{8})\(Cpu\* c\)", open(os.path.join(folder, fn), encoding="utf-8", errors="replace").read()))
    return found


def wraps_declared(lifted_h):
    """The wrap_ hooks a translation was made for."""
    return set(re.findall(r"void wrap_([0-9a-f]{8})\(Cpu\* c\);", open(lifted_h, encoding="utf-8", errors="replace").read()))


def european_ports():
    """The runtime written out for each European program (build/pal_<language>/src), from today's
    source. A program is translated again only if its translation is missing."""
    us = os.path.join(GAME_DATA, "default.xbe")
    for language in EUROPEAN:
        name = "pal_" + language.lower()
        out = os.path.join(REPO, "build", name)
        os.makedirs(out, exist_ok=True)
        args = [sys.executable, "-I", os.path.join(REPO, "tools", "recomp", "port_build.py"), us,
                os.path.join(EUROPEAN_DATA, f"TJEIII_RELEASE{language}.xbe"), name, "--no-build"]
        if os.path.exists(os.path.join(out, "recomp", "lifted.h")):
            args.append("--no-lift")
        r = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
        if not r.returncode and "--no-lift" in args and \
                wraps_in(os.path.join(out, "src", "runtime")) != wraps_declared(os.path.join(out, "recomp", "lifted.h")):
            # The runtime's wrap_ hooks changed since this program was translated: calls inside the
            # translated code reach a hook only if it was known then, so translate it again.
            print(f"{name}: hooks changed, translating again")
            args.remove("--no-lift")
            r = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
        with open(os.path.join(out, "port.log"), "w", encoding="utf-8") as f:
            f.write(r.stdout)
        if r.returncode:
            sys.exit(f"RELEASE STOPPED: the {language.lower()} program could not be prepared:\n" + r.stdout[-3000:])
        report = os.path.join(out, "port_report.tsv")
        lost = [line for line in open(report, encoding="utf-8", errors="replace")] if os.path.exists(report) else []
        lost = sorted({line.strip() for line in lost if "NOT PLACED" in line and line.split("\t")[1] not in ENGLISH_ONLY})
        if lost:
            sys.exit(f"RELEASE STOPPED: {len(lost)} address(es) have no place in the {language.lower()} program:\n" + "\n".join(lost[:20]))
        print(f"{name}: runtime written")


def windows_game(out_exe, lifted, vulkan, version):
    """The Windows program for sharing: the game translated from each of its six programs
    (the US disc's and the European disc's five) and no game files. On first start it
    copies the player's own disc image or game folder beside itself."""
    sys.path.insert(0, os.path.join(REPO, "tools", "recomp"))
    import build_all
    work = out_exe + ".work"
    if os.path.isdir(work):
        shutil.rmtree(work)
    os.makedirs(work)
    lifted = os.path.abspath(lifted)
    runtime = os.path.join(REPO, "runtime")
    european_ports()
    # No folder names from this PC inside the program.
    hide = [f"-ffile-prefix-map={p}=." for p in (REPO, REPO.replace("\\", "/"), lifted, lifted.replace("\\", "/"))]
    numbers = (version.lstrip("v").split("-")[0].split(".") + ["0"] * 4)[:4]
    res = os.path.join(work, "res.o")
    for n in ("tje3.rc", "tje3.manifest"):
        shutil.copyfile(os.path.join(runtime, "win", n), os.path.join(work, n))
    title_icon(os.path.join(work, "tje3.ico"))
    subprocess.run(["llvm-windres", f"-DTJE_VERSION_COMMAS={','.join(numbers)}",
                    f"-DTJE_VERSION_TEXT=\\\"{version.lstrip('v')}\\\"", "tje3.rc", "-o", res], cwd=work, check=True)
    # Not stripped, with version details and no build date inside: virus scanners misjudged
    # an earlier stripped, anonymous program. -mwindows: no console window behind the game.
    build_all.build(out_exe, vulkan, work=os.path.join(work, "obj"), resources=[res], hide=hide, us_lifted=lifted)
    shutil.rmtree(work)


def add_licenses(dst, vulkan, android_sdk):
    """Licences of what is linked into or shipped beside the program."""
    base = os.path.dirname(os.path.dirname(shutil.which("clang++")))
    copy(os.path.join(base, "LICENSE.TXT"), os.path.join(dst, "llvm-mingw.txt"))
    copy(os.path.join(vulkan, "Licenses", "LICENSE.txt"), os.path.join(dst, "vulkan-sdk.txt"))
    ndk = sorted(glob.glob(os.path.join(android_sdk, "ndk", "*")))[-1]
    third = os.path.join(ndk, "sources", "third_party", "shaderc")
    for pattern, name in ((os.path.join(third, "third_party", "glslang", "LICENSE*"), "glslang.txt"),
                          (os.path.join(third, "third_party", "spirv-tools", "LICENSE*"), "spirv-tools.txt")):
        found = glob.glob(pattern)
        if found:
            copy(found[0], os.path.join(dst, name))
    with open(os.path.join(dst, "NOTICE.txt"), "w", newline="\n") as f:
        f.write("TJE3.exe is built with LLVM-MinGW and includes its runtime libraries (llvm-mingw.txt).\n"
                "shaderc_shared.dll: Copyright The Shaderc Authors, Apache License 2.0. It includes SPIRV-Tools "
                "(Apache License 2.0) and glslang (BSD 3-Clause and others: "
                "https://github.com/KhronosGroup/glslang/blob/main/LICENSE.txt).\n"
                "Vulkan headers: Copyright The Khronos Group Inc., Apache License 2.0 or MIT.\n"
                "The text of the Apache License 2.0 is in llvm-mingw.txt and at "
                "https://www.apache.org/licenses/LICENSE-2.0\n")


def android_app(out_apk, lifted, sdk, shaderc, vulkan, key_path):
    """The Android app for sharing: the game translated from each of its six programs and no game
    files. On first launch it copies the player's own disc image or game folder into itself.
    Expects the European programs prepared (european_ports, which the Windows program runs)."""
    sys.path[:0] = [os.path.join(REPO, "tools", "android"), os.path.join(REPO, "tools"), os.path.join(REPO, "tools", "recomp")]
    import android_build
    import build_all
    programs = [(name,) + build_all.language_dirs(name, os.path.abspath(lifted)) for name in build_all.LANGUAGES]
    import xbox_texture
    newest = lambda pattern: sorted(glob.glob(pattern))[-1]
    ndk = newest(os.path.join(sdk, "ndk", "*"))
    work = out_apk + ".work"
    if os.path.isdir(work):
        shutil.rmtree(work)
    os.makedirs(work)
    libs = sorted(glob.glob(os.path.join(shaderc, "*.a")))
    if not any(os.path.basename(f) == "libshaderc.a" for f in libs):
        sys.exit(f"RELEASE STOPPED: no libshaderc.a in {shaderc}. Without it the Android app cannot start.")
    includes = [os.path.join(ndk, "sources", "third_party", "shaderc", "libshaderc", "include"), os.path.join(vulkan, "Include")]
    # No folder names from this PC inside the program.
    hide = [f"-ffile-prefix-map={p}=." for p in (REPO, REPO.replace("\\", "/"), os.path.abspath(lifted), os.path.abspath(lifted).replace("\\", "/"))]
    so = android_build.compile_library(ndk, lifted, REPO, includes, libs, work, extra_flags=hide, programs=programs)
    sys.path.insert(0, os.path.join(REPO, "tools", "emu"))
    from xbe_image import XbeImage
    # The icon is the game's own title image, read from the disc at release time; it isn't kept in the source.
    size, rgba = xbox_texture.title_image(XbeImage(os.path.join(GAME_DATA, "default.xbe")))
    icon = os.path.join(work, "icon.png")
    xbox_texture.write_png(icon, size, size, rgba)
    skeleton = android_build.make_skeleton(os.path.join(newest(os.path.join(sdk, "build-tools", "*")), "aapt2.exe"),
                                           os.path.join(newest(os.path.join(sdk, "platforms", "android-*")), "android.jar"),
                                           work, lambda p: xbox_texture.write_png(p, 1, 1, bytes(4)))
    with open(icon, "rb") as f:
        png = f.read()
    if not os.path.exists(key_path):
        sys.exit(f"RELEASE STOPPED: no signing key at {key_path}. Every version must be signed with the same key.")
    android_build.package(skeleton, so, png, android_build.load_key(key_path), out_apk)
    shutil.rmtree(work)
    # The app holds the game's program by design; it must still hold none of its files and no private names.
    with zipfile.ZipFile(out_apk) as z:
        names = z.namelist()
        blob = b"".join(z.read(n) for n in names).lower()
    problems = [f"game files inside the app: {n}" for n in names if n.startswith("assets/")]
    problems += [f"private name inside the app: {s.decode(errors='replace')}" for s in private_names()[1] if s in blob]
    if problems:
        os.remove(out_apk)
        for problem in problems:
            print(problem)
        sys.exit(f"RELEASE STOPPED: {len(problems)} problem(s) in the Android app")
    print(f"{out_apk}: {os.path.getsize(out_apk) >> 20} MB")


def package(dst, lifted, vulkan, android_sdk, version):
    os.makedirs(dst)
    windows_game(os.path.join(dst, "TJE3.exe"), lifted, vulkan, version)
    copy(os.path.join(vulkan, "Bin", "shaderc_shared.dll"), os.path.join(dst, "shaderc_shared.dll"))
    copy(os.path.join(REPO, "tools", "release", "README_PUBLIC.md"), os.path.join(dst, "README.txt"))
    add_licenses(os.path.join(dst, "licenses"), vulkan, android_sdk)


# ---------------------------------------------------------------- the audit

def walk(top):
    for root, dirs, names in os.walk(top):
        dirs[:] = [d for d in dirs if d != ".git"]
        for n in names:
            yield os.path.join(root, n)


def is_third_party(path):
    p = path.replace("\\", "/")
    return any(s in p for s in ("/licenses/", "/shaderc_shared.dll"))


def private_names():
    """(names that must appear nowhere, names that must not appear in our own files)"""
    everywhere = {getpass.getuser(), REPO, REPO.replace("\\", "/")}
    for key in ("user.name", "user.email"):
        r = subprocess.run(["git", "config", key], cwd=REPO, capture_output=True, text=True)
        if r.stdout.strip():
            everywhere.add(r.stdout.strip())
    own = set(everywhere)
    extra = os.path.join(REPO, "userdata", "private_names.txt")
    if os.path.exists(extra):
        own |= {line.strip() for line in open(extra, encoding="utf-8") if line.strip()}
    return [s.lower().encode() for s in everywhere], [s.lower().encode() for s in own]


def game_samples():
    """Slices of the game's program and data, to look for in every file."""
    rng = random.Random(3)
    samples = []
    def take(path, count):
        data = open(path, "rb").read()
        tries = 0
        got = 0
        while got < count and tries < count * 50 and len(data) > 64:
            tries += 1
            o = rng.randrange(0, len(data) - 48)
            s = data[o:o + 48]
            if len(set(s)) >= 24:
                samples.append(s)
                got += 1
    for program in programs():
        take(program, 60)
    for top in (GAME_DATA, EUROPEAN_DATA):
        files = sorted(f for f in walk(top) if not f.endswith(".xbe") and os.path.getsize(f) < (1 << 26))
        for f in rng.sample(files, min(30, len(files))):
            take(f, 1)
    return samples


def programs():
    """The game's six programs: the US disc's, and the European disc's five."""
    return [os.path.join(GAME_DATA, "default.xbe")] + [os.path.join(EUROPEAN_DATA, f"TJEIII_RELEASE{n}.xbe") for n in EUROPEAN]


def xbe_windows():
    """For each program: its 16-byte windows and where they are. And every window of any of them."""
    each = []
    for program in programs():
        data = open(program, "rb").read()
        start = int.from_bytes(data[0x108:0x10c], "little")      # past the header, which holds the game's title
        each.append({data[o:o + 16]: o for o in range(start, len(data) - 16, 8) if len(set(data[o:o + 16])) >= 8})
    return each, set().union(*each)


def copied_run(data, windows):
    """True if data holds 48 or more bytes in a row from one of the game's programs.
    Shorter matches are shared text such as API names or a table of hex digits."""
    each, any_program = windows
    for o in range(max(0, len(data) - 39)):
        if data[o:o + 16] not in any_program:
            continue
        for one in each:
            x = one.get(data[o:o + 16])
            if x is not None and all(one.get(data[o + k:o + k + 16]) == x + k for k in (8, 16, 24)):
                return True
    return False


def audit(tops, program):
    """program: the Windows program. It holds the game's program by design, translated, so
    it is not checked for that; it must still hold none of the game's files and no private names."""
    everywhere, own_names = private_names()
    samples = game_samples()
    windows = xbe_windows()
    problems, files, bytes_total = [], 0, 0
    for top in tops:
        for path in walk(top):
            name = os.path.basename(path).lower()
            third = is_third_party(path)
            if any(fnmatch.fnmatch(name, pat) for pat in (NEVER_ANYWHERE if third else NEVER_ANYWHERE + NEVER_OURS)):
                problems.append(f"forbidden file type: {path}")
            data = open(path, "rb").read()
            files += 1
            bytes_total += len(data)
            low = data.lower()
            for s in everywhere if third else own_names:
                if s in low:
                    problems.append(f"private name found in {path}")
            if any(s in data for s in samples):
                problems.append(f"game data found in {path}")
            if not third and path != program and copied_run(data, windows):
                problems.append(f"game code bytes found in {path}")
    print(f"audit: {files} files, {bytes_total >> 20} MB, {len(samples)} game samples, {len(windows[1])} code windows")
    return problems


def make_zip(folder, path):
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as z:
        for f in walk(folder):
            z.write(f, os.path.relpath(f, folder))


def main():
    global EUROPEAN_DATA
    a = argparse.ArgumentParser()
    a.add_argument("--out", required=True)
    a.add_argument("--vulkan", required=True)
    a.add_argument("--android-sdk", required=True)
    a.add_argument("--shaderc", required=True, help="folder of shaderc .a files built for arm64-v8a")
    a.add_argument("--version", default="v2.1.1")
    a.add_argument("--european", default=EUROPEAN_DATA, help="the European disc, extracted to a folder")
    a.add_argument("--no-zip", action="store_true")
    a.add_argument("--lifted", "--android-lifted", required=True, help="folder of the game's translated C++ (build/recomp_all)")
    a.add_argument("--android-key", default=os.path.join(REPO, "userdata", "release_signing_key.json"))
    args = a.parse_args()
    EUROPEAN_DATA = os.path.abspath(args.european)
    missing = [p for p in programs() if not os.path.exists(p)]
    if missing:
        sys.exit("RELEASE STOPPED: a program of the game is missing: " + ", ".join(missing))
    manifest = open(os.path.join(REPO, "tools", "android", "AndroidManifest.xml"), encoding="utf-8").read()
    if f'android:versionName="{args.version.lstrip("v")}"' not in manifest:
        sys.exit(f"RELEASE STOPPED: tools/android/AndroidManifest.xml is not version {args.version.lstrip('v')}. "
                 "Set its versionName, and raise its versionCode by one.")
    out = os.path.abspath(args.out)
    if os.path.isdir(out):
        shutil.rmtree(out)
    repo, pkg = os.path.join(out, "repo"), os.path.join(out, "package")
    public_repo(repo)
    if wraps_in(os.path.join(REPO, "runtime")) != wraps_declared(os.path.join(args.lifted, "lifted.h")):
        sys.exit("RELEASE STOPPED: the runtime's wrap_ hooks changed since the USA program was translated, so some "
                 "would never run. Translate it again: tools/recomp/build_game.py <default.xbe>")
    package(pkg, args.lifted, args.vulkan, args.android_sdk, args.version)
    problems = audit([repo, pkg], os.path.join(pkg, "TJE3.exe"))
    if problems:
        print("\n".join(problems[:50]))
        sys.exit(f"RELEASE STOPPED: {len(problems)} problem(s)")
    print("audit passed")
    if not args.no_zip:
        path = os.path.join(out, f"TJE3-Recomp-Windows-x64-{args.version}.zip")
        make_zip(pkg, path)
        print(f"{path}: {os.path.getsize(path) >> 20} MB")
    android_app(os.path.join(out, f"TJE3-Recomp-Android-arm64-{args.version}.apk"), args.lifted,
                args.android_sdk, args.shaderc, args.vulkan, args.android_key)


if __name__ == "__main__":
    main()
