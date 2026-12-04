// 值摘要与键序列化工具。浏览器与 Node 18+ 都自带 crypto.subtle / structuredClone，
// 因此本文件没有任何 Node 专有依赖，可直接在页面中以 ES Module 加载。

function bytesToBase64(bytes) {
  let binary = '';
  for (const b of bytes) binary += String.fromCharCode(b);
  // btoa 存在于浏览器；Node 26 也全局可用。兜底 Buffer 仅在非浏览器环境生效。
  if (typeof btoa === 'function') return btoa(binary);
  return Buffer.from(bytes).toString('base64');
}

// 规范化 JSON：对象键排序，使等价对象得到相同字符串；
// 对 Date / ArrayBuffer /TypedArray 给出带类型标记的稳定编码。
export function canonical(value) {
  if (value === null || typeof value !== 'object') return JSON.stringify(value);
  if (value instanceof Date) return JSON.stringify({ __date: value.toISOString() });
  if (value instanceof ArrayBuffer) {
    return JSON.stringify({ __bin: bytesToBase64(new Uint8Array(value)) });
  }
  if (ArrayBuffer.isView(value)) {
    return JSON.stringify({
      __view: value.constructor.name,
      __bin: bytesToBase64(new Uint8Array(value.buffer, value.byteOffset, value.byteLength)),
    });
  }
  if (Array.isArray(value)) return `[${value.map(canonical).join(',')}]`;
  const keys = Object.keys(value).sort();
  return `{${keys.map((k) => `${JSON.stringify(k)}:${canonical(value[k])}`).join(',')}}`;
}

// 对结构化克隆后的值计算 SHA-256 摘要，返回十六进制字符串。
export async function digestValue(value) {
  const cloned = structuredClone(value);
  const bytes = new TextEncoder().encode(canonical(cloned));
  const buf = await crypto.subtle.digest('SHA-256', bytes);
  return [...new Uint8Array(buf)]
    .map((b) => b.toString(16).padStart(2, '0'))
    .join('');
}

// 同步指纹（FNV-1a 32 位）。IndexedDB 事务在事件循环任务边界自动提交，
// 事务内部不能 await crypto.subtle 这类异步任务，因此删除前的最后一道
// 同事务校验使用同步指纹；权威摘要仍以 digestValue 的 SHA-256 为准。
export function fingerprintValue(value) {
  const text = canonical(structuredClone(value));
  let hash = 0x811c9dc5;
  for (let i = 0; i < text.length; i++) {
    hash ^= text.charCodeAt(i);
    hash = Math.imul(hash, 0x01000193) >>> 0;
  }
  return hash >>> 0;
}

// IndexedDB 键的稳定字符串编码（键可以是 string/number/Date/ArrayBuffer/数组）。
export function keyToString(key) {
  if (typeof key === 'string') return `s:${key}`;
  if (typeof key === 'number') return `n:${String(key)}`;
  if (key instanceof Date) return `d:${key.getTime()}`;
  if (key instanceof ArrayBuffer) return `b:${bytesToBase64(new Uint8Array(key))}`;
  if (Array.isArray(key)) return `a:[${key.map(keyToString).join(',')}]`;
  throw new TypeError(`不支持的 IndexedDB 键类型: ${typeof key}`);
}

export function shortDigest(hex) {
  return hex.slice(0, 10);
}
