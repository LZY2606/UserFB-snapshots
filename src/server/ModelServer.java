package server;

import com.sun.net.httpserver.HttpExchange;
import com.sun.net.httpserver.HttpServer;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetSocketAddress;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.Executors;

/**
 * Model editor server built only on the Java standard library
 * (com.sun.net.httpserver). Serves the API under /api/ and the native
 * browser UI from web/.
 */
public final class ModelServer {

    public static void main(String[] args) throws Exception {
        int port = Integer.parseInt(System.getenv().getOrDefault("PORT", "8080"));
        Model model = Model.seed();

        HttpServer server = HttpServer.create(new InetSocketAddress(port), 0);
        server.createContext("/api/", ex -> handleApi(model, ex));
        server.createContext("/", ModelServer::handleStatic);
        server.setExecutor(Executors.newFixedThreadPool(4));
        server.start();
        System.out.println("READY port=" + port);
    }

    // ------------------------------------------------------------------ API

    @SuppressWarnings("unchecked")
    private static void handleApi(Model model, HttpExchange ex) throws IOException {
        try {
            String path = ex.getRequestURI().getPath();
            String method = ex.getRequestMethod();
            Object result;

            if ("GET".equals(method) && "/api/model".equals(path)) {
                result = model.snapshot();
            } else if ("POST".equals(method) && "/api/create".equals(path)) {
                Map<String, Object> body = bodyJson(ex);
                List<Map<String, String>> refs = new ArrayList<>();
                Object rawRefs = body.get("refs");
                if (rawRefs instanceof List) {
                    for (Object o : (List<Object>) rawRefs) {
                        Map<String, Object> r = (Map<String, Object>) o;
                        Map<String, String> rr = new LinkedHashMap<>();
                        rr.put("slot", str(r.get("slot")));
                        rr.put("target", str(r.get("target")));
                        refs.add(rr);
                    }
                }
                result = model.create(str(body.get("id")), str(body.get("type")),
                        str(body.get("name")), str(body.get("parent")), refs);
            } else if ("POST".equals(method) && "/api/delete/preview".equals(path)) {
                Map<String, Object> body = bodyJson(ex);
                result = model.previewDelete(str(body.get("id")));
            } else if ("POST".equals(method) && "/api/delete/commit".equals(path)) {
                Map<String, Object> body = bodyJson(ex);
                List<Map<String, Object>> resolutions =
                        body.get("resolutions") instanceof List
                                ? (List<Map<String, Object>>) body.get("resolutions")
                                : List.of();
                result = model.commitDelete(str(body.get("planId")), resolutions);
            } else if ("POST".equals(method) && "/api/undo".equals(path)) {
                result = model.undo();
            } else {
                send(ex, 404, Map.of("error", "NOT_FOUND", "message", path));
                return;
            }
            send(ex, 200, result);
        } catch (Model.ApiException e) {
            send(ex, e.status, Map.of("error", e.code, "message", e.getMessage()));
        } catch (IllegalArgumentException e) {
            send(ex, 400, Map.of("error", "BAD_JSON", "message", String.valueOf(e.getMessage())));
        } catch (Exception e) {
            send(ex, 500, Map.of("error", "INTERNAL", "message", String.valueOf(e)));
        } finally {
            ex.close();
        }
    }

    private static Map<String, Object> bodyJson(HttpExchange ex) throws IOException {
        String text = new String(readAll(ex.getRequestBody()), StandardCharsets.UTF_8);
        if (text.isBlank()) return new LinkedHashMap<>();
        return Json.parseObject(text);
    }

    private static byte[] readAll(InputStream in) throws IOException {
        byte[] buf = new byte[8192];
        int n;
        java.io.ByteArrayOutputStream out = new java.io.ByteArrayOutputStream();
        while ((n = in.read(buf)) != -1) out.write(buf, 0, n);
        return out.toByteArray();
    }

    private static void send(HttpExchange ex, int status, Object body) throws IOException {
        byte[] bytes = Json.write(body).getBytes(StandardCharsets.UTF_8);
        ex.getResponseHeaders().set("Content-Type", "application/json; charset=utf-8");
        ex.sendResponseHeaders(status, bytes.length);
        try (OutputStream os = ex.getResponseBody()) {
            os.write(bytes);
        }
    }

    private static String str(Object o) {
        return o == null ? null : o.toString();
    }

    // --------------------------------------------------------------- static

    private static final Map<String, String> MIME = Map.of(
            ".html", "text/html; charset=utf-8",
            ".js", "text/javascript; charset=utf-8",
            ".css", "text/css; charset=utf-8");

    private static void handleStatic(HttpExchange ex) throws IOException {
        try {
            String path = ex.getRequestURI().getPath();
            if ("/".equals(path)) path = "/index.html";
            // no traversal: only a plain file name under web/
            if (path.contains("..") || path.indexOf('/', 1) != -1) {
                ex.sendResponseHeaders(403, -1);
                return;
            }
            Path file = Path.of("web", path.substring(1));
            if (!Files.isRegularFile(file)) {
                ex.sendResponseHeaders(404, -1);
                return;
            }
            byte[] bytes = Files.readAllBytes(file);
            String name = file.getFileName().toString();
            String mime = MIME.entrySet().stream()
                    .filter(e -> name.endsWith(e.getKey()))
                    .map(Map.Entry::getValue).findFirst()
                    .orElse("application/octet-stream");
            ex.getResponseHeaders().set("Content-Type", mime);
            ex.sendResponseHeaders(200, bytes.length);
            try (OutputStream os = ex.getResponseBody()) {
                os.write(bytes);
            }
        } finally {
            ex.close();
        }
    }
}
