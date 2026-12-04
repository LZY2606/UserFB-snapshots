// IndexedDB 键类型比较与键条件匹配。
// 类型顺序遵循 IndexedDB 规范：number/Date（数值类） < string < ArrayBuffer（二进制） < array。
// https://w3c.github.io/IndexedDB/#compare-two-keys

function typeRank(key) {
  if (typeof key === 'number') return 1;
  if (key instanceof Date) return 1; // Date 在 IDB 中按数值比较
  if (typeof key === 'string') return 2;
  if (key instanceof ArrayBuffer) return 3;
  if (ArrayBuffer.isView(key)) return 3;
  if (Array.isArray(key)) return 4;
  throw new TypeError(`不支持的键类型: ${typeof key}`);
}

function numericOf(key) {
  return key instanceof Date ? key.getTime() : key;
}

export function compareKeys(a, b) {
  const ra = typeRank(a);
  const rb = typeRank(b);
  if (ra !== rb) return ra < rb ? -1 : 1;
  if (ra === 1) {
    const x = numericOf(a);
    const y = numericOf(b);
    return x < y ? -1 : x > y ? 1 : 0;
  }
  if (ra === 2) return a < b ? -1 : a > b ? 1 : 0;
  if (ra === 3) {
    const ba = new Uint8Array(a.buffer ? a.buffer : a, a.byteOffset ?? 0, a.byteLength ?? a.length);
    const bb = new Uint8Array(b.buffer ? b.buffer : b, b.byteOffset ?? 0, b.byteLength ?? b.length);
    const n = Math.min(ba.length, bb.length);
    for (let i = 0; i < n; i++) {
      if (ba[i] !== bb[i]) return ba[i] < bb[i] ? -1 : 1;
    }
    return ba.length === bb.length ? 0 : ba.length < bb.length ? -1 : 1;
  }
  // 数组键：逐元素比较，前缀短者更小
  const n = Math.min(a.length, b.length);
  for (let i = 0; i < n; i++) {
    const r = compareKeys(a[i], b[i]);
    if (r !== 0) return r;
  }
  return a.length === b.length ? 0 : a.length < b.length ? -1 : 1;
}

// 条件形态：
//   { type: 'all' }
//   { type: 'keys', values: [...] }   精确键集合
//   { type: 'range', lower?, upper?, lowerOpen?, upperOpen? }
export function matchCondition(key, condition) {
  if (condition.type === 'all') return true;
  if (condition.type === 'keys') {
    return condition.values.some((k) => compareKeys(k, key) === 0);
  }
  if (condition.type === 'range') {
    if (condition.lower !== undefined && condition.lower !== null) {
      const c = compareKeys(condition.lower, key);
      if (condition.lowerOpen ? c >= 0 : c > 0) return false;
    }
    if (condition.upper !== undefined && condition.upper !== null) {
      const c = compareKeys(key, condition.upper);
      if (condition.upperOpen ? c >= 0 : c > 0) return false;
    }
    return true;
  }
  throw new TypeError(`未知键条件: ${condition.type}`);
}
