package app;

import java.time.Instant;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/**
 * 应用核心：与传输无关的路由 + 用例实现。
 * HTTP（{@link Server}）与 stdin/stdout JSON 桥（{@link Cli}）都调用
 * {@link #handle(String, String, Map)}，因此两套入口走的是同一份真实逻辑。
 *
 * 身份模型：
 * - 每个节点有稳定的 {@code id}（身份）和可变的 {@code name}（显示名称），二者分离；
 * - 实例的 overrides 以 {@code 节点id -> (属性key -> 值)} 存储，只记录改过的属性；
 * - 解析时按 id 合并主组件当前树，所以改名 / 移动 / 新增属性都不会让覆写错贴到邻居；
 * - 主组件删除节点后，对应 override 仍保留，解析结果归入 orphans；撤销删除（快照恢复
 *   原节点 id）后覆写自动重新挂回；
 * - detach 把“合并后的完整结果”深拷贝成一个普通组件，之后与主组件再无关联。
 */
public class App {

    public static final class Response {
        public final int status;
        public final Object payload;

        public Response(int status, Object payload) {
            this.status = status;
            this.payload = payload;
        }
    }

    private final Store store;

    public App(Store store) {
        this.store = store;
    }

    public Response handle(String method, String path, Map<String, Object> body) {
        if (body == null) {
            body = new LinkedHashMap<>();
        }
        try {
            return dispatch(method.toUpperCase(), path, body);
        } catch (ApiException e) {
            return new Response(e.status, Map.of("error", e.getMessage()));
        }
    }

    // ------------------------------------------------------------------
    // 路由
    // ------------------------------------------------------------------

    private Response dispatch(String method, String path, Map<String, Object> b) {
        if (!path.startsWith("/api/")) {
            throw ApiException.notFound("未知路径: " + path);
        }
        String[] s = path.substring("/api/".length()).split("/");
        // s[0] = 资源名
        String resource = s[0];

        switch (resource) {
            case "health":
                return ok(Map.of("ok", true, "app", "component-tree-editor", "time", Instant.now().toString()));

            case "state":
                requireGet(method);
                return ok(store.read(store::statePayload));

            case "save":
                requirePost(method);
                store.saveNow();
                return ok(Map.of("ok", true, "savedAt", Instant.now().toString()));

            case "reset":
                requirePost(method);
                return ok(store.mutate(() -> {
                    store.resetDemo();
                    return store.statePayload();
                }));

            case "undo":
                requirePost(method);
                return ok(store.mutate(store::undoLast));

            case "components":
                return routeComponents(method, s, b);

            case "instances":
                return routeInstances(method, s, b);

            default:
                throw ApiException.notFound("未知接口: " + method + " " + path);
        }
    }

    private Response routeComponents(String method, String[] s, Map<String, Object> b) {
        // /api/components
        if (s.length == 1) {
            requirePost(method);
            return ok(store.mutate(() -> createComponent(b)));
        }
        String cid = s[1];

        // /api/components/{cid}
        if (s.length == 2) {
            if (method.equals("GET")) {
                Map<String, Object> c = store.read(() -> store.findComponent(cid));
                return ok(Map.of("component", c));
            }
            if (method.equals("PATCH")) {
                return ok(store.mutate(() -> updateComponent(cid, b)));
            }
            throw methodNotAllowed(method);
        }

        // /api/components/{cid}/nodes
        if (s.length == 3 && s[2].equals("nodes")) {
            requirePost(method);
            return ok(store.mutate(() -> addNode(cid, b)));
        }

        // /api/components/{cid}/nodes/{nid}
        if (s.length == 4 && s[2].equals("nodes")) {
            String nid = s[3];
            if (method.equals("PATCH")) {
                return ok(store.mutate(() -> updateNode(cid, nid, b)));
            }
            if (method.equals("DELETE")) {
                return ok(store.mutate(() -> deleteNode(cid, nid)));
            }
            throw methodNotAllowed(method);
        }

        // /api/components/{cid}/nodes/{nid}/move
        if (s.length == 5 && s[2].equals("nodes") && s[4].equals("move")) {
            requirePost(method);
            return ok(store.mutate(() -> moveNode(cid, s[3], b)));
        }

        // /api/components/{cid}/nodes/{nid}/props
        if (s.length == 5 && s[2].equals("nodes") && s[4].equals("props")) {
            requirePut(method);
            return ok(store.mutate(() -> setNodeProp(cid, s[3], b)));
        }

        // /api/components/{cid}/nodes/{nid}/props/{key}
        if (s.length == 6 && s[2].equals("nodes") && s[4].equals("props")) {
            requireDelete(method);
            return ok(store.mutate(() -> deleteNodeProp(cid, s[3], s[5])));
        }

        throw ApiException.notFound("未知组件接口");
    }

