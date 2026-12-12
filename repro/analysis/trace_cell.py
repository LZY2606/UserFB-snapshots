import glob
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from cdm import CdmGrid

run = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "run_new")
cdm = glob.glob(os.path.join(run, "Cache", "*.cdm"))[0]
g = CdmGrid(cdm)

p = g.node_position(0)
print("node0 pos", p, "domain_min", g.domain_min, "inv cell", g.inv_cell_size, "res", g.resolution)
mi = []
for a in range(3):
    v = int((p[a] - g.domain_min[a]) * g.inv_cell_size[a])
    v = max(0, min(v, g.resolution[a] - 1))
    mi.append(v)
print("mi", mi)
nx, ny, nz = g.resolution
cell_index = (mi[2] * ny + mi[1]) * nx + mi[0]
mapped = g.cell_map[0][cell_index]
print("cell_index", cell_index, "mapped", mapped)
cell = g.cells[0][mapped]
print("cell[0..7] vertex indices", cell[:8])
sd_min = tuple(g.domain_min[a] + g.cell_size[a] * mi[a] for a in range(3))
xi = tuple(-1.0 + 2.0 * (p[a] - sd_min[a]) / g.cell_size[a] for a in range(3))
print("xi", xi)
N = g._shape(xi)
print("N[:8]", [round(v, 4) for v in N[:8]])
print("sum N", sum(N), "argmax", max(range(32), key=lambda j: N[j]))
