import com.sun.net.httpserver.HttpExchange;
import com.sun.net.httpserver.HttpServer;

import java.io.IOException;
import java.io.OutputStream;
import java.net.InetSocketAddress;
import java.net.URLDecoder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.HashMap;
import java.util.Map;

/**
 * 设备配置演示应用的本地服务：静态文件 + 随包语言包。
 *
 * 语言包接口 GET /i18n/{locale}.json 支持两个演示参数：
 *   ?delay=毫秒  模拟慢包返回
 *   ?fail=1      模拟下载失败（返回 500）
 *
 * 用法：java -cp build DeviceConfigServer [端口] [webRoot]
 * 端口传 0 时自动分配，启动后向 stdout 打印 PORT=实际端口。
 */
public class DeviceConfigServer {
    public static void main(String[] args) throws Exception {
        int port = args.length > 0 ? Integer.parseInt(args[0]) : 8080;
        Path webRoot = Paths.get(args.length > 1 ? args[1] : "public").toAbsolutePath().normalize();
        HttpServer server = HttpServer.create(new InetSocketAddress("127.0.0.1", port), 0);
        server.createContext("/i18n/", ex -> handlePack(ex, webRoot));
        server.createContext("/", ex -> handleStatic(ex, webRoot));
        server.start();
        System.out.println("PORT=" + server.getAddress().getPort());
        System.out.flush();
    }

    private static void handlePack(HttpExchange ex, Path webRoot) throws IOException {
        try {
            Map<String, String> q = query(ex.getRequestURI().getRawQuery());
            if ("1".equals(q.get("fail"))) {
                respond(ex, 500, "application/json; charset=utf-8",
                        "{\"error\":\"pack-load\"}".getBytes(StandardCharsets.UTF_8));
                return;
            }
            if (q.containsKey("delay")) {
                Thread.sleep(Math.min(Long.parseLong(q.get("delay")), 10000));
            }
            String name = ex.getRequestURI().getPath().substring("/i18n/".length());
            if (!name.matches("[a-z]{2}(-[a-zA-Z]+)?\\.json")) {
                respond(ex, 404, "application/json; charset=utf-8",
                        "{\"error\":\"unknown-locale\"}".getBytes(StandardCharsets.UTF_8));
                return;
            }
            Path file = webRoot.resolve("i18n").resolve(name).normalize();
            if (!file.startsWith(webRoot) || !Files.isRegularFile(file)) {
                respond(ex, 404, "application/json; charset=utf-8",
                        "{\"error\":\"unknown-locale\"}".getBytes(StandardCharsets.UTF_8));
                return;
            }
            respond(ex, 200, "application/json; charset=utf-8", Files.readAllBytes(file));
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            respond(ex, 500, "text/plain; charset=utf-8", new byte[0]);
        } catch (NumberFormatException e) {
            respond(ex, 400, "text/plain; charset=utf-8", new byte[0]);
        }
    }

    private static void handleStatic(HttpExchange ex, Path webRoot) throws IOException {
        String path = ex.getRequestURI().getPath();
        if (path.equals("/")) path = "/index.html";
        Path file = webRoot.resolve(path.substring(1)).normalize();
        if (!file.startsWith(webRoot) || !Files.isRegularFile(file)) {
            respond(ex, 404, "text/plain; charset=utf-8",
                    "not found".getBytes(StandardCharsets.UTF_8));
            return;
        }
        respond(ex, 200, contentType(path), Files.readAllBytes(file));
    }

    private static String contentType(String path) {
        if (path.endsWith(".html")) return "text/html; charset=utf-8";
        if (path.endsWith(".js")) return "text/javascript; charset=utf-8";
        if (path.endsWith(".css")) return "text/css; charset=utf-8";
        if (path.endsWith(".json")) return "application/json; charset=utf-8";
        return "application/octet-stream";
    }

    private static Map<String, String> query(String raw) {
        Map<String, String> out = new HashMap<>();
        if (raw == null) return out;
        for (String pair : raw.split("&")) {
            int i = pair.indexOf('=');
            if (i > 0) {
                out.put(URLDecoder.decode(pair.substring(0, i), StandardCharsets.UTF_8),
                        URLDecoder.decode(pair.substring(i + 1), StandardCharsets.UTF_8));
            }
        }
        return out;
    }

    private static void respond(HttpExchange ex, int status, String type, byte[] body) throws IOException {
        ex.getResponseHeaders().set("Content-Type", type);
        ex.sendResponseHeaders(status, body.length);
        try (OutputStream os = ex.getResponseBody()) {
            os.write(body);
        }
    }
}