    private Response routeInstances(String method, String[] s, Map<String, Object> b) {
        // /api/instances
        if (s.length == 1) {
            requirePost(method);
            return ok(store.mutate(() -> createInstance(b)));
        }
        String iid = s[1];

        // /api/instances/{iid}
        if (s.length == 2) {
            if (method.equals("GET")) {
                Map<String, Object> c = store.read(() -> store.findInstance(iid));
                return ok(Map.of("instance", c));
            }
            if (method.equals("PATCH")) {
                return ok(store.mutate(() -> updateInstance(iid, b)));
            }
            throw methodNotAllowed(method);
        }

        // /api/instances/{iid}/resolved
        if (s.length == 3 && s[2].equals("resolved")) {
            requireGet(method);
            return ok(store.read(() -> resolveInstance(iid)));
        }

        // /api/instances/{iid}/detach
        if (s.length == 3 && s[2].equals("detach")) {
            requirePost(method);
            return ok(store.mutate(() -> detach(iid)));
        }

        // /api/instances/{iid}/reset
        if (s.length == 3 && s[2].equals("reset")) {
            requirePost(method);
            return ok(store.mutate(() -> resetOverrides(iid)));
        }

        // /api/instances/{iid}/overrides
        if (s.length == 3 && s[2].equals("overrides")) {
            requirePost(method);
            return ok(store.mutate(() -> setOverride(iid, b)));
        }

        // /api/instances/{iid}/overrides/{nodeId}
        if (s.length == 4 && s[2].equals("overrides")) {
            requireDelete(method);
            return ok(store.mutate(() -> deleteOverrideNode(iid, s[3])));
        }

        // /api/instances/{iid}/overrides/{nodeId}/{key}
        if (s.length == 5 && s[2].equals("overrides")) {
            requireDelete(method);
            return ok(store.mutate(() -> deleteOverrideKey(iid, s[3], s[4])));
        }

        throw ApiException.notFound("未知实例接口");
    }

    // ------------------------------------------------------------------
    // 组件 / 节点用例
    // ------------------------------------------------------------------

    private Map<String, Object> createComponent(Map<String, Object> b) {
        String cid = str(b.get("id"));
        if (cid.isEmpty()) {
            cid = Store.newId("cmp-");
        }
        if (store.componentExists(cid)) {
            throw ApiException.conflict("组件 id 已存在: " + cid);
        }
        String name = strOr(b.get("name"), "未命名组件");
        String rootId = str(b.get("rootId"));
        if (rootId.isEmpty()) {
            rootId = Store.newId("n-root-");
        }
        String rootName = strOr(b.get("rootName"), "根节点");
        String rootKind = strOr(b.get("rootKind"), "box");

        Map<String, Object> root = new LinkedHashMap<>();
        root.put("id", rootId);
        root.put("name", rootName);
        root.put("kind", rootKind);
        root.put("props", new LinkedHashMap<>());
        root.put("children", new ArrayList<>());

        Map<String, Object> nodes = new LinkedHashMap<>();
        nodes.put(rootId, root);

        Map<String, Object> comp = new LinkedHashMap<>();
        comp.put("id", cid);
        comp.put("name", name);
        comp.put("rootId", rootId);
        comp.put("nodes", nodes);

        Json.asList(store.doc().get("components")).add(comp);
        return Map.of("component", comp);
    }

    private Map<String, Object> updateComponent(String cid, Map<String, Object> b) {
        Map<String, Object> comp = store.findComponent(cid);
        if (b.containsKey("name")) {
            String name = str(b.get("name"));
            if (name.isBlank()) {
                throw ApiException.bad("组件名称不能为空");
            }
            comp.put("name", name);
        }
        return Map.of("component", comp);
    }

    private Map<String, Object> updateInstance(String iid, Map<String, Object> b) {
        Map<String, Object> inst = store.findInstance(iid);
        if (b.containsKey("name")) {
            String name = str(b.get("name"));
            if (name.isBlank()) {
                throw ApiException.bad("实例名称不能为空");
            }
            inst.put("name", name);
        }
        return Map.of("instance", inst);
    }

