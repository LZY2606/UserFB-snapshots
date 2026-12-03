import { isString, makeString, getPathWithDefaults, deepFind, regexEscape } from './utils.js';
import keysFromSelector from './selector.js';
import Interpolator from './Interpolator.js';
import PartTreeError from './PartTreeError.js';

const hasOwn = (object, key) => Object.prototype.hasOwnProperty.call(object, key);

// A slot name is a caller-registered identifier, never markup: letters, digits, '_', '.' and '-'
const SLOT_NAME_REGEXP = /^[A-Za-z][A-Za-z0-9_.-]*$/;

const JSON_PRIMITIVE_TYPES = new Set(['string', 'number', 'boolean']);

const isPlainDescriptor = (value) =>
  value !== null &&
  (typeof value === 'function' || typeof value === 'object') &&
  !Array.isArray(value);

// Translation options in the t() options object are never mistaken for a component by the
// `slots: { name: component }` shorthand check: a template tag named like one of these is
// resolved from `slots` / `slotComponents` only.
const OPTION_KEYS = new Set([
  'defaultValue',
  'count',
  'ordinal',
  'context',
  'replace',
  'lng',
  'lngs',
  'fallbackLng',
  'ns',
  'keySeparator',
  'nsSeparator',
  'returnObjects',
  'returnDetails',
  'joinArrays',
  'postProcess',
  'applyPostProcessor',
  'interpolation',
  'slots',
  'slotComponents',
  'skipInterpolation',
  'nest',
  'missingInterpolationHandler',
  'missingKeyNoValueFallbackToKey',
]);

const isSlotShorthand = (opt, name) =>
  !OPTION_KEYS.has(name) && hasOwn(opt, name) && isPlainDescriptor(opt[name]);

