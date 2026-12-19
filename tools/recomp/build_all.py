"""Build one program holding the game translated from each of its programs (US and the European five).

Usage (emu-venv): python -I build_all.py <out.exe> [--vulkan <sdk>]

Expects build/recomp_all (the US lift) and build/pal_<language>/{src,recomp} from port_build.py.
Each language's runtime and lifted code is compiled in a namespace of its own (tje_<name>), and
runtime/multi/all_languages.cpp chooses between them when the program starts.
Objects are kept in <out.exe>.obj and reused while their sources are unchanged.
"""
import concurrent.futures
import glob
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
RUNTIME_SOURCES = ("main", "runtime", "kernel", "trace", "sched", "settings", "language", "audio_out")
SYSTEM_LIBS = ("winmm", "kernel32", "user32", "gdi32", "shell32", "ole32", "oleaut32", "uuid", "advapi32", "comctl32", "comdlg32")
LANGUAGES = ("us", "british", "french", "german", "italian", "spanish")


def language_dirs(name, us_lifted=None):
    """(runtime folder, lifted folder) of one language."""
    if name == "us":
        return os.path.join(ROOT, "runtime"), us_lifted or os.path.join(ROOT, "build", "recomp_all")
    return os.path.join(ROOT, "build", "pal_" + name, "src", "runtime"), os.path.join(ROOT, "build", "pal_" + name, "recomp")


def compile_jobs(work, vulkan, extra=(), hide=(), us_lifted=None):
    """[(command, object)] for every language, and the list of all objects."""
    jobs, objects = [], []
    for index, name in enumerate(LANGUAGES):
        runtime, lifted = language_dirs(name, us_lifted)
        odir = os.path.join(work, name)
        os.makedirs(odir, exist_ok=True)
        base = ["clang++", "-c", "-O2", "-DNDEBUG", "-DTJE_SHARED_BUILD", "-std=gnu++17", f"-Dtje=tje_{name}",
                f"-DTJE_LANG={index}", f"-DTJE_ENTRY=tje_entry_{name}", "-I", runtime, "-I", lifted,
                "-I", os.path.join(vulkan, "Include")] + list(extra) + list(hide)
        sources = [(os.path.join(runtime, n + ".cpp"), []) for n in RUNTIME_SOURCES]
        sources += [(f, []) for f in sorted(glob.glob(os.path.join(runtime, "hle", "*.cpp")))]
        sources += [(f, []) for f in sorted(glob.glob(os.path.join(runtime, "gpu", "*.cpp")))]
        sources.append((os.path.join(lifted, "hle_libs_generated.cpp"), []))
        sources += [(f, ["-w"]) for f in sorted(glob.glob(os.path.join(lifted, "lifted_*.cpp")))]
        headers = glob.glob(os.path.join(runtime, "**", "*.h"), recursive=True) + glob.glob(os.path.join(runtime, "*.inc")) + \
            glob.glob(os.path.join(lifted, "*.h"))
        newest_header = max(os.path.getmtime(h) for h in headers)
        for source, more in sources:
            obj = os.path.join(odir, os.path.basename(os.path.dirname(source)) + "_" + os.path.basename(source)[:-4] + ".o")
            objects.append(obj)
            if not os.path.exists(obj) or os.path.getmtime(obj) < max(os.path.getmtime(source), newest_header):
                jobs.append((base + more + [source, "-o", obj], obj))
    # The start of the program, once.
    entry = os.path.join(ROOT, "runtime", "multi", "all_languages.cpp")
    obj = os.path.join(work, "all_languages.o")
    objects.append(obj)
    jobs.append((["clang++", "-c", "-O2", "-DNDEBUG", "-std=gnu++17", entry, "-o", obj] + list(hide), obj))
    return jobs, objects


def build(out_exe, vulkan, work=None, resources=(), hide=(), us_lifted=None):
    work = work or out_exe + ".obj"
    jobs, objects = compile_jobs(work, vulkan, hide=hide, us_lifted=us_lifted)

    def run(job):
        r = subprocess.run(job[0], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
        if r.returncode and os.path.exists(job[1]):
            os.remove(job[1])
        return r.returncode, r.stdout
    print(f"compiling {len(jobs)} of {len(objects)} files")
    with concurrent.futures.ThreadPoolExecutor(os.cpu_count() or 2) as pool:
        for code, output in pool.map(run, jobs):
            if code:
                sys.exit("the program didn't compile:\n" + output[-3000:])
    rsp = os.path.join(work, "link.rsp")
    with open(rsp, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join('"' + o.replace("\\", "/") + '"' for o in objects + list(resources)))
    r = subprocess.run(["clang++", "-static", "-mwindows", "-Wl,--no-insert-timestamp", "@" + rsp, "-o", out_exe] +
                       ["-l" + lib for lib in SYSTEM_LIBS], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    if r.returncode:
        sys.exit("the program didn't link:\n" + r.stdout[-6000:])
    print(f"{out_exe}: {os.path.getsize(out_exe) >> 20} MB")


if __name__ == "__main__":
    vulkan = sys.argv[sys.argv.index("--vulkan") + 1] if "--vulkan" in sys.argv else "G:/DevTools/VulkanSDK/1.4.363.0"
    build(os.path.abspath(sys.argv[1]), vulkan)
