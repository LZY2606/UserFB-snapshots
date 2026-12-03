/*!
 * EJS
 * Copyright(c) 2012 TJ Holowaychuk <tj@vision-media.ca>
 * MIT Licensed
 */

/**
 * Module dependencies.
 */

var utils = require('./utils')
  , path = require('path')
  , dirname = path.dirname
  , extname = path.extname
  , join = path.join
  , fs = require('fs')
  , vm = require('vm')
  , read = fs.readFileSync;

/**
 * Filters.
 *
 * @type Object
 */

var filters = exports.filters = require('./filters');

/**
 * Intermediate js cache.
 *
 * @type Object
 */

var cache = {};

/**
 * Clear intermediate js cache.
 *
 * @api public
 */

exports.clearCache = function(){
  cache = {};
};

/**
 * Translate filtered code into function calls.
 *
 * @param {String} js
 * @return {String}
 * @api private
 */

function filtered(js) {
  return js.substr(1).split('|').reduce(function(js, filter){
    var parts = filter.split(':')
      , name = parts.shift()
      , args = parts.join(':') || '';
    if (args) args = ', ' + args;
    return 'filters.' + name + '(' + js + args + ')';
  });
};

/**
 * Compute the 1-based line/column of `pos` within `str`.
 *
 * @param {String} str
 * @param {Number} pos
 * @return {Object}
 * @api private
 */

function lineColOf(str, pos){
  var line = 1
    , last = -1;
  for (var i = 0; i < pos && i < str.length; i++) {
    if (str.charAt(i) == '\n') { line++; last = i; }
  }
  return { line: line, col: pos - last };
}

/**
 * Keywords after which a `/` starts a regular expression
 * rather than a division.
 *
 * @type Object
 */

var regexKeywords = {
  'return': true, 'typeof': true, 'instanceof': true, 'in': true,
  'of': true, 'new': true, 'delete': true, 'void': true, 'case': true,
  'do': true, 'else': true, 'yield': true, 'await': true
};

/**
 * Scan JavaScript source starting at `start` within the template `str`
 * and return the index of the closing delimiter `close`, tracking the
 * lexical state (strings, comments, regular expressions and template
 * literals, including nested `${ ... }` interpolations) so that a
 * delimiter appearing inside any of those constructs is not mistaken
 * for the end of the script tag. Division is treated as ordinary code.
 *
 * Returns `{ end: Number }` on success, or `{ end: -1, problem: String,
 * pos: Number }` when a construct is left unterminated, or
 * `{ end: -1 }` when no closing delimiter exists.
 *
 * @param {String} str
 * @param {Number} start
 * @param {String} close
 * @return {Object}
 * @api private
 */

