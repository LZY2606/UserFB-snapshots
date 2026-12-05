package com.quantlab.quantity;

import com.sun.net.httpserver.HttpExchange;
import com.sun.net.httpserver.HttpHandler;
import com.sun.net.httpserver.HttpServer;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetSocketAddress;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.concurrent.Executors;

/**
 * Local demo server: JDK built-in {@link HttpServer} only (no framework, no numeric library).
 *
 * <p>Routes:
 * <ul>
 *   <li>{@code GET  /api/config}    — server constraints (max text length, mm bounds, units),</li>
 *   <li>{@code POST /api/validate}  — validate {@code {text,unit,decimals,version,session,...}},</li>
 *   <li>{@code POST /api/convert}   — exact mm rational -> target unit + rounded display,</li>
 *   <li>{@code GET  /}              — the engineering settings demo page ({@code src/web}),</li>
 *   <li>{@code GET  /js/*}          — reusable JavaScript core/component from {@code src/js},</li>
 *   <li>other static files under {@code src/web}.</li>
 * </ul>
 *
 * Usage: {@code java com.quantlab.quantity.QuantityServer [--port 8080] [--webroot src/web]
 * [--jsroot src/js]}. Environment variables {@code PORT}, {@code QUANTITY_WEB_ROOT},
 * {@code QUANTITY_JS_ROOT} are honored.
 */
public final class QuantityServer {

    private final int port;
    private final Path webRoot;
    private final Path jsRoot;
    private final QuantityService service = new QuantityService();

    public QuantityServer(int port, Path webRoot, Path jsRoot) {
        this.port = port;
        this.webRoot = webRoot.toAbsolutePath().normalize();
        this.jsRoot = jsRoot.toAbsolutePath().normalize();
    }

    public static void main(String[] args) throws Exception {
        int port = Integer.parseInt(System.getenv().getOrDefault("PORT", "8080"));
        Path webRoot = Paths.get(System.getenv().getOrDefault("QUANTITY_WEB_ROOT", "src/web"));
        Path jsRoot = Paths.get(System.getenv().getOrDefault("QUANTITY_JS_ROOT", "src/js"));
        for (int i = 0; i < args.length; i++) {
            switch (args[i]) {
                case "--port" -> port = Integer.parseInt(args[++i]);
                case "--webroot" -> webRoot = Paths.get(args[++i]);
                case "--jsroot" -> jsRoot = Paths.get(args[++i]);
                default -> throw new IllegalArgumentException("unknown argument: " + args[i]);
            }
        }
        QuantityServer server = new QuantityServer(port, webRoot, jsRoot);
        server.start();
    }

    public void start() throws IOException {
        HttpServer httpServer = HttpServer.create(new InetSocketAddress("127.0.0.1", port), 0);
        httpServer.createContext("/api/config", exchange -> handleConfig(exchange));
        httpServer.createContext("/api/validate", exchange -> handleApi(exchange, "validate"));
        httpServer.createContext("/api/convert", exchange -> handleApi(exchange, "convert"));
        httpServer.createContext("/js/", new StaticHandler(jsRoot, "/js/"));
        httpServer.createContext("/", new StaticHandler(webRoot, "/"));
        httpServer.setExecutor(Executors.newFixedThreadPool(8));
        Runtime.getRuntime().addShutdownHook(new Thread(() -> httpServer.stop(0), "quantity-server-shutdown"));
        httpServer.start();
        System.out.println("QUANTITY_SERVER_READY http://127.0.0.1:" + port + "/");
        System.out.println("  web root: " + webRoot);
        System.out.println("  js  root: " + jsRoot);
        System.out.println("  demo page: http://127.0.0.1:" + port + "/settings.html");
    }

    private void handleConfig(HttpExchange exchange) throws IOException {
        if (!"GET".equalsIgnoreCase(exchange.getRequestMethod())) {
            sendJson(exchange, 405, Map.of("status", "error", "code", "METHOD_NOT_ALLOWED"));
            return;
        }
        sendJson(exchange, 200, service.config());
    }

