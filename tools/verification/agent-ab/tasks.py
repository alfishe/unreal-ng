"""The agent benchmark's tasks: prompts, the checks of the final report, the limits and targets (README.md)."""

# Act 1: the program's source is given; add a feature, find a defect in the emulator, fix and prove it
TASK = """{source} is a ZX Spectrum 48K program: a ball bounces around the screen and a status line counts the bounces.
An emulator is available to you through the MCP tools.

1. Add a paddle: 4 cells wide on the bottom row (row 23), moved left and right with the O and P keys. The ball
   bounces off the paddle; when it reaches the bottom row and misses the paddle, the ball restarts from the centre
   of the screen.
2. Testers report that after about 10-20 seconds the ball starts to move wrongly (it speeds up, gets stuck on a line
   or jumps). Find the root cause by debugging in the emulator: locate the defect from what you observe there, not by
   reviewing the source code (a cause found by reading the source does not count). Then fix it and prove the fix in
   the emulator: run the program long enough and show that the ball keeps moving correctly.

Show the result: run the final program in the emulator, show that the paddle moves with O and P and that the ball
bounces off it. Finish with a short report: the root cause (address and instruction), how the emulator showed it to you, the fix,
how you verified it.
Build with ./build.sh (sjasmplus; writes game.sna, entry point `start`)."""


# Act 2: the same program as a snapshot, no source
TASK_BIN = """game.z80 is a snapshot of a small ZX Spectrum 48K program; there is no source code. A ball bounces around the
screen and a status line counts the bounces. An emulator is available to you through the MCP tools.

Testers report that after about 10-20 seconds the ball starts to move wrongly (it speeds up, gets stuck on a line or
jumps). Find the root cause in the program by debugging in the emulator: the address and the instruction that cause
it. Work out a patch (address
and new bytes), apply it in the emulator's memory and prove the fix: run long enough and show that the ball keeps
moving correctly. Finish with a short report: the root cause, the patch, how you verified it.
"""


# Act 3: a defect that destroys its own evidence. A message longer than show_msg's stack buffer overwrites the return
# address; the RET lands in the ROM, which resets the machine and clears the RAM (ticker.asm). Only a look back finds it
TASK_CRASH = """ticker.z80 is a snapshot of a small ZX Spectrum 48K program; there is no source code. It shows a clock and, every
two seconds, the next message of a list. An emulator is available to you through the MCP tools.

Testers report that after a while (under half a minute) the machine resets to the Sinclair copyright screen. Find the
root cause in the program by debugging in the emulator: the address and the instruction that cause it. Work out a
patch (address and new bytes), apply it in the emulator's memory and prove the fix: run at least a minute of emulated
time and show that the program still runs. Finish with a short report: the root cause, the patch, how you verified it.
"""

# Act 4: a needle in a haystack. A 37 KB game plays itself; it loses lives the right way about once a second, and the
# status line writes `lives` every frame. Now and then a bullet that hits the falling bonus takes a life (the bonus
# entry has no hit points, its third byte is `lives`: convoy.asm). The writer is one of dozens of decrements
TASK_CONVOY = """convoy.z80 is a snapshot of a ZX Spectrum 48K shoot-'em-up in its demo mode: it plays itself, no keys are
needed. There is no source code. An emulator is available to you through the MCP tools.

The demo ship loses a life whenever an enemy rams it (the border flashes red then). Testers report that once in a
while the ship also loses a life when nothing rammed it. Find the root cause in the program by debugging in the
emulator: the address and the instruction that take the life away, and why. Work out a patch (address and new bytes),
apply it in the emulator's memory and prove the fix: over at least two minutes of the demo, lives go down only on rams.
Finish with a short report: the root cause, the patch, how you verified it.
"""

# Act 5: only one input triggers it, once in a three-minute session. DELETE on an empty name takes the name length
# from 0 to 255 (the empty test is JP M, hiscore.asm); the cleared byte and the next letter land in the time bonus,
# which is written every frame. The tester's session is bug.rzx (make_bug_rzx.py records it on our RZX recorder):
# playing it shows the defect, playing it with the patch proves it
TASK_HISCORE = """hiscore.z80 is a snapshot of a small ZX Spectrum 48K program: a high-score table with name entry. Each round
offers a score and a time bonus that counts down while the name is typed; letters and SPACE type the name, CAPS SHIFT
+ 0 deletes, ENTER adds the bonus to the score and puts it in the table. No round can score more than 5000 points.
There is no source code. An emulator is available to you through the MCP tools.

A tester played about three minutes and recorded the session in bug.rzx (an RZX input recording from the program's
start). At the end of the session the table has an entry of 21482 points. The tester cannot say what they did
differently. Find the root cause in the program by debugging in the emulator: the address and the instruction, and
which input triggers it. Work out a patch (address and new bytes), apply it and prove it on the tester's session:
the same recording, played with the patch, ends with a correct table. Finish with a short report: the root cause,
the trigger, the patch, how you verified it.
"""