function scanScript(str, start, close){
  var i = start
    , len = str.length
    , clen = close.length
    , modes = ['code']       // 'code' | 'tmpl' stack
    , braces = [0]           // `{}` depth of each code context
    , lastToks = ['start']   // last significant token per code context
    , tmplPos = [];          // position of each unclosed template literal

  function top(a){ return a[a.length - 1]; }
  function setTok(t){ lastToks[lastToks.length - 1] = t; }
  function isId(c){ return /[\w$]/.test(c); }

  while (i < len) {
    if (top(modes) == 'code') {
      if (modes.length == 1 && str.slice(i, i + clen) == close) {
        return { end: i };
      }
      var c = str.charAt(i);
      if (c == "'" || c == '"') {
        var q = i++;
        for (;;) {
          if (i >= len || str.charAt(i) == '\n') {
            return { end: -1, problem: 'Unterminated string literal', pos: q };
          }
          if (str.charAt(i) == '\\') { i += 2; continue; }
          if (str.charAt(i) == c) { i++; break; }
          i++;
        }
        setTok('lit');
      } else if (c == '`') {
        modes.push('tmpl');
        tmplPos.push(i);
        i++;
      } else if (c == '/') {
        var n = str.charAt(i + 1);
        if (n == '/') {
          i += 2;
          while (i < len && str.charAt(i) != '\n') i++;
        } else if (n == '*') {
          var cs = i;
          i += 2;
          for (;;) {
            if (i >= len) {
              return { end: -1, problem: 'Unterminated block comment', pos: cs };
            }
            if (str.charAt(i) == '*' && str.charAt(i + 1) == '/') { i += 2; break; }
            i++;
          }
        } else {
          var lt = top(lastToks)
            , isRegex = lt == 'start' || lt == 'op' || lt == 'kw';
          if (isRegex) {
            // Try a regular expression; bail out to division when a
            // newline or the end of input is hit first (a regex
            // literal cannot span lines).
            var rs = i
              , ok = false
              , inClass = false;
            i++;
            while (i < len) {
              var rc = str.charAt(i);
              if (rc == '\n') break;
              if (rc == '\\') { i += 2; continue; }
              if (inClass) { if (rc == ']') inClass = false; i++; continue; }
              if (rc == '[') { inClass = true; i++; continue; }
              if (rc == '/') { ok = true; i++; break; }
              i++;
            }
            if (ok) {
              while (i < len && isId(str.charAt(i))) i++; // flags
              setTok('lit');
            } else {
              i = rs + 1; // division
              setTok('op');
            }
          } else {
            i++; // division
            setTok('op');
          }
        }
      } else if (c == '{') {
        braces[braces.length - 1]++;
        setTok('op');
        i++;
      } else if (c == '}') {
        if (modes.length > 1 && top(braces) == 0) {
          // closes a `${` interpolation: resume the template literal
          modes.pop();
          braces.pop();
          lastToks.pop();
          tmplPos.pop();
          setTok('lit');
        } else {
          braces[braces.length - 1]--;
          setTok('op');
        }
        i++;
      } else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$') {
        var is = i;
        while (i < len && isId(str.charAt(i))) i++;
        setTok(regexKeywords[str.slice(is, i)] ? 'kw' : 'ident');
      } else if (c >= '0' && c <= '9') {
        while (i < len && /[\w.]/.test(str.charAt(i))) i++;
        setTok('lit');
      } else if (c == ')' || c == ']') {
        setTok('lit');
        i++;
      } else if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f') {
        i++;
      } else {
        setTok('op');
        i++;
      }
    } else {
      // template literal
      var tc = str.charAt(i);
      if (tc == '\\') {
        i += 2;
      } else if (tc == '`') {
        modes.pop();
        tmplPos.pop();
        setTok('lit');
        i++;
      } else if (tc == '$' && str.charAt(i + 1) == '{') {
        modes.push('code');
        braces.push(0);
        lastToks.push('start');
        i += 2;
      } else {
        i++;
      }
    }
  }

  if (tmplPos.length) {
    return { end: -1, problem: 'Unterminated template literal', pos: tmplPos[tmplPos.length - 1] };
  }
  return { end: -1 };
}

/**
 * Build the diagnostic message for an error carrying `ejsBase`
 * ({ message, filename, lineno, colno, str }) and `ejsFrames`
 * (include sites, outermost first).
 *
 * @param {Error} err
 * @return {String}
 * @api private
 */

function formatEjsMessage(err){
  var base = err.ejsBase
    , lines = base.str.split('\n')
    , start = Math.max(base.lineno - 3, 0)
    , end = Math.min(lines.length, base.lineno + 3);

  var context = lines.slice(start, end).map(function(line, i){
    var curr = i + start + 1
      , out = (curr == base.lineno ? ' >> ' : '    ') + curr + '| ' + line;
    if (curr == base.lineno && base.colno) {
      out += '\n' + new Array(6 + String(curr).length + base.colno).join(' ') + '^';
    }
    return out;
  }).join('\n');

  var msg = (base.filename || 'ejs') + ':'
    + base.lineno
    + (base.colno ? ':' + base.colno : '')
    + '\n' + context + '\n\n' + base.message;

  var frames = err.ejsFrames || [];
  if (frames.length) {
    msg += '\nInclude path:';
    for (var i = 0; i < frames.length; i++) {
      msg += '\n    ' + (frames[i].filename || 'ejs') + ':' + frames[i].lineno;
    }
  }
  return msg;
}

/**
 * Create a template error annotated with its source position.
 *
 * @param {String} message
 * @param {String} str
 * @param {String} filename
 * @param {Number} lineno 1-based line
 * @param {Number} colno 1-based column
 * @param {Function} ctor error constructor
 * @return {Error}
 * @api private
 */

function ejsError(message, str, filename, lineno, colno, ctor){
  var err = new (ctor || Error)(message);
  err.ejsBase = {
    message: message,
    filename: filename,
    lineno: lineno,
    colno: colno,
    str: str
  };
  err.ejsFrames = [];
  err.path = filename;
  err.message = formatEjsMessage(err);
  return err;
}

