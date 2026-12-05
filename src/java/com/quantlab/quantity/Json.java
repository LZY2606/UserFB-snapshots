package com.quantlab.quantity;

import java.math.BigDecimal;
import java.math.BigInteger;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/**
 * Tiny JSON parser/encoder for the local CLI and HTTP API.
 *
 * <p>Only the JDK is used (the task forbids adding numeric libraries beyond the JDK; a JSON
 * dependency would also be unnecessary). Objects parse to {@link LinkedHashMap}, arrays to
 * {@link ArrayList}; integral numbers parse to {@link Long} (or {@link BigInteger} when huge),
 * decimal numbers to {@link BigDecimal}.
 */
public final class Json {

    private Json() {
    }

    // ------------------------------------------------------------------ parsing

    public static Object parse(String input) {
        Parser parser = new Parser(input);
        Object value = parser.parseValue();
        parser.skipWhitespace();
        if (!parser.atEnd()) {
            throw new IllegalArgumentException("trailing characters after JSON value at " + parser.pos);
        }
        return value;
    }

    @SuppressWarnings("unchecked")
    public static Map<String, Object> parseObject(String input) {
        Object value = parse(input);
        if (!(value instanceof Map<?, ?>)) {
            throw new IllegalArgumentException("expected a JSON object");
        }
        return (Map<String, Object>) value;
    }

    private static final class Parser {
        private final String s;
        private int pos;

        Parser(String s) {
            this.s = s;
        }

        boolean atEnd() {
            return pos >= s.length();
        }

        void skipWhitespace() {
            while (pos < s.length()) {
                char c = s.charAt(pos);
                if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                    pos++;
                } else {
                    break;
                }
            }
        }

        Object parseValue() {
            skipWhitespace();
            if (atEnd()) {
                throw new IllegalArgumentException("unexpected end of JSON");
            }
            char c = s.charAt(pos);
            switch (c) {
                case '{':
                    return parseObject();
                case '[':
                    return parseArray();
                case '"':
                    return parseString();
                case 't':
                case 'f':
                    return parseBoolean();
                case 'n':
                    return parseNull();
                default:
                    if (c == '-' || (c >= '0' && c <= '9')) {
                        return parseNumber();
                    }
                    throw new IllegalArgumentException("unexpected character '" + c + "' at " + pos);
            }
        }

        Map<String, Object> parseObject() {
            Map<String, Object> map = new LinkedHashMap<>();
            expect('{');
            skipWhitespace();
            if (peek() == '}') {
                pos++;
                return map;
            }
            while (true) {
                skipWhitespace();
                String key = parseString();
                skipWhitespace();
                expect(':');
                Object value = parseValue();
                map.put(key, value);
                skipWhitespace();
                char separator = next();
                if (separator == '}') {
                    return map;
                }
                if (separator != ',') {
                    throw new IllegalArgumentException("expected ',' or '}' at " + pos);
                }
            }
        }

        List<Object> parseArray() {
            List<Object> list = new ArrayList<>();
            expect('[');
            skipWhitespace();
            if (peek() == ']') {
                pos++;
                return list;
            }
            while (true) {
                list.add(parseValue());
                skipWhitespace();
                char separator = next();
                if (separator == ']') {
                    return list;
                }
                if (separator != ',') {
                    throw new IllegalArgumentException("expected ',' or ']' at " + pos);
                }
            }
        }

        String parseString() {
            expect('"');
            StringBuilder out = new StringBuilder();
            while (true) {
                if (atEnd()) {
                    throw new IllegalArgumentException("unterminated string");
                }
                char c = s.charAt(pos++);
                if (c == '"') {
                    return out.toString();
                }
                if (c == '\\') {
                    if (atEnd()) {
                        throw new IllegalArgumentException("unterminated escape");
                    }
                    char escaped = s.charAt(pos++);
                    switch (escaped) {
                        case '"':
                            out.append('"');
                            break;
                        case '\\':
                            out.append('\\');
                            break;
                        case '/':
                            out.append('/');
                            break;
                        case 'b':
                            out.append('\b');
                            break;
                        case 'f':
                            out.append('\f');
                            break;
                        case 'n':
                            out.append('\n');
                            break;
                        case 'r':
                            out.append('\r');
                            break;
                        case 't':
                            out.append('\t');
                            break;
                        case 'u': {
                            if (pos + 4 > s.length()) {
                                throw new IllegalArgumentException("bad unicode escape");
                            }
                            String hex = s.substring(pos, pos + 4);
                            out.append((char) Integer.parseInt(hex, 16));
                            pos += 4;
                            break;
                        }
                        default:
                            throw new IllegalArgumentException("bad escape \\" + escaped);
                    }
                } else {
                    out.append(c);
                }
            }
        }

        Boolean parseBoolean() {
            if (s.startsWith("true", pos)) {
                pos += 4;
                return Boolean.TRUE;
            }
            if (s.startsWith("false", pos)) {
                pos += 5;
                return Boolean.FALSE;
            }
            throw new IllegalArgumentException("invalid boolean at " + pos);
        }

        Object parseNull() {
            if (s.startsWith("null", pos)) {
                pos += 4;
                return null;
            }
            throw new IllegalArgumentException("invalid null at " + pos);
        }

        Object parseNumber() {
            int start = pos;
            if (peek() == '-') {
                pos++;
            }
            while (pos < s.length() && isNumberChar(s.charAt(pos))) {
                pos++;
            }
            String token = s.substring(start, pos);
            if (token.contains(".") || token.contains("e") || token.contains("E")) {
                return new BigDecimal(token);
            }
            try {
                return Long.valueOf(token);
            } catch (NumberFormatException ex) {
                return new BigInteger(token);
            }
        }

