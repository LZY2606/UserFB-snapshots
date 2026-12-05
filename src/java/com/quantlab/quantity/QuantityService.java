package com.quantlab.quantity;

import java.util.LinkedHashMap;
import java.util.Locale;
import java.util.Map;

/**
 * Server-side quantity validation. Stateless with respect to values (each request is parsed
 * from its raw text), but owns the version guard used to mark superseded request versions.
 *
 * <p>Constraints (character length and physical millimetre bounds) are always compared as
 * exact {@link Rational} values — never by parsing a formatted display string.
 */
public final class QuantityService {

    public static final int DEFAULT_DECIMALS = 4;
    public static final int DEFAULT_MAX_TEXT_LENGTH = 80;
    /** Default physical range in millimetres: +/- 1 000 000 mm (+/- 1 km). */
    public static final Rational DEFAULT_MIN_MM = Rational.of(-1_000_000L, 1L);
    public static final Rational DEFAULT_MAX_MM = Rational.of(1_000_000L, 1L);
    public static final int MAX_DECIMALS = 12;

    private final Integer defaultMaxTextLength;
    private final Rational defaultMinMm;
    private final Rational defaultMaxMm;
    private final VersionGuard versionGuard = new VersionGuard();

    public QuantityService() {
        this(DEFAULT_MAX_TEXT_LENGTH, DEFAULT_MIN_MM, DEFAULT_MAX_MM);
    }

    public QuantityService(Integer defaultMaxTextLength, Rational defaultMinMm, Rational defaultMaxMm) {
        this.defaultMaxTextLength = defaultMaxTextLength;
        this.defaultMinMm = defaultMinMm;
        this.defaultMaxMm = defaultMaxMm;
    }

    public VersionGuard versionGuard() {
        return versionGuard;
    }

    /** Public configuration returned by GET /api/config and echoed on every validation. */
    public Map<String, Object> config() {
        Map<String, Object> config = new LinkedHashMap<>();
        config.put("service", "quantlab-length");
        config.put("unitCodes", new String[] {"mm", "cm", "inch"});
        Map<String, Object> factors = new LinkedHashMap<>();
        for (Unit unit : Unit.values()) {
            Map<String, Object> f = new LinkedHashMap<>();
            f.put("code", unit.code());
            f.put("label", unit.label());
            f.put("mmFactor", Json.rationalJson(unit.millimetreFactor()));
            factors.put(unit.code(), f);
        }
        config.put("unitsDetail", factors);
        config.put("inchDefinition", "1 inch = 25.4 mm = 127/5 mm (exact)");
        config.put("maxTextLength", defaultMaxTextLength);
        config.put("minMm", Json.rationalJson(defaultMinMm));
        config.put("maxMm", Json.rationalJson(defaultMaxMm));
        config.put("defaultDecimals", DEFAULT_DECIMALS);
        config.put("maxSignificantDigits", QuantitySyntax.MAX_SIGNIFICANT_DIGITS);
        config.put("exponentRange", new int[] {QuantitySyntax.MIN_EXPONENT, QuantitySyntax.MAX_EXPONENT});
        config.put("rounding", "half away from zero");
        return config;
    }

    /** Dispatch a parsed JSON request map to the right operation. */
    public Map<String, Object> dispatch(Map<String, Object> request) {
        String op = Json.string(request, "op", "validate");
        if ("convert".equalsIgnoreCase(op)) {
            return convert(request);
        }
        return validate(request);
    }

    public Map<String, Object> validate(Map<String, Object> req) {
        String id = Json.string(req, "id", null);
        long version = Json.Long(req, "version", 0L);
        String session = Json.string(req, "session", null);
        boolean stale = versionGuard.isStale(session, version);

        String text = Json.string(req, "text", "");
        String unitCode = Json.string(req, "unit", "mm");
        Unit unit = Unit.fromCode(unitCode);
        int decimals = clampDecimals(Json.integer(req, "decimals", DEFAULT_DECIMALS));
        Integer maxTextLength = Json.integer(req, "maxTextLength", defaultMaxTextLength);
        Rational minMm = Json.rational(req, "minMm");
        if (minMm == null) {
            minMm = defaultMinMm;
        }
        Rational maxMm = Json.rational(req, "maxMm");
        if (maxMm == null) {
            maxMm = defaultMaxMm;
        }

        Map<String, Object> result = baseResult(id, version, stale, "validate");
        result.put("text", text);
        result.put("requestedUnit", unitCode);
        result.put("unit", unit == null ? unitCode : unit.code());
        result.put("decimals", decimals);
        result.put("constraints", constraintsJson(maxTextLength, minMm, maxMm));

        if (unit == null) {
            return failure(result, "INVALID", "UNKNOWN_UNIT",
                    "不支持的单位“" + unitCode + "”；允许的显示单位为 mm、cm、inch（1 inch = 25.4 mm）");
        }

        if (maxTextLength != null && maxTextLength > 0 && text.length() > maxTextLength) {
            return failure(result, "INVALID", "TEXT_TOO_LONG",
                    "输入文本长度 " + text.length() + " 超过服务端最大长度约束 " + maxTextLength
                            + " 个字符");
        }

        QuantitySyntax.ParseResult parsed = QuantitySyntax.parse(text);
        result.put("parseCode", parsed.code());
        if (parsed.kind() != QuantitySyntax.Kind.COMPLETE) {
            result.put("status", parsed.kind().name().toLowerCase(Locale.ROOT));
            result.put("code", parsed.code());
            result.put("message", parsed.message());
            return result;
        }

        Rational valueInUnit = parsed.valueInUnit();
        Rational millimetres = unit.toMillimetres(valueInUnit);

        // Exact rational constraint comparison — never from a formatted string.
        if (millimetres.compareTo(minMm) < 0) {
            return failure(result, "INVALID", "BELOW_MIN",
                    "标准值 " + millimetres.toFractionString() + " mm 小于服务端下限 "
                            + minMm.toFractionString() + " mm（按精确有理数比较）",
                    millimetres, valueInUnit, unit, decimals, parsed);
        }
        if (millimetres.compareTo(maxMm) > 0) {
            return failure(result, "INVALID", "ABOVE_MAX",
                    "标准值 " + millimetres.toFractionString() + " mm 超过服务端上限 "
                            + maxMm.toFractionString() + " mm（按精确有理数比较）",
                    millimetres, valueInUnit, unit, decimals, parsed);
        }

        String displayText = valueInUnit.toTrimmedFixed(decimals);
        String displayFixed = valueInUnit.toFixed(decimals);

        result.put("status", "complete");
        result.put("code", "OK");
        result.put("message", parsed.message());
        result.put("mm", Json.rationalJson(millimetres));
        result.put("valueInUnit", Json.rationalJson(valueInUnit));
        result.put("significantDigits", parsed.significantDigits());
        if (parsed.exponent() != null) {
            result.put("exponent", parsed.exponent());
        }
        result.put("displayText", displayText);
        result.put("displayFixed", displayFixed);
        return result;
    }

