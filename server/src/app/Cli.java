package app;

import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.LinkedHashMap;
import java.util.Map;

/**
 * 传输无关的 JSON 行协议桥（不监听端口）：
 *   java -cp build/classes -Dfile.encoding=UTF-8 app.Cli [dataDir]
 * 每行输入一个请求：{"method":"POST","path":"/api/...","body":{...}}
 * 每行输出一个响应：{"status":200,"payload":{...}} 或 {"status":4xx,"error":"..."}
 * 与 {@link Server} 共用 {@link App}，供自动化检查在无法绑定本地端口的环境中
 * 仍然调用同一份真实 Java 实现。
 */
public class Cli {

    public static void main(String[] args) throws Exception {
        Path dataDir = Paths.get(args.length > 0 && !args[0].isBlank() ? args[0] : "data-cli")
                .toAbsolutePath().normalize();
        Files.createDirectories(dataDir);
        Store store = Store.open(dataDir.resolve("store.json"));
        App app = new App(store);

        System.out.println("CLI_READY");
        System.out.flush();

        BufferedReader in = new BufferedReader(new InputStreamReader(System.in, StandardCharsets.UTF_8));
        String line;
        while ((line = in.readLine()) != null) {
            if (line.isBlank()) {
                continue;
            }
            Map<String, Object> request;
            try {
                Object parsed = Json.parse(line);
                if (!(parsed instanceof Map)) {
                    writeResponse(400, Map.of("error", "请求必须是 JSON 对象"));
                    continue;
                }
                @SuppressWarnings("unchecked")
                Map<String, Object> rm = (Map<String, Object>) parsed;
                request = rm;
            } catch (Exception e) {
                writeResponse(400, Map.of("error", "请求 JSON 解析失败: " + e.getMessage()));
                continue;
            }

            String method = String.valueOf(request.getOrDefault("method", "GET"));
            String path = String.valueOf(request.get("path"));
            Object bodyObj = request.get("body");
            Map<String, Object> body = bodyObj instanceof Map
                    ? Json.asMap(bodyObj) : new LinkedHashMap<>();

            try {
                App.Response response = app.handle(method, path, body);
                writeResponse(response.status, response.payload);
            } catch (ApiException e) {
                writeResponse(e.status, Map.of("error", e.getMessage()));
            } catch (Exception e) {
                e.printStackTrace();
                writeResponse(500, Map.of("error", String.valueOf(e.getMessage())));
            }
        }
    }

    private static void writeResponse(int status, Object payload) {
        Map<String, Object> envelope = new LinkedHashMap<>();
        envelope.put("status", status);
        envelope.put("payload", payload);
        System.out.println(Json.write(envelope));
        System.out.flush();
    }
}
