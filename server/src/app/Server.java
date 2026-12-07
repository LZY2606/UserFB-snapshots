package app;

import com.sun.net.httpserver.HttpExchange;
import com.sun.net.httpserver.HttpServer;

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
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.Executors;

/**
 * 本地 HTTP 服务：
 *   java -cp build/classes app.Server [port] [dataDir] [webDir]
 * 默认 127.0.0.1:8080，数据存 data/store.json，静态前端在 web/。
 * port 传 0 时由操作系统分配端口，并打印 SERVER_READY port=<n>。
 */
public class Server {

    public static void main(String[] args) throws Exception {
        int port = args.length > 0 ? Integer.parseInt(args[0]) : 8080;
        Path dataDir = Paths.get(args.length > 1 && !args[1].isBlank() ? args[1] : "data")
                .toAbsolutePath().normalize();
        Path webDir = Paths.get(args.length > 2 && !args[2].isBlank() ? args[2] : "web")
                .toAbsolutePath().normalize();

        Files.createDirectories(dataDir);
        Store store = Store.open(dataDir.resolve("store.json"));
        App app = new App(store);

        HttpServer server = HttpServer.create(new InetSocketAddress("127.0.0.1", port), 0);
        server.createContext("/", exchange -> handle(exchange, app, webDir));
        server.setExecutor(Executors.newFixedThreadPool(8));
        server.start();

        int actualPort = server.getAddress().getPort();
        System.out.println("SERVER_READY port=" + actualPort);
        System.out.println("APP_URL=http://127.0.0.1:" + actualPort + "/");
        System.out.println("DATA_FILE=" + dataDir.resolve("store.json"));
        System.out.println("WEB_DIR=" + webDir);
        System.out.flush();

        Runtime.getRuntime().addShutdownHook(new Thread(() -> server.stop(0), "http-shutdown"));
        new CountDownLatch(1).await();
    }

    static void handle(HttpExchange exchange, App app, Path webDir) {
        try {
            String method = exchange.getRequestMethod();
            String path = exchange.getRequestURI().getPath();

            if (path.startsWith("/api/")) {
                Map<String, Object> body = readJsonBody(exchange);
                App.Response response;
                try {
                    response = app.handle(method, path, body);
                } catch (ApiException e) {
                    response = new App.Response(e.status, Map.of("error", e.getMessage()));
                } catch (Exception e) {
                    e.printStackTrace();
                    response = new App.Response(500, Map.of("error", "服务器内部错误: " + e.getMessage()));
                }
                writeJson(exchange, response.status, response.payload);
            } else {
                serveStatic(exchange, webDir, path);
            }
        } catch (Exception e) {
            e.printStackTrace();
            try {
                writeJson(exchange, 500, Map.of("error", e.getMessage() == null ? e.toString() : e.getMessage()));
            } catch (Exception ignored) {
                // 连接可能已断开
            }
        } finally {
            exchange.close();
        }
    }

    @SuppressWarnings("unchecked")
    private static Map<String, Object> readJsonBody(HttpExchange exchange) throws IOException {
        byte[] bytes;
        try (InputStream in = exchange.getRequestBody()) {
            bytes = in.readAllBytes();
        }
        if (bytes.length == 0) {
            return new LinkedHashMap<>();
        }
        String text = new String(bytes, StandardCharsets.UTF_8);
        Object parsed = Json.parse(text);
        if (parsed instanceof Map) {
            return (Map<String, Object>) parsed;
        }
        if (parsed == null) {
            return new LinkedHashMap<>();
        }
        throw ApiException.bad("请求体必须是 JSON 对象");
    }

    private static void writeJson(HttpExchange exchange, int status, Object payload) throws IOException {
        byte[] bytes = Json.write(payload).getBytes(StandardCharsets.UTF_8);
        exchange.getResponseHeaders().set("Content-Type", "application/json; charset=utf-8");
        exchange.getResponseHeaders().set("Cache-Control", "no-store");
        exchange.sendResponseHeaders(status, bytes.length);
        try (OutputStream out = exchange.getResponseBody()) {
            out.write(bytes);
        }
    }

    private static void serveStatic(HttpExchange exchange, Path webDir, String rawPath) throws IOException {
        String path = rawPath;
        if (path.equals("/favicon.ico")) {
            exchange.sendResponseHeaders(204, -1);
            return;
        }
        if (path.equals("/") || path.isEmpty()) {
            path = "/index.html";
        }
        // 去掉 query（URI.getPath 已不含 query），防止路径穿越
        Path target = webDir.resolve(path.substring(1)).normalize();
        if (!target.startsWith(webDir) || !Files.isRegularFile(target)) {
            byte[] msg = ("404 Not Found: " + rawPath).getBytes(StandardCharsets.UTF_8);
            exchange.getResponseHeaders().set("Content-Type", "text/plain; charset=utf-8");
            exchange.sendResponseHeaders(404, msg.length);
            try (OutputStream out = exchange.getResponseBody()) {
                out.write(msg);
            }
            return;
        }

        String name = target.getFileName().toString().toLowerCase();
        String contentType;
        if (name.endsWith(".html")) {
            contentType = "text/html; charset=utf-8";
        } else if (name.endsWith(".js")) {
            contentType = "text/javascript; charset=utf-8";
        } else if (name.endsWith(".css")) {
            contentType = "text/css; charset=utf-8";
        } else if (name.endsWith(".json")) {
            contentType = "application/json; charset=utf-8";
        } else if (name.endsWith(".svg")) {
            contentType = "image/svg+xml";
        } else if (name.endsWith(".png")) {
            contentType = "image/png";
        } else if (name.endsWith(".ico")) {
            contentType = "image/x-icon";
        } else {
            contentType = "application/octet-stream";
        }

        byte[] bytes = Files.readAllBytes(target);
        exchange.getResponseHeaders().set("Content-Type", contentType);
        exchange.getResponseHeaders().set("Cache-Control", "no-cache");
        exchange.sendResponseHeaders(200, bytes.length);
        try (OutputStream out = exchange.getResponseBody()) {
            out.write(bytes);
        }
    }
}
