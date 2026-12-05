package com.quantlab.quantity;

import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.util.LinkedHashMap;
import java.util.Map;

/**
 * Command-line facade for the quantity validation service.
 *
 * <p>Two modes:
 * <ul>
 *   <li><b>JSONL batch</b> (default, used by {@code test/checks.mjs}): read one JSON request
 *       per line from stdin and print one JSON result per line. Each request may carry
 *       {@code "op":"validate"} (default) or {@code "op":"convert"}.</li>
 *   <li><b>flag mode</b>: {@code QuantityCli validate --text "1" --unit inch --decimals 4}
 *       or {@code QuantityCli convert --mm-num 1 --mm-den 3 --unit cm --decimals 2}.</li>
 * </ul>
 *
 * No external libraries; output is UTF-8 JSON on stdout.
 */
public final class QuantityCli {

    private QuantityCli() {
    }

    public static void main(String[] args) throws Exception {
        QuantityService service = new QuantityService();
        if (args.length > 0 && (args[0].equals("validate") || args[0].equals("convert"))) {
            Map<String, Object> request = parseFlags(args);
            if (args[0].equals("convert")) {
                request.put("op", "convert");
            }
            System.out.println(Json.write(service.dispatch(request)));
            return;
        }

        // JSONL batch mode.
        try (BufferedReader reader = new BufferedReader(
                new InputStreamReader(System.in, StandardCharsets.UTF_8))) {
            String line;
            while ((line = reader.readLine()) != null) {
                String trimmed = line.trim();
                if (trimmed.isEmpty()) {
                    continue;
                }
                Map<String, Object> result;
                try {
                    Map<String, Object> request = Json.parseObject(trimmed);
                    result = service.dispatch(request);
                } catch (Exception ex) {
                    result = new LinkedHashMap<>();
                    result.put("status", "error");
                    result.put("code", "BAD_REQUEST");
                    result.put("message", String.valueOf(ex.getMessage()));
                }
                System.out.println(Json.write(result));
            }
        }
    }

    private static Map<String, Object> parseFlags(String[] args) {
        Map<String, Object> request = new LinkedHashMap<>();
        for (int i = 1; i < args.length; i++) {
            String flag = args[i];
            String value;
            if (flag.startsWith("--")) {
                int eq = flag.indexOf('=');
                if (eq >= 0) {
                    value = flag.substring(eq + 1);
                    flag = flag.substring(0, eq);
                } else if (i + 1 < args.length && !args[i + 1].startsWith("--")) {
                    value = args[++i];
                } else {
                    value = "true";
                }
            } else {
                continue;
            }
            switch (flag) {
                case "--text" -> request.put("text", value);
                case "--unit" -> request.put("unit", value);
                case "--decimals" -> request.put("decimals", Long.parseLong(value));
                case "--max-length", "--max-text-length" -> request.put("maxTextLength", Long.parseLong(value));
                case "--version" -> request.put("version", Long.parseLong(value));
                case "--session" -> request.put("session", value);
                case "--id" -> request.put("id", value);
                case "--mm-num" -> request.put("mmNum", value);
                case "--mm-den" -> request.put("mmDen", value);
                case "--mm" -> request.put("mm", value);
                case "--min-mm" -> request.put("minMm", value);
                case "--max-mm" -> request.put("maxMm", value);
                default -> throw new IllegalArgumentException("unknown flag: " + flag);
            }
        }
        return request;
    }
}