    /**
     * Convert an exact millimetre rational (from {@code mm:{num,den}} or {@code mmNum}/{@code mmDen})
     * into the target unit and produce the rounded display. This is the operation that backs the
     * recovery scenario: switching units never re-parses a rounded display.
     */
    public Map<String, Object> convert(Map<String, Object> req) {
        String id = Json.string(req, "id", null);
        long version = Json.Long(req, "version", 0L);
        String session = Json.string(req, "session", null);
        boolean stale = versionGuard.isStale(session, version);

        String unitCode = Json.string(req, "unit", "mm");
        Unit unit = Unit.fromCode(unitCode);
        int decimals = clampDecimals(Json.integer(req, "decimals", DEFAULT_DECIMALS));

        Rational millimetres = Json.rational(req, "mm");
        if (millimetres == null) {
            String num = Json.string(req, "mmNum", null);
            String den = Json.string(req, "mmDen", "1");
            if (num != null) {
                millimetres = Rational.of(new java.math.BigInteger(num.trim()),
                        new java.math.BigInteger(den.trim()));
            }
        }

        Map<String, Object> result = baseResult(id, version, stale, "convert");
        result.put("unit", unit == null ? unitCode : unit.code());
        result.put("decimals", decimals);
        if (unit == null) {
            return failure(result, "INVALID", "UNKNOWN_UNIT",
                    "不支持的单位“" + unitCode + "”；允许 mm、cm、inch");
        }
        if (millimetres == null) {
            return failure(result, "INVALID", "MISSING_MM", "convert 操作需要 mm 精确值 {num,den} 或 mmNum/mmDen");
        }

        Rational valueInUnit = unit.fromMillimetres(millimetres);
        result.put("status", "complete");
        result.put("code", "OK");
        result.put("message", "按精确有理数换算，未使用舍入后的显示值反算");
        result.put("mm", Json.rationalJson(millimetres));
        result.put("valueInUnit", Json.rationalJson(valueInUnit));
        result.put("displayText", valueInUnit.toTrimmedFixed(decimals));
        result.put("displayFixed", valueInUnit.toFixed(decimals));
        return result;
    }

    // ------------------------------------------------------------------ helpers

    private Map<String, Object> baseResult(String id, long version, boolean stale, String op) {
        Map<String, Object> result = new LinkedHashMap<>();
        if (id != null) {
            result.put("id", id);
        }
        result.put("op", op);
        result.put("version", version);
        result.put("stale", stale);
        return result;
    }

    private Map<String, Object> constraintsJson(Integer maxTextLength, Rational minMm, Rational maxMm) {
        Map<String, Object> constraints = new LinkedHashMap<>();
        constraints.put("maxTextLength", maxTextLength);
        constraints.put("minMm", Json.rationalJson(minMm));
        constraints.put("maxMm", Json.rationalJson(maxMm));
        return constraints;
    }

    private Map<String, Object> failure(Map<String, Object> result, String status, String code, String message) {
        result.put("status", status);
        result.put("code", code);
        result.put("message", message);
        return result;
    }

    private Map<String, Object> failure(Map<String, Object> result, String status, String code, String message,
                                        Rational millimetres, Rational valueInUnit, Unit unit, int decimals,
                                        QuantitySyntax.ParseResult parsed) {
        failure(result, status, code, message);
        result.put("mm", Json.rationalJson(millimetres));
        result.put("valueInUnit", Json.rationalJson(valueInUnit));
        result.put("displayText", valueInUnit.toTrimmedFixed(decimals));
        result.put("displayFixed", valueInUnit.toFixed(decimals));
        result.put("significantDigits", parsed.significantDigits());
        return result;
    }

    private static int clampDecimals(Integer decimals) {
        if (decimals == null) {
            return DEFAULT_DECIMALS;
        }
        return Math.max(0, Math.min(MAX_DECIMALS, decimals));
    }
}
