package com.quantlab.quantity;

import java.math.BigInteger;

/**
 * Syntax classification for the quantity text box.
 *
 * <p>The grammar accepts:
 * <ul>
 *   <li>finite decimal literals: {@code 1}, {@code 25.4}, {@code 1.}, {@code .5} (the last two
 *       are drafts when the text ends right there because the user is still typing),</li>
 *   <li>scientific notation with a signed exponent: {@code 1e-3}, {@code 1.5E+2}.</li>
 * </ul>
 *
 * <p>Inputs that are clearly mid-edit — empty string, a lone sign, a trailing decimal point,
 * an exponent marker without digits ({@code 1e-}) — are classified as {@link Kind#DRAFT}:
 * they must never be coerced to zero and never produce a submitted value or a hard error.
 * Malformed text ({@code abc}, {@code 1.2.3}) is {@link Kind#INVALID}.
 *
 * <p>Constraints (materials/requirements.md): scientific exponent in [-18, 18],
 * at most 30 significant decimal digits. All values are built as integer rationals;
 * no floating point is used.
 */
public final class QuantitySyntax {

    public static final int MIN_EXPONENT = -18;
    public static final int MAX_EXPONENT = 18;
    public static final int MAX_SIGNIFICANT_DIGITS = 30;

    public enum Kind {
        /** Empty text or a typing fragment that is expected to become a number. */
        DRAFT,
        /** A complete, parseable number satisfying the range/digit constraints. */
        COMPLETE,
        /** Present text that cannot be part of the accepted grammar or violates a limit. */
        INVALID
    }

    /** Stable machine-readable codes shared with the JavaScript core. */
    public static final String CODE_EMPTY = "EMPTY";
    public static final String CODE_SIGN_ONLY = "SIGN_ONLY";
    public static final String CODE_TRAILING_DOT = "TRAILING_DOT";
    public static final String CODE_LEADING_DOT_NO_DIGIT = "LEADING_DOT_NO_DIGIT";
    public static final String CODE_EXPONENT_INCOMPLETE = "EXPONENT_INCOMPLETE";
    public static final String CODE_SYNTAX = "SYNTAX";
    public static final String CODE_EXPONENT_RANGE = "EXPONENT_RANGE";
    public static final String CODE_SIGNIFICANT_DIGITS = "SIGNIFICANT_DIGITS_LIMIT";

    private QuantitySyntax() {
    }

    public static final class ParseResult {
        private final Kind kind;
        private final String code;
        private final String message;
        /** For COMPLETE: the literal value in the chosen display unit (before the mm factor). */
        private final Rational valueInUnit;
        private final int significantDigits;
        private final Integer exponent;

        private ParseResult(Kind kind, String code, String message,
                             Rational valueInUnit, int significantDigits, Integer exponent) {
            this.kind = kind;
            this.code = code;
            this.message = message;
            this.valueInUnit = valueInUnit;
            this.significantDigits = significantDigits;
            this.exponent = exponent;
        }

        public Kind kind() {
            return kind;
        }

        public String code() {
            return code;
        }

        public String message() {
            return message;
        }

        public Rational valueInUnit() {
            return valueInUnit;
        }

        public int significantDigits() {
            return significantDigits;
        }

        public Integer exponent() {
            return exponent;
        }

        public boolean isDraft() {
            return kind == Kind.DRAFT;
        }

        public boolean isComplete() {
            return kind == Kind.COMPLETE;
        }

        public boolean isInvalid() {
            return kind == Kind.INVALID;
        }
    }

    private static ParseResult draft(String code, String message) {
        return new ParseResult(Kind.DRAFT, code, message, null, 0, null);
    }

    private static ParseResult invalid(String code, String message) {
        return new ParseResult(Kind.INVALID, code, message, null, 0, null);
    }