        private static boolean isNumberChar(char c) {
            return (c >= '0' && c <= '9') || c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-';
        }

        char peek() {
            if (atEnd()) {
                throw new IllegalArgumentException("unexpected end of JSON");
            }
            return s.charAt(pos);
        }

        char next() {
            if (atEnd()) {
                throw new IllegalArgumentException("unexpected end of JSON");
            }
            return s.charAt(pos++);
        }

        void expect(char expected) {
            skipWhitespace();
            char actual = next();
            if (actual != expected) {
                throw new IllegalArgumentException("expected '" + expected + "' but found '" + actual + "' at " + (pos - 1));
            }
        }
    }

    // ------------------------------------------------------------------ encoding

    public static String write(Object value) {
        StringBuilder out = new StringBuilder();
        writeValue(out, value);
        return out.toString();
    }

    @SuppressWarnings("unchecked")
    private static void writeValue(StringBuilder out, Object value) {
        if (value == null) {
            out.append("null");
        } else if (value instanceof String str) {
            writeString(out, str);
        } else if (value instanceof Boolean b) {
            out.append(b.booleanValue());
        } else if (value instanceof Rational r) {
            // Rationals are emitted as {"num":"...","den":"..."} by callers; bare Rational
            // falls back to its fraction string.
            writeString(out, r.toFractionString());
        } else if (value instanceof Map<?, ?> map) {
            out.append('{');
            boolean first = true;
            for (Map.Entry<?, ?> entry : map.entrySet()) {
                if (!first) {
                    out.append(',');
                }
                first = false;
                writeString(out, String.valueOf(entry.getKey()));
                out.append(':');
                writeValue(out, entry.getValue());
            }
            out.append('}');
        } else if (value instanceof Iterable<?> iterable) {
            out.append('[');
            boolean first = true;
            for (Object item : iterable) {
                if (!first) {
                    out.append(',');
                }
                first = false;
                writeValue(out, item);
            }
            out.append(']');
        } else if (value instanceof Object[] array) {
            out.append('[');
            for (int i = 0; i < array.length; i++) {
                if (i > 0) {
                    out.append(',');
                }
                writeValue(out, array[i]);
            }
            out.append(']');
        } else if (value instanceof Number number) {
            out.append(number.toString());
        } else {
            writeString(out, value.toString());
        }
    }

    public static void writeString(StringBuilder out, String value) {
        out.append('"');
        for (int i = 0; i < value.length(); i++) {
            char c = value.charAt(i);
            switch (c) {
                case '"':
                    out.append("\\\"");
                    break;
                case '\\':
                    out.append("\\\\");
                    break;
                case '\b':
                    out.append("\\b");
                    break;
                case '\f':
                    out.append("\\f");
                    break;
                case '\n':
                    out.append("\\n");
                    break;
                case '\r':
                    out.append("\\r");
                    break;
                case '\t':
                    out.append("\\t");
                    break;
                default:
                    if (c < 0x20) {
                        out.append(String.format("\\u%04x", (int) c));
                    } else {
                        out.append(c);
                    }
            }
        }
        out.append('"');
    }

    // ------------------------------------------------------------- typed helpers

    public static String string(Map<String, Object> map, String key, String fallback) {
        Object v = map.get(key);
        return v == null ? fallback : String.valueOf(v);
    }

    public static long Long(Map<String, Object> map, String key, long fallback) {
        Object v = map.get(key);
        if (v instanceof Number n) {
            return n.longValue();
        }
        if (v instanceof String s && !s.isEmpty()) {
            try {
                return Long.parseLong(s.trim());
            } catch (NumberFormatException ignored) {
                return fallback;
            }
        }
        return fallback;
    }

    public static Integer integer(Map<String, Object> map, String key, Integer fallback) {
        Object v = map.get(key);
        if (v instanceof Number n) {
            return n.intValue();
        }
        if (v instanceof String s && !s.isEmpty()) {
            try {
                return Integer.parseInt(s.trim());
            } catch (NumberFormatException ignored) {
                return fallback;
            }
        }
        return fallback;
    }

    /** Read a rational from either {"num":"1","den":"3"} or the string "1/3". */
    public static Rational rational(Map<String, Object> map, String key) {
        Object v = map.get(key);
        if (v instanceof Map<?, ?> r) {
            Object n = r.get("num");
            Object d = r.get("den");
            if (n != null && d != null) {
                return Rational.of(new BigInteger(String.valueOf(n)), new BigInteger(String.valueOf(d)));
            }
        }
        if (v instanceof String s) {
            return parseRationalString(s);
        }
        return null;
    }

    public static Rational parseRationalString(String s) {
        String t = s.trim();
        int slash = t.indexOf('/');
        if (slash >= 0) {
            return Rational.of(
                    new BigInteger(t.substring(0, slash).trim()),
                    new BigInteger(t.substring(slash + 1).trim()));
        }
        // Allow a plain decimal constraint such as "25.4" as an exact rational.
        if (t.contains(".") || t.contains("e") || t.contains("E")) {
            QuantitySyntax.ParseResult parsed = QuantitySyntax.parse(t);
            if (parsed.isComplete()) {
                return parsed.valueInUnit();
            }
            throw new IllegalArgumentException("cannot parse rational constraint: " + s);
        }
        return Rational.of(new BigInteger(t), BigInteger.ONE);
    }

    public static Map<String, Object> rationalJson(Rational r) {
        Map<String, Object> map = new LinkedHashMap<>();
        map.put("num", r.numerator().toString());
        map.put("den", r.denominator().toString());
        return map;
    }
}
