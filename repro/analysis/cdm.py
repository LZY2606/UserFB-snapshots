"""Minimal pure-stdlib reader for Discregrid CubicLagrangeDiscreteGrid .cdm files.

Layout (little-endian, native POD):
  AlignedBox3d domain      : 6 float64
  uint32[3]  resolution
  float64[3] cell_size
  float64[3] inv_cell_size
  size_t     n_cells
  size_t     n_fields
  per field:
    size_t n_nodes; size_t node_count; node_count float64
  per field:
    size_t n_cells; size_t cell_count; cell_count uint32[32]
  per field:
    size_t n_maps; size_t map_count; map_count uint32
"""
import struct


class CdmGrid:
    def __init__(self, path):
        with open(path, "rb") as fh:
            data = fh.read()
        off = 0

        def rd(fmt):
            nonlocal off
            size = struct.calcsize(fmt)
            vals = struct.unpack_from(fmt, data, off)
            off += size
            return vals

        box = rd("<6d")
        self.domain_min = box[:3]
        self.domain_max = box[3:]
        self.resolution = rd("<3I")
        self.cell_size = rd("<3d")
        self.inv_cell_size = rd("<3d")
        (self.n_cells,) = rd("<Q")
        (self.n_fields,) = rd("<Q")

        self.nodes = []
        (outer,) = rd("<Q")
        assert outer == self.n_fields
        for _ in range(outer):
            (count,) = rd("<Q")
            self.nodes.append(list(rd("<%dd" % count)))
        self.cells = []
        (outer,) = rd("<Q")
        assert outer == self.n_fields
        for _ in range(outer):
            (count,) = rd("<Q")
            flat = rd("<%dI" % (count * 32))
            self.cells.append([flat[i:i + 32] for i in range(0, count * 32, 32)])
        self.cell_map = []
        (outer,) = rd("<Q")
        assert outer == self.n_fields
        for _ in range(outer):
            (count,) = rd("<Q")
            self.cell_map.append(list(rd("<%dI" % count)))
        self.leftover = len(data) - off

    # ------------------------------------------------- node positions
    def vertex_node_count(self):
        nx, ny, nz = self.resolution
        return (nx + 1) * (ny + 1) * (nz + 1)

    def vertex_position(self, l):
        nx, ny, nz = self.resolution
        k = l // ((ny + 1) * (nx + 1))
        temp = l % ((ny + 1) * (nx + 1))
        j = temp // (nx + 1)
        i = temp % (nx + 1)
        return tuple(self.domain_min[a] + self.cell_size[a] * idx
                     for a, idx in enumerate((i, j, k)))

    def node_position(self, l):
        """Mirrors CubicLagrangeDiscreteGrid::indexToNodePosition."""
        nx, ny, nz = self.resolution
        nv = (nx + 1) * (ny + 1) * (nz + 1)
        ne_x = nx * (ny + 1) * (nz + 1)
        ne_y = (nx + 1) * ny * (nz + 1)
        if l < nv:
            return self.vertex_position(l)
        if l < nv + 2 * ne_x:
            ll = l - nv
            e_ind = ll // 2
            k = e_ind // ((ny + 1) * nx)
            temp = e_ind % ((ny + 1) * nx)
            j = temp // nx
            i = temp % nx
            pos = [self.domain_min[a] + self.cell_size[a] * idx
                   for a, idx in enumerate((i, j, k))]
            pos[0] += (1 + (ll % 2)) / 3.0 * self.cell_size[0]
            return tuple(pos)
        if l < nv + 2 * (ne_x + ne_y):
            ll = l - (nv + 2 * ne_x)
            e_ind = ll // 2
            i = e_ind // ((nz + 1) * ny)
            temp = e_ind % ((nz + 1) * ny)
            k = temp // ny
            j = temp % ny
            pos = [self.domain_min[a] + self.cell_size[a] * idx
                   for a, idx in enumerate((i, j, k))]
            pos[1] += (1 + (ll % 2)) / 3.0 * self.cell_size[1]
            return tuple(pos)
        ll = l - (nv + 2 * (ne_x + ne_y))
        e_ind = ll // 2
        j = e_ind // ((nx + 1) * nz)
        temp = e_ind % ((nx + 1) * nz)
        i = temp // nz
        k = temp % nz
        pos = [self.domain_min[a] + self.cell_size[a] * idx
               for a, idx in enumerate((i, j, k))]
        pos[2] += (1 + (ll % 2)) / 3.0 * self.cell_size[2]
        return tuple(pos)

    # ------------------------------------------------- interpolation
    @staticmethod
    def _shape(xi):
        # Direct port of shape_function_ in cubic_lagrange_discrete_grid.cpp,
        # including its corner sign table and edge-node nesting order.
        x, y, z = xi
        x2, y2, z2 = x * x, y * y, z * z
        N = [0.0] * 32

        _1mx, _1my, _1mz = 1 - x, 1 - y, 1 - z
        _1px, _1py, _1pz = 1 + x, 1 + y, 1 + z
        _1m3x, _1m3y, _1m3z = 1 - 3 * x, 1 - 3 * y, 1 - 3 * z
        _1p3x, _1p3y, _1p3z = 1 + 3 * x, 1 + 3 * y, 1 + 3 * z
        _1mxt1my, _1mxt1py = _1mx * _1my, _1mx * _1py
        _1pxt1my, _1pxt1py = _1px * _1my, _1px * _1py
        _1mxt1mz, _1mxt1pz = _1mx * _1mz, _1mx * _1pz
        _1pxt1mz, _1pxt1pz = _1px * _1mz, _1px * _1pz
        _1myt1mz, _1myt1pz = _1my * _1mz, _1my * _1pz
        _1pyt1mz, _1pyt1pz = _1py * _1mz, _1py * _1pz

        fac = 1.0 / 64.0 * (9.0 * (x2 + y2 + z2) - 19.0)
        N[0] = fac * _1mxt1my * _1mz
        N[1] = fac * _1pxt1my * _1mz
        N[2] = fac * _1mxt1py * _1mz
        N[3] = fac * _1pxt1py * _1mz
        N[4] = fac * _1mxt1my * _1pz
        N[5] = fac * _1pxt1my * _1pz
        N[6] = fac * _1mxt1py * _1pz
        N[7] = fac * _1pxt1py * _1pz

        fac = 9.0 / 64.0 * (1 - x2)
        f_m3x, f_p3x = fac * _1m3x, fac * _1p3x
        N[8] = f_m3x * _1myt1mz
        N[9] = f_p3x * _1myt1mz
        N[10] = f_m3x * _1myt1pz
        N[11] = f_p3x * _1myt1pz
        N[12] = f_m3x * _1pyt1mz
        N[13] = f_p3x * _1pyt1mz
        N[14] = f_m3x * _1pyt1pz
        N[15] = f_p3x * _1pyt1pz

        fac = 9.0 / 64.0 * (1 - y2)
        f_m3y, f_p3y = fac * _1m3y, fac * _1p3y
        N[16] = f_m3y * _1mxt1mz
        N[17] = f_p3y * _1mxt1mz
        N[18] = f_m3y * _1pxt1mz
        N[19] = f_p3y * _1pxt1mz
        N[20] = f_m3y * _1mxt1pz
        N[21] = f_p3y * _1mxt1pz
        N[22] = f_m3y * _1pxt1pz
        N[23] = f_p3y * _1pxt1pz

        fac = 9.0 / 64.0 * (1 - z2)
        f_m3z, f_p3z = fac * _1m3z, fac * _1p3z
        N[24] = f_m3z * _1mxt1my
        N[25] = f_p3z * _1mxt1my
        N[26] = f_m3z * _1mxt1py
        N[27] = f_p3z * _1mxt1py
        N[28] = f_m3z * _1pxt1my
        N[29] = f_p3z * _1pxt1my
        N[30] = f_m3z * _1pxt1py
        N[31] = f_p3z * _1pxt1py
        return N

    def interpolate(self, field_id, point):
        nx, ny, nz = self.resolution
        mi = []
        for a in range(3):
            v = int((point[a] - self.domain_min[a]) * self.inv_cell_size[a])
            v = max(0, min(v, self.resolution[a] - 1))
            mi.append(v)
        cell_index = (mi[2] * ny + mi[1]) * nx + mi[0]
        mapped = self.cell_map[field_id][cell_index]
        if mapped == 0xFFFFFFFF:
            return float("nan")
        sd_min = tuple(self.domain_min[a] + self.cell_size[a] * mi[a] for a in range(3))
        xi = tuple(-1.0 + 2.0 * (point[a] - sd_min[a]) / self.cell_size[a] for a in range(3))
        N = self._shape(xi)
        cell = self.cells[field_id][mapped]
        coeffs = self.nodes[field_id]
        total = 0.0
        for j in range(32):
            c = coeffs[cell[j]]
            if c == 1.7976931348623157e308:
                return float("nan")
            total += c * N[j]
        return total
