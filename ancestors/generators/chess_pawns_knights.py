# Builds ancestors/chess_pawns_knights.txt, a Network genome. With an argument, also writes its move list there, one
# "kind from to" per line in priority order, for checking the network against the rule it was built from.
# Run from anywhere: python3 ancestors/generators/chess_pawns_knights.py [move list path]
import math, os, sys
HERE = os.path.dirname(os.path.abspath(__file__))
INPUT, HIDDEN, OUT = 10, 2058, 6154
def inp(byte, value): return INPUT + byte * 8 + (7 - int(math.log2(value)))     # value: the bit's value, e.g. 0x40
def out(byte, value): return OUT + byte * 8 + (7 - int(math.log2(value)))
def bits(n): return [1 << k for k in range(8) if n >> k & 1]
ON, OFF = 4, -12          # per required-on bit, per forbidden bit
INHIBIT, RELAY, DRIVE = -20, 0.4, 2

FILES = [4, 3, 2, 5, 1, 6, 0, 7]   # e d c f b g a h
def sq(r, f): return r * 8 + f

# Candidates in priority order, highest first: (group, square, from, to, on bits, off bits)
P_ON, P_OFF = [0x40, 0x10], [0x20, 0x01, 0x02]                 # own pawn 'P' 0x50
N_ON, N_OFF = [0x40, 0x08, 0x04, 0x02], [0x20, 0x10, 0x01]     # own knight 'N' 0x4E
cands = []
for r in range(1, 7):                       # captures, least advanced pawns first
    for f in FILES:
        s = sq(r, f)
        for df in sorted([-1, 1], key=lambda d: abs(f + d - 3.5)):
            if 0 <= f + df < 8:
                t = sq(r + 1, f + df)
                cands.append(("capture", s, s, t, [(s, b) for b in P_ON] + [(t, 0x40), (t, 0x20)], [(s, b) for b in P_OFF]))
for r in range(1, 7):                       # single pushes (a push to the last rank promotes)
    for f in FILES:
        s = sq(r, f); t = s + 8
        cands.append(("push", s, s, t, [(s, b) for b in P_ON] + [(t, 0x20)], [(s, b) for b in P_OFF] + [(t, 0x40)]))
JUMPS = [(1, 2), (2, 1), (2, -1), (1, -2), (-1, -2), (-2, -1), (-2, 1), (-1, 2)]
for r in range(8):                          # knight moves onto an empty square or an opponent's piece, central first
    for f in FILES:
        s = sq(r, f)
        dests = [sq(r + dr, f + df) for dr, df in JUMPS if 0 <= r + dr < 8 and 0 <= f + df < 8]
        dests.sort(key=lambda t: (abs(t // 8 - 3.5) + abs(t % 8 - 3.5), -(t // 8)))
        for t in dests:
            cands.append(("knight", s, s, t, [(s, b) for b in N_ON] + [(t, 0x20)], [(s, b) for b in N_OFF]))

n = len(cands)
# Hidden neurons: candidates get the highest indices, highest priority highest, so a direct inhibition lands after the
# lower candidate's reset within a round. Relays, square hubs and group hubs go below them
cand_id = [HIDDEN + 4095 - k for k in range(n)]
next_id = HIDDEN
def new():
    global next_id
    next_id += 1
    return next_id - 1
relay = [new() for _ in range(n)]
groups = ["capture", "push", "knight"]
square_hub = {}
for c in cands:
    square_hub.setdefault((c[0], c[1]), new())
group_hub = {g: new() for g in groups}
assert next_id < cand_id[-1]

syn = []
for k, (g, s, fr, to, on, off) in enumerate(cands):
    c = cand_id[k]
    for byte, b in on: syn.append((inp(byte, b), c, ON))
    for byte, b in off: syn.append((inp(byte, b), c, OFF))
    syn.append((0, c, -ON * len(on) + 2))                     # bias from oscillator 0 (fires every round): +2 when all conditions hold
    syn.append((c, relay[k], RELAY))
    for b in bits(fr): syn.append((relay[k], out(0, b), DRIVE))
    for b in bits(to): syn.append((relay[k], out(1, b), DRIVE))
    syn.append((c, square_hub[(g, s)], 1))
    syn.append((c, group_hub[g], 1))
# Priority: within a square directly, across squares through the square's hub, across groups through the group's hub
for k, (g, s, *_) in enumerate(cands):
    for j in range(k + 1, n):
        if cands[j][0] == g and cands[j][1] == s:
            syn.append((cand_id[k], cand_id[j], INHIBIT))
first_of = {}
for k, (g, s, *_) in enumerate(cands):
    first_of.setdefault((g, s), k)
for (g, s), hub in square_hub.items():
    for j in range(n):
        gj, sj = cands[j][0], cands[j][1]
        if gj == g and sj != s and first_of[(g, sj)] > first_of[(g, s)]:
            syn.append((hub, cand_id[j], INHIBIT))
for gi, g in enumerate(groups):
    for j in range(n):
        if groups.index(cands[j][0]) > gi:
            syn.append((group_hub[g], cand_id[j], INHIBIT))

header = """Chess: plays the first move it finds in this order: a pawn capture, a one-square pawn push, a knight move.
Pawns closest to home and central files go first. It reads every move off the board, so it plays legal chess
until it's in check, its move is pinned, or it runs out of pawn and knight moves.
Built by a generator: each candidate move is a neuron that fires only when its squares hold the right bytes
(input bits wired at +4, forbidden bits at -12, a bias from oscillator 0). Higher priority moves inhibit lower ones,
and a move only reaches output[0] (from) and output[1] (to) through a relay that needs several spikes in a row.
%d candidate moves, %d synapses.""" % (n, len(syn))
with open(os.path.join(HERE, "..", "chess_pawns_knights.txt"), "w") as f:
    f.write(header + "\n" + "".join(f"{{{a}, {b}, {w:g}}},\n" for a, b, w in syn))
if len(sys.argv) > 1:
    with open(sys.argv[1], "w") as f:
        for g, s, fr, to, *_ in cands:
            f.write(f"{g} {fr} {to}\n")
print(n, "candidates,", len(syn), "synapses")
