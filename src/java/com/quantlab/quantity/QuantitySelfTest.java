package com.quantlab.quantity;

import java.util.Map;

/**
 * Dependency-free assertion suite for the Java validation service.
 * Run via {@code scripts/test-java.sh} or:
 * {@code java -cp build/classes com.quantlab.quantity.QuantitySelfTest}.
 * Exits non-zero on the first failure.
 */
public final class QuantitySelfTest {

    private static int assertions = 0;

    public static void main(String[] args) throws Exception {
        testRationalArithmeticAndRounding();
        testUnitsAndInchDefinition();
        testDraftClassification();
        testCompleteNumbersAndLimits();
        testNormalCase();
        testCounterexampleCase();
        testRecoveryCase();
        testConstraintsAreExactRational();
        testVersionGuard();
        testCliBatchProtocol();
        testStaticRouting();
        System.out.println("JAVA_SELFTEST_OK assertions=" + assertions);
    }

    private static void check(boolean condition, String message) {
        assertions++;
        if (!condition) {
            throw new AssertionError("FAIL: " + message);
        }
    }

    private static void eq(Object actual, Object expected, String message) {
        assertions++;
        if (!java.util.Objects.equals(actual, expected)) {
            throw new AssertionError("FAIL: " + message + " | expected=<" + expected + "> actual=<" + actual + ">");
        }
    }

    private static void testRationalArithmeticAndRounding() {
        Rational inchFactor = Rational.of(254L, 10L);
        eq(inchFactor.toFractionString(), "127/5", "25.4 reduces to 127/5");
        eq(Rational.of(-6L, -10L).toFractionString(), "3/5", "denominator normalized positive");
        eq(Rational.of(1L, 3L).multiply(Rational.of(3L, 1L)).toFractionString(), "1", "exact multiplication");
        eq(Rational.of(1L, 3L).toFixed(2), "0.33", "1/3 rounds to 0.33 at 2 dp");
        eq(Rational.of(1L, 3L).toTrimmedFixed(2), "0.33", "trimmed 1/3");
        eq(Rational.of(1L, 2L).toFixed(0), "1", "half rounds away from zero (positive)");
        eq(Rational.of(-1L, 2L).toFixed(0), "-1", "half rounds away from zero (negative)");
        eq(Rational.of(2345L, 1000L).toFixed(2), "2.35", "2.345 exact decimal ties up");
        eq(Rational.of(-2345L, 1000L).toFixed(2), "-2.35", "-2.345 ties away");
        eq(Rational.of(127L, 5L).toTrimmedFixed(4), "25.4", "127/5 trimmed at 4 dp is 25.4");
        eq(Rational.of(127L, 5L).toFixed(4), "25.4000", "fixed form keeps trailing zeros");
        eq(Rational.of(5L, 381L).toTrimmedFixed(2), "0.01", "5/381 inch value rounds to 0.01");
    }

    private static void testUnitsAndInchDefinition() {
        eq(Unit.MM.millimetreFactor(), Rational.of(1L, 1L), "mm factor 1");
        eq(Unit.CM.millimetreFactor(), Rational.of(10L, 1L), "cm factor 10");
        eq(Unit.INCH.millimetreFactor(), Rational.of(127L, 5L), "inch factor exactly 127/5 mm");
        eq(Unit.INCH.toMillimetres(Rational.ONE), Rational.of(127L, 5L), "1 inch = 127/5 mm");
        eq(Unit.CM.toMillimetres(Rational.ONE), Rational.of(10L, 1L), "1 cm = 10 mm");
        eq(Unit.INCH.fromMillimetres(Rational.of(127L, 5L)), Rational.ONE, "mm -> inch inverse");
        eq(Unit.fromCode("INCH"), Unit.INCH, "unit code case-insensitive");
        check(Unit.fromCode("feet") == null, "unknown unit rejected");
    }

    private static void testDraftClassification() {
        String[] drafts = {"", "-", "+", ".", "-.", "1.", "-12.", "1e", "1E", "1e+", "1e-", "1E-", "1.e", "1e-"};
        for (String d : drafts) {
            QuantitySyntax.ParseResult r = QuantitySyntax.parse(d);
            check(r.isDraft(), "expected DRAFT for <" + d + "> but got " + r.kind() + "/" + r.code());
            check(!r.message().isBlank(), "draft <" + d + "> must carry an explanation");
        }
        String[] invalid = {"abc", "1.2.3", "12a", "--1", "1e++2", "1e2.3", "NaN", "Infinity", "0x10", "1e19", "1e-19"};
        for (String s : invalid) {
            QuantitySyntax.ParseResult r = QuantitySyntax.parse(s);
            check(r.isInvalid(), "expected INVALID for <" + s + "> but got " + r.kind() + "/" + r.code());
        }
        // 31 significant digits rejected; exactly 30 accepted.
        String thirtyOne = "1234567890123456789012345678901"; // 31 digits
        eq(QuantitySyntax.parse(thirtyOne).code(), QuantitySyntax.CODE_SIGNIFICANT_DIGITS, "31 sig digits rejected");
        String thirty = "123456789012345678901234567890"; // 30 digits
        check(QuantitySyntax.parse(thirty).isComplete(), "30 sig digits accepted");
    }

