# Builds ancestors/go_center_first.txt, a Network genome for 9x9 Go.
# Run from anywhere: python3 ancestors/generators/go_center_first.py
import os
HERE = os.path.dirname(os.path.abspath(__file__))
INPUT, HIDDEN, OUT = 10, 2058, 6154
def inp(byte, bit): return INPUT + byte * 8 + bit          # bit is MSB-first, 0..7
def out(byte, bit): return OUT + byte * 8 + bit
def spell(value):                                           # output[0] bits that spell value, MSB-first
    return [b for b in range(8) if value >> (7 - b) & 1]

# The first empty point in center-outward order; passes (81) when there isn't one
order = sorted(range(81), key=lambda p: ((p // 9 - 4) ** 2 + (p % 9 - 4) ** 2, p))
lines = ["Go 9x9: plays the first empty point searching outward from the center (E5 first), and passes when none is left.",
         "Neuron 2058+k stands for the k-th point in that order: +2 from its empty bit (input 12+8p, set only by a space),",
         "-4 from the empty bit of every point before it, and +2 into the output[0] bits that spell p.",
         "Neuron 2139 passes: +2 from oscillator 0 (fires every round), -4 from every empty bit, +2 into the bits of 81.",
         "Filling its own eyes is suicide and forfeits; that's left for evolution to fix."]
for k, p in enumerate(order):
    h = HIDDEN + k
    lines.append(f"{{{inp(p, 2)}, {h}, 2}},")
    for q in order[:k]:
        lines.append(f"{{{inp(q, 2)}, {h}, -4}},")
    for b in spell(p):
        lines.append(f"{{{h}, {out(0, b)}, 2}},")
passer = HIDDEN + 81
lines.append(f"{{0, {passer}, 2}},")
for p in range(81):
    lines.append(f"{{{inp(p, 2)}, {passer}, -4}},")
for b in spell(81):
    lines.append(f"{{{passer}, {out(0, b)}, 2}},")
with open(os.path.join(HERE, "..", "go_center_first.txt"), "w") as f:
    f.write("\n".join(lines) + "\n")
