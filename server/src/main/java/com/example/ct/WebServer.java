package com.example.ct;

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
import java.util.LinkedHashMap;
import java.util.Map;

/**
 * Local-only HTTP server. All behaviour is in AppService; this class only
 * translates JSON requests and serves the static frontend.
 */
public final class WebServer {

    private final AppService service;
    private final Path staticDir;
    private HttpServer server;

    public WebServer(AppService service, Path staticDir) {
        this.service = service;
        this.staticDir = staticDir;
    }

    public void start(int port) throws IOException {
        server = HttpServer.create(new InetSocketAddress("127.0.0.1", port), 0);
        server.createContext("/api/view", exchange -> respondJson(exchange, 200, service.view()));
        server.createContext("/api/", this::handleApi);
        server.createContext("/", this::handleStatic);
        server.setExecutor(null);
        server.start();
    }

    public int port() {
        return server.getAddress().getPort();
    }

    public void stop() {
        if (server != null) {
            server.stop(0);
        }
    }

    // ------------------------------------------------------------------ API

    private void handleApi(HttpExchange exchange) throws IOException {
        try {
            String path = exchange.getRequestURI().getPath().substring("/api/".length());
            Map<String, Object> body = readBody(exchange);
            Object result = dispatch(path, body);
            respondJson(exchange, 200, result == null ? new LinkedHashMap<>() : result);
        } catch (IllegalArgumentException e) {
            respondJson(exchange, 400, Map.of("error", e.getMessage()));
        } catch (Exception e) {
            respondJson(exchange, 500, Map.of("error", String.valueOf(e.getMessage())));
        }
    }

    private Object dispatch(String action, Map<String, Object> body) {
        switch (action) {
            case "master/create": {
                Models.Component created = service.createMaster(str(body, "name"), str(body, "nodeId"));
                return withView(service, Map.of("id", created.id, "rootId", created.root.id));
            }
            case "node/create": {
                Models.Node n = service.createNode(str(body, "componentId"), str(body, "parentId"),
                        str(body, "type"), str(body, "nodeId"));
                return withView(service, Map.of("id", n.id, "rootId", n.id));
            }
            case "node/rename":
                service.renameNode(str(body, "componentId"), str(body, "nodeId"), str(body, "name"));
                return service.view();
            case "node/set-prop":
                service.setNodeProp(str(body, "componentId"), str(body, "nodeId"),
                        str(body, "prop"), body.get("value"));
                return service.view();
            case "node/remove-prop":
                service.removeNodeProp(str(body, "componentId"), str(body, "nodeId"), str(body, "prop"));
                return service.view();
            case "node/delete":
                service.deleteNode(str(body, "componentId"), str(body, "nodeId"));
                return service.view();
            case "node/undo-delete":
                service.undoDelete(str(body, "componentId"), str(body, "nodeId"));
                return service.view();
            case "node/reorder":
                service.reorderChildren(str(body, "componentId"), str(body, "parentId"),
                        toStringList(body.get("orderedIds")));
                return service.view();
            case "node/move":
                service.moveNode(str(body, "componentId"), str(body, "nodeId"),
                        str(body, "targetParentId"), intVal(body, "index"));
                return service.view();
            case "instance/create": {
                Models.Instance i = service.createInstance(str(body, "masterId"), str(body, "name"));
                return withView(service, Map.of("id", i.id));
            }
            case "instance/set-override":
                service.setOverride(str(body, "instanceId"), str(body, "nodeId"),
                        str(body, "prop"), body.get("value"));
                return service.view();
            case "instance/reset-override":
                service.resetOverride(str(body, "instanceId"), str(body, "nodeId"), str(body, "prop"));
                return service.view();
            case "instance/delete":
                service.deleteInstance(str(body, "instanceId"));
                return service.view();
            case "instance/detach": {
                Models.Component c = service.detachInstance(str(body, "instanceId"), str(body, "name"));
                return withView(service, Map.of("id", c.id, "kind", c.kind,
                        "masterId", String.valueOf(c.masterId)));
            }
            case "instance/resolve":
                return service.resolutionView(str(body, "instanceId"));
            case "state/save":
                service.flush();
                return Map.of("saved", true);
            default:
                throw new IllegalArgumentException("unknown action: " + action);
        }
    }

    private static Map<String, Object> withView(AppService service, Map<String, Object> fields) {
        Map<String, Object> out = new LinkedHashMap<>(fields);
        out.put("view", service.view());
        return out;
    }

    // ---------------------------------------------------------------- static

    private void handleStatic(HttpExchange exchange) throws IOException {
        String raw = exchange.getRequestURI().getPath();
        if (raw.equals("/")) {
            raw = "/index.html";
        }
        Path target = staticDir.resolve(raw.substring(1)).normalize();
        if (!target.startsWith(staticDir) || !Files.isRegularFile(target)) {
            respond(exchange, 404, "text/plain; charset=utf-8", "not found".getBytes(StandardCharsets.UTF_8));
            return;
        }
        String mime = mime(target.getFileName().toString());
        respond(exchange, 200, mime, Files.readAllBytes(target));
    }

    private static String mime(String name) {
        if (name.endsWith(".html")) {
            return "text/html; charset=utf-8";
        }
        if (name.endsWith(".js")) {
            return "application/javascript; charset=utf-8";
        }
        if (name.endsWith(".css")) {
            return "text/css; charset=utf-8";
        }
        if (name.endsWith(".json")) {
            return "application/json; charset=utf-8";
        }
        return "application/octet-stream";
    }

    // ----------------------------------------------------------------- utils

    private static String str(Map<String, Object> body, String key) {
        Object v = body.get(key);
        return v == null ? null : String.valueOf(v);
    }

    private static int intVal(Map<String, Object> body, String key) {
        Object v = body.get(key);
        return v == null ? 0 : ((Number) v).intValue();
    }

    @SuppressWarnings("unchecked")
    private static java.util.List<String> toStringList(Object o) {
        java.util.List<String> out = new java.util.ArrayList<>();
        for (Object item : (java.util.List<Object>) o) {
            out.add(String.valueOf(item));
        }
        return out;
    }

    private static Map<String, Object> readBody(HttpExchange exchange) throws IOException {
        try (InputStream in = exchange.getRequestBody()) {
            ByteArrayOutputStream buf = new ByteArrayOutputStream();
            byte[] chunk = new byte[4096];
            int n;
            while ((n = in.read(chunk)) != -1) {
                buf.write(chunk, 0, n);
            }
            String text = buf.toString(StandardCharsets.UTF_8).trim();
            if (text.isEmpty()) {
                return new LinkedHashMap<>();
            }
            @SuppressWarnings("unchecked")
            Map<String, Object> parsed = (Map<String, Object>) Json.parse(text);
            return parsed;
        }
    }

    private void respondJson(HttpExchange exchange, int status, Object payload) throws IOException {
        byte[] bytes = Json.write(payload).getBytes(StandardCharsets.UTF_8);
        respond(exchange, status, "application/json; charset=utf-8", bytes);
    }

    private static void respond(HttpExchange exchange, int status, String mime, byte[] bytes)
            throws IOException {
        exchange.getResponseHeaders().set("Content-Type", mime);
        exchange.sendResponseHeaders(status, bytes.length);
        try (OutputStream out = exchange.getResponseBody()) {
            out.write(bytes);
        }
    }
}
