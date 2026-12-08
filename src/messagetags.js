'use strict';

module.exports.decodeValue = decodeValue;
module.exports.encodeValue = encodeValue;
module.exports.decode = decode;
module.exports.encode = encode;

function decodeValue(value) {
    // Fast path: tag values without a backslash have nothing to unescape.
    // The regex version had to scan even plain values, which dominates on the
    // large client-tag values seen on real streams.
    if (value.indexOf('\\') === -1) {
        return value;
    }

    let result = '';
    let seg_start = 0;

    for (let i = 0; i < value.length; i++) {
        if (value.charCodeAt(i) !== 92 /* '\\' */) {
            continue;
        }

        result += value.slice(seg_start, i);

        const next = value.charAt(i + 1);
        if (next === '\\') {
            result += '\\';
            i += 1;
        } else if (next === ':') {
            result += ';';
            i += 1;
        } else if (next === 's') {
            result += ' ';
            i += 1;
        } else if (next === 'n') {
            result += '\n';
            i += 1;
        } else if (next === 'r') {
            result += '\r';
            i += 1;
        }
        // Any other (or no) following character drops the lone backslash,
        // matching the regex's invalid-escape behaviour.

        seg_start = i + 1;
    }

    result += value.slice(seg_start);
    return result;
}

const vals_map = {
    '\\': '\\\\',
    ';': '\\:',
    ' ': '\\s',
    '\n': '\\n',
    '\r': '\\r',
};

const val_lookup = /\\|;| |\n|\r/gi;

function encodeValue(value) {
    return value.replace(val_lookup, m => vals_map[m] || '');
}

function decode(tag_str) {
    const tags = Object.create(null);
    const tag_parts = tag_str.split(';');

    for (let i = 0; i < tag_parts.length; i++) {
        const tag = tag_parts[i];
        const eq_pos = tag.indexOf('=');
        const key = (eq_pos === -1 ? tag : tag.substring(0, eq_pos)).toLowerCase();

        if (!key) {
            continue;
        }

        const value = decodeValue(eq_pos === -1 ? '' : tag.substring(eq_pos + 1));
        tags[key] = value;
    }

    return tags;
}

function encode(tags, separator = ';') {
    const parts = Object.keys(tags).map(key => {
        const val = tags[key];

        if (typeof val === 'boolean') {
            return key;
        }

        return key + '=' + encodeValue(val.toString());
    });

    return parts.join(separator);
}