    private Map<String, Object> addNode(String cid, Map<String, Object> b) {
        Map<String, Object> comp = store.findComponent(cid);
        Map<String, Object> nodes = Json.asMap(comp.get("nodes"));

        String nid = str(b.get("id"));
        if (nid.isEmpty()) {
            nid = Store.newId("n-");
        }
        if (nodes.containsKey(nid)) {
            throw ApiException.conflict("节点 id 已存在: " + nid);
        }

        String parentId = str(b.get("parentId"));
        if (parentId.isEmpty()) {
            parentId = (String) comp.get("rootId");
        }
        Map<String, Object> parent = nodes.get(parentId) instanceof Map
                ? Json.asMap(nodes.get(parentId)) : null;
        if (parent == null) {
            throw ApiException.bad("父节点不存在: " + parentId);
        }

        String kind = strOr(b.get("kind"), "text");
        String name = strOr(b.get("name"), "新节点");

        Map<String, Object> props = new LinkedHashMap<>();
        Object propsObj = b.get("props");
        if (propsObj instanceof Map) {
            for (Map.Entry<?, ?> e : ((Map<?, ?>) propsObj).entrySet()) {
                props.put(String.valueOf(e.getKey()), e.getValue());
            }
        }

        Map<String, Object> node = new LinkedHashMap<>();
        node.put("id", nid);
        node.put("name", name);
        node.put("kind", kind);
        node.put("props", props);
        node.put("children", new ArrayList<>());

        nodes.put(nid, node);
        @SuppressWarnings("unchecked")
        List<Object> parentChildren = (List<Object>) parent.get("children");
        parentChildren.add(nid);

        return Map.of("node", node, "component", comp);
    }

    private Map<String, Object> updateNode(String cid, String nid, Map<String, Object> b) {
        Map<String, Object> comp = store.findComponent(cid);
        Map<String, Object> node = store.findNode(comp, nid);
        if (b.containsKey("name")) {
            String name = str(b.get("name"));
            if (name.isBlank()) {
                throw ApiException.bad("节点显示名称不能为空");
            }
            node.put("name", name); // 只改显示名称，id 不动
        }
        if (b.containsKey("kind")) {
            String kind = str(b.get("kind"));
            if (kind.isBlank()) {
                throw ApiException.bad("节点类型不能为空");
            }
            node.put("kind", kind);
        }
        return Map.of("node", node);
    }

    private Map<String, Object> setNodeProp(String cid, String nid, Map<String, Object> b) {
        Map<String, Object> comp = store.findComponent(cid);
        Map<String, Object> node = store.findNode(comp, nid);
        String key = str(b.get("key"));
        if (key.isBlank()) {
            throw ApiException.bad("属性 key 不能为空");
        }
        Map<String, Object> props = Json.asMap(node.get("props"));
        props.put(key, b.get("value"));
        node.put("props", props);
        return Map.of("node", node);
    }

    private Map<String, Object> deleteNodeProp(String cid, String nid, String key) {
        Map<String, Object> comp = store.findComponent(cid);
        Map<String, Object> node = store.findNode(comp, nid);
        Json.asMap(node.get("props")).remove(key);
        return Map.of("node", node);
    }

    private Map<String, Object> moveNode(String cid, String nid, Map<String, Object> b) {
        Map<String, Object> comp = store.findComponent(cid);
        Map<String, Object> nodes = Json.asMap(comp.get("nodes"));
        Map<String, Object> node = store.findNode(comp, nid);

        if (nid.equals(comp.get("rootId"))) {
            throw ApiException.bad("根节点不能移动");
        }
        String parentId = str(b.get("parentId"));
        if (parentId.isEmpty() || !nodes.containsKey(parentId)) {
            throw ApiException.bad("目标父节点不存在: " + parentId);
        }
        if (parentId.equals(nid)) {
            throw ApiException.bad("不能把节点移动到它自己");
        }
        if (Store.isInSubtree(nodes, nid, parentId)) {
            throw ApiException.bad("不能把节点移动到它自己的子节点中");
        }

        List<Object> oldOwner = Store.findOwnerChildren(nodes, nid);
        if (oldOwner == null) {
            throw ApiException.bad("找不到节点的当前位置");
        }
        oldOwner.remove(nid);

        Map<String, Object> targetParent = Json.asMap(nodes.get(parentId));
        List<Object> targetChildren = Json.asList(targetParent.get("children"));
        int index;
        Object idxObj = b.get("index");
        if (idxObj instanceof Number) {
            index = ((Number) idxObj).intValue();
        } else {
            index = targetChildren.size();
        }
        index = Math.max(0, Math.min(index, targetChildren.size()));
        targetChildren.add(index, nid);

        return Map.of("node", node, "parentId", parentId, "index", index);
    }