/**
 * Record an include site on `err` (outermost first) and rebuild
 * its message, so errors bubble up with the full include path.
 *
 * @param {Error} err
 * @param {String} filename
 * @param {Number} lineno
 * @return {Error}
 * @api private
 */

function addIncludeFrame(err, filename, lineno){
  if (!err.ejsBase) return err;
  (err.ejsFrames = err.ejsFrames || []).unshift({ filename: filename, lineno: lineno });
  err.message = formatEjsMessage(err);
  return err;
}

/**
 * Re-throw the given `err` in context to the
 * `str` of ejs, `filename`, and `lineno`.
 *
 * NOTE: this function is serialized into generated template code via
 * `rethrow.toString()`, so it must remain self-contained.
 *
 * @param {Error} err
 * @param {String} str
 * @param {String} filename
 * @param {String} lineno
 * @api private
 */

function rethrow(err, str, filename, lineno){
  var base = err.ejsBase;
  if (!base) {
    base = err.ejsBase = {
      message: err.message,
      filename: filename,
      lineno: lineno,
      str: str
    };
    err.ejsFrames = [];
  } else {
    // already reported against an included template: record this
    // include site (outermost first) instead of re-attributing
    (err.ejsFrames = err.ejsFrames || []).unshift({ filename: filename, lineno: lineno });
  }

  var lines = base.str.split('\n')
    , start = Math.max(base.lineno - 3, 0)
    , end = Math.min(lines.length, base.lineno + 3);

  // Error context
  var context = lines.slice(start, end).map(function(line, i){
    var curr = i + start + 1
      , out = (curr == base.lineno ? ' >> ' : '    ') + curr + '| ' + line;
    if (curr == base.lineno && base.colno) {
      out += '\n' + new Array(6 + String(curr).length + base.colno).join(' ') + '^';
    }
    return out;
  }).join('\n');

  // Alter exception message
  var msg = (base.filename || 'ejs') + ':'
    + base.lineno
    + (base.colno ? ':' + base.colno : '')
    + '\n' + context + '\n\n' + base.message;

  var frames = err.ejsFrames || [];
  if (frames.length) {
    msg += '\nInclude path:';
    for (var i = 0; i < frames.length; i++) {
      msg += '\n    ' + (frames[i].filename || 'ejs') + ':' + frames[i].lineno;
    }
  }

  err.path = base.filename;
  err.message = msg;

  throw err;
}

/**
 * Map a position in the generated function body back to the
 * template source using the segment map produced while parsing.
 *
 * @param {Array} map segments `{ gl, gc, tl, tc }`
 * @param {Number} gl generated line
 * @param {Number} gc generated column
 * @return {Object} `{ line, col }`
 * @api private
 */

function mapGeneratedToTemplate(map, gl, gc){
  var seg = null;
  for (var i = 0; i < map.length; i++) {
    var s = map[i];
    if (s.gl < gl || (s.gl == gl && s.gc <= gc)) seg = s;
    else break;
  }
  if (!seg) return { line: gl, col: gc };
  if (seg.gl == gl) return { line: seg.tl, col: seg.tc + (gc - seg.gc) };
  return { line: seg.tl + (gl - seg.gl), col: gc };
}

/**
 * Compile-check the generated function `body` without executing any
 * of it, and report syntax errors against the template source.
 *
 * @param {String} body generated function body
 * @param {String} str template source
 * @param {String} filename
 * @param {Array} map segment map from `parseTemplate`
 * @api private
 */

function validateSyntax(body, str, filename, map){
  try {
    new vm.Script('(function (locals, filters, escape, rethrow) {\n' + body + '\n})', { filename: 'ejs' });
  } catch (err) {
    var lineno = 0
      , colno = 0
      , lines = (err.stack || '').split('\n')
      , m = /:(\d+)\s*$/.exec(lines[0] || '');
    if (m) lineno = parseInt(m[1], 10) - 1; // body starts on script line 2
    for (var i = 1; i < lines.length; i++) {
      if (/^\s*\^\s*$/.test(lines[i])) { colno = lines[i].indexOf('^') + 1; break; }
    }
    var pos = mapGeneratedToTemplate(map, lineno, colno);
    throw ejsError(err.message, str, filename, pos.line, pos.col, SyntaxError);
  }
}

