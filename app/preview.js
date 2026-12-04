// The current editor rebuilds every row and exposes only the top-level detail.
export function renderRows(i18n, rows) {
  return rows.map(({id,key,options}) => ({id,text:i18n.t(key,options),details:i18n.t(key,{...options,returnDetails:true,nest:false})}));
}
export function editResource(i18n, rows, edit) {
  i18n.addResource(edit.lng, edit.ns, edit.key, edit.value);
  return renderRows(i18n, rows);
}

const hasOwn = (object, key) => Object.prototype.hasOwnProperty.call(object, key);

// Identity of one resource a lookup read: language, namespace and the exact (plural/context)
// key. Flat resources (keySeparator: false) never split the key, so this is the whole path.
const candidateId = (lng, ns, key) => `${lng}\u0000${ns}\u0000${key}`;

const optionsOf = (args) => (args[1] && typeof args[1] === 'object' ? args[1] : {});

const extractKeyOf = (translator, rawKey, opt) => {
  if (rawKey == null) return null;
  let key = rawKey;
  if (Array.isArray(key)) key = key[key.length - 1];
  if (typeof key === 'function') return null;
  try {
    return translator.extractFromKey(String(key), opt).key;
  } catch {
    return String(key);
  }
};

// Runs one t() through the production translator and records, for every translate() call it
// makes, the resolution and the nested calls (in the order the text uses them). The methods are
// shadowed on this instance's translator only, and put back in the finally block: other
// instances, and later plain t() calls, see the untouched methods.
function traceCall(i18n, translator, key, options) {
  const state = { stack: [], root: null, reads: [] };
  const saved = [];

  const shadow = (name, replacement) => {
    saved.push({ name, had: hasOwn(translator, name), descriptor: Object.getOwnPropertyDescriptor(translator, name) });
    Object.defineProperty(translator, name, {
      configurable: true, writable: true, enumerable: false, value: replacement,
    });
  };

  const originalTranslate = translator.translate;
  const originalResolve = translator.resolve;
  const originalGetResource = translator.getResource;

  shadow('translate', function (...args) {
    const frame = {
      args,
      opt: optionsOf(args),
      resolved: undefined,
      children: [],
    };
    state.stack.push(frame);
    let result;
    try {
      result = originalTranslate.apply(this, args);
    } finally {
      state.stack.pop();
      const resolved = frame.resolved;
      const hit = resolved !== undefined && translator.isValidLookup(resolved.res);
      const node = {
        key: resolved?.usedKey !== undefined
          ? resolved.usedKey
          : extractKeyOf(translator, frame.args[0], frame.opt),
        count: frame.opt.count !== undefined ? frame.opt.count : null,
        usedLng: hit ? resolved.usedLng : null,
        usedNS: hit ? resolved.usedNS : null,
        exactUsedKey: hit ? resolved.exactUsedKey : null,
        text: result,
        children: frame.children,
      };
      if (state.stack.length) state.stack[state.stack.length - 1].children.push(node);
      else state.root = node;
    }
    return result;
  });

  shadow('resolve', function (...args) {
    const resolved = originalResolve.apply(this, args);
    const frame = state.stack[state.stack.length - 1];
    // only the first resolution decides the message; a debug-only follow-up probe (flat-key
    // warning) must not replace it
    if (frame && frame.resolved === undefined) frame.resolved = resolved;
    return resolved;
  });

  shadow('getResource', function (code, ns, resourceKey, opt) {
    if (state.stack.length) state.reads.push([code, ns, resourceKey]);
    return originalGetResource.call(this, code, ns, resourceKey, opt);
  });

  let result;
  try {
    result = i18n.t(key, options);
  } finally {
    for (const { name, had, descriptor } of saved) {
      if (had) Object.defineProperty(translator, name, descriptor);
      else delete translator[name];
    }
  }

  return { root: state.root, reads: state.reads, text: result };
}

export function createPreview(i18n, rows) {
  const translator = i18n.translator;

  const records = rows.map(({ id, key, options }) => ({ id, key, options, deps: new Set(), row: null }));

  const build = (record) => {
    const traced = traceCall(i18n, translator, record.key, record.options);
    record.deps = new Set(traced.reads.map(([lng, ns, resourceKey]) => candidateId(lng, ns, resourceKey)));
    return { id: record.id, text: traced.text, trace: traced.root };
  };

  const snapshot = () => records.map((record) => record.row);
  const refresh = (record) => {
    record.row = build(record);
    return record.row;
  };

  // resolve every row once, so the first edit already knows what each row read
  records.forEach(refresh);

  const edit = ({ lng, ns, key, value }) => {
    i18n.addResource(lng, ns, key, value);
    const touched = candidateId(lng, ns, key);
    const changed = [];
    records.forEach((record) => {
      // unchanged rows keep the very object the caller already holds
      if (!record.deps.has(touched)) return;
      refresh(record);
      changed.push(record.id);
    });
    return { changed, snapshot: snapshot() };
  };

  return { snapshot, edit };
}