    private Map<String, Object> deleteNode(String cid, String nid) {
        Map<String, Object> comp = store.findComponent(cid);
        Map<String, Object> nodes = Json.asMap(comp.get("nodes"));
        store.findNode(comp, nid); // 存在性校验
        if (nid.equals(comp.get("rootId"))) {
            throw ApiException.bad("根节点不能删除；如需删除整个组件请使用其他管理方式");
        }

        List<Object> owner = Store.findOwnerChildren(nodes, nid);
        if (owner != null) {
            owner.remove(nid);
        }
        List<String> deleted = new ArrayList<>();
        Store.collectSubtree(nodes, nid, deleted);
        for (String id : deleted) {
            nodes.remove(id);
        }
        // 注意：实例 overrides 中以这些 id 为键的覆写原样保留 -> 成为孤立覆写。
        return Map.of("deleted", deleted, "component", comp);
    }

    // ------------------------------------------------------------------
    // 实例 / 覆写用例
    // ------------------------------------------------------------------

    private Map<String, Object> createInstance(Map<String, Object> b) {
        String masterId = str(b.get("masterId"));
        Map<String, Object> master = store.findComponent(masterId);

        String iid = str(b.get("id"));
        if (iid.isEmpty()) {
            iid = Store.newId("ins-");
        }
        if (store.instanceExists(iid)) {
            throw ApiException.conflict("实例 id 已存在: " + iid);
        }
        String name = strOr(b.get("name"), String.valueOf(master.get("name")) + " · 实例");

        Map<String, Object> inst = new LinkedHashMap<>();
        inst.put("id", iid);
        inst.put("name", name);
        inst.put("masterId", masterId);
        inst.put("overrides", new LinkedHashMap<String, Object>());

        Json.asList(store.doc().get("instances")).add(inst);
        return Map.of("instance", inst);
    }

    private Map<String, Object> setOverride(String iid, Map<String, Object> b) {
        Map<String, Object> inst = store.findInstance(iid);
        String nodeId = str(b.get("nodeId"));
        String key = str(b.get("key"));
        if (nodeId.isBlank()) {
            throw ApiException.bad("nodeId 不能为空（覆写按节点身份 id 存储）");
        }
        if (key.isBlank()) {
            throw ApiException.bad("属性 key 不能为空");
        }
        Map<String, Object> overrides = Json.asMap(inst.get("overrides"));
        Map<String, Object> nodeOverrides;
        Object existing = overrides.get(nodeId);
        if (existing instanceof Map) {
            nodeOverrides = Json.asMap(existing);
        } else {
            nodeOverrides = new LinkedHashMap<>();
            overrides.put(nodeId, nodeOverrides);
        }
        nodeOverrides.put(key, b.get("value"));
        inst.put("overrides", overrides);
        return Map.of("instance", inst);
    }

    private Map<String, Object> deleteOverrideKey(String iid, String nodeId, String key) {
        Map<String, Object> inst = store.findInstance(iid);
        Map<String, Object> overrides = Json.asMap(inst.get("overrides"));
        Object nodeObj = overrides.get(nodeId);
        if (nodeObj instanceof Map) {
            Map<String, Object> nodeOverrides = Json.asMap(nodeObj);
            nodeOverrides.remove(key);
            if (nodeOverrides.isEmpty()) {
                overrides.remove(nodeId);
            }
        }
        return Map.of("instance", inst);
    }

    private Map<String, Object> deleteOverrideNode(String iid, String nodeId) {
        Map<String, Object> inst = store.findInstance(iid);
        Json.asMap(inst.get("overrides")).remove(nodeId);
        return Map.of("instance", inst);
    }

    private Map<String, Object> resetOverrides(String iid) {
        Map<String, Object> inst = store.findInstance(iid);
        inst.put("overrides", new LinkedHashMap<String, Object>());
        return Map.of("instance", inst);
    }

