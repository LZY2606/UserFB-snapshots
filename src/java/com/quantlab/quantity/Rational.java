package com.quantlab.quantity;

import java.math.BigInteger;
import java.util.Objects;

/**
 * Exact signed rational used to store millimetre values as integer numerator / denominator.
 *
 * <p>Invariants: denominator is always positive and the fraction is reduced by the greatest
 * common divisor. All arithmetic is exact; no floating point is used anywhere in this service.
 */
public final class Rational implements Comparable<Rational> {

    public static final Rational ZERO = new Rational(BigInteger.ZERO, BigInteger.ONE);
    public static final Rational ONE = Rational.of(1, 1);

    private final BigInteger num;
    private final BigInteger den;

    private Rational(BigInteger numerator, BigInteger denominator) {
        if (denominator == null || numerator == null) {
            throw new NullPointerException("rational components must not be null");
        }
        if (denominator.signum() == 0) {
            throw new IllegalArgumentException("zero denominator");
        }
        if (denominator.signum() < 0) {
            numerator = numerator.negate();
            denominator = denominator.negate();
        }
        BigInteger g = numerator.abs().gcd(denominator);
        if (g.signum() > 0 && !g.equals(BigInteger.ONE)) {
            numerator = numerator.divide(g);
            denominator = denominator.divide(g);
        }
        this.num = numerator;
        this.den = denominator;
    }

    public static Rational of(BigInteger numerator, BigInteger denominator) {
        return new Rational(numerator, denominator);
    }

    public static Rational of(long numerator, long denominator) {
        return new Rational(BigInteger.valueOf(numerator), BigInteger.valueOf(denominator));
    }

    public static Rational integer(long value) {
        return Rational.of(value, 1L);
    }

    public BigInteger numerator() {
        return num;
    }

    public BigInteger denominator() {
        return den;
    }

    public boolean isZero() {
        return num.signum() == 0;
    }

    public int signum() {
        return num.signum();
    }

    public Rational multiply(Rational other) {
        return new Rational(num.multiply(other.num), den.multiply(other.den));
    }

    public Rational divide(Rational other) {
        if (other.isZero()) {
            throw new ArithmeticException("division by zero rational");
        }
        return new Rational(num.multiply(other.den), den.multiply(other.num));
    }

    public Rational add(Rational other) {
        return new Rational(
                num.multiply(other.den).add(other.num.multiply(den)),
                den.multiply(other.den));
    }

    public Rational negate() {
        return new Rational(num.negate(), den);
    }

    @Override
    public int compareTo(Rational other) {
        return num.multiply(other.den).compareTo(other.num.multiply(den));
    }

    /** True when this rational has a finite decimal expansion (denominator factors only 2 and 5). */
    public boolean hasFiniteDecimal() {
        BigInteger d = den;
        BigInteger five = BigInteger.valueOf(5);
        while (d.mod(BigInteger.TWO).signum() == 0) {
            d = d.divide(BigInteger.TWO);
        }
        while (d.mod(five).signum() == 0) {
            d = d.divide(five);
        }
        return d.equals(BigInteger.ONE);
    }

    /**
     * Round this value to {@code scale} digits after the decimal point using
     * round-half-away-from-zero (ties go away from zero), and return the scaled integer
     * {@code k} such that the rounded value is {@code k / 10^scale}.
     */
    public BigInteger roundScaled(int scale) {
        if (scale < 0) {
            throw new IllegalArgumentException("scale must be >= 0");
        }
        BigInteger power = BigInteger.TEN.pow(scale);
        BigInteger absoluteNumerator = num.abs().multiply(power);
        BigInteger[] quotientAndRemainder = absoluteNumerator.divideAndRemainder(den);
        BigInteger scaled = quotientAndRemainder[0];
        BigInteger remainder = quotientAndRemainder[1];
        // remainder * 2 >= denominator  <=>  fractional part >= 1/2
        if (remainder.multiply(BigInteger.TWO).compareTo(den) >= 0) {
            scaled = scaled.add(BigInteger.ONE);
        }
        return num.signum() < 0 ? scaled.negate() : scaled;
    }

    /** Rounded rational at the given scale (reduced). */
    public Rational roundHalfAwayFromZero(int scale) {
        return Rational.of(roundScaled(scale), BigInteger.TEN.pow(scale));
    }

    /**
     * Render with exactly {@code scale} digits after the decimal point, rounding half away
     * from zero. Examples: 1/3 at scale 2 -> "0.33"; -1/2 at scale 0 -> "-1"; 2.345 at
     * scale 2 (exact rational 2345/1000) -> "2.35".
     */
    public String toFixed(int scale) {
        BigInteger scaled = roundScaled(scale);
        boolean negative = scaled.signum() < 0;
        String digits = scaled.abs().toString();
        StringBuilder out = new StringBuilder(digits.length() + (scale > 0 ? scale + 2 : 1));
        if (negative) {
            out.append('-');
        }
        if (scale == 0) {
            return out.append(digits).toString();
        }
        if (digits.length() <= scale) {
            out.append("0.");
            out.append("0".repeat(scale - digits.length()));
            out.append(digits);
        } else {
            out.append(digits, 0, digits.length() - scale);
            out.append('.');
            out.append(digits, digits.length() - scale, digits.length());
        }
        return out.toString();
    }

    /**
     * Render rounded to at most {@code scale} decimal places: the fixed representation is
     * produced first and trailing zeroes (and the lingering decimal point) are stripped.
     * This is the display form used after submit/blur/unit switch, e.g. 127/5 at scale 4
     * -> "25.4", 1/3 at scale 2 -> "0.33".
     */
    public String toTrimmedFixed(int scale) {
        String fixed = toFixed(scale);
        int dot = fixed.indexOf('.');
        if (dot < 0) {
            return fixed;
        }
        int end = fixed.length();
        while (end > dot + 1 && fixed.charAt(end - 1) == '0') {
            end--;
        }
        if (end == dot + 1) {
            end--; // drop the decimal point itself
        }
        return fixed.substring(0, end);
    }

    /** Canonical fraction form, e.g. "127/5" or "25". */
    public String toFractionString() {
        return den.equals(BigInteger.ONE) ? num.toString() : num + "/" + den;
    }

    /** Approximate decimal rendering with up to {@code scale} digits (truncation-free via rounding). */
    public String toApproxDecimal(int scale) {
        return toFixed(scale);
    }

    @Override
    public boolean equals(Object other) {
        if (this == other) {
            return true;
        }
        if (!(other instanceof Rational rational)) {
            return false;
        }
        return num.equals(rational.num) && den.equals(rational.den);
    }

    @Override
    public int hashCode() {
        return Objects.hash(num, den);
    }

    @Override
    public String toString() {
        return toFractionString();
    }
}