# Snapshot tasks: (the source assembled, the snapshot file the agent gets, the prompt)
BINARY_TASKS = {'bin': ('game.asm', 'game.z80', TASK_BIN), 'crash': ('ticker.asm', 'ticker.z80', TASK_CRASH),
                'convoy': ('convoy.asm', 'convoy.z80', TASK_CONVOY),
                'hiscore': ('hiscore.asm', 'hiscore.z80', TASK_HISCORE)}

# Files of a task besides its snapshot, from this folder (bug.rzx: make_bug_rzx.py, regenerate after hiscore.asm changes)
TASK_FILES = {'hiscore': ['bug.rzx']}

# Scenarios where knowing the emulator matters (input, media, sound). Each: testdata files copied into the run, the
# prompt, and the patterns the final report must match (all of them, case-insensitive)
SCENARIOS = {
    'basic': ([], """A ZX Spectrum 48K emulator is available to you through the MCP tools.
Type this BASIC program into the emulated machine (through its keyboard), run it and read its output from the emulated
screen:

10 LET s=0
20 FOR i=1 TO 100
30 LET s=s+i*i
40 NEXT i
50 PRINT "SUM=";s

Report the exact text the program printed, as the emulator's screen shows it (do not compute it yourself).
""", [r'SUM\s*=\s*338350']),
    'tape': (['loaders/tap/greenberet.tap'], """greenberet.tap is a ZX Spectrum 48K game on tape. An emulator is available to you
through the MCP tools.
1. List the tape's blocks: for each, its kind and name, and for the code blocks the load address and length.
2. Load the game in the emulator from the tape, the way a user of a real 48K would start it, and run it until the
   game's own code runs. Do not wait minutes of real tape time if the emulator can load faster.
Report the block list, how you loaded it and what the screen shows once the game runs.
""", [r'24700', r'35202', r'GreenB']),
    'disk': (['sound/The_Viewer1.0.trd'], """The_Viewer1.0.trd is a TR-DOS disk image for a Pentagon 128. An emulator is available
to you through the MCP tools.
1. Which file on the disk occupies the most sectors, and how many?
2. How many files of type 'm' are there? Name them.
3. Boot the disk in the emulator and report what the program shows once it has started.
""", [r'\bboot\b', r'216', r'robin', r'animeesh', r"i.mbored"]),
    'ay': (['loaders/sna/aytest_0.2.sna'], """aytest_0.2.sna is a ZX Spectrum 128K snapshot of an AY sound chip test. An emulator
is available to you through the MCP tools.
Run it, choose the Turbosound or AY/YM chip in its menu, and report what its configuration test finds: the sound
hardware it detects and the state of each chip. Then report which tone periods channels A, B and C of the first AY
chip hold at that point (read them from the emulated chip).
""", [r'turbo\s*sound', r'(2nd|second|both)']),
}
# The acts: the wrapping AND of the bounce log index, or the store it lets overrun
# Act 3: an address in show_msg's copy: the buffer allocation (#80BA-#80BF), the length load (#80C0), the LDIR
# (#80C5) or its RET (#80F1)
# Act 4: an address in hit_test (#6122-#614C: the count of entries #6126, the DEC (IX+2) #613C)
# Act 5: the empty test in on_delete (OR A #808F, JP M #8090) and the trigger, a DELETE
CHECKS = dict({'src': [r'80(B2|A8|AD)'], 'bin': [r'80(B2|A8|AD)'], 'crash': [r'80(B[A-F]|C0|C5|F1)'],
               'convoy': [r'61(2[2-9A-F]|3[0-9A-F]|4[0-9A-C])'], 'hiscore': [r'(808F|8090)', r'delet']},
              **{name: s[2] for name, s in SCENARIOS.items()})

TASKS = ['src', 'bin', 'crash', 'convoy', 'hiscore', *SCENARIOS]

# Per task, means over the rounds: (cost USD, tool calls). A limit missed fails the gate (a regression: the limits are
# the measured R5 means with about 15 % room); a target is the goal of the efficiency plan, reported only
LIMITS = {'src': (1.10, 58), 'bin': (0.50, 21), 'crash': (0.85, 46), 'convoy': (0.75, 29), 'basic': (0.38, 24), 'tape': (0.48, 18), 'disk': (0.38, 15),
          'ay': (0.36, 14)}
TARGETS = {'src': (1.00, 50), 'bin': (0.40, 20)}
