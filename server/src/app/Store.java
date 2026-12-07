package app;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.AtomicMoveNotSupportedException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Deque;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ThreadLocalRandom;

/**
 * 文档存储：components（主组件 / 已脱离物化的普通组件）与 instances（实例）。
 * 整个文档是一份可 JSON 序列化的 Map，每次成功的修改前压入一份快照用于撤销，
 * 每次修改后原子写入 data/store.json，因此重启服务 / 重新打开页面数据仍在。
 */
public class Store {

    private static final int MAX_UNDO = 100;

    private final Path dataFile;
    private Map<String, Object> doc;
    private final Deque<String> undoStack = new ArrayDeque<>();

    public Store(Path dataFile) {
        this.dataFile = dataFile;
    }

    /** 打开存储；文件不存在或损坏时写入内置演示数据。 */
    @SuppressWarnings("unchecked")
    public static Store open(Path dataFile) {
        Store store = new Store(dataFile);
        if (Files.exists(dataFile)) {
            try {
                String text = Files.readString(dataFile, StandardCharsets.UTF_8);
                Object parsed = Json.parse(text);
                if (parsed instanceof Map) {
                    Map<String, Object> map = (Map<String, Object>) parsed;
                    if (map.containsKey("components") && map.containsKey("instances")) {
                        store.doc = map;
                    }
                }
            } catch (Exception e) {
                System.err.println("[store] 读取 " + dataFile + " 失败，改用演示数据: " + e.getMessage());
            }
        }
        if (store.doc == null) {
            store.doc = Seed.demoDocument();
            store.persist();
        }
        return store;
    }

    public synchronized Map<String, Object> doc() {
        return doc;
    }

    public synchronized int undoDepth() {
        return undoStack.size();
    }

    /** 只读访问。 */
    public synchronized <T> T read(java.util.function.Supplier<T> fn) {
        return fn.get();
    }

    /**
     * 执行一次修改：先保存当前文档快照（供撤销），执行操作，
     * 成功后入栈并持久化；操作抛异常时不留快照、不写盘。
     */
    public synchronized <T> T mutate(java.util.function.Supplier<T> action) {
        String before = Json.write(doc);
        T result = action.get(); // 业务校验失败会抛 ApiException
        undoStack.push(before);
        while (undoStack.size() > MAX_UNDO) {
            undoStack.pollLast();
        }
        persist();
        return result;
    }

    /** 撤销最近一次修改，恢复到该次修改之前的完整文档（节点身份一并回来）。 */
    @SuppressWarnings("unchecked")
    public synchronized Map<String, Object> undoLast() {
        if (undoStack.isEmpty()) {
            throw ApiException.bad("没有可撤销的操作");
        }
        String previous = undoStack.pop();
        doc = (Map<String, Object>) Json.parse(previous);
        persist();
        return statePayload();
    }

    public synchronized void saveNow() {
        persist();
    }

    /** 重置为演示数据（作为一次修改，可被撤销）。 */
    public synchronized void resetDemo() {
        doc = Seed.demoDocument();
        persist();
    }

    public Map<String, Object> statePayload() {
        Map<String, Object> payload = new LinkedHashMap<>();
        payload.put("components", doc.get("components"));
        payload.put("instances", doc.get("instances"));
        payload.put("undoDepth", undoStack.size());
        return payload;
    }

    public void persist() {
        try {
            Path parent = dataFile.getParent();
            if (parent != null) {
                Files.createDirectories(parent);
            }
            Path tmp = dataFile.resolveSibling(dataFile.getFileName() + ".tmp");
            Files.writeString(tmp, Json.writePretty(doc), StandardCharsets.UTF_8);
            try {
                Files.move(tmp, dataFile, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
            } catch (AtomicMoveNotSupportedException e) {
                Files.move(tmp, dataFile, StandardCopyOption.REPLACE_EXISTING);
            }
        } catch (IOException e) {
            throw new RuntimeException("写入数据文件失败: " + e.getMessage(), e);
        }
    }

    // ---------- 查询辅助 ----------

    public Map<String, Object> findComponent(String id) {
        for (Object o : Json.asList(doc.get("components"))) {
            Map<String, Object> c = Json.asMap(o);
            if (id.equals(c.get("id"))) {
                return c;
            }
        }
        throw ApiException.notFound("主组件不存在: " + id);
    }

    public Map<String, Object> findInstance(String id) {
        for (Object o : Json.asList(doc.get("instances"))) {
            Map<String, Object> i = Json.asMap(o);
            if (id.equals(i.get("id"))) {
                return i;
            }
        }
        throw ApiException.notFound("实例不存在: " + id);
    }

    public Map<String, Object> findNode(Map<String, Object> component, String nodeId) {
        Map<String, Object> nodes = Json.asMap(component.get("nodes"));
        Object node = nodes.get(nodeId);
        if (!(node instanceof Map)) {
            throw ApiException.notFound("节点不存在: " + nodeId);
        }
        return Json.asMap(node);
    }

    public boolean componentExists(String id) {
        for (Object o : Json.asList(doc.get("components"))) {
            if (id.equals(Json.asMap(o).get("id"))) {
                return true;
            }
        }
        return false;
    }

    public boolean instanceExists(String id) {
        for (Object o : Json.asList(doc.get("instances"))) {
            if (id.equals(Json.asMap(o).get("id"))) {
                return true;
            }
        }
        return false;
    }

    public static String newId(String prefix) {
        return prefix + Long.toString(System.currentTimeMillis(), 36)
                + Integer.toString(ThreadLocalRandom.current().nextInt(0x10000, 0xfffff), 36);
    }

    /** 找到 children 列表中包含 nodeId 的那个父节点的 children 列表；根节点外的节点总能找到。 */
    @SuppressWarnings("unchecked")
    public static List<Object> findOwnerChildren(Map<String, Object> nodes, String nodeId) {
        for (Object nodeObj : nodes.values()) {
            List<Object> children = Json.asList(Json.asMap(nodeObj).get("children"));
            if (children.contains(nodeId)) {
                return children;
            }
        }
        return null;
    }

    /** ancestorId 的子树中是否包含 candidateId（用于阻止把节点移入自己的后代）。 */
    public static boolean isInSubtree(Map<String, Object> nodes, String ancestorId, String candidateId) {
        Map<String, Object> ancestor = Json.asMap(nodes.get(ancestorId));
        return containsDeep(nodes, Json.asList(ancestor.get("children")), candidateId);
    }

    private static boolean containsDeep(Map<String, Object> nodes, List<Object> ids, String target) {
        for (Object idObj : ids) {
            String id = String.valueOf(idObj);
            if (id.equals(target)) {
                return true;
            }
            Map<String, Object> node = Json.asMap(nodes.get(id));
            if (containsDeep(nodes, Json.asList(node.get("children")), target)) {
                return true;
            }
        }
        return false;
    }

    /** 收集 nodeId 及其全部后代 id（深度优先）。 */
    public static void collectSubtree(Map<String, Object> nodes, String nodeId, List<String> out) {
        out.add(nodeId);
        Map<String, Object> node = Json.asMap(nodes.get(nodeId));
        for (Object child : Json.asList(node.get("children"))) {
            collectSubtree(nodes, String.valueOf(child), out);
        }
    }

    static List<Object> newList(Object... items) {
        List<Object> list = new ArrayList<>();
        for (Object item : items) {
            list.add(item);
        }
        return list;
    }
}