// A value inside the `$t(key, { ... })` options, escaped for a JSON string. Same as Interpolator:
// an injected value can not end the string, so it can not add nesting options.
const escapeNestingOptionsValue = (value) =>
  makeString(value).replace(
    // eslint-disable-next-line no-control-regex
    /["'\\&<>\u0000-\u001f]/g,
    (c) => `\\u${c.charCodeAt(0).toString(16).padStart(4, '0')}`,
  );

const attachMeta = (node, meta) => {
  Object.defineProperty(node, '_meta', {
    value: meta,
    writable: true,
    configurable: true,
    enumerable: false,
  });
  return node;
};

const makeTextNode = (value, meta) => attachMeta({ node: 'text', value }, meta);

const readRange = (name, min, max, fail) => {
  const cleanMin = min === undefined ? 0 : min;
  const cleanMax = max === undefined ? Infinity : max;
  if (!Number.isInteger(cleanMin) || cleanMin < 0) {
    fail(`slot "${name}": min must be a non-negative integer`);
  }
  if (!(cleanMax === Infinity || (Number.isInteger(cleanMax) && cleanMax >= 0))) {
    fail(`slot "${name}": max must be a non-negative integer or Infinity`);
  }
  if (cleanMax < cleanMin) {
    fail(`slot "${name}": max (${cleanMax}) is smaller than min (${cleanMin})`);
  }
  return { min: cleanMin, max: cleanMax };
};

// The ways a caller can register a slot:
//   slots: { name: Component }                 the component itself (a function or an object)
//   slots: { name: { component: C, min, max } } a component with an occurrence range
//   slots: { name: { min, max } }               only a range; the component comes from slotComponents
//   slots: { name: true }                       use slotComponents[name]
//   slotComponents: { name: Component }         a component factory map (a reference, never called)
//   options[name] = Component                   shorthand when the name is no translation option
// A component is caller data: tParts() never calls it, it only puts the reference in the tree.
const normalizeSlotConfig = (raw, name, fallbackComponent, fail) => {
  if (raw === true || raw === undefined) {
    return { component: fallbackComponent, min: 0, max: Infinity };
  }
  if (typeof raw === 'function') {
    return { component: raw, min: 0, max: Infinity };
  }
  if (!isPlainDescriptor(raw)) {
    fail(`slot "${name}": the configuration must be a function or a plain object`);
  }
  const keys = Object.keys(raw);
  let component = fallbackComponent;
  if (hasOwn(raw, 'component')) {
    component = raw.component;
  } else if (hasOwn(raw, 'render')) {
    component = raw.render;
  } else if (keys.every((key) => key === 'min' || key === 'max')) {
    // a range only: the component comes from slotComponents (fallbackComponent)
  } else if (fallbackComponent === undefined) {
    // the object is itself the caller's component description (e.g. { href, label })
    component = raw;
  }
  return { component, ...readRange(name, raw.min, raw.max, fail) };
};

// The slot configuration the caller registered for a name, or null if it registered none.
const resolveRegisteredSlot = (opt, name, fail) => {
  if (opt.slots && hasOwn(opt.slots, name)) {
    const fallback =
      opt.slotComponents && hasOwn(opt.slotComponents, name)
        ? opt.slotComponents[name]
        : undefined;
    return normalizeSlotConfig(opt.slots[name], name, fallback, fail);
  }
  if (opt.slotComponents && hasOwn(opt.slotComponents, name)) {
    return normalizeSlotConfig(true, name, opt.slotComponents[name], fail);
  }
  if (isSlotShorthand(opt, name)) {
    const raw = opt[name];
    return typeof raw === 'function'
      ? normalizeSlotConfig(raw, name, undefined, fail)
      : { component: raw, ...readRange(name, raw?.min, raw?.max, fail) };
  }
  return null;
};

class PartTreeBuilder {
  constructor(translator, keys, options) {
    this.translator = translator;
    this.keys = keys;
    this.opt = options === undefined || options === null ? {} : { ...options };
    this.layers = [];
    this.seenSlots = Object.create(null);
    this.defaultVariables = translator.interpolator?.options?.interpolation?.defaultVariables;
  }

  fail(code, message, ctx, extra = {}) {
    throw new PartTreeError(code, message, {
      key: extra.key !== undefined ? extra.key : ctx?.key,
      ns: extra.ns !== undefined ? extra.ns : ctx?.ns,
      lng: extra.lng !== undefined ? extra.lng : ctx?.lng,
      position: extra.position !== undefined ? extra.position : ctx?.position,
      path: extra.path !== undefined ? extra.path : ctx?.path,
      slot: extra.slot !== undefined ? extra.slot : ctx?.slot,
    });
  }

  // Honours per-call interpolation options as t() does; the instance interpolator is reused when
  // the call does not override them.
  interpolationFor(opt) {
    const translator = this.translator;
    if (!opt.interpolation) return translator.interpolator;
    return new Interpolator(
      {
        ...translator.options,
        interpolation: { ...(translator.options.interpolation || {}), ...opt.interpolation },
      },
      translator.logger,
    );
  }

  interpolationData(opt) {
    const defaultVariables = this.defaultVariables;
    let data = opt.replace && !isString(opt.replace) ? opt.replace : opt;
    if (defaultVariables) data = { ...defaultVariables, ...data };
    return data;
  }

  // The data lookup + formatter step of Interpolator.handleFormat, with the "was a value found"
  // distinction that skipOnVariables needs. It does not escape and does not build instructions.
  interpolationValue(rawName, data, defaultData, interp, opt, lng) {
    const separator = interp.formatSeparator;
    let key = rawName;
    let formatName;
    if (rawName.includes(separator)) {
      const parts = rawName.split(separator);
      key = parts.shift().trim();
      formatName = parts.join(separator).trim();
    }
    let value = getPathWithDefaults(data, defaultData, key);
    if (value == null && interp.options?.ignoreJSONStructure !== false && isString(key)) {
      value = deepFind(data, key, interp.options?.keySeparator);
      if (value === undefined) value = deepFind(defaultData, key, interp.options?.keySeparator);
    }
    if (formatName !== undefined || interp.alwaysFormat) {
      value = interp.format(value, formatName, lng, {
        ...opt,
        ...data,
        interpolationkey: key,
      });
    }
    return { found: value !== undefined, value };
  }

  // Interpolation values and formatter results are opaque text. Only JSON-expressible primitives
  // are accepted: an object could smuggle structure or methods into the tree.
  opaqueText(value, what, ctx, position) {
    if (value === undefined || value === null) return '';
    const type = typeof value;
    if (JSON_PRIMITIVE_TYPES.has(type)) return makeString(value);
    this.fail(
      'invalid-value',
      `${what} must be a plain JSON value (string, number, boolean or null), got ${
        type === 'object' ? 'an object/array' : type
      }`,
      { ...ctx, position },
    );
    return '';
  }

  parseTemplate(template, ctx) {
    const interp = ctx.interp;
    const nodes = [];
    const stack = [];
    const currentChildren = () => (stack.length ? stack[stack.length - 1].node.children : nodes);
    const meta = () => ({ key: ctx.key, ns: ctx.ns, lng: ctx.lng, path: [...ctx.path] });

    const addText = (value, position) => {
      if (!value) return;
      const children = currentChildren();
      const last = children[children.length - 1];
      if (last && last.node === 'text') last.value += value;
      else children.push(makeTextNode(value, { ...meta(), position }));
    };
    const addNode = (node) => {
      if (node.node === 'text') addText(node.value, node._meta?.position);
      else currentChildren().push(node);
    };
    const appendNodes = (incoming) => incoming.forEach(addNode);

    const resolveSlot = (name, position) => {
      const fail = (message) =>
        this.fail('invalid-slot', message, { ...ctx, position, slot: name });
      const config = resolveRegisteredSlot(ctx.opt, name, fail);
      if (!config) {
        this.fail(
          'unknown-slot',
          `unknown slot "${name}": no slot with that name was registered for this call`,
          { ...ctx, position, slot: name },
        );
      }
      this.seenSlots[name] = (this.seenSlots[name] || 0) + 1;
      return config;
    };

    const parseTag = (position) => {
      const sliced = template.slice(position);
      const match = /^<(\/?)([A-Za-z][A-Za-z0-9_.-]*)([\s\S]*?)>/.exec(sliced);
      if (!match) return null;
      const [raw, closing, name, tail] = match;
      const attributes = tail.replace(/\/\s*$/, '').trim();
      if (attributes) {
        this.fail(
          'invalid-tag',
          `tag "<${closing ? '/' : ''}${name}>" can not carry attributes or other markup ("${attributes}")`,
          { ...ctx, position, slot: name },
        );
      }
      if (!SLOT_NAME_REGEXP.test(name)) {
        this.fail('invalid-tag', `invalid slot name "${name}"`, { ...ctx, position });
      }
      return {
        name,
        closing: closing === '/',
        selfClosing: /\/\s*>$/.test(raw),
        end: position + raw.length,
      };
    };

    // Literal text may contain '<' (math, arrows). A '<' that starts something shaped like a tag
    // but can not be parsed is reported, so a malformed tag can not silently become text.
    const looksLikeTagStart = (position) =>
      /^<\/?[A-Za-z][A-Za-z0-9_.-]*/.test(template.slice(position));

    // A `{{ ... }}` at this exact position, preferring the unescape form. Both are opaque text.
    const parseInterpolation = (position) => {
      const candidates = [];
      for (const regex of [interp.regexpUnescape, interp.regexp]) {
        const re = new RegExp(regex.source, 'g');
        re.lastIndex = position;
        const match = re.exec(template);
        if (match && match.index === position) candidates.push({ match, end: re.lastIndex });
      }
      if (!candidates.length) return null;
      return candidates.sort((a, b) => b.end - a.end)[0];
    };

    const parseNesting = (position) => {
      const re = new RegExp(interp.nestingRegexp.source, 'g');
      re.lastIndex = position;
      const match = re.exec(template);
      if (!match || match.index !== position) return null;
      return { match, end: re.lastIndex };
    };

    const processInterpolation = (token, position) => {
      if (ctx.skipInterpolation) {
        addText(token.raw, position);
        return;
      }
      const rawName = token.name.trim();
      const { found, value } = this.interpolationValue(
        rawName,
        ctx.data,
        ctx.defaultData,
        interp,
        ctx.opt,
        ctx.lng,
      );
      if (!found) {
        const missingHandler =
          ctx.opt.missingInterpolationHandler ||
          interp.options?.missingInterpolationHandler;
        if (typeof missingHandler === 'function') {
          const matchLike = Object.assign([token.raw, token.name], { index: position });
          const temp = missingHandler(template, matchLike, ctx.opt);
          addText(isString(temp) ? temp : '', position);
          return;
        }
        if (hasOwn(ctx.opt, rawName.split(interp.formatSeparator)[0].trim())) {
          return; // undefined becomes ''
        }
        if (interp.options?.interpolation?.skipOnVariables) {
          if (this.translator.logger?.debug) {
            this.translator.logger.warn(
              `missed to pass in variable ${rawName} for interpolating ${template}`,
            );
          }
          addText(token.raw, position);
          return;
        }
        this.translator.logger?.warn(
          `missed to pass in variable ${rawName} for interpolating ${template}`,
        );
        return;
      }
      addText(this.opaqueText(value, 'interpolation value', ctx, position), position);
    };

    // Splits `<key>{{ options}},<formatters>` like Interpolator.nest(); the options string is
    // interpolated with the same JSON escaping, so an injected value can not add options.
    const parseNestedToken = (inner) => {
      let formatters = [];
      let key = inner;
      const keyEndIndex = /{.*}/s.test(inner)
        ? inner.lastIndexOf('}') + 1
        : inner.indexOf(interp.formatSeparator);
      if (keyEndIndex !== -1) {
        formatters = inner
          .slice(keyEndIndex)
          .split(interp.formatSeparator)
          .map((part) => part.trim())
          .filter(Boolean);
        key = inner.slice(0, keyEndIndex);
      }
      key = key.trim();
      const inherited =
        ctx.opt.replace && !isString(ctx.opt.replace)
          ? { ...ctx.opt.replace }
          : { ...ctx.opt };
      inherited.applyPostProcessor = false;
      delete inherited.defaultValue;

      const sep = interp.nestingOptionsSeparator;
      if (!key.includes(sep)) {
        return { key, options: inherited, formatters, failed: false };
      }
      const split = key.split(new RegExp(`${regexEscape(sep)}[ ]*{`));
      if (split.length < 2) return { key, options: inherited, formatters, failed: false };

      const head = split[0];
      const templateOptions = `{${split[1]}`;
      let optionsString;
      const parse = (escape) => {
        optionsString = interp.interpolate(
          templateOptions,
          inherited,
          ctx.lng,
          ctx.opt,
          escape,
        );
        const single = optionsString.match(/'/g);
        const double = optionsString.match(/"/g);
        if (
          ((single?.length ?? 0) % 2 === 0 && !double) ||
          (double?.length ?? 0) % 2 !== 0
        ) {
          optionsString = optionsString.replace(/'/g, '"');
        }
        return JSON.parse(optionsString);
      };
      try {
        const parsed = parse(escapeNestingOptionsValue);
        const merged = { ...inherited, ...parsed };
        if (merged.defaultValue && String(merged.defaultValue).includes(interp.prefixText)) {
          delete merged.defaultValue;
        }
        return { key: head, options: merged, formatters, failed: false };
      } catch (error) {
        this.translator.logger?.warn(
          `failed parsing options string in nesting for key ${head}`,
          error,
        );
        return {
          key: `${head}${sep}${optionsString}`,
          options: inherited,
          formatters,
          failed: true,
        };
      }
    };

    const processNesting = (parsed, position) => {
      if (parsed.formatters.length) {
        this.fail(
          'unsupported-feature',
          'formatters on a nested translation are not supported by tParts(); format the nested values where they are defined instead',
          { ...ctx, position },
        );
      }
      // Same recursion guard as t(): nesting the same key into itself is stopped (unless a context
      // changes the lookup).
      if (
        isString(parsed.key) &&
        parsed.key === ctx.key &&
        !parsed.options.context
      ) {
        this.translator.logger?.warn(
          `It seems you are nesting recursively key: ${parsed.key} in key: ${ctx.key}`,
        );
        return [];
      }
      const nested = this.buildLayer(parsed.key, parsed.options, {
        ...ctx,
        path: [...ctx.path, parsed.key],
        depth: ctx.depth + 1,
      });
      return nested.nodes;
    };

    let position = 0;
    let textStart = 0;
    const flushText = (end) => {
      if (end > textStart) addText(template.slice(textStart, end), textStart);
    };

    while (position < template.length) {
      const char = template[position];
      const startsInterpolation = template.startsWith(interp.prefixText, position);
      const startsNesting = template.startsWith(interp.nestingPrefixText, position);

      if (char === '<' || startsInterpolation || startsNesting) {
        let handled = false;

        if (char === '<') {
          const tag = parseTag(position);
          if (tag) {
            flushText(position);
            handled = true;
            if (tag.closing) {
              if (!stack.length) {
                this.fail(
                  'unpaired-tag',
                  `closing tag "</${tag.name}>" has no open tag in the same message`,
                  { ...ctx, position, slot: tag.name },
                );
              }
              const open = stack.pop();
              if (open.name !== tag.name) {
                this.fail(
                  'unpaired-tag',
                  `closing tag "</${tag.name}>" does not match the open tag "<${open.name}>"`,
                  { ...ctx, position, slot: tag.name },
                );
              }
            } else {
              const config = resolveSlot(tag.name, position);
              const node = attachMeta(
                { node: 'slot', slot: tag.name, component: config.component, children: [] },
                { ...meta(), position },
              );
              currentChildren().push(node);
              if (!tag.selfClosing) stack.push({ name: tag.name, node, position });
            }
            position = tag.end;
            textStart = position;
          } else if (looksLikeTagStart(position)) {
            this.fail(
              'invalid-tag',
              `"${template.slice(position, Math.min(template.length, position + 32))}" is not a valid slot tag; tags are "<name>" and "</name>" and take no attributes`,
              { ...ctx, position },
            );
          }
        }

        if (!handled && startsNesting) {
          const token = parseNesting(position);
          if (token) {
            const parsed = parseNestedToken(token.match[1]);
            if (!parsed.failed) {
              // A nested translation wins over an interpolation that starts inside it, as t()
              // interpolates first and nests afterwards. Its own tokens are resolved there.
              flushText(position);
              handled = true;
              appendNodes(processNesting(parsed, position));
              position = token.end;
              textStart = position;
            }
            // A nesting token whose options do not parse stays literal text, exactly as t():
            // interpolation may still run inside it, but no new nesting is parsed there.
          }
        }

        if (!handled && startsInterpolation && !ctx.skipInterpolation) {
          const token = parseInterpolation(position);
          if (token) {
            flushText(position);
            handled = true;
            processInterpolation({ raw: token.match[0], name: token.match[1] }, position);
            position = token.end;
            textStart = position;
          }
        }

        if (!handled) {
          position += 1; // a literal '<' or an unmatched prefix stays text
          continue;
        }
        continue;
      }
      position += 1;
    }
    flushText(template.length);

    if (stack.length) {
      const open = stack[stack.length - 1];
      this.fail(
        'unpaired-tag',
        `open tag "<${open.name}>" is not closed in the same message`,
        { ...ctx, position: open.position, slot: open.name },
      );
    }
    return nodes;
  }

  buildLayer(keys, opt, parentCtx = {}) {
    const translator = this.translator;
    if (keys == null) return { nodes: [], layer: null };

    let allKeys = keys;
    if (typeof allKeys === 'function') {
      allKeys = keysFromSelector(allKeys, { ...translator.options, ...opt });
    }
    if (!Array.isArray(allKeys)) allKeys = [String(allKeys)];
    allKeys = allKeys.map((key) =>
      typeof key === 'function'
        ? keysFromSelector(key, { ...translator.options, ...opt })
        : String(key),
    );

    const { key: extractedKey, namespaces } = translator.extractFromKey(
      allKeys[allKeys.length - 1],
      opt,
    );
    const namespace = namespaces[namespaces.length - 1];
    const lng = opt.lng || translator.language;
    const path = parentCtx.path || [extractedKey];

    if (isString(lng) && lng.toLowerCase() === 'cimode') {
      let nsSeparator =
        opt.nsSeparator !== undefined ? opt.nsSeparator : translator.options.nsSeparator;
      if (nsSeparator === undefined) nsSeparator = ':';
      const appendNamespace =
        opt.appendNamespaceToCIMode || translator.options.appendNamespaceToCIMode;
      const record = {
        key: extractedKey,
        exactKey: extractedKey,
        lng,
        ns: namespace,
        path: [...path],
      };
      this.layers.push(record);
      const node = makeTextNode(
        appendNamespace ? `${namespace}${nsSeparator}${extractedKey}` : extractedKey,
        { key: extractedKey, ns: namespace, lng, path: [...path], position: 0 },
      );
      return { nodes: [node], layer: record };
    }

    const resolved = translator.resolve(allKeys, opt);
    const resUsedKey = resolved?.usedKey || extractedKey;
    const resExactUsedKey = resolved?.exactUsedKey || extractedKey;
    const usedLng = resolved?.usedLng || lng;
    const usedNS = resolved?.usedNS || namespace;
    const record = {
      key: resUsedKey,
      exactKey: resExactUsedKey,
      lng: resolved?.usedLng,
      ns: resolved?.usedNS,
      path: [...path],
    };
    this.layers.push(record);

    const interp = this.interpolationFor(opt);
    const data = this.interpolationData(opt);

    let res = resolved?.res;
    if (res !== null && typeof res === 'object' && !isString(res)) {
      const joinArrays =
        opt.joinArrays !== undefined ? opt.joinArrays : translator.options.joinArrays;
      if (Array.isArray(res) && isString(joinArrays)) {
        res = res.join(joinArrays);
      } else {
        this.fail(
          'unsupported-value',
          'tParts() does not support resources that are objects or arrays; it returns text and slot nodes',
          { key: resUsedKey, ns: usedNS, lng: usedLng, path: [...path], position: 0 },
        );
      }
    }

    let usedKey = false;
    let usedDefault = false;
    const hasDefaultValue = translator.constructor.hasDefaultValue(opt);
    const needsPluralHandling = opt.count !== undefined && !isString(opt.count);
    const sep = translator.options.pluralSeparator;
    const pluralSuffix = needsPluralHandling
      ? translator.pluralResolver.getSuffix(lng, opt.count, opt)
      : '';
    const pluralSuffixOrdinalFallback =
      opt.ordinal && needsPluralHandling
        ? translator.pluralResolver.getSuffix(lng, opt.count, { ordinal: false })
        : '';
    const otherDefaultValue =
      opt.defaultValue ??
      (needsPluralHandling
        ? opt[`defaultValue${opt.ordinal ? `${sep}ordinal${sep}` : sep}other`]
        : undefined);
    const countDefaultValue =
      opt[`defaultValue${pluralSuffix}`] ??
      opt[`defaultValue${pluralSuffixOrdinalFallback}`] ??
      otherDefaultValue;
    const isZeroCount = opt.count === 0 || (typeof opt.count === 'bigint' && !opt.count);
    const defaultValue =
      (needsPluralHandling && isZeroCount ? opt[`defaultValue${sep}zero`] : undefined) ??
      countDefaultValue;

    if (!translator.isValidLookup(res) && hasDefaultValue) {
      usedDefault = true;
      res = defaultValue;
    }
    if (!translator.isValidLookup(res) && !(usedDefault && res === '')) {
      usedKey = true;
      res = extractedKey;
    }

    if (usedKey) {
      let nsSeparator =
        opt.nsSeparator !== undefined ? opt.nsSeparator : translator.options.nsSeparator;
      if (nsSeparator === undefined) nsSeparator = ':';
      if (translator.options.appendNamespaceToMissingKey) {
        res = `${namespace}${nsSeparator}${extractedKey}`;
      }
      if (typeof translator.options.parseMissingKeyHandler === 'function') {
        res = translator.options.parseMissingKeyHandler(
          translator.options.appendNamespaceToMissingKey
            ? `${namespace}${nsSeparator}${extractedKey}`
            : extractedKey,
          usedDefault ? res : undefined,
          opt,
        );
      }
    }

    if (!isString(res)) res = makeString(res);

    // Mirror t(): a nested lookup with no explicit lng stays on the language that resolved the
    // outer message, so nested fallbacks do not drift.
    if (!opt.lng && resolved?.res) opt.lng = translator.language || resolved.usedLng;

    const ctx = {
      key: resUsedKey,
      ns: usedNS,
      lng: resolved?.usedLng || lng,
      path: [...path],
      opt,
      interp,
      data,
      defaultData: this.defaultVariables || {},
      skipInterpolation: !!opt.skipInterpolation,
      depth: parentCtx.depth || 0,
    };
    const nodes = this.parseTemplate(res, ctx);
    return { nodes, layer: record };
  }

  readConfiguredSlot(name, fail) {
    return resolveRegisteredSlot(this.opt, name, fail);
  }

  // Slot occurrence ranges are checked on the synthesized tree, across nesting layers (an inner
  // layer can contribute its own slots but can not close the outer message's tags).
  checkSlotCounts(rootNodes) {
    const names = new Set(Object.keys(this.opt.slots || {}));
    Object.keys(this.seenSlots).forEach((name) => names.add(name));
    Object.keys(this.opt).forEach((name) => {
      if (isSlotShorthand(this.opt, name)) names.add(name);
    });

    const counts = Object.create(null);
    const firstMeta = Object.create(null);
    const collect = (nodes) => {
      nodes.forEach((node) => {
        if (node.node !== 'slot') return;
        counts[node.slot] = (counts[node.slot] || 0) + 1;
        if (!firstMeta[node.slot]) firstMeta[node.slot] = node._meta;
        collect(node.children);
      });
    };
    collect(rootNodes);

    names.forEach((name) => {
      const config = this.readConfiguredSlot(name, (message) => {
        throw new PartTreeError('invalid-slot', message, { slot: name });
      });
      if (!config) return;
      const count = counts[name] || 0;
      if (count < config.min) {
        throw new PartTreeError(
          'slot-count',
          `slot "${name}" occurs ${count} time(s) but its minimum is ${config.min}`,
          {
            key: firstMeta[name]?.key ?? this.rootKey,
            ns: firstMeta[name]?.ns,
            lng: firstMeta[name]?.lng ?? this.rootLng,
            position: firstMeta[name]?.position ?? 0,
            path: firstMeta[name]?.path ?? [this.rootKey],
            slot: name,
          },
        );
      }
      if (count > config.max) {
        // point at the first occurrence that is over the maximum
        const offenders = [];
        const gather = (nodes) => {
          nodes.forEach((node) => {
            if (node.node !== 'slot') return;
            if (node.slot === name) offenders.push(node);
            gather(node.children);
          });
        };
        gather(rootNodes);
        const offender = offenders[config.max] || offenders[offenders.length - 1];
        throw new PartTreeError(
          'slot-count',
          `slot "${name}" occurs ${count} time(s) but its maximum is ${config.max}`,
          {
            key: offender?._meta?.key ?? this.rootKey,
            ns: offender?._meta?.ns,
            lng: offender?._meta?.lng ?? this.rootLng,
            position: offender?._meta?.position ?? 0,
            path: offender?._meta?.path ?? [this.rootKey],
            slot: name,
          },
        );
      }
    });
  }

  run() {
    const result = this.buildLayer(this.keys, this.opt, { path: undefined, depth: 0 });
    if (!result.layer) return [];
    this.rootKey = result.layer.key;
    this.rootLng = result.layer.lng;
    this.checkSlotCounts(result.nodes);

    const parts = result.nodes;
    Object.defineProperties(parts, {
      parts: { value: parts, enumerable: false },
      key: { value: result.layer.key, enumerable: false },
      exactKey: { value: result.layer.exactKey, enumerable: false },
      lng: { value: result.layer.lng, enumerable: false },
      ns: { value: result.layer.ns, enumerable: false },
      layers: { value: this.layers, enumerable: false },
    });
    return parts;
  }
}

export const buildPartTree = (translator, keys, options) =>
  new PartTreeBuilder(translator, keys, options).run();

export default buildPartTree;