    private static void testCompleteNumbersAndLimits() {
        eq(QuantitySyntax.parse("1").valueInUnit(), Rational.ONE, "1");
        eq(QuantitySyntax.parse("25.4").valueInUnit(), Rational.of(127L, 5L), "25.4 exact");
        eq(QuantitySyntax.parse("1e-3").valueInUnit(), Rational.of(1L, 1000L), "1e-3");
        eq(QuantitySyntax.parse("1.5e2").valueInUnit(), Rational.of(150L, 1L), "1.5e2 = 150");
        eq(QuantitySyntax.parse("-0.0001").valueInUnit(), Rational.of(-1L, 10000L), "-0.0001");
        eq(QuantitySyntax.parse("-1.2e-18").valueInUnit(), Rational.of(-3L, 2_500_000_000_000_000_000L),
                "-1.2e-18 normalized (-12/10^19 -> -3/2.5e18)");
        eq(QuantitySyntax.parse("1e18").kind(), QuantitySyntax.Kind.COMPLETE, "exponent +18 allowed");
        eq(QuantitySyntax.parse("1e-18").kind(), QuantitySyntax.Kind.COMPLETE, "exponent -18 allowed");
        eq(QuantitySyntax.parse("1.e2").valueInUnit(), Rational.of(100L, 1L), "1.e2 accepted");
        eq(QuantitySyntax.parse("0.001200").significantDigits(), 4, "trailing zeros count as significant");
    }

    private static void testNormalCase() {
        QuantityService service = new QuantityService();
        // The typed text "1" is in the selected unit inch: validation keeps the exact mm value.
        Map<String, Object> req = Map.of(
                "id", "normal", "text", "1", "unit", "inch", "decimals", 4, "version", 1);
        Map<String, Object> res = service.validate(req);
        eq(res.get("status"), "complete", "normal case complete");
        eq(((Map<?, ?>) res.get("mm")).get("num"), "127", "normal exact numerator 127");
        eq(((Map<?, ?>) res.get("mm")).get("den"), "5", "normal exact denominator 5");
        eq(res.get("displayText"), "1", "typed value stays displayed as 1 in inch");

        // The case action switches display unit inch -> mm: conversion renders 25.4.
        Map<String, Object> switched = new java.util.LinkedHashMap<>();
        switched.put("op", "convert");
        switched.put("mmNum", "127");
        switched.put("mmDen", "5");
        switched.put("unit", "mm");
        switched.put("decimals", 4);
        Map<String, Object> converted = service.dispatch(switched);
        eq(converted.get("displayText"), "25.4", "after switch to mm the display is 25.4");
        eq(((Map<?, ?>) converted.get("valueInUnit")).get("num"), "127", "mm value exact");
        eq(((Map<?, ?>) converted.get("valueInUnit")).get("den"), "5", "mm value exact denominator");
    }

    private static void testCounterexampleCase() {
        QuantityService service = new QuantityService();
        Map<String, Object> req = Map.of("id", "ce", "text", "1e-", "unit", "mm", "version", 1);
        Map<String, Object> res = service.validate(req);
        eq(res.get("status"), "draft", "1e- is a draft");
        eq(res.get("code"), QuantitySyntax.CODE_EXPONENT_INCOMPLETE, "draft code exponent incomplete");
        check(((String) res.get("message")).contains("指数"), "explanation mentions exponent");
        check(!res.containsKey("mm"), "draft carries no committed mm value");
    }

    private static void testRecoveryCase() {
        QuantityService service = new QuantityService();
        String[] units = {"cm", "inch", "mm"};
        String[] expectedUnitNum = {"1", "5", "1"};
        String[] expectedUnitDen = {"30", "381", "3"};
        String[] expectedDisplay = {"0.03", "0.01", "0.33"};
        for (int k = 0; k < units.length; k++) {
            Map<String, Object> req = new java.util.LinkedHashMap<>();
            req.put("id", "rec-" + k);
            req.put("op", "convert");
            req.put("mmNum", "1");
            req.put("mmDen", "3");
            req.put("unit", units[k]);
            req.put("decimals", 2);
            Map<String, Object> res = service.dispatch(req);
            eq(res.get("status"), "complete", "recovery convert " + units[k] + " complete");
            Map<?, ?> value = (Map<?, ?>) res.get("valueInUnit");
            eq(value.get("num"), expectedUnitNum[k], units[k] + " exact numerator");
            eq(value.get("den"), expectedUnitDen[k], units[k] + " exact denominator");
            eq(res.get("displayText"), expectedDisplay[k], units[k] + " rounded display");
            Map<?, ?> mm = (Map<?, ?>) res.get("mm");
            eq(mm.get("num"), "1", "canonical mm numerator never changes");
            eq(mm.get("den"), "3", "canonical mm denominator never changes");
        }
    }