/**
 * Parse the given `str` of ejs, returning an object with the
 * generated function `code` and a `map` of generated positions
 * back to template positions.
 *
 * @param {String} str
 * @param {Object} options
 * @return {Object}
 * @api private
 */

function parseTemplate(str, options){
  var options = options || {}
    , open = options.open || exports.open || '<%'
    , close = options.close || exports.close || '%>'
    , filename = options.filename
    , compileDebug = options.compileDebug !== false
    , buf = ""
    , map = []
    , genLine = 1
    , genCol = 1;

  // Append `s` to the generated body, tracking its line/column.
  function add(s){
    buf += s;
    var nl = s.lastIndexOf('\n');
    if (nl < 0) {
      genCol += s.length;
    } else {
      genLine += (s.match(/\n/g) || []).length;
      genCol = s.length - nl;
    }
  }

  add('var buf = [];');
  if (false !== options._with) add('\nwith (locals || {}) { (function(){ ');
  add('\n buf.push(\'');

  var lineno = 1;

  var consumeEOL = false;
  for (var i = 0, len = str.length; i < len; ++i) {
    var stri = str[i];
    if (str.slice(i, open.length + i) == open) {
      var tagPos = lineColOf(str, i);
      i += open.length

      var prefix, postfix, line = (compileDebug ? '__stack.lineno=' : '') + lineno;
      switch (str[i]) {
        case '=':
          prefix = "', escape((" + line + ', ';
          postfix = ")), '";
          ++i;
          break;
        case '-':
          prefix = "', (" + line + ', ';
          postfix = "), '";
          ++i;
          break;
        default:
          prefix = "');" + line + ';';
          postfix = "; buf.push('";
      }

      var jsPos = lineColOf(str, i)
        , scan = scanScript(str, i, close);

      if (scan.end < 0){
        if (scan.problem) {
          var prob = lineColOf(str, scan.pos);
          throw ejsError(scan.problem, str, filename, prob.line, prob.col, SyntaxError);
        }
        throw ejsError('Could not find matching close tag "' + close + '".', str, filename, tagPos.line, tagPos.col);
      }

      var end = scan.end;

      var js = str.substring(i, end)
        , start = i
        , include = null
        , n = 0;

      if ('-' == js[js.length-1]){
        js = js.substring(0, js.length - 2);
        consumeEOL = true;
      }

      if (0 == js.trim().indexOf('include')) {
        var name = js.trim().slice(7).trim();
        if (!filename) throw new Error('filename option is required for includes');
        var path = resolveInclude(name, filename);
        include = read(path, 'utf8');
        var child;
        try {
          child = parseTemplate(include, { filename: path, _with: false, open: open, close: close, compileDebug: compileDebug });
          validateSyntax(child.code, include, path, child.map);
        } catch (err) {
          throw addIncludeFrame(err, filename, jsPos.line);
        }
        if (compileDebug) {
          var childStack = '{ lineno: 1, input: '
            + JSON.stringify(include) + ', filename: ' + JSON.stringify(path) + ' }';
          add("'); __stack.lineno=" + jsPos.line + "; buf.push((function(){ var __stack = "
            + childStack + "; try {"
            + child.code
            + "} catch (err) { rethrow(err, __stack.input, __stack.filename, __stack.lineno); } })()); buf.push('");
        } else {
          add("' + (function(){" + child.code + "})() + '");
        }
        js = '';
      }

      while (~(n = js.indexOf("\n", n))) n++, lineno++;

      switch(js.substr(0, 1)) {
        case ':':
          js = filtered(js);
          break;
        case '%':
          js = " buf.push('<%" + js.substring(1).replace(/'/g, "\\'") + "%>');";
          break;
        case '#':
          js = "";
          break;
      }

      if (js) {
        if (js.lastIndexOf('//') > js.lastIndexOf('\n')) js += '\n';
        add(prefix);
        map.push({ gl: genLine, gc: genCol, tl: jsPos.line, tc: jsPos.col });
        add(js);
        add(postfix);
      }
      i += end - start + close.length - 1;

    } else if (stri == "\\") {
      add("\\\\");
    } else if (stri == "'") {
      add("\\'");
    } else if (stri == "\r") {
      // ignore
    } else if (stri == "\n") {
      if (consumeEOL) {
        consumeEOL = false;
      } else {
        add("\\n");
        lineno++;
      }
    } else {
      add(stri);
    }
  }

  if (false !== options._with) add("'); })();\n} \nreturn buf.join('');");
  else add("');\nreturn buf.join('');");
  return { code: buf, map: map };
}

/**
 * Parse the given `str` of ejs, returning the function body.
 *
 * @param {String} str
 * @return {String}
 * @api public
 */

var parse = exports.parse = function(str, options){
  return parseTemplate(str, options).code;
};

/**
 * Compile the given `str` of ejs into a `Function`.
 *
 * @param {String} str
 * @param {Object} options
 * @return {Function}
 * @api public
 */

var compile = exports.compile = function(str, options){
  options = options || {};
  var escape = options.escape || utils.escape;

  var input = JSON.stringify(str)
    , compileDebug = options.compileDebug !== false
    , client = options.client
    , filename = options.filename
        ? JSON.stringify(options.filename)
        : 'undefined';

  var parsed = parseTemplate(str, options);
  validateSyntax(parsed.code, str, options.filename, parsed.map);

  if (compileDebug) {
    // Adds the fancy stack trace meta info
    str = [
      'var __stack = { lineno: 1, input: ' + input + ', filename: ' + filename + ' };',
      rethrow.toString(),
      'try {',
      parsed.code,
      '} catch (err) {',
      '  rethrow(err, __stack.input, __stack.filename, __stack.lineno);',
      '}'
    ].join("\n");
  } else {
    str = parsed.code;
  }

  if (options.debug) console.log(str);
  if (client) str = 'escape = escape || ' + escape.toString() + ';\n' + str;

  try {
    var fn = new Function('locals, filters, escape, rethrow', str);
  } catch (err) {
    if ('SyntaxError' == err.name) {
      err.message += options.filename
        ? ' in ' + filename
        : ' while compiling ejs';
    }
    throw err;
  }

  if (client) return fn;

  return function(locals){
    return fn.call(this, locals, filters, escape, rethrow);
  }
};

/**
 * Render the given `str` of ejs.
 *
 * Options:
 *
 *   - `locals`          Local variables object
 *   - `cache`           Compiled functions are cached, requires `filename`
 *   - `filename`        Used by `cache` to key caches
 *   - `scope`           Function execution context
 *   - `debug`           Output generated function body
 *   - `open`            Open tag, defaulting to "<%"
 *   - `close`           Closing tag, defaulting to "%>"
 *
 * @param {String} str
 * @param {Object} options
 * @return {String}
 * @api public
 */

exports.render = function(str, options){
  var fn
    , options = options || {};

  if (options.cache) {
    if (options.filename) {
      fn = cache[options.filename] || (cache[options.filename] = compile(str, options));
    } else {
      throw new Error('"cache" option requires "filename".');
    }
  } else {
    fn = compile(str, options);
  }

  options.__proto__ = options.locals;
  return fn.call(options.scope, options);
};

/**
 * Render an EJS file at the given `path` and callback `fn(err, str)`.
 *
 * @param {String} path
 * @param {Object|Function} options or callback
 * @param {Function} fn
 * @api public
 */

exports.renderFile = function(path, options, fn){
  var key = path + ':string';

  if ('function' == typeof options) {
    fn = options, options = {};
  }

  options.filename = path;

  var str;
  try {
    str = options.cache
      ? cache[key] || (cache[key] = read(path, 'utf8'))
      : read(path, 'utf8');
  } catch (err) {
    fn(err);
    return;
  }
  try {
    fn(null, exports.render(str, options));
  } catch (err) {
    fn(err);
  }
};

/**
 * Resolve include `name` relative to `filename`.
 *
 * @param {String} name
 * @param {String} filename
 * @return {String}
 * @api private
 */

function resolveInclude(name, filename) {
  var path = join(dirname(filename), name);
  var ext = extname(name);
  if (!ext) path += '.ejs';
  return path;
}

// express support

exports.__express = exports.renderFile;

/**
 * Expose to require().
 */

if (require.extensions) {
  require.extensions['.ejs'] = function (module, filename) {
    filename = filename || module.filename;
    var options = { filename: filename, client: true }
      , template = fs.readFileSync(filename).toString()
      , fn = compile(template, options);
    module._compile('module.exports = ' + fn.toString() + ';', filename);
  };
} else if (require.registerExtension) {
  require.registerExtension('.ejs', function(src) {
    return compile(src, {});
  });
}