    public static ParseResult parse(String raw) {
        String text = raw == null ? "" : raw;
        int len = text.length();
        if (len == 0) {
            return draft(CODE_EMPTY, "输入为空：请输入长度数值（支持小数与科学记数法，如 25.4、1e-3）");
        }

        int i = 0;
        boolean negative = false;
        char first = text.charAt(0);
        if (first == '-' || first == '+') {
            negative = first == '-';
            i++;
            if (i == len) {
                return draft(CODE_SIGN_ONLY,
                        negative ? "只有负号“-”，还不是完整数字，请继续输入数字"
                                 : "只有正号“+”，还不是完整数字，请继续输入数字");
            }
        }

        // Mantissa digit run (all digits around the decimal point, dots handled separately).
        StringBuilder mantissaDigits = new StringBuilder();
        boolean hasMantissaDigit = false;
        int digitsBeforeDot = 0;
        while (i < len && isDigit(text.charAt(i))) {
            mantissaDigits.append(text.charAt(i));
            hasMantissaDigit = true;
            digitsBeforeDot++;
            i++;
        }

        boolean hasDot = false;
        int digitsAfterDot = 0;
        if (i < len && text.charAt(i) == '.') {
            hasDot = true;
            i++;
            int digitsAfterDotStart = i;
            while (i < len && isDigit(text.charAt(i))) {
                mantissaDigits.append(text.charAt(i));
                hasMantissaDigit = true;
                digitsAfterDot++;
                i++;
            }
            if (digitsAfterDot == 0) {
                // The dot was not followed by a mantissa digit.
                if (i == len) {
                    // Text ends right after the dot: mid-edit draft (".", "-.", "1.", "-12.").
                    if (!hasMantissaDigit) {
                        return draft(CODE_LEADING_DOT_NO_DIGIT,
                                "只有小数点“" + text.substring(Math.max(0, i - 1)) + "”，请继续输入小数数字");
                    }
                    return draft(CODE_TRAILING_DOT,
                            "末尾的小数点“.”尚未完成，请继续输入小数位或指数（如 1.2、1.e3）");
                }
                char afterDot = text.charAt(i);
                if (afterDot == 'e' || afterDot == 'E') {
                    // "1.e2" is a complete literal; "1.e" falls through to the exponent draft.
                } else {
                    return invalid(CODE_SYNTAX, "小数点后需要数字，但遇到了“" + afterDot + "”");
                }
            }
        }

        Integer exponent = null;
        if (i < len && (text.charAt(i) == 'e' || text.charAt(i) == 'E')) {
            int exponentStart = i;
            char eMarker = text.charAt(i);
            i++;
            boolean exponentNegative = false;
            if (i < len && (text.charAt(i) == '+' || text.charAt(i) == '-')) {
                exponentNegative = text.charAt(i) == '-';
                i++;
            }
            int exponentDigitsStart = i;
            while (i < len && isDigit(text.charAt(i))) {
                i++;
            }
            int exponentDigitCount = i - exponentDigitsStart;
            if (exponentDigitCount == 0) {
                String fragment = text.substring(exponentStart);
                if (i == len) {
                    return draft(CODE_EXPONENT_INCOMPLETE,
                            "科学计数法的指数尚未写完（当前片段“" + fragment
                                    + "”），请继续输入指数数字，例如 1e-3");
                }
                return invalid(CODE_SYNTAX, "科学计数法指数格式错误：“" + fragment + "”中指数符号后需要数字");
            }
            if (i != len) {
                return invalid(CODE_SYNTAX, "科学计数法指数之后存在多余字符“" + text.charAt(i) + "”");
            }
            String exponentDigits = text.substring(exponentDigitsStart, i);
            BigInteger exponentValue;
            try {
                exponentValue = new BigInteger(exponentDigits);
            } catch (NumberFormatException ex) {
                return invalid(CODE_SYNTAX, "科学计数法指数不是合法整数");
            }
            if (exponentNegative) {
                exponentValue = exponentValue.negate();
            }
            if (exponentValue.compareTo(BigInteger.valueOf(MIN_EXPONENT)) < 0
                    || exponentValue.compareTo(BigInteger.valueOf(MAX_EXPONENT)) > 0) {
                return invalid(CODE_EXPONENT_RANGE,
                        "科学计数法指数必须在 " + MIN_EXPONENT + " 到 " + MAX_EXPONENT + " 之间，当前为 "
                                + exponentValue.toString());
            }
            exponent = exponentValue.intValueExact();
        } else if (i != len) {
            char bad = text.charAt(i);
            if (bad == '.' && hasDot) {
                return invalid(CODE_SYNTAX, "数字中出现了多个小数点");
            }
            return invalid(CODE_SYNTAX, "无法识别的字符“" + bad + "”（仅允许数字、小数点、e/E 与正负号）");
        }

        if (!hasMantissaDigit) {
            // e.g. "." handled above when at end; anything else reaching here is malformed.
            return invalid(CODE_SYNTAX, "数字缺少整数或小数位");
        }

        String digits = mantissaDigits.toString();
        int significantDigits = countSignificantDigits(digits);
        if (significantDigits > MAX_SIGNIFICANT_DIGITS) {
            return invalid(CODE_SIGNIFICANT_DIGITS,
                    "十进制有效数字最多 " + MAX_SIGNIFICANT_DIGITS + " 位，当前约 " + significantDigits + " 位");
        }

        // Literal rational: sign * D * 10^(exponent - fractionalDigits),
        // where D is the mantissa digit sequence as an integer and fractionalDigits is the
        // number of mantissa digits after the decimal point.
        int fractionalDigits = digits.length() - digitsBeforeDot;
        int power = (exponent == null ? 0 : exponent) - fractionalDigits;
        BigInteger mantissaInteger = new BigInteger(digits);
        Rational value;
        if (mantissaInteger.signum() == 0) {
            value = Rational.ZERO;
        } else if (power >= 0) {
            value = Rational.of(mantissaInteger.multiply(BigInteger.TEN.pow(power)), BigInteger.ONE);
        } else {
            value = Rational.of(mantissaInteger, BigInteger.TEN.pow(-power));
        }
        if (negative) {
            value = value.negate();
        }
        return new ParseResult(Kind.COMPLETE, "OK",
                "完整数字，可解析为精确有理数 " + value.toFractionString(),
                value, significantDigits, exponent);
    }

    private static boolean isDigit(char c) {
        return c >= '0' && c <= '9';
    }

    /** Significant digits of a concatenated mantissa digit run: strip leading zeroes. */
    static int countSignificantDigits(String digits) {
        int firstNonZero = 0;
        while (firstNonZero < digits.length() && digits.charAt(firstNonZero) == '0') {
            firstNonZero++;
        }
        if (firstNonZero == digits.length()) {
            return 1; // the number is zero; count the single significant zero convention
        }
        return digits.length() - firstNonZero;
    }
}
