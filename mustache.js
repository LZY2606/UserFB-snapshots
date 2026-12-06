/*!
 * mustache.js - Logic-less {{mustache}} templates with JavaScript
 * http://github.com/janl/mustache.js
 */

var objectToString = Object.prototype.toString;
var isArray = Array.isArray || function isArrayPolyfill (object) {
  return objectToString.call(object) === '[object Array]';
};

function isFunction (object) {
  return typeof object === 'function';
}

/**
 * More correct typeof string handling array
 * which normally returns typeof 'object'
 */
function typeStr (obj) {
  return isArray(obj) ? 'array' : typeof obj;
}

function escapeRegExp (string) {
  return string.replace(/[\-\[\]{}()*+?.,\\\^$|#\s]/g, '\\$&');
}

/**
 * Null safe way of checking whether or not an object,
 * including its prototype, has a given property
 */
function hasProperty (obj, propName) {
  return obj != null && typeof obj === 'object' && (propName in obj);
}

/**
 * Safe way of detecting whether or not the given thing is a primitive and
 * whether it has the given property
 */
function primitiveHasOwnProperty (primitive, propName) {
  return (
    primitive != null
    && typeof primitive !== 'object'
    && primitive.hasOwnProperty
    && primitive.hasOwnProperty(propName)
  );
}

// Workaround for https://issues.apache.org/jira/browse/COUCHDB-577
// See https://github.com/janl/mustache.js/issues/189
var regExpTest = RegExp.prototype.test;
function testRegExp (re, string) {
  return regExpTest.call(re, string);
}

var nonSpaceRe = /\S/;
function isWhitespace (string) {
  return !testRegExp(nonSpaceRe, string);
}

var entityMap = {
  '&': '&amp;',
  '<': '&lt;',
  '>': '&gt;',
  '"': '&quot;',
  "'": '&#39;',
  '/': '&#x2F;',
  '`': '&#x60;',
  '=': '&#x3D;'
};

function escapeHtml (string) {
  return String(string).replace(/[&<>"'`=\/]/g, function fromEntityMap (s) {
    return entityMap[s];
  });
}

var whiteRe = /\s*/;
var spaceRe = /\s+/;
var equalsRe = /\s*=/;
var curlyRe = /\s*\}/;
var tagRe = /#|\^|\/|>|\{|&|=|!/;

/**
 * Breaks up the given `template` string into a tree of tokens. If the `tags`
 * argument is given here it must be an array with two string values: the
 * opening and closing tags used in the template (e.g. [ "<%", "%>" ]). Of
 * course, the default is to use mustaches (i.e. mustache.tags).
 *
 * A token is an array with at least 4 elements. The first element is the
 * mustache symbol that was used inside the tag, e.g. "#" or "&". If the tag
 * did not contain a symbol (i.e. {{myValue}}) this element is "name". For
 * all text that appears outside a symbol this element is "text".
 *
 * The second element of a token is its "value". For mustache tags this is
 * whatever else was inside the tag besides the opening symbol. For text tokens
 * this is the text itself.
 *
 * The third and fourth elements of the token are the start and end indices,
 * respectively, of the token in the original template.
 *
 * Tokens that are the root node of a subtree contain two more elements: 1) an
 * array of tokens in the subtree and 2) the index in the original template at
 * which the closing tag for that section begins.
 *
 * Tokens for partials also contain two more elements: 1) a string value of
 * indendation prior to that tag and 2) the index of that tag on that line -
 * eg a value of 2 indicates the partial is the third tag on this line.
 */
function parseTemplate (template, tags) {
  if (!template)
    return [];
  var lineHasNonSpace = false;
  var sections = [];     // Stack to hold section tokens
  var tokens = [];       // Buffer to hold the tokens
  var spaces = [];       // Indices of whitespace tokens on the current line
  var hasTag = false;    // Is there a {{tag}} on the current line?
  var nonSpace = false;  // Is there a non-space char on the current line?
  var indentation = '';  // Tracks indentation for tags that use it
  var tagIndex = 0;      // Stores a count of number of tags encountered on a line

  // Strips all whitespace tokens array for the current line
  // if there was a {{#tag}} on it and otherwise only space.
  function stripSpace () {
    if (hasTag && !nonSpace) {
      while (spaces.length)
        delete tokens[spaces.pop()];
    } else {
      spaces = [];
    }

    hasTag = false;
    nonSpace = false;
  }

  var openingTagRe, closingTagRe, closingCurlyRe;
  function compileTags (tagsToCompile) {
    if (typeof tagsToCompile === 'string')
      tagsToCompile = tagsToCompile.split(spaceRe, 2);

    if (!isArray(tagsToCompile) || tagsToCompile.length !== 2)
      throw new Error('Invalid tags: ' + tagsToCompile);

    openingTagRe = new RegExp(escapeRegExp(tagsToCompile[0]) + '\\s*');
    closingTagRe = new RegExp('\\s*' + escapeRegExp(tagsToCompile[1]));
    closingCurlyRe = new RegExp('\\s*' + escapeRegExp('}' + tagsToCompile[1]));
  }

  compileTags(tags || mustache.tags);

  var scanner = new Scanner(template);

  var start, type, value, chr, token, openSection;
  while (!scanner.eos()) {
    start = scanner.pos;

    // Match any text between tags.
    value = scanner.scanUntil(openingTagRe);

    if (value) {
      for (var i = 0, valueLength = value.length; i < valueLength; ++i) {
        chr = value.charAt(i);

        if (isWhitespace(chr)) {
          spaces.push(tokens.length);
          indentation += chr;
        } else {
          nonSpace = true;
          lineHasNonSpace = true;
          indentation += ' ';
        }

        tokens.push([ 'text', chr, start, start + 1 ]);
        start += 1;

        // Check for whitespace on the current line.
        if (chr === '\n') {
          stripSpace();
          indentation = '';
          tagIndex = 0;
          lineHasNonSpace = false;
        }
      }
    }

    // Match the opening tag.
    if (!scanner.scan(openingTagRe))
      break;

    hasTag = true;

    // Get the tag type.
    type = scanner.scan(tagRe) || 'name';
    scanner.scan(whiteRe);

    // Get the tag value.
    if (type === '=') {
      value = scanner.scanUntil(equalsRe);
      scanner.scan(equalsRe);
      scanner.scanUntil(closingTagRe);
    } else if (type === '{') {
      value = scanner.scanUntil(closingCurlyRe);
      scanner.scan(curlyRe);
      scanner.scanUntil(closingTagRe);
      type = '&';
    } else {
      value = scanner.scanUntil(closingTagRe);
    }

    // Match the closing tag.
    if (!scanner.scan(closingTagRe))
      throw new Error('Unclosed tag at ' + scanner.pos);

    if (type == '>') {
      token = [ type, value, start, scanner.pos, indentation, tagIndex, lineHasNonSpace ];
    } else {
      token = [ type, value, start, scanner.pos ];
    }
    tagIndex++;
    tokens.push(token);

    if (type === '#' || type === '^') {
      sections.push(token);
    } else if (type === '/') {
      // Check section nesting.
      openSection = sections.pop();

      if (!openSection)
        throw new Error('Unopened section "' + value + '" at ' + start);

      if (openSection[1] !== value)
        throw new Error('Unclosed section "' + openSection[1] + '" at ' + start);
    } else if (type === 'name' || type === '{' || type === '&') {
      nonSpace = true;
    } else if (type === '=') {
      // Set the tags for the next time around.
      compileTags(value);
    }
  }

  stripSpace();

  // Make sure there are no open sections when we're done.
  openSection = sections.pop();

  if (openSection)
    throw new Error('Unclosed section "' + openSection[1] + '" at ' + scanner.pos);

  return nestTokens(squashTokens(tokens));
}

/**
 * Combines the values of consecutive text tokens in the given `tokens` array
 * to a single token.
 */
function squashTokens (tokens) {
  var squashedTokens = [];

  var token, lastToken;
  for (var i = 0, numTokens = tokens.length; i < numTokens; ++i) {
    token = tokens[i];

    if (token) {
      if (token[0] === 'text' && lastToken && lastToken[0] === 'text') {
        lastToken[1] += token[1];
        lastToken[3] = token[3];
      } else {
        squashedTokens.push(token);
        lastToken = token;
      }
    }
  }

  return squashedTokens;
}

/**
 * Forms the given array of `tokens` into a nested tree structure where
 * tokens that represent a section have two additional items: 1) an array of
 * all tokens that appear in that section and 2) the index in the original
 * template that represents the end of that section.
 */
function nestTokens (tokens) {
  var nestedTokens = [];
  var collector = nestedTokens;
  var sections = [];

  var token, section;
  for (var i = 0, numTokens = tokens.length; i < numTokens; ++i) {
    token = tokens[i];

    switch (token[0]) {
      case '#':
      case '^':
        collector.push(token);
        sections.push(token);
        collector = token[4] = [];
        break;
      case '/':
        section = sections.pop();
        section[5] = token[2];
        collector = sections.length > 0 ? sections[sections.length - 1][4] : nestedTokens;
        break;
      default:
        collector.push(token);
    }
  }

  return nestedTokens;
}

/**
 * A simple string scanner that is used by the template parser to find
 * tokens in template strings.
 */
function Scanner (string) {
  this.string = string;
  this.tail = string;
  this.pos = 0;
}

/**
 * Returns `true` if the tail is empty (end of string).
 */
Scanner.prototype.eos = function eos () {
  return this.tail === '';
};

/**
 * Tries to match the given regular expression at the current position.
 * Returns the matched text if it can match, the empty string otherwise.
 */
Scanner.prototype.scan = function scan (re) {
  var match = this.tail.match(re);

  if (!match || match.index !== 0)
    return '';

  var string = match[0];

  this.tail = this.tail.substring(string.length);
  this.pos += string.length;

  return string;
};

/**
 * Skips all text until the given regular expression can be matched. Returns
 * the skipped string, which is the entire tail if no match can be made.
 */
Scanner.prototype.scanUntil = function scanUntil (re) {
  var index = this.tail.search(re), match;

  switch (index) {
    case -1:
      match = this.tail;
      this.tail = '';
      break;
    case 0:
      match = '';
      break;
    default:
      match = this.tail.substring(0, index);
      this.tail = this.tail.substring(index);
  }

  this.pos += match.length;

  return match;
};

/**
 * Represents a rendering context by wrapping a view object and
 * maintaining a reference to the parent context.
 */
function Context (view, parentContext) {
  this.view = view;
  this.cache = { '.': this.view };
  this.parent = parentContext;
}

/**
 * Creates a new context using the given view with this context
 * as the parent.
 */
Context.prototype.push = function push (view) {
  return new Context(view, this);
};

/**
 * Returns the value of the given name in this context, traversing
 * up the context hierarchy if the value is absent in this context's view.
 */
Context.prototype.lookup = function lookup (name) {
  var cache = this.cache;

  var value;
  if (cache.hasOwnProperty(name)) {
    value = cache[name];
  } else {
    var context = this, intermediateValue, names, index, lookupHit = false;

    while (context) {
      if (name.indexOf('.') > 0) {
        intermediateValue = context.view;
        names = name.split('.');
        index = 0;

        /**
         * Using the dot notion path in `name`, we descend through the
         * nested objects.
         *
         * To be certain that the lookup has been successful, we have to
         * check if the last object in the path actually has the property
         * we are looking for. We store the result in `lookupHit`.
         *
         * This is specially necessary for when the value has been set to
         * `undefined` and we want to avoid looking up parent contexts.
         *
         * In the case where dot notation is used, we consider the lookup
         * to be successful even if the last "object" in the path is
         * not actually an object but a primitive (e.g., a string, or an
         * integer), because it is sometimes useful to access a property
         * of an autoboxed primitive, such as the length of a string.
         **/
        while (intermediateValue != null && index < names.length) {
          if (index === names.length - 1)
            lookupHit = (
              hasProperty(intermediateValue, names[index])
              || primitiveHasOwnProperty(intermediateValue, names[index])
            );

          intermediateValue = intermediateValue[names[index++]];
        }
      } else {
        intermediateValue = context.view[name];

        /**
         * Only checking against `hasProperty`, which always returns `false` if
         * `context.view` is not an object. Deliberately omitting the check
         * against `primitiveHasOwnProperty` if dot notation is not used.
         *
         * Consider this example:
         * ```
         * Mustache.render("The length of a football field is {{#length}}{{length}}{{/length}}.", {length: "100 yards"})
         * ```
         *
         * If we were to check also against `primitiveHasOwnProperty`, as we do
         * in the dot notation case, then render call would return:
         *
         * "The length of a football field is 9."
         *
         * rather than the expected:
         *
         * "The length of a football field is 100 yards."
         **/
        lookupHit = hasProperty(context.view, name);
      }

      if (lookupHit) {
        value = intermediateValue;
        break;
      }

      context = context.parent;
    }

    cache[name] = value;
  }

  if (isFunction(value))
    value = value.call(this.view);

  return value;
};

/**
 * A Writer knows how to take a stream of tokens and render them to a
 * string, given a context. It also maintains a cache of templates to
 * avoid the need to parse the same template twice.
 */
function Writer () {
  this.templateCache = {
    _cache: {},
    set: function set (key, value) {
      this._cache[key] = value;
    },
    get: function get (key) {
      return this._cache[key];
    },
    clear: function clear () {
      this._cache = {};
    }
  };
}

/**
 * Clears all cached templates in this writer.
 */
Writer.prototype.clearCache = function clearCache () {
  if (typeof this.templateCache !== 'undefined') {
    this.templateCache.clear();
  }
};

/**
 * Parses and caches the given `template` according to the given `tags` or
 * `mustache.tags` if `tags` is omitted,  and returns the array of tokens
 * that is generated from the parse.
 */
Writer.prototype.parse = function parse (template, tags) {
  var cache = this.templateCache;
  var cacheKey = template + ':' + (tags || mustache.tags).join(':');
  var isCacheEnabled = typeof cache !== 'undefined';
  var tokens = isCacheEnabled ? cache.get(cacheKey) : undefined;

  if (tokens == undefined) {
    tokens = parseTemplate(template, tags);
    isCacheEnabled && cache.set(cacheKey, tokens);
  }
  return tokens;
};

/**
 * High-level method that is used to render the given `template` with
 * the given `view`.
 *
 * The optional `partials` argument may be an object that contains the
 * names and templates of partials that are used in the template. It may
 * also be a function that is used to load partial templates on the fly
 * that takes a single argument: the name of the partial.
 *
 * If the optional `config` argument is given here, then it should be an
 * object with a `tags` attribute or an `escape` attribute or both.
 * If an array is passed, then it will be interpreted the same way as
 * a `tags` attribute on a `config` object.
 *
 * The `tags` attribute of a `config` object must be an array with two
 * string values: the opening and closing tags used in the template (e.g.
 * [ "<%", "%>" ]). The default is to mustache.tags.
 *
 * The `escape` attribute of a `config` object must be a function which
 * accepts a string as input and outputs a safely escaped string.
 * If an `escape` function is not provided, then an HTML-safe string
 * escaping function is used as the default.
 */
Writer.prototype.render = function render (template, view, partials, config) {
  var tags = this.getConfigTags(config);
  var tokens = this.parse(template, tags);
  var context = (view instanceof Context) ? view : new Context(view, undefined);
  return this.renderTokens(tokens, context, partials, template, config);
};

/**
 * Low-level method that renders the given array of `tokens` using
 * the given `context` and `partials`.
 *
 * Note: The `originalTemplate` is only ever used to extract the portion
 * of the original template that was contained in a higher-order section.
 * If the template doesn't use higher-order sections, this argument may
 * be omitted.
 */
Writer.prototype.renderTokens = function renderTokens (tokens, context, partials, originalTemplate, config) {
  var buffer = '';

  var token, symbol, value;
  for (var i = 0, numTokens = tokens.length; i < numTokens; ++i) {
    value = undefined;
    token = tokens[i];
    symbol = token[0];

    if (symbol === '#') value = this.renderSection(token, context, partials, originalTemplate, config);
    else if (symbol === '^') value = this.renderInverted(token, context, partials, originalTemplate, config);
    else if (symbol === '>') value = this.renderPartial(token, context, partials, config);
    else if (symbol === '&') value = this.unescapedValue(token, context);
    else if (symbol === 'name') value = this.escapedValue(token, context, config);
    else if (symbol === 'text') value = this.rawValue(token);

    if (value !== undefined)
      buffer += value;
  }

  return buffer;
};

Writer.prototype.renderSection = function renderSection (token, context, partials, originalTemplate, config) {
  var self = this;
  var buffer = '';
  var value = context.lookup(token[1]);

  // This function is used to render an arbitrary template
  // in the current context by higher-order sections.
  function subRender (template) {
    return self.render(template, context, partials, config);
  }

  if (!value) return;

  if (isArray(value)) {
    for (var j = 0, valueLength = value.length; j < valueLength; ++j) {
      buffer += this.renderTokens(token[4], context.push(value[j]), partials, originalTemplate, config);
    }
  } else if (typeof value === 'object' || typeof value === 'string' || typeof value === 'number') {
    buffer += this.renderTokens(token[4], context.push(value), partials, originalTemplate, config);
  } else if (isFunction(value)) {
    if (typeof originalTemplate !== 'string')
      throw new Error('Cannot use higher-order sections without the original template');

    // Extract the portion of the original template that the section contains.
    value = value.call(context.view, originalTemplate.slice(token[3], token[5]), subRender);

    if (value != null)
      buffer += value;
  } else {
    buffer += this.renderTokens(token[4], context, partials, originalTemplate, config);
  }
  return buffer;
};

Writer.prototype.renderInverted = function renderInverted (token, context, partials, originalTemplate, config) {
  var value = context.lookup(token[1]);

  // Use JavaScript's definition of falsy. Include empty arrays.
  // See https://github.com/janl/mustache.js/issues/186
  if (!value || (isArray(value) && value.length === 0))
    return this.renderTokens(token[4], context, partials, originalTemplate, config);
};

Writer.prototype.indentPartial = function indentPartial (partial, indentation, lineHasNonSpace) {
  var filteredIndentation = indentation.replace(/[^ \t]/g, '');
  var partialByNl = partial.split('\n');
  for (var i = 0; i < partialByNl.length; i++) {
    if (partialByNl[i].length && (i > 0 || !lineHasNonSpace)) {
      partialByNl[i] = filteredIndentation + partialByNl[i];
    }
  }
  return partialByNl.join('\n');
};

Writer.prototype.renderPartial = function renderPartial (token, context, partials, config) {
  if (!partials) return;
  var tags = this.getConfigTags(config);

  var value = isFunction(partials) ? partials(token[1]) : partials[token[1]];
  if (value != null) {
    var lineHasNonSpace = token[6];
    var tagIndex = token[5];
    var indentation = token[4];
    var indentedValue = value;
    if (tagIndex == 0 && indentation) {
      indentedValue = this.indentPartial(value, indentation, lineHasNonSpace);
    }
    var tokens = this.parse(indentedValue, tags);
    return this.renderTokens(tokens, context, partials, indentedValue, config);
  }
};

Writer.prototype.unescapedValue = function unescapedValue (token, context) {
  var value = context.lookup(token[1]);
  if (value != null)
    return value;
};

Writer.prototype.escapedValue = function escapedValue (token, context, config) {
  var escape = this.getConfigEscape(config) || mustache.escape;
  var value = context.lookup(token[1]);
  if (value != null)
    return (typeof value === 'number' && escape === mustache.escape) ? String(value) : escape(value);
};

Writer.prototype.rawValue = function rawValue (token) {
  return token[1];
};

Writer.prototype.getConfigTags = function getConfigTags (config) {
  if (isArray(config)) {
    return config;
  }
  else if (config && typeof config === 'object') {
    return config.tags;
  }
  else {
    return undefined;
  }
};

Writer.prototype.getConfigEscape = function getConfigEscape (config) {
  if (config && typeof config === 'object' && !isArray(config)) {
    return config.escape;
  }
  else {
    return undefined;
  }
};

/* ---------------------------------------------------------------------------
 * Incremental render tracing support
 *
 * renderTrace() renders a template with the exact same escaping, section,
 * inverted-section and partial rules as Writer#render, but additionally
 * records, for every piece of produced output, which parsed template token
 * produced it, which data paths (as actually resolved) were read, and the
 * UTF-16 interval it occupies in the rendered text.
 * ------------------------------------------------------------------------- */

var TRACE_VERSION = 1;

function traceError (code, message, extra) {
  var error = new Error(message);
  error.code = code;
  if (extra) {
    for (var key in extra) {
      if (extra.hasOwnProperty(key)) error[key] = extra[key];
    }
  }
  return error;
}

function copyPath (path) {
  return path ? path.slice() : [];
}

function pathIsPrefix (prefix, path) {
  if (!prefix || !path || prefix.length > path.length) return false;
  for (var i = 0; i < prefix.length; ++i) {
    if (String(prefix[i]) !== String(path[i])) return false;
  }
  return true;
}

function pathsTouch (a, b) {
  return pathIsPrefix(a, b) || pathIsPrefix(b, a);
}

function splitChangedPath (path) {
  if (isArray(path)) {
    return path.map(function (part) {
      return typeof part === 'number' ? part : String(part);
    });
  }
  if (typeof path === 'string') {
    if (path === '') return [];
    return path.split('.');
  }
  throw traceError('TRACE_INVALID_PATHS',
    'changedPaths entries must be arrays of keys/indices or dot separated strings');
}

function normalizeChangedPaths (paths) {
  if (paths == null) return [];
  if (typeof paths === 'string') return [splitChangedPath(paths)];
  if (!isArray(paths)) {
    throw traceError('TRACE_INVALID_PATHS', 'changedPaths must be an array');
  }
  var normalized = [];
  for (var i = 0; i < paths.length; ++i) {
    normalized.push(splitChangedPath(paths[i]));
  }
  return normalized;
}

// Identity bookkeeping for configuration functions. A trace must never
// silently reuse output spans recorded under a different escaping rule.
var identityMap = typeof WeakMap === 'function' ? new WeakMap() : null;
var nextIdentity = 0;
function identityOf (fn) {
  if (fn == null) return 'default';
  if (identityMap) {
    var known = identityMap.get(fn);
    if (known !== undefined) return known;
    var id = ++nextIdentity;
    identityMap.set(fn, id);
    return id;
  }
  if (!fn.hasOwnProperty('__mustacheTraceIdentity')) {
    fn.__mustacheTraceIdentity = ++nextIdentity;
  }
  return fn.__mustacheTraceIdentity;
}

function traceIntegrityKey (trace) {
  return [
    trace.template,
    (trace.tags || []).join('\u0002'),
    trace.escapeSource,
    trace.escapeIdentity,
    trace.opaqueLambdas ? '1' : '0'
  ].join('\u0003');
}

// A conservative fingerprint used only to enforce the documented opaque
// lambda contract: in opaque mode a lambda may not mutate the view or the
// partials configuration.
function structuralFingerprint (value, seen, depth) {
  if (value === null) return 'null';
  var type = typeof value;
  if (type === 'string') return 's:' + value;
  if (type === 'number') return 'n:' + String(value);
  if (type === 'boolean') return 'b:' + String(value);
  if (type === 'undefined') return 'u:';
  if (type === 'function') return 'f:';
  if (type === 'symbol') return 'y:' + String(value);
  if (type !== 'object') return type + ':?';
  if (depth > 12) return 'object:<deep>';
  var seenList = seen || [];
  if (seenList.indexOf(value) !== -1) return 'o:<cycle>';
  var nextSeen = seenList.concat([value]);
  if (isArray(value)) {
    var parts = [];
    for (var i = 0; i < value.length; ++i) {
      parts.push(structuralFingerprint(value[i], nextSeen, depth + 1));
    }
    return 'a:[' + parts.join(',') + ']';
  }
  var keys = Object.keys(value).sort();
  var props = [];
  for (var j = 0; j < keys.length; ++j) {
    props.push(keys[j] + '=' + structuralFingerprint(value[keys[j]], nextSeen, depth + 1));
  }
  return 'o:{' + props.join(',') + '}';
}

/**
 * A Context identical in lookup behaviour to mustache's Context, but which
 * reports the fully-qualified data path a value was found at and whether the
 * lookup had to fall back to a parent context. resolve() never invokes
 * function values; section rendering does so explicitly so undeclared lambdas
 * can be rejected before they are called.
 */
function TracedContext (view, parentContext, path, tracer) {
  Context.call(this, view, parentContext);
  this.path = path || [];
  this.scopePaths = parentContext
    ? parentContext.scopePaths.concat([this.path])
    : [this.path];
  this.tracer = tracer;
  this.cacheInfo = {};
}

TracedContext.prototype = Object.create(Context.prototype);
TracedContext.prototype.constructor = TracedContext;

TracedContext.prototype.push = function push (view, path) {
  if (arguments.length < 2) path = this.path.concat(['<sub>']);
  return new TracedContext(view, this, path, this.tracer);
};

TracedContext.prototype.resolve = function resolve (name) {
  var cache = this.cacheInfo;

  if (name === '.') {
    return {
      value: this.view,
      path: copyPath(this.path),
      scopePath: copyPath(this.path),
      fallback: false,
      found: true,
      candidates: [copyPath(this.path)]
    };
  }

  if (cache.hasOwnProperty(name)) {
    var cached = cache[name];
    return {
      value: cached.value,
      path: cached.path ? copyPath(cached.path) : null,
      scopePath: copyPath(cached.scopePath),
      fallback: cached.fallback,
      found: cached.found,
      candidates: cached.candidates.map(copyPath)
    };
  }

  var context = this;
  var intermediateValue;
  var names;
  var index;
  var lookupHit;
  var candidates = [];
  var result;

  while (context) {
    lookupHit = false;
    if (name.indexOf('.') > 0) {
      intermediateValue = context.view;
      names = name.split('.');
      index = 0;
      var dottedPath = context.path.concat(names);
      candidates.push(copyPath(dottedPath));
      while (intermediateValue != null && index < names.length) {
        if (index === names.length - 1) {
          lookupHit = (
            hasProperty(intermediateValue, names[index])
            || primitiveHasOwnProperty(intermediateValue, names[index])
          );
        }
        intermediateValue = intermediateValue[names[index++]];
      }
      if (lookupHit) {
        result = {
          value: intermediateValue,
          path: dottedPath,
          scopePath: copyPath(context.path),
          fallback: context !== this,
          found: true,
          candidates: candidates.map(copyPath)
        };
        cache[name] = result;
        return result;
      }
    } else {
      intermediateValue = context.view[name];
      candidates.push(context.path.concat([name]));
      lookupHit = hasProperty(context.view, name);
      if (lookupHit) {
        result = {
          value: intermediateValue,
          path: context.path.concat([name]),
          scopePath: copyPath(context.path),
          fallback: context !== this,
          found: true,
          candidates: candidates.map(copyPath)
        };
        cache[name] = result;
        return result;
      }
    }
    context = context.parent;
  }

  result = {
    value: undefined,
    path: null,
    scopePath: copyPath(this.path),
    fallback: false,
    found: false,
    candidates: candidates.map(copyPath)
  };
  cache[name] = result;
  return result;
};

function describeRead (resolution, name) {
  var via;
  if (!resolution.found) via = 'missing';
  else if (resolution.fallback) via = 'parent';
  else via = 'own';
  return {
    name: name,
    path: resolution.path ? copyPath(resolution.path) : null,
    scopePath: copyPath(resolution.scopePath),
    fromParent: resolution.fallback,
    found: resolution.found,
    via: via,
    candidates: resolution.candidates.map(copyPath)
  };
}

TracedContext.prototype.observe = function observe (name) {
  var resolution = this.resolve(name);
  var read = describeRead(resolution, name);
  resolution.read = read;
  this.tracer.recordRead(read);
  return resolution;
};

TracedContext.prototype.lookup = function lookup (name) {
  var tracer = this.tracer;
  var resolution = this.observe(name);

  var value = resolution.value;
  if (isFunction(value)) {
    if (!tracer.opaqueLambdas) throw tracer.undeclaredLambda(name, 'value');
    return tracer.invokeLambda(value, this.view, name, resolution.read);
  }
  return value;
};

/**
 * Performs one traced render pass. Rendering always uses the same rules as the
 * stock Writer; tracing observes the result.
 */
function Tracer (writer, template, partials, config, opaqueLambdas) {
  this.writer = writer;
  this.template = template;
  this.partials = partials;
  this.config = config;
  this.tags = writer.getConfigTags(config);
  this.templateCache = {};
  this.opaqueLambdas = opaqueLambdas;
  this.lambdaCalls = [];
  this.records = [];
  this.expansions = [];
  this.readScopes = [];
  this.templateSpanId = 0;
  this.containerStack = [];
  this.viewRoot = undefined;
  this.partialsRoot = undefined;
}

Tracer.prototype.parseTemplate = function parseTemplateForTrace (template, tags) {
  var key = template + ':' + (tags || mustache.tags).join(':');
  var cached = this.templateCache[key];
  if (cached === undefined) {
    cached = parseTemplate(template, tags);
    this.templateCache[key] = cached;
  }
  return cached;
};

Tracer.prototype.undeclaredLambda = function undeclaredLambda (name, what) {
  return traceError('TRACE_LAMBDA_UNSUPPORTED',
    'Encountered a ' + what + ' lambda named "' + name + '" while tracing. ' +
    'renderTrace cannot know which data a lambda reads, so it refuses to call ' +
    'it. Re-run renderTrace with config.opaqueLambdas: true to opt in to ' +
    'full-replay tracing.',
    { lambdaName: name });
};

Tracer.prototype.recordRead = function recordRead (read) {
  for (var i = 0; i < this.readScopes.length; ++i) {
    this.readScopes[i].all.push(read);
  }
  if (this.readScopes.length) {
    this.readScopes[this.readScopes.length - 1].direct.push(read);
  }
};

Tracer.prototype.scope = function scope (token, fn) {
  var depth = this.readScopes.length;
  var reads = { all: [], direct: [], token: token };
  this.readScopes.push(reads);
  try {
    fn();
  } finally {
    this.readScopes.length = depth;
  }
  return reads;
};

Tracer.prototype.record = function record (token, kind, span, reads, context, partialOwner) {
  var item = {
    start: span.start,
    end: span.end,
    output: span.output,
    token: token,
    kind: kind,
    symbol: token[0],
    name: token[1],
    partialName: token.__tracePartialName == null ? null : token.__tracePartialName,
    templateId: token.__traceTemplateId == null ? null : token.__traceTemplateId,
    contextChain: context ? context.scopePaths.map(copyPath) : null,
    containers: this.containerStack.slice(),
    reads: reads.all,
    directReads: reads.direct
  };
  this.records.push(item);
  return item;
};

/**
 * Runs `fn` while `frame` is the innermost open container. Children recorded
 * inside inherit the frame, which makes both "is this token nested in that
 * section/partial?" and partial expansion boundaries explicit.
 */
Tracer.prototype.withContainer = function withContainer (frame, fn) {
  this.containerStack.push(frame);
  try {
    return fn();
  } finally {
    this.containerStack.pop();
  }
};

Tracer.prototype.invokeLambda = function invokeLambda (value, view, name, read) {
  var callIndex = this.lambdaCalls.length + 1;
  var beforeView = structuralFingerprint(this.viewRoot, null, 0);
  var beforePartials = structuralFingerprint(this.partialsRoot, null, 0);
  var result;
  try {
    result = { value: value.call(view) };
  } catch (error) {
    this.lambdaCalls.push({
      name: name, count: callIndex, opaque: true,
      error: String(error && error.message || error)
    });
    throw error;
  }
  this.assertNoMutation(beforeView, beforePartials);
  this.lambdaCalls.push({ name: name, count: callIndex, opaque: true });
  read.opaqueLambda = true;
  read.opaque = true;
  read.via = 'opaque-lambda';
  read.path = null;
  read.fromParent = false;
  read.found = false;
  return result.value;
};

Tracer.prototype.assertNoMutation = function assertNoMutation (beforeView, beforePartials) {
  if (!this.opaqueLambdas) return;
  if (beforeView !== structuralFingerprint(this.viewRoot, null, 0) ||
      beforePartials !== structuralFingerprint(this.partialsRoot, null, 0)) {
    throw traceError('TRACE_LAMBDA_MUTATED_VIEW',
      'A lambda changed the view or the partials configuration while ' +
      'opaqueLambdas tracing was active. This mode does not support that.');
  }
};

Tracer.prototype.renderTokens = function renderTokens (tokens, context, originalTemplate, kind, partialOwner, base) {
  var buffer = '';
  var token, symbol, value, start, end, reads, text;

  base = base || 0;

  for (var i = 0, numTokens = tokens.length; i < numTokens; ++i) {
    token = tokens[i];
    symbol = token[0];
    value = undefined;
    start = base + buffer.length;

    reads = this.scope(token, function () {
      if (symbol === '#') value = this.renderSection(token, context, originalTemplate, partialOwner, start);
      else if (symbol === '^') value = this.renderInverted(token, context, originalTemplate, partialOwner, start);
      else if (symbol === '>') value = this.renderPartial(token, context, partialOwner, start);
      else if (symbol === '&') value = this.unescapedValue(token, context);
      else if (symbol === 'name') value = this.escapedValue(token, context);
      else if (symbol === 'text') value = token[1];
    }.bind(this));

    // Every token is recorded, even when it produced no text: a zero-length
    // span still carries the reads that were performed, which lets an empty
    // section or a previously-missing field be detected later.
    text = value === undefined ? '' : String(value);
    buffer += text;
    end = base + buffer.length;
    if (symbol === '>') {
      // renderPartial already recorded the tag together with the expansion
      // identity and the scope the partial was expanded in.
      continue;
    }
    this.record(token, kind, { start: start, end: end, output: text }, reads, context, partialOwner);
  }

  return buffer;
};

Tracer.prototype.renderSection = function renderSection (token, context, originalTemplate, partialOwner, base) {
  var name = token[1];
  var resolution = context.observe(name);
  var value = resolution.value;
  var buffer = '';
  var j, valueLength, read;
  base = base || 0;

  read = resolution.read;
  read.section = true;
  read.sectionValue = {
    kind: typeStr(value),
    arrayLength: isArray(value) ? value.length : null,
    truthy: !!value
  };

  if (isFunction(value)) {
    if (!this.opaqueLambdas) throw this.undeclaredLambda(name, 'section');
    if (typeof originalTemplate !== 'string') {
      throw new Error('Cannot use higher-order sections without the original template');
    }

    var outer = this;
    var beforeView = structuralFingerprint(this.viewRoot, null, 0);
    var beforePartials = structuralFingerprint(this.partialsRoot, null, 0);
    var raw = originalTemplate.slice(token[3], token[5]);
    read.opaqueLambda = true;
    read.opaque = true;
    read.via = 'opaque-lambda';
    read.path = null;
    read.found = false;
    this.lambdaCalls.push({ name: name, count: this.lambdaCalls.length + 1, opaque: true });

    // subRender is exactly the stock Writer render (function-valued names and
    // partials behave as in mustache.render), but it runs on our traced
    // context so nested lookups are still observed and counted.
    var result = value.call(context.view, raw, function subRender (template) {
      return outer.writer.render(
        template,
        new TracedContext(context.view, context.parent, context.path, outer),
        outer.partials,
        outer.config
      );
    });

    this.assertNoMutation(beforeView, beforePartials);
    if (result != null) buffer += String(result);
    return buffer;
  }

  if (!value) return buffer;

  var frame = {
    token: token,
    kind: 'section',
    templateId: token.__traceTemplateId == null ? null : token.__traceTemplateId
  };
  var self = this;
  function renderChild (ctx, childKind) {
    return self.withContainer(frame, function () {
      return self.renderTokens(
        token[4],
        ctx,
        originalTemplate,
        childKind,
        partialOwner,
        base + buffer.length
      );
    });
  }

  if (isArray(value)) {
    for (j = 0, valueLength = value.length; j < valueLength; ++j) {
      buffer += renderChild(
        context.push(value[j], (resolution.path || context.path).concat([j])),
        'section-item'
      );
    }
  } else if (typeof value === 'object' || typeof value === 'string' || typeof value === 'number') {
    buffer += renderChild(context.push(value, resolution.path || context.path), 'section');
  } else {
    buffer += renderChild(context, 'section');
  }
  return buffer;
};

Tracer.prototype.renderInverted = function renderInverted (token, context, originalTemplate, partialOwner, base) {
  var resolution = context.observe(token[1]);
  var read = resolution.read;
  read.section = true;
  read.inverted = true;
  read.sectionValue = {
    kind: typeStr(resolution.value),
    arrayLength: isArray(resolution.value) ? resolution.value.length : null,
    truthy: !!resolution.value
  };
  var value = resolution.value;

  if (!value || (isArray(value) && value.length === 0)) {
    var frame = {
      token: token,
      kind: 'inverted',
      templateId: token.__traceTemplateId == null ? null : token.__traceTemplateId
    };
    return this.withContainer(frame, function () {
      return this.renderTokens(token[4], context, originalTemplate, 'inverted', partialOwner, base || 0);
    }.bind(this));
  }
};

Tracer.prototype.indentPartial = function indentPartial (partial, indentation, lineHasNonSpace) {
  return this.writer.indentPartial(partial, indentation, lineHasNonSpace);
};

Tracer.prototype.renderPartial = function renderPartial (token, context, partialOwner, base) {
  if (!this.partials) return;
  var tags = this.writer.getConfigTags(this.config);
  var value = isFunction(this.partials)
    ? this.partials(token[1])
    : this.partials[token[1]];
  if (value == null) return;

  var indentedValue = value;
  if (token[5] === 0 && token[4]) {
    indentedValue = this.indentPartial(value, token[4], token[6]);
  }
  if (isFunction(indentedValue)) {
    // A resolved partial value that is itself a function can inject arbitrary
    // output; treat it as an undeclared lambda.
    if (!this.opaqueLambdas) throw this.undeclaredLambda(token[1], 'partial');
    var opaqueText = String(indentedValue(token[1] || ''));
    this.records.push({
      start: base || 0,
      end: (base || 0) + opaqueText.length,
      output: opaqueText,
      token: token,
      kind: 'partial-tag',
      symbol: '>',
      name: token[1],
      partialName: token[1],
      templateId: null,
      expansionId: null,
      contextChain: context.scopePaths.map(copyPath),
      containers: this.containerStack.slice(),
      reads: [],
      directReads: [{
        name: token[1], path: null, scopePath: copyPath(context.path),
        fromParent: false, found: false, via: 'opaque-lambda',
        opaqueLambda: true, candidates: []
      }]
    });
    return opaqueText;
  }

  var expansionId = this.templateSpanId++;
  this.expansions.push({
    id: expansionId,
    name: token[1],
    template: indentedValue,
    parentId: partialOwner == null ? null : partialOwner
  });
  var tokens = cloneTokensWithIdentity(this.parseTemplate(indentedValue, tags), expansionId, token[1]);
  var frame = {
    token: token,
    kind: 'partial',
    templateId: expansionId,
    partialName: token[1]
  };
  var text = this.withContainer(frame, function () {
    return this.renderTokens(tokens, context, indentedValue, 'partial', expansionId, base || 0);
  }.bind(this));

  // Record the partial tag with this expansion's identity and the scope it
  // ran in. A parsed partial token is shared by every expansion, so the
  // expansion id is what keeps occurrences distinct.
  this.records.push({
    start: base || 0,
    end: (base || 0) + text.length,
    output: text,
    token: token,
    kind: 'partial-tag',
    symbol: '>',
    name: token[1],
    partialName: token[1],
    templateId: expansionId,
    expansionId: expansionId,
    contextChain: context.scopePaths.map(copyPath),
    containers: this.containerStack.slice(0, this.containerStack.length - 1),
    reads: [],
    directReads: []
  });
  return text;
};

Tracer.prototype.unescapedValue = function unescapedValue (token, context) {
  var value = context.lookup(token[1]);
  if (value != null) return value;
};

Tracer.prototype.escapedValue = function escapedValue (token, context) {
  var escape = this.writer.getConfigEscape(this.config) || mustache.escape;
  var value = context.lookup(token[1]);
  if (value != null) {
    return (typeof value === 'number' && escape === mustache.escape)
      ? String(value)
      : escape(value);
  }
};

function cloneTokensWithIdentity (tokens, templateId, partialName) {
  var cloned = [];
  for (var i = 0; i < tokens.length; ++i) {
    var token = tokens[i];
    var copy = token.slice();
    copy.__traceTemplateId = templateId;
    copy.__tracePartialName = partialName;
    if (isArray(token[4])) {
      copy[4] = cloneTokensWithIdentity(token[4], templateId, partialName);
    }
    cloned.push(copy);
  }
  return cloned;
}

Tracer.prototype.run = function run (view) {
  this.viewRoot = view;
  this.partialsRoot = this.partials;
  var context = new TracedContext(view, undefined, [], this);
  var output = this.renderTokens(
    this.parseTemplate(this.template, this.tags),
    context,
    this.template,
    'root',
    null
  );
  return output;
};

function readSummary (read) {
  var summary = {
    name: read.name,
    path: read.path ? copyPath(read.path) : null,
    scopePath: copyPath(read.scopePath),
    fromParent: read.fromParent,
    found: read.found,
    via: read.via,
    candidates: read.candidates.map(copyPath)
  };
  if (read.section) summary.section = true;
  if (read.inverted) summary.inverted = true;
  if (read.sectionValue) summary.sectionValue = read.sectionValue;
  if (read.opaqueLambda) summary.opaqueLambda = true;
  return summary;
}

function pathKindOf (reads) {
  if (!reads.length) return 'none';
  for (var i = 0; i < reads.length; ++i) {
    if (reads[i].via === 'opaque-lambda') return 'opaque-lambda';
  }
  for (var j = 0; j < reads.length; ++j) {
    if (reads[j].via === 'parent') return 'parent';
  }
  for (var k = 0; k < reads.length; ++k) {
    if (reads[k].via === 'missing') return 'missing';
  }
  return 'own';
}

function buildProvenance (records) {
  var list = [];
  var closures = [];
  var i, j, record, entry, prev;

  for (i = 0; i < records.length; ++i) {
    record = records[i];
    prev = null;
    for (j = i - 1; j >= 0; --j) {
      if (records[j].token === record.token) { prev = records[j]; break; }
    }

    entry = {
      seq: i + 1,
      start: record.start,
      end: record.end,
      output: record.output,
      outputStale: !!record.outputStale,
      kind: record.kind,
      symbol: record.symbol,
      name: record.name,
      partialName: record.partialName,
      templateId: record.templateId,
      templateStart: record.token[2],
      templateEnd: record.token[3],
      contextChain: record.contextChain,
      pathKind: pathKindOf(record.directReads),
      directReads: record.directReads.map(readSummary),
      reads: record.reads.map(readSummary)
    };
    if (prev) {
      entry.renderedIndex = prev.renderedIndex + 1;
    } else {
      entry.renderedIndex = closures.length;
      closures.push(record.token);
    }
    list.push(entry);
  }
  return list;
}

function makeTrace (tracer, template, partials, config, opaqueLambdas, text, escapeFn, tags) {
  var trace = {
    version: TRACE_VERSION,
    template: template,
    tokens: tracer.parseTemplate(template, tags),
    tags: tags.slice(),
    configRef: config,
    partialsRef: partials,
    partialsLoaderIdentity: isFunction(partials) ? identityOf(partials) : 'object',
    partialKeys: !isFunction(partials) && partials != null
      ? Object.keys(partials).sort()
      : null,
    partialsFingerprint: !isFunction(partials)
      ? structuralFingerprint(partials, null, 0)
      : null,
    escape: escapeFn,
    escapeIdentity: identityOf(escapeFn),
    escapeSource: String(escapeFn),
    opaqueLambdas: opaqueLambdas,
    lambdaPolicy: opaqueLambdas ? 'opaque-replay' : 'reject',
    records: tracer.records,
    expansions: tracer.expansions,
    lambdaCalls: tracer.lambdaCalls,
    text: text,
    output: text,
    degraded: opaqueLambdas
      ? {
        reason: 'opaqueLambdas',
        message: 'config.opaqueLambdas is enabled: every updateTrace call fully ' +
          'replays the root template. No lambda and no partial is promised to ' +
          'be skipped, and nothing here is claimed to be independent of an ' +
          'opaque lambda.'
      }
      : null,
    guarantees: opaqueLambdas
      ? { fullReplay: true, skipsLambdas: false, skipsPartials: false }
      : { fullReplay: false, skipsLambdas: true }
  };
  trace.integrityKey = traceIntegrityKey(trace);
  trace.provenance = buildProvenance(tracer.records);
  return trace;
}

/**
 * Renders `template` with `view`, `partials` and `config` and returns both the
 * text and a trace describing template tokens, actually-read data paths, and
 * the UTF-16 output span each token produced.
 *
 * Lambdas are rejected before they are called unless config.opaqueLambdas is
 * true; that mode makes every update perform a documented full replay.
 */
function renderTrace (template, view, partials, config) {
  if (typeof template !== 'string') {
    throw new TypeError('Invalid template! Template should be a "string" ' +
      'but "' + typeStr(template) + '" was given as the first argument ' +
      'for mustache#renderTrace(template, view, partials, config)');
  }
  var tags = defaultWriter.getConfigTags(config) || mustache.tags;
  var escapeFn = defaultWriter.getConfigEscape(config) || mustache.escape;
  var opaqueLambdas = !!(config && typeof config === 'object' &&
    !isArray(config) && config.opaqueLambdas);
  var tracer = new Tracer(defaultWriter, template, partials, config, opaqueLambdas);
  var text = tracer.run(view);
  return { text: text, trace: makeTrace(tracer, template, partials, config, opaqueLambdas, text, escapeFn, tags) };
}

/**
 * Applies an ordered list of non-overlapping replacements to `text`. Every
 * patch start/end is expressed in coordinates of that supplied text.
 */
function applyPatches (text, patches) {
  if (typeof text !== 'string') {
    throw new TypeError('applyPatches expects the original text as a string');
  }
  if (!isArray(patches)) {
    throw traceError('TRACE_INVALID_PATCH', 'patches must be an array');
  }
  var result = '';
  var cursor = 0;
  for (var i = 0; i < patches.length; ++i) {
    var patch = patches[i];
    if (patch.start < cursor || patch.end < patch.start || patch.end > text.length) {
      throw traceError('TRACE_OVERLAPPING_PATCH',
        'Patches must be non-overlapping and within the original text');
    }
    result += text.slice(cursor, patch.start) + patch.replacement;
    cursor = patch.end;
  }
  return result + text.slice(cursor);
}

function assertTraceUsable (trace) {
  if (!trace || typeof trace !== 'object' || trace.version !== TRACE_VERSION) {
    throw traceError('TRACE_INVALID', 'Not a trace produced by renderTrace()');
  }
  if (traceIntegrityKey(trace) !== trace.integrityKey) {
    throw traceError('TRACE_STALE_TEMPLATE',
      'The trace template, tags or escape configuration changed after it was ' +
      'created. Call renderTrace again.');
  }
}

function validateBindings (trace, options) {
  options = options || {};
  if (options.template !== undefined && options.template !== trace.template) {
    throw traceError('TRACE_STALE_TEMPLATE',
      'The template changed; call renderTrace again instead of reusing the old trace');
  }
  if (options.partials !== undefined && options.partials !== trace.partialsRef) {
    throw traceError('TRACE_STALE_PARTIALS',
      'The partials dictionary changed; call renderTrace again');
  }
  if (options.config !== undefined) {
    var newTags = defaultWriter.getConfigTags(options.config) || mustache.tags;
    var newEscape = defaultWriter.getConfigEscape(options.config) || mustache.escape;
    var newOpaque = !!(options.config && typeof options.config === 'object' &&
      !isArray(options.config) && options.config.opaqueLambdas);
    if (newTags.join('\u0002') !== trace.tags.join('\u0002') ||
        identityOf(newEscape) !== trace.escapeIdentity ||
        newOpaque !== trace.opaqueLambdas) {
      throw traceError('TRACE_STALE_CONFIG',
        'The tags, escape function or opaqueLambdas mode changed; call renderTrace again');
    }
  }

  // Detect mutations of the stored configuration and of the ambient escape
  // function: both would change how re-rendered regions are escaped.
  var storedTags = defaultWriter.getConfigTags(trace.configRef) || mustache.tags;
  if (storedTags.join('\u0002') !== trace.tags.join('\u0002')) {
    throw traceError('TRACE_STALE_CONFIG', 'The trace configuration tags changed');
  }
  var storedEscape = defaultWriter.getConfigEscape(trace.configRef) || mustache.escape;
  if (identityOf(storedEscape) !== trace.escapeIdentity) {
    throw traceError('TRACE_STALE_CONFIG', 'The trace configuration escape function changed');
  }
  if (trace.partialsLoaderIdentity !==
      (isFunction(trace.partialsRef) ? identityOf(trace.partialsRef) : 'object')) {
    throw traceError('TRACE_STALE_PARTIALS', 'The partials loader function changed');
  }
  if (!isFunction(trace.partialsRef)) {
    var keys = trace.partialsRef == null ? null : Object.keys(trace.partialsRef).sort();
    if ((keys || []).join('\u0002') !== ((trace.partialKeys || []).join('\u0002'))) {
      throw traceError('TRACE_STALE_PARTIALS', 'The partials dictionary keys changed');
    }
    if (structuralFingerprint(trace.partialsRef, null, 0) !== trace.partialsFingerprint) {
      throw traceError('TRACE_STALE_PARTIALS', 'The partials dictionary content changed');
    }
  }
}

function getAtPath (root, path) {
  var value = root;
  for (var i = 0; i < path.length; ++i) {
    var key = path[i];
    if (value == null) return { ok: false, value: undefined };
    var type = typeof value;
    if (type !== 'object' && type !== 'string' && type !== 'function') {
      return { ok: false, value: undefined };
    }
    if (type === 'object' && !(key in value)) return { ok: false, value: undefined };
    if (type === 'string' && !primitiveHasOwnProperty(value, key)) {
      return { ok: false, value: undefined };
    }
    value = value[key];
  }
  return { ok: true, value: value };
}

function contextFromChain (tracer, root, chain) {
  var context = new TracedContext(root, undefined, [], tracer);
  for (var i = 1; i < chain.length; ++i) {
    var resolved = getAtPath(root, chain[i]);
    if (!resolved.ok) return null;
    context = context.push(resolved.value, chain[i]);
  }
  return context;
}

/**
 * Returns the scope chain a region must be re-rendered in. Partial tag
 * records carry the scope their expansion ran in, so this is simply the
 * record's chain (the root scope when none was recorded).
 */
function resolveRegionContext (region) {
  return region.contextChain || [];
}

function readMatchesChange (read, changed, newView) {
  if (read.opaqueLambda || read.via === 'opaque-lambda') return true;

  var path = read.path;
  var i, j, change;

  if (read.section) {
    for (i = 0; i < changed.length; ++i) {
      change = changed[i];
      // A change at or above the section value can change membership/order.
      if (path && pathIsPrefix(change, path)) return true;
      if (path && pathIsPrefix(path, change) && String(change[path.length]) === 'length') return true;
      // If the section name was not found (or was resolved through a parent),
      // a change at or above one of the probed keys can make it appear or
      // shadow it. Changes below a probed key only touch the value's content,
      // which the section's own snapshot check and its child records cover.
      if (!read.found || read.via === 'parent') {
        for (j = 0; j < read.candidates.length; ++j) {
          if (pathIsPrefix(change, read.candidates[j])) return true;
        }
      }
    }
    if (!path) return false;
    var current = getAtPath(newView, path);
    if (!current.ok) return true;
    var snapshot = read.sectionValue;
    if (snapshot) {
      if (typeStr(current.value) !== snapshot.kind) return true;
      if (isArray(current.value)) {
        if (current.value.length !== snapshot.arrayLength) return true;
      } else if (!!current.value !== snapshot.truthy) {
        return true;
      }
    }
    return false;
  }

  for (i = 0; i < changed.length; ++i) {
    change = changed[i];
    if (path && pathsTouch(change, path)) return true;
    if (read.scopePath && pathIsPrefix(change, read.scopePath)) return true;
    // Candidates are the scopes probed before (or at) the winner. A change at
    // or above an earlier candidate can shadow a value that resolved from a
    // parent; changes below it only touch that value's content.
    for (j = 0; j < read.candidates.length; ++j) {
      if (pathIsPrefix(change, read.candidates[j])) return true;
    }
  }
  return false;
}

function recordAffected (record, changed, newView) {
  var reads = record.directReads;
  for (var i = 0; i < reads.length; ++i) {
    if (readMatchesChange(reads[i], changed, newView)) return true;
  }
  return false;
}

function frameMatchesRecord (frame, record) {
  if (!frame || !record || record.token !== frame.token) return false;
  if (frame.kind === 'partial' || frame.kind === 'section') {
    if (frame.templateId != null && record.templateId != null &&
        frame.templateId !== record.templateId) {
      return false;
    }
    if (frame.kind === 'partial' && frame.templateId != null &&
        record.templateId == null) {
      return false;
    }
  }
  return true;
}

function isContainerSymbol (symbol) {
  return symbol === '#' || symbol === '^' || symbol === '>';
}

/**
 * Chooses outermost necessary regions. Nested affected tokens collapse to the
 * outermost affected container (tracked through explicit container ancestry,
 * not output spans, because a section and its only child share a span). An
 * affected token nested in a partial expansion is widened to that expansion so
 * partial rules (including dynamic partial loaders) are re-applied.
 */
function selectRegions (trace, changed, newView) {
  var records = trace.records;
  var i, j, record, other;

  var affected = [];
  for (i = 0; i < records.length; ++i) {
    record = records[i];
    if (recordAffected(record, changed, newView)) affected.push(record);
  }
  if (!affected.length) return [];

  // A record is dominated when an affected container frame sits in its
  // ancestry and that container token itself rendered.
  var needed = [];
  for (i = 0; i < affected.length; ++i) {
    record = affected[i];
    var dominated = false;
    for (j = 0; j < affected.length; ++j) {
      other = affected[j];
      if (i === j) continue;
      for (var c = 0; c < record.containers.length; ++c) {
        if (frameMatchesRecord(record.containers[c], other)) { dominated = true; break; }
      }
      if (dominated) break;
    }
    if (!dominated) needed.push(record);
  }

  // Widen to the partial expansion that owns the record, if any.
  for (i = 0; i < needed.length; ++i) {
    record = needed[i];
    var target = record;
    var best = null;
    for (j = record.containers.length - 1; j >= 0; --j) {
      var frame = record.containers[j];
      if (frame.kind !== 'partial') continue;
      var owner = null;
      for (var k = 0; k < records.length; ++k) {
        if (frameMatchesRecord(frame, records[k])) { owner = records[k]; break; }
      }
      if (owner && owner.end > owner.start &&
          owner.start <= record.start && owner.end >= record.end) {
        if (!best || (owner.end - owner.start) < (best.end - best.start)) best = owner;
      }
      break;
    }
    if (record.symbol === '>') best = null;
    if (best) target = best;
    needed[i] = target;
  }

  var unique = [];
  for (i = 0; i < needed.length; ++i) {
    record = needed[i];
    var dup = false;
    for (j = 0; j < unique.length; ++j) {
      if (unique[j].start === record.start && unique[j].end === record.end &&
          unique[j].token === record.token) { dup = true; break; }
    }
    if (!dup) unique.push(record);
  }

  unique.sort(function (a, b) { return a.start - b.start || a.end - b.end; });
  var regions = [];
  for (i = 0; i < unique.length; ++i) {
    record = unique[i];
    var last = regions[regions.length - 1];
    if (last && record.start < last.end) {
      throw traceError('TRACE_OVERLAP_FALLBACK',
        'Affected regions cannot be ordered without overlap; falling back to a full replay');
    }
    regions.push(record);
  }
  return regions;
}

/**
 * True when an old record belongs to the token occurrence re-rendered by a
 * region. Membership is decided by container ancestry (or by being the
 * region's own token occurrence), never by spans alone, so zero-length
 * records that merely share an offset with a region are preserved.
 */
function recordIsInRegion (oldRecord, region) {
  if (oldRecord.token === region.token &&
      oldRecord.start === region.start && oldRecord.end === region.end) {
    return true;
  }
  if (oldRecord.start < region.start || oldRecord.end > region.end) {
    return false;
  }
  for (var c = 0; c < oldRecord.containers.length; ++c) {
    if (frameMatchesRecord(oldRecord.containers[c], region)) return true;
  }
  return false;
}

function newTraceFor (trace, records, expansions, text, lambdaCalls) {
  var copy = {};
  for (var key in trace) {
    if (!trace.hasOwnProperty(key)) continue;
    if (key === 'records' || key === 'provenance' || key === 'expansions' ||
        key === 'lambdaCalls' || key === 'text' || key === 'output' ||
        key === 'degraded') continue;
    copy[key] = trace[key];
  }
  copy.text = text;
  copy.output = text;
  copy.records = records;
  copy.expansions = expansions;
  copy.lambdaCalls = lambdaCalls;
  copy.degraded = trace.degraded;
  copy.integrityKey = traceIntegrityKey(copy);
  copy.provenance = buildProvenance(records);
  return copy;
}

function simpleDiff (oldText, newText) {
  if (oldText === newText) return [];
  var prefix = 0;
  while (prefix < oldText.length && prefix < newText.length &&
         oldText.charCodeAt(prefix) === newText.charCodeAt(prefix)) {
    prefix++;
  }
  var suffix = 0;
  while (suffix < oldText.length - prefix && suffix < newText.length - prefix &&
         oldText.charCodeAt(oldText.length - 1 - suffix) ===
         newText.charCodeAt(newText.length - 1 - suffix)) {
    suffix++;
  }
  return [{
    start: prefix,
    end: oldText.length - suffix,
    replacement: newText.slice(prefix, newText.length - suffix)
  }];
}

function fullReplayUpdate (trace, newView, reason) {
  var replayed = renderTrace(trace.template, newView, trace.partialsRef, trace.configRef);
  var result = {
    text: replayed.text,
    trace: replayed.trace,
    patches: simpleDiff(trace.text, replayed.text),
    regions: [],
    reason: reason || (trace.opaqueLambdas ? 'opaqueLambdas' : 'full-replay'),
    degraded: replayed.trace.degraded
  };
  if (trace.opaqueLambdas) {
    result.reason = 'opaqueLambdas';
    result.degraded = trace.degraded || replayed.trace.degraded;
    replayed.trace.degraded = result.degraded;
  }
  return result;
}

/**
 * Incrementally updates a trace produced by renderTrace().
 *
 * Returns the new text, a new trace usable for further updates, and an
 * ordered list of non-overlapping replacement patches. Every patch start and
 * end is a coordinate in the old text (trace.text). applyPatches(trace.text,
 * patches) reproduces the new text.
 */
function updateTrace (trace, newView, changedPaths, options) {
  assertTraceUsable(trace);
  validateBindings(trace, options);

  if (trace.opaqueLambdas) {
    // Documented degradation: always replay the whole root template.
    return fullReplayUpdate(trace, newView, 'opaqueLambdas');
  }

  if (changedPaths == null) {
    // Unknown changes: replay the root template rather than guess.
    return fullReplayUpdate(trace, newView, 'full-replay');
  }

  var changed = normalizeChangedPaths(changedPaths);

  if (!changed.length) {
    return {
      text: trace.text,
      trace: newTraceFor(trace, trace.records, trace.expansions, trace.text, trace.lambdaCalls),
      patches: [],
      regions: [],
      reason: 'no-changes',
      degraded: trace.degraded
    };
  }

  var regions;
  try {
    regions = selectRegions(trace, changed, newView);
  } catch (error) {
    if (error && error.code === 'TRACE_OVERLAP_FALLBACK') {
      return fullReplayUpdate(trace, newView);
    }
    throw error;
  }

  if (!regions.length) {
    return {
      text: trace.text,
      trace: newTraceFor(trace, trace.records, trace.expansions, trace.text, trace.lambdaCalls),
      patches: [],
      regions: [],
      reason: 'no-changes',
      degraded: trace.degraded
    };
  }

  var patches = [];
  var renderedRegions = [];
  var freshRecords = [];
  var freshExpansions = [];
  var deltas = [];
  var oldMaxExpansion = -1;
  for (var e0 = 0; e0 < trace.expansions.length; ++e0) {
    if (trace.expansions[e0].id > oldMaxExpansion) oldMaxExpansion = trace.expansions[e0].id;
  }
  var expansionBase = oldMaxExpansion + 1;
  var i, j, k, region, tracer, context, replacement, source, oldText;

  oldText = trace.text;

  for (i = 0; i < regions.length; ++i) {
    region = regions[i];
    tracer = new Tracer(defaultWriter, trace.template, trace.partialsRef, trace.configRef, false);
    tracer.viewRoot = newView;
    tracer.partialsRoot = trace.partialsRef;
    tracer.templateSpanId = expansionBase;

    context = contextFromChain(tracer, newView, resolveRegionContext(region));
    if (!context) {
      return fullReplayUpdate(trace, newView, 'scope-missing');
    }

    source = region.sourceTemplate;
    if (source == undefined) source = trace.template;

    replacement = tracer.renderTokens(
      [region.token],
      context,
      source,
      region.kind,
      region.templateId
    );

    var oldSlice = oldText.slice(region.start, region.end);
    var delta = replacement.length - oldSlice.length;
    deltas.push(delta);
    if (replacement !== oldSlice) {
      patches.push({ start: region.start, end: region.end, replacement: replacement });
    }
    renderedRegions.push({
      start: region.start,
      end: region.end,
      replacement: replacement,
      changed: replacement !== oldSlice,
      token: region.token,
      kind: region.kind,
      name: region.name,
      partialName: region.partialName,
      templateId: region.templateId,
      delta: delta
    });

    var insertBase = region.start;
    for (k = 0; k < i; ++k) insertBase += deltas[k];
    for (j = 0; j < tracer.records.length; ++j) {
      var rec = tracer.records[j];
      rec.start += insertBase;
      rec.end += insertBase;
      if (rec.contextChain === null) rec.contextChain = region.contextChain;
      freshRecords.push(rec);
    }
    for (j = 0; j < tracer.expansions.length; ++j) {
      freshExpansions.push(tracer.expansions[j]);
    }
    expansionBase = tracer.templateSpanId;
  }

  // Map old positions outside replaced regions to new positions. Regions are
  // disjoint and sorted by start.
  function shiftPosition (pos) {
    var shift = 0;
    for (var q = 0; q < renderedRegions.length; ++q) {
      if (renderedRegions[q].end <= pos) shift += renderedRegions[q].delta;
    }
    return pos + shift;
  }

  // Ancestors of a region that survived as records (e.g. the root section
  // around a re-rendered inner section) keep their new boundary: it is the
  // shifted old start and the shifted old end, both of which include the
  // region's delta because the region lies strictly inside them. Ancestors
  // that contain a region have their pre-existing duplicate records dropped
  // so each token keeps exactly one current record.
  var keptRecords = [];
  var oldRecords = trace.records;
  for (i = 0; i < oldRecords.length; ++i) {
    var oldRecord = oldRecords[i];
    var redundant = false;
    for (j = 0; j < renderedRegions.length; ++j) {
      var rr = renderedRegions[j];
      if (recordIsInRegion(oldRecord, rr)) {
        redundant = true;
        break;
      }
    }
    if (redundant) continue;
    var moved = {
      start: shiftPosition(oldRecord.start),
      end: shiftPosition(oldRecord.end),
      output: oldRecord.output,
      token: oldRecord.token,
      kind: oldRecord.kind,
      symbol: oldRecord.symbol,
      name: oldRecord.name,
      partialName: oldRecord.partialName,
      templateId: oldRecord.templateId,
      contextChain: oldRecord.contextChain,
      containers: oldRecord.containers,
      reads: oldRecord.reads,
      directReads: oldRecord.directReads,
      outputStale: oldRecord.outputStale
    };
    for (j = 0; j < renderedRegions.length; ++j) {
      var rr2 = renderedRegions[j];
      if (moved.symbol && isContainerSymbol(moved.symbol) &&
          moved.start <= shiftPosition(rr2.start) &&
          moved.end >= shiftPosition(rr2.end) &&
          !(moved.start === rr2.start && moved.end === rr2.end)) {
        moved.outputStale = true;
      }
    }
    keptRecords.push(moved);
  }

  var records = freshRecords.concat(keptRecords);
  records.sort(function (a, b) {
    return a.start - b.start || b.end - a.end;
  });

  var newText = applyPatches(oldText, patches);
  // Recompute the recorded output of any kept container whose new span now
  // covers different text (its own output becomes stale after a nested
  // change). A stale marker is exact; a stale string is never presented.
  for (i = 0; i < records.length; ++i) {
    var kept = records[i];
    if (!kept.outputStale && kept.start <= kept.end && kept.end <= newText.length) {
      var current = newText.slice(kept.start, kept.end);
      if (current !== kept.output) {
        kept.outputStale = true;
      }
    }
  }
  var newTrace = newTraceFor(trace, records, freshExpansions.concat(keptExpansions(trace, renderedRegions)), newText, trace.lambdaCalls);
  return {
    text: newText,
    trace: newTrace,
    patches: patches,
    regions: renderedRegions,
    reason: 'local',
    degraded: trace.degraded
  };
}

function keptExpansions (trace, renderedRegions) {
  var kept = [];
  for (var i = 0; i < trace.expansions.length; ++i) {
    var exp = trace.expansions[i];
    var replaced = false;
    for (var j = 0; j < renderedRegions.length; ++j) {
      var rr = renderedRegions[j];
      // A region whose token is the partial tag replaces that expansion.
      if (rr.token && rr.token[0] === '>' && rr.templateId !== null &&
          rr.templateId === exp.id) {
        replaced = true;
        break;
      }
    }
    if (!replaced) kept.push(exp);
  }
  return kept;
}

var mustache = {
  name: 'mustache.js',
  version: '4.2.0',
  tags: [ '{{', '}}' ],
  clearCache: undefined,
  escape: undefined,
  parse: undefined,
  render: undefined,
  Scanner: undefined,
  Context: undefined,
  Writer: undefined,
  /**
   * Allows a user to override the default caching strategy, by providing an
   * object with set, get and clear methods. This can also be used to disable
   * the cache by setting it to the literal `undefined`.
   */
  set templateCache (cache) {
    defaultWriter.templateCache = cache;
  },
  /**
   * Gets the default or overridden caching object from the default writer.
   */
  get templateCache () {
    return defaultWriter.templateCache;
  }
};

// All high-level mustache.* functions use this writer.
var defaultWriter = new Writer();

/**
 * Clears all cached templates in the default writer.
 */
mustache.clearCache = function clearCache () {
  return defaultWriter.clearCache();
};

/**
 * Parses and caches the given template in the default writer and returns the
 * array of tokens it contains. Doing this ahead of time avoids the need to
 * parse templates on the fly as they are rendered.
 */
mustache.parse = function parse (template, tags) {
  return defaultWriter.parse(template, tags);
};

/**
 * Renders the `template` with the given `view`, `partials`, and `config`
 * using the default writer.
 */
mustache.render = function render (template, view, partials, config) {
  if (typeof template !== 'string') {
    throw new TypeError('Invalid template! Template should be a "string" ' +
                        'but "' + typeStr(template) + '" was given as the first ' +
                        'argument for mustache#render(template, view, partials)');
  }

  return defaultWriter.render(template, view, partials, config);
};

// Export the escaping function so that the user may override it.
// See https://github.com/janl/mustache.js/issues/244
mustache.escape = escapeHtml;

/**
 * Renders `template` and returns `{ text, trace }`. The trace records the
 * parsed template tokens, the data paths that were actually read, and the
 * UTF-16 interval in `text` that each piece of output occupies.
 *
 * See the documentation above renderTrace() for lambda handling.
 */
mustache.renderTrace = renderTrace;

/**
 * Updates a trace for `newView`, given the paths that changed, and returns
 * `{ text, trace, patches, regions, reason, degraded }`. Patch coordinates
 * always refer to the old text. In config.opaqueLambdas mode every call fully
 * replays the root template and says so in `reason`/`degraded`.
 */
mustache.updateTrace = updateTrace;

/**
 * Applies the non-overlapping patches returned by updateTrace() to `text`.
 */
mustache.applyPatches = applyPatches;

// Export these mainly for testing, but also for advanced usage.
mustache.Scanner = Scanner;
mustache.Context = Context;
mustache.Writer = Writer;

export default mustache;
