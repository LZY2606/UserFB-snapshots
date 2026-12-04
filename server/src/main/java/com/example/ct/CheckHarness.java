package com.example.ct;

import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/**
 * Offline entry point used by test/checks.mjs (no HTTP needed, so it also
 * works in sandboxes where binding a local port is forbidden). Reads
 * {"commands":[...]} from stdin, executes every command against a real
 * AppService backed by the data file given as argv[0], and prints
 * {"results":[...], "view":{...}} as JSON.
 */
public final class CheckHarness {

    public static void main(String[] args) throws Exception {
        String dataFile = args.length > 0 ? args[0] : System.getProperty("java.io.tmpdir") + "/ct-check.json";
        Store store = new Store(Paths.get(dataFile));
        AppService service = new AppService(store);

        String input = readAll(System.in);
        Map<?, ?> request = (Map<?, ?>) Json.parse(input);
        List<?> commands = (List<?>) request.get("commands");

        List<Object> results = new ArrayList<>();
        for (Object o : commands) {
            results.add(run(service, (Map<?, ?>) o));
        }
        Map<String, Object> out = new LinkedHashMap<>();
        out.put("results", results);
        out.put("view", service.view());
        System.out.println(Json.write(out));
    }

    private static Object run(AppService service, Map<?, ?> cmd) {
        String op = (String) cmd.get("op");
        switch (op) {
            case "createMaster": {
                Models.Component c = service.createMaster((String) cmd.get("name"), (String) cmd.get("rootId"));
                return Map.of("componentId", c.id, "rootId", c.root.id);
            }
            case "createNode": {
                Models.Node n = service.createNode((String) cmd.get("componentId"), (String) cmd.get("parentId"),
                        (String) cmd.get("type"), (String) cmd.get("nodeId"));
                return Map.of("nodeId", n.id);
            }
            case "renameNode":
                service.renameNode((String) cmd.get("componentId"), (String) cmd.get("nodeId"),
                        (String) cmd.get("name"));
                return Map.of("ok", true);
            case "setNodeProp":
                service.setNodeProp((String) cmd.get("componentId"), (String) cmd.get("nodeId"),
                        (String) cmd.get("prop"), cmd.get("value"));
                return Map.of("ok", true);
            case "removeNodeProp":
                service.removeNodeProp((String) cmd.get("componentId"), (String) cmd.get("nodeId"),
                        (String) cmd.get("prop"));
                return Map.of("ok", true);
            case "deleteNode":
                service.deleteNode((String) cmd.get("componentId"), (String) cmd.get("nodeId"));
                return Map.of("ok", true);
            case "undoDelete":
                service.undoDelete((String) cmd.get("componentId"), (String) cmd.get("nodeId"));
                return Map.of("ok", true);
            case "reorder":
                service.reorderChildren((String) cmd.get("componentId"), (String) cmd.get("parentId"),
                        toStringList(cmd.get("orderedIds")));
                return Map.of("ok", true);
            case "moveNode":
                service.moveNode((String) cmd.get("componentId"), (String) cmd.get("nodeId"),
                        (String) cmd.get("targetParentId"), ((Number) cmd.get("index")).intValue());
                return Map.of("ok", true);
            case "createInstance": {
                Models.Instance i = service.createInstance((String) cmd.get("masterId"), (String) cmd.get("name"));
                return Map.of("instanceId", i.id);
            }
            case "setOverride":
                service.setOverride((String) cmd.get("instanceId"), (String) cmd.get("nodeId"),
                        (String) cmd.get("prop"), cmd.get("value"));
                return Map.of("ok", true);
            case "resetOverride":
                service.resetOverride((String) cmd.get("instanceId"), (String) cmd.get("nodeId"),
                        (String) cmd.get("prop"));
                return Map.of("ok", true);
            case "detach": {
                Models.Component c = service.detachInstance((String) cmd.get("instanceId"),
                        (String) cmd.get("name"));
                return Map.of("componentId", c.id, "kind", c.kind, "masterId", String.valueOf(c.masterId));
            }
            case "resolve":
                return service.resolutionView((String) cmd.get("instanceId"));
            case "view":
                return service.view();
            default:
                throw new IllegalArgumentException("unknown op: " + op);
        }
    }

    private static List<String> toStringList(Object o) {
        List<String> out = new ArrayList<>();
        for (Object item : (List<?>) o) {
            out.add(String.valueOf(item));
        }
        return out;
    }

    private static String readAll(InputStream in) throws Exception {
        ByteArrayOutputStream buf = new ByteArrayOutputStream();
        byte[] chunk = new byte[4096];
        int n;
        while ((n = in.read(chunk)) != -1) {
            buf.write(chunk, 0, n);
        }
        return buf.toString(StandardCharsets.UTF_8);
    }
}