    private void handleApi(HttpExchange exchange, String op) throws IOException {
        if (!"POST".equalsIgnoreCase(exchange.getRequestMethod())) {
            sendJson(exchange, 405, Map.of("status", "error", "code", "METHOD_NOT_ALLOWED"));
            return;
        }
        try {
            byte[] body = readAll(exchange.getRequestBody());
            String raw = new String(body, StandardCharsets.UTF_8);
            Map<String, Object> request = Json.parseObject(raw.isEmpty() ? "{}" : raw);
            request.putIfAbsent("op", op);
            Map<String, Object> response = service.dispatch(request);
            sendJson(exchange, 200, response);
        } catch (Exception ex) {
            Map<String, Object> error = new LinkedHashMap<>();
            error.put("status", "error");
            error.put("code", "BAD_REQUEST");
            error.put("message", String.valueOf(ex.getMessage()));
            sendJson(exchange, 400, error);
        } finally {
            exchange.close();
        }
    }

    private static void sendJson(HttpExchange exchange, int status, Object payload) throws IOException {
        byte[] bytes = Json.write(payload).getBytes(StandardCharsets.UTF_8);
        exchange.getResponseHeaders().set("Content-Type", "application/json; charset=utf-8");
        exchange.getResponseHeaders().set("Cache-Control", "no-store");
        exchange.sendResponseHeaders(status, bytes.length);
        try (OutputStream out = exchange.getResponseBody()) {
            out.write(bytes);
        }
        exchange.close();
    }

    private static byte[] readAll(InputStream in) throws IOException {
        ByteArrayOutputStream buffer = new ByteArrayOutputStream();
        byte[] chunk = new byte[4096];
        int read;
        while ((read = in.read(chunk)) != -1) {
            buffer.write(chunk, 0, read);
        }
        return buffer.toByteArray();
    }

    /**
     * Map a request path under a URL mount prefix to a file inside {@code root}, stripping the
     * prefix. Returns {@code null} for traversal attempts. Package-visible for unit tests.
     */
    static Path resolveStaticFile(Path root, String prefix, String rawPath) {
        String path = rawPath;
        if ("/".equals(path)) {
            path = "/settings.html";
        }
        String relative;
        if (prefix != null && !"/".equals(prefix) && path.startsWith(prefix)) {
            relative = path.substring(prefix.length()); // e.g. "quantity-core.mjs"
        } else {
            relative = path.startsWith("/") ? path.substring(1) : path;
        }
        Path resolved = root.resolve(relative).normalize();
        if (!resolved.startsWith(root)) {
            return null; // path traversal
        }
        return resolved;
    }

    /** Serves files from a root directory with path-traversal protection and basic content types. */
    private static final class StaticHandler implements HttpHandler {
        private final Path root;
        private final String prefix;

        StaticHandler(Path root, String prefix) {
            this.root = root.toAbsolutePath().normalize();
            this.prefix = prefix;
        }

        @Override
        public void handle(HttpExchange exchange) throws IOException {
            String path = exchange.getRequestURI().getPath();
            try {
                Path file = resolveStaticFile(root, prefix, path);
                if (file == null || !Files.isRegularFile(file)) {
                    sendText(exchange, 404, "Not found: " + path);
                    return;
                }
                byte[] bytes = Files.readAllBytes(file);
                exchange.getResponseHeaders().set("Content-Type", contentType(file.getFileName().toString()));
                exchange.sendResponseHeaders(200, bytes.length);
                try (OutputStream out = exchange.getResponseBody()) {
                    out.write(bytes);
                }
            } catch (Exception ex) {
                sendText(exchange, 500, "Server error: " + ex.getMessage());
            } finally {
                exchange.close();
            }
        }

        private static String contentType(String fileName) {
            String lower = fileName.toLowerCase(java.util.Locale.ROOT);
            if (lower.endsWith(".html") || lower.endsWith(".htm")) {
                return "text/html; charset=utf-8";
            }
            if (lower.endsWith(".js") || lower.endsWith(".mjs")) {
                return "text/javascript; charset=utf-8";
            }
            if (lower.endsWith(".css")) {
                return "text/css; charset=utf-8";
            }
            if (lower.endsWith(".json")) {
                return "application/json; charset=utf-8";
            }
            if (lower.endsWith(".svg")) {
                return "image/svg+xml";
            }
            return "application/octet-stream";
        }

        private static void sendText(HttpExchange exchange, int status, String text) throws IOException {
            byte[] bytes = text.getBytes(StandardCharsets.UTF_8);
            exchange.getResponseHeaders().set("Content-Type", "text/plain; charset=utf-8");
            exchange.sendResponseHeaders(status, bytes.length);
            try (OutputStream out = exchange.getResponseBody()) {
                out.write(bytes);
            }
        }
    }
}
