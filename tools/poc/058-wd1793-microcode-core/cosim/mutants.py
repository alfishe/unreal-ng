"""Does the bench notice an error? One small change of vg93.h at a time, built and run against recorded runs of the RTL.

mutants.py RUNS_FILE WORK_DIR JOBS [ONLY]
RUNS_FILE: lines "run SEED PROFILE MILLISECONDS HASH" of lockstep with the RTL. ONLY: a file with the numbers of the
mutants to run. The survivors go to WORK_DIR/survivors, their numbers to WORK_DIR/survivors.id. The unchanged model runs
first and has to pass: else "killed" would mean nothing. VG93_ROM names the microcode.
"""
import concurrent.futures
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
runs, build, jobs = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2]), int(sys.argv[3])
only = set(open(sys.argv[4]).read().split()) if len(sys.argv) > 4 else None
source = open(HERE + "/../cpp/vg93.h").read().split("\n")

SWAPS = [("&&", "||"), ("||", "&&"), ("==", "!="), ("!=", "=="), (" < ", " <= "), (" <= ", " < "), (" > ", " >= "), (" >= ", " > "),
         ("true", "false"), ("false", "true"), (" + ", " - "), (" - ", " + "), (" << ", " >> "), (" >> ", " << "), (" ? ", " ? !")]


LIMIT = 400  # seconds for all the runs


def mutations():
    inside = False
    for n, line in enumerate(source):
        if line.startswith("struct Rom") or line.startswith("class Vg93"):
            inside = True
        if "bool Load(const char" in line:
            inside = False
        text = line.split("//")[0]
        if not inside or not text.strip() or text.strip().startswith(("///", "*", "constexpr", "static_assert", "enum", "explicit", "return;")):
            continue
        for old, new in SWAPS:
            for m in re.finditer(re.escape(old), text):
                yield n, line[:m.start()] + new + line[m.end():]
        for m in re.finditer(r"!(?=[a-zA-Z(])", text):
            yield n, line[:m.start()] + line[m.end():]
        for m in re.finditer(r"(?<![\w.])(0x[0-9A-Fa-f]+|\d+)(?![\w.])", text):
            value = int(m[0], 0)
            yield n, line[:m.start()] + (hex(value ^ 1) if m[0].startswith("0x") else str(value + 1)) + line[m.end():]
        if re.match(r"\s+(case .*: )?(s|w)\.[\w.]+ [|&^]?= .*;(\s*break;)?\s*$", text) or re.match(r"\s+[A-Z]\w+\(.*\);\s*$", text):
            yield n, re.sub(r"(s|w)\.[\w.]+ [|&^]?= .*?;|[A-Z]\w+\(.*\);", ";", line, count=1)


def run(job):
    number, (n, line) = job
    d = f"{build}/mutant/{number}"
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d + "/cpp"), os.makedirs(d + "/cosim")
    open(d + "/cpp/vg93.h", "w").write("\n".join(source[:n] + [line] + source[n + 1:]))
    shutil.copy(HERE + "/lockstep.cpp", d + "/cosim")
    result = "survived"
    if subprocess.run(f"nice -n 10 {os.environ.get('CXX', 'c++')} -std=c++17 -O1 -w -DWITHOUT_RTL {d}/cosim/lockstep.cpp -o {d}/t",
                      shell=True, stderr=subprocess.DEVNULL).returncode:
        result = "does not compile"
    else:
        try:
            if subprocess.run(["nice", "-n", "10", d + "/t", "check", runs], env=dict(os.environ, FIRST="1"), timeout=LIMIT,
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode:
                result = "killed"
        except subprocess.TimeoutExpired:
            result = "killed, never ends"
    shutil.rmtree(d, ignore_errors=True)
    return number, n, line, result


if os.path.exists(build + "/mutant"):
    sys.exit(f"{build}/mutant exists: another run is using this directory, or one was cut short")
with concurrent.futures.ThreadPoolExecutor(1) as pool:
    control = run(("control", (0, source[0])))
if control[3] != "survived":
    sys.exit(f"the unchanged model: {control[3]}")
all_of_them = [(i, m) for i, m in enumerate(mutations()) if not only or str(i) in only]
count = {}
with concurrent.futures.ThreadPoolExecutor(jobs) as pool, open(build + "/survivors", "w") as out, open(build + "/survivors.id", "w") as ids:
    for number, n, line, result in pool.map(run, all_of_them):
        count[result] = count.get(result, 0) + 1
        if result == "survived":
            ids.write(f"{number}\n")
            out.write(f"{number} line {n + 1}\n  - {source[n].strip()}\n  + {line.strip()}\n")
os.rmdir(build + "/mutant")
print(len(all_of_them), "mutants:", count)
