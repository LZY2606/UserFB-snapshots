// Pure response-curve logic shared by the browser UI, the bundled replay
// script and the Node checks. No DOM access, no third-party libraries.
//
// A curve is an array of {in, out} points. Both axes live in [0,1]; inputs
// are strictly increasing, outputs non-decreasing, and the two endpoints are
// fixed at (0,0) and (1,1). Mapping between points is linear interpolation.

export function clamp01(value) {
  if (Number.isNaN(value)) return 0;
  return Math.min(1, Math.max(0, value));
}

export function isUnit(value) {
  return typeof value === 'number' && Number.isFinite(value) && value >= 0 && value <= 1;
}

// validateCurve returns {ok, errors}. An invalid curve is kept as a draft by
// the editor; it can never be published because save is blocked on ok=false.
export function validateCurve(points) {
  const errors = [];
  if (!Array.isArray(points) || points.length < 2) {
    errors.push('曲线至少需要两个控制点');
    return { ok: false, errors };
  }
  points.forEach((p, i) => {
    if (!isUnit(p.in) || !isUnit(p.out)) {
      errors.push(`第 ${i + 1} 个点的输入/输出必须在 0 到 1 之间`);
    }
  });
  const first = points[0];
  const last = points[points.length - 1];
  if (first.in !== 0 || first.out !== 0) errors.push('起点必须固定为 (0, 0)');
  if (last.in !== 1 || last.out !== 1) errors.push('终点必须固定为 (1, 1)');
  for (let i = 1; i < points.length; i += 1) {
    const prev = points[i - 1];
    const cur = points[i];
    if (!(cur.in > prev.in)) errors.push(`第 ${i + 1} 个点输入必须严格递增`);
    if (cur.out < prev.out) errors.push(`第 ${i + 1} 个点输出不能递减`);
  }
  return { ok: errors.length === 0, errors };
}

// mapValue performs piecewise-linear interpolation. The caller is expected to
// pass a publishable curve; drafts still map best-effort with clamping.
export function mapValue(points, raw) {
  const x = clamp01(raw);
  if (points.length === 0) return x;
  if (x <= points[0].in) return points[0].out;
  if (x >= points[points.length - 1].in) return points[points.length - 1].out;
  for (let i = 1; i < points.length; i += 1) {
    if (x <= points[i].in) {
      const a = points[i - 1];
      const b = points[i];
      const t = (x - a.in) / (b.in - a.in);
      return a.out + t * (b.out - a.out);
    }
  }
  return points[points.length - 1].out;
}

export function identityCurve() {
  return [
    { in: 0, out: 0 },
    { in: 1, out: 1 },
  ];
}

export function cloneCurve(points) {
  return points.map((p) => ({ in: p.in, out: p.out }));
}
