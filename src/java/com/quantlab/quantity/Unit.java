package com.quantlab.quantity;

import java.util.Arrays;

/**
 * Display length units. Every unit carries its exact factor to millimetres as a rational.
 *
 * <p>Per the task definition {@code 1 inch = 25.4 mm} exactly, and 25.4 = 254/10 = 127/5
 * as an integer fraction, so no floating-point conversion is involved.
 */
public enum Unit {

    MM("mm", "毫米", Rational.of(1L, 1L)),
    CM("cm", "厘米", Rational.of(10L, 1L)),
    INCH("inch", "英寸", Rational.of(127L, 5L));

    private final String code;
    private final String label;
    /** Millimetres represented by one unit of this type. */
    private final Rational millimetreFactor;

    Unit(String code, String label, Rational millimetreFactor) {
        this.code = code;
        this.label = label;
        this.millimetreFactor = millimetreFactor;
    }

    public String code() {
        return code;
    }

    public String label() {
        return label;
    }

    public Rational millimetreFactor() {
        return millimetreFactor;
    }

    /** Convert a value expressed in this unit to the canonical millimetre rational. */
    public Rational toMillimetres(Rational valueInUnit) {
        return valueInUnit.multiply(millimetreFactor);
    }

    /** Convert a canonical millimetre rational to a value expressed in this unit. */
    public Rational fromMillimetres(Rational millimetres) {
        return millimetres.divide(millimetreFactor);
    }

    public static Unit fromCode(String code) {
        if (code == null) {
            return null;
        }
        String normalized = code.trim().toLowerCase(java.util.Locale.ROOT);
        return Arrays.stream(values())
                .filter(u -> u.code.equals(normalized))
                .findFirst()
                .orElse(null);
    }
}