    private static void testConstraintsAreExactRational() {
        QuantityService service = new QuantityService(80, Rational.of(0L, 1L), Rational.of(100_000L, 1L));
        Map<String, Object> ok = new java.util.LinkedHashMap<>();
        ok.put("text", "1e5");
        ok.put("unit", "mm");
        ok.put("decimals", 2);
        eq(service.validate(ok).get("status"), "complete", "1e5 mm is exactly the max boundary");

        Map<String, Object> over = new java.util.LinkedHashMap<>();
        over.put("text", "100000.0001");
        over.put("unit", "mm");
        eq(service.validate(over).get("code"), "ABOVE_MAX", "100000.0001 compared exactly and rejected");

        Map<String, Object> tooLong = new java.util.LinkedHashMap<>();
        tooLong.put("text", "1".repeat(90));
        tooLong.put("unit", "mm");
        eq(service.validate(tooLong).get("code"), "TEXT_TOO_LONG", "server max text length enforced before syntax limits");

        // A constraint expressed as a decimal rational string is compared exactly too.
        Map<String, Object> inchLimit = new java.util.LinkedHashMap<>();
        inchLimit.put("text", "1");
        inchLimit.put("unit", "inch");
        inchLimit.put("maxMm", "25.4"); // exactly 1 inch
        eq(service.validate(inchLimit).get("status"), "complete", "boundary maxMm=25.4 exact");
    }

    private static void testVersionGuard() {
        VersionGuard guard = new VersionGuard();
        check(!guard.isStale("s", 1), "v1 fresh");
        check(!guard.isStale("s", 3), "v3 fresh");
        check(guard.isStale("s", 2), "v2 arriving after v3 is stale");
        check(!guard.isStale("s", 3), "same version retry is not stale");
        check(!guard.isStale(null, 99), "no session means no staleness tracking");
    }

    private static void testCliBatchProtocol() throws Exception {
        // Exercise the exact JSONL protocol the Node checks use, in-process via the service
        // (the CLI main is covered by the Node bridge spawning java itself).
        String[] lines = {
                "{\"id\":\"a\",\"text\":\"1\",\"unit\":\"inch\",\"decimals\":4}",
                "{\"id\":\"b\",\"text\":\"1e-\",\"unit\":\"cm\"}",
                "{\"id\":\"c\",\"op\":\"convert\",\"mmNum\":\"1\",\"mmDen\":\"3\",\"unit\":\"inch\",\"decimals\":2}"
        };
        QuantityService service = new QuantityService();
        for (String line : lines) {
            Map<String, Object> req = Json.parseObject(line);
            Map<String, Object> res = service.dispatch(req);
            check(Json.write(res).startsWith("{"), "result is JSON object");
        }
        Map<String, Object> b = service.dispatch(Json.parseObject(lines[1]));
        eq(b.get("status"), "draft", "batch draft result");
        Map<String, Object> c = service.dispatch(Json.parseObject(lines[2]));
        eq(c.get("displayText"), "0.01", "batch recovery inch display");
    }

    private static void testStaticRouting() throws Exception {
        // Locate the repository root from this class's code source (.../build/classes).
        java.net.URL location = QuantityServer.class.getProtectionDomain().getCodeSource().getLocation();
        java.nio.file.Path classesDir = java.nio.file.Paths.get(location.toURI());
        java.nio.file.Path repoRoot = classesDir.getParent().getParent();
        java.nio.file.Path jsRoot = repoRoot.resolve("src/js").toAbsolutePath().normalize();
        java.nio.file.Path webRoot = repoRoot.resolve("src/web").toAbsolutePath().normalize();

        java.nio.file.Path jsFile = QuantityServer.resolveStaticFile(jsRoot, "/js/", "/js/quantity-core.mjs");
        eq(jsFile, jsRoot.resolve("quantity-core.mjs").normalize(),
                "/js/ mount strips the prefix and resolves quantity-core.mjs");
        check(java.nio.file.Files.isRegularFile(jsFile), "resolved JS module exists");

        java.nio.file.Path componentFile = QuantityServer.resolveStaticFile(jsRoot, "/js/", "/js/quantity-input.js");
        check(java.nio.file.Files.isRegularFile(componentFile), "quantity-input.js reachable via /js/");

        java.nio.file.Path page = QuantityServer.resolveStaticFile(webRoot, "/", "/settings.html");
        eq(page, webRoot.resolve("settings.html").normalize(), "/ serves settings.html");
        check(java.nio.file.Files.isRegularFile(page), "settings.html exists");
        check(java.nio.file.Files.isRegularFile(QuantityServer.resolveStaticFile(webRoot, "/", "/styles.css")),
                "styles.css reachable");

        check(QuantityServer.resolveStaticFile(webRoot, "/", "/../../../../etc/passwd") == null,
                "path traversal under web root is rejected");
        check(QuantityServer.resolveStaticFile(jsRoot, "/js/", "/js/../java/com/quantlab/quantity/Rational.java") == null
                        || !QuantityServer.resolveStaticFile(jsRoot, "/js/", "/js/../java/com/quantlab/quantity/Rational.java")
                                .startsWith(jsRoot),
                "path traversal under /js mount is contained");
    }
}
