"""Gauss-Legendre nodes/weights on [-1, 1] via Newton iteration on P_n roots."""
import math


def _legendre(n, x):
    p_prev, p = 1.0, x
    if n == 0:
        return p_prev, 0.0
    if n == 1:
        return p, 1.0
    for k in range(2, n + 1):
        p_next = ((2.0 * k - 1.0) * x * p - (k - 1.0) * p_prev) / k
        p_prev, p = p, p_next
    dp = n * (x * p - p_prev) / (x * x - 1.0)
    return p, dp


def gauss_legendre(n):
    nodes = [0.0] * n
    weights = [0.0] * n
    for i in range(n):
        x = math.cos(math.pi * (i + 0.75) / (n + 0.5))
        for _ in range(100):
            p, dp = _legendre(n, x)
            x_new = x - p / dp
            if abs(x_new - x) < 1e-15:
                x = x_new
                break
            x = x_new
        p, dp = _legendre(n, x)
        nodes[i] = x
        weights[i] = 2.0 / ((1.0 - x * x) * dp * dp)
    return nodes, weights


class TensorGauss3D:
    """Tensor-product Gauss rule on a 3D box, replicating GaussQuadrature::integrate."""

    def __init__(self, n):
        nodes, weights = gauss_legendre(n)
        self.nodes = nodes
        self.weights = weights
        self.n = n

    def integrate(self, fn, lo, hi):
        c0 = [0.5 * (hi[a] - lo[a]) for a in range(3)]
        c1 = [0.5 * (hi[a] + lo[a]) for a in range(3)]
        total = 0.0
        ns, ws = self.nodes, self.weights
        for i in range(self.n):
            xi0 = c0[0] * ns[i] + c1[0]
            wi = ws[i]
            for j in range(self.n):
                xi1 = c0[1] * ns[j] + c1[1]
                wij = wi * ws[j]
                for k in range(self.n):
                    xi2 = c0[2] * ns[k] + c1[2]
                    total += wij * ws[k] * fn((xi0, xi1, xi2))
        return c0[0] * c0[1] * c0[2] * total