    /**
     * 按节点稳定 id 把主组件当前树与实例覆写合并，得到有效结果；
     * 主组件中已不存在的节点 id 对应的覆写进入 orphans（保留但不参与渲染）。
     */
    public Map<String, Object> resolveInstance(String iid) {
        Map<String, Object> inst = store.findInstance(iid);
        Map<String, Object> master = store.findComponent(str(inst.get("masterId")));
        Map<String, Object> masterNodes = Json.asMap(master.get("nodes"));
        Map<String, Object> overrides = Json.asMap(inst.get("overrides"));

        Map<String, Object> resolvedNodes = new LinkedHashMap<>();
        for (Map.Entry<String, Object> entry : masterNodes.entrySet()) {
            String nid = entry.getKey();
            Map<String, Object> node = Json.asMap(entry.getValue());

            Map<String, Object> props = new LinkedHashMap<>();
            Map<String, Object> sources = new LinkedHashMap<>();
            for (Map.Entry<String, Object> pe : Json.asMap(node.get("props")).entrySet()) {
                props.put(pe.getKey(), pe.getValue());
                sources.put(pe.getKey(), "inherited");
            }
            Object ovNodeObj = overrides.get(nid);
            if (ovNodeObj instanceof Map) {
                for (Map.Entry<String, Object> pe : Json.asMap(ovNodeObj).entrySet()) {
                    props.put(pe.getKey(), pe.getValue());
                    sources.put(pe.getKey(), "override");
                }
            }

            Map<String, Object> rn = new LinkedHashMap<>();
            rn.put("id", node.get("id"));
            rn.put("name", node.get("name"));
            rn.put("kind", node.get("kind"));
            rn.put("children", new ArrayList<>(Json.asList(node.get("children"))));
            rn.put("props", props);
            rn.put("sources", sources);
            resolvedNodes.put(nid, rn);
        }

        List<Object> orphans = new ArrayList<>();
        for (Map.Entry<String, Object> entry : overrides.entrySet()) {
            String nid = entry.getKey();
            if (!masterNodes.containsKey(nid)) {
                Map<String, Object> orphan = new LinkedHashMap<>();
                orphan.put("nodeId", nid);
                orphan.put("overrides", Json.asMap(entry.getValue()));
                orphans.add(orphan);
            }
        }

        Map<String, Object> result = new LinkedHashMap<>();
        result.put("instanceId", iid);
        result.put("instanceName", inst.get("name"));
        result.put("masterId", master.get("id"));
        result.put("masterName", master.get("name"));
        result.put("rootId", master.get("rootId"));
        result.put("nodes", resolvedNodes);
        result.put("orphans", orphans);
        return result;
    }

    /**
     * 脱离：把实例当前的完整有效结果（继承值 + 覆写值）深拷贝物化为一个普通组件。
     * 新组件不引用任何 master，此后主组件的改名 / 移动 / 改属性都不再影响它。
     * 孤立覆写对应的节点结构已不存在，无法物化进树，随实例记录一并移除。
     */
    private Map<String, Object> detach(String iid) {
        Map<String, Object> inst = store.findInstance(iid);
        Map<String, Object> resolved = resolveInstance(iid);

        String cid = Store.newId("cmp-det-");
        while (store.componentExists(cid)) {
            cid = Store.newId("cmp-det-");
        }

        Map<String, Object> materializedNodes = new LinkedHashMap<>();
        for (Map.Entry<String, Object> entry : Json.asMap(resolved.get("nodes")).entrySet()) {
            Map<String, Object> rn = Json.asMap(entry.getValue());
            Map<String, Object> n = new LinkedHashMap<>();
            n.put("id", rn.get("id"));
            n.put("name", rn.get("name"));
            n.put("kind", rn.get("kind"));
            n.put("props", new LinkedHashMap<>(Json.asMap(rn.get("props"))));
            n.put("children", new ArrayList<>(Json.asList(rn.get("children"))));
            materializedNodes.put(entry.getKey(), n);
        }

        Map<String, Object> component = new LinkedHashMap<>();
        component.put("id", cid);
        component.put("name", inst.get("name"));
        component.put("rootId", resolved.get("rootId"));
        component.put("nodes", materializedNodes);
        component.put("detachedFrom", iid);

        Json.asList(store.doc().get("components")).add(component);
        List<Object> instances = Json.asList(store.doc().get("instances"));
        instances.removeIf(o -> iid.equals(Json.asMap(o).get("id")));

        return Map.of("component", component);
    }

    // ------------------------------------------------------------------
    // 小工具
    // ------------------------------------------------------------------

    private static Response ok(Object payload) {
        return new Response(200, payload);
    }

    private static void requireGet(String method) {
        if (!method.equals("GET")) {
            throw methodNotAllowed(method);
        }
    }

    private static void requirePost(String method) {
        if (!method.equals("POST")) {
            throw methodNotAllowed(method);
        }
    }

    private static void requirePut(String method) {
        if (!method.equals("PUT")) {
            throw methodNotAllowed(method);
        }
    }

    private static void requireDelete(String method) {
        if (!method.equals("DELETE")) {
            throw methodNotAllowed(method);
        }
    }

    private static ApiException methodNotAllowed(String method) {
        return new ApiException(405, "不支持的方法: " + method);
    }

    private static String str(Object o) {
        return o == null ? "" : String.valueOf(o);
    }

    private static String strOr(Object o, String fallback) {
        String s = str(o);
        return s.isEmpty() ? fallback : s;
    }
}
