"""coverage.py DIR...: which microwords the runs executed and how each was left, and the first differences by kind"""
import collections, glob, os, re, sys

words, total, kinds, example = collections.defaultdict(set), collections.Counter(), collections.Counter(), {}
for path in [p for d in sys.argv[1:] for p in glob.glob(d + "/*")]:
    for line in open(path, errors="replace"):
        if line.startswith("words"):
            for address, *ways in re.findall(r"(\d+):(\d+)/(\d+)/(\d+)/(\d+)", line):
                words[int(address)] |= {i for i in range(4) if ways[i] != "0"}
                total[int(address)] += sum(map(int, ways[1:]))
        found = re.search(r"\(cycle \d+\) ([^:]+): RTL", line)
        if found:
            kinds[found[1]] += 1
            example.setdefault(found[1], path)
print("microwords executed:", len(words), " ways out of a word:", sum(map(len, words.values())))
print("not executed:", *[a for a in range(256) if a not in words])
TESTS = {1, 2, 8, 0x0D, 0x0F, 0x14, 0x19, 0x1C, 0x2A, 0x2B, 0x37, 0x38, 0x3C, 0x3D} | set(range(0x20, 0x28))
WAITS = {0, 2, 3, 6, 7, 8, 9, 10, 11, 12, 13, 14}
rom = [int(l, 16) for l in open(os.environ["VG93_ROM"]) if not l.startswith("/") and l.strip()]
single = []
for a in sorted(words):
    m = rom[a]
    command, mod, rw, imm = m >> 10 & 63, m >> 7 & 7, m >> 4 & 7, m & 15
    if rw != 6 and (command in TESTS or (mod & 5 == 5 and imm in WAITS)) and len(words[a]) < 2:
        single.append(f"{a}:{'stay next skip jump'.split()[min(words[a])]}")
print("a condition with one outcome only:", *single)
for kind, count in kinds.most_common():
    print(count, kind, example[kind])
if os.environ.get("COUNTS"):
    print("times a word was left:", *[f"{a}:{total[a]}" for a in sorted(words)])
