package com.example.ct;

import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/**
 * All application behaviour lives here, independent of HTTP. The HTTP
 * server and the offline check harness both call these same methods.
 *
 * Invariants:
 *  - overrides are keyed "nodeId.property" and follow node identity, never
 *    a tree path or a display name;
 *  - deleting a master node moves its subtree to the trash but leaves every
 *    override untouched (it becomes an orphaned override);
 *  - undo restores the subtree with stable ids, so the same overrides bind
 *    to the same nodes again;
 *  - detaching materializes the fully resolved tree once and cuts the link.
 */
public final class AppService {

    private final Store store;

    public AppService(Store store) {
        this.store = store;
    }

    // ============================================================ helpers

    private Models.AppState s() {
        return store.state();
    }

    public synchronized Models.Component getComponent(String id) {
        for (Models.Component c : s().components) {
            if (c.id.equals(id)) {
                return c;
            }
        }
        throw new IllegalArgumentException("component not found: " + id);
    }

    public synchronized Models.Instance getInstance(String id) {
        for (Models.Instance i : s().instances) {
            if (i.id.equals(id)) {
                return i;
            }
        }
        throw new IllegalArgumentException("instance not found: " + id);
    }

    private Models.Component requireMaster(String masterId) {
        Models.Component c = getComponent(masterId);
        if (!"master".equals(c.kind)) {
            throw new IllegalArgumentException("not a master component: " + masterId);
        }
        return c;
    }

    private void persist() {
        store.save();
    }

    /** Explicit save (every mutating call already persists; this exists for the UI button). */
    public synchronized void flush() {
        store.save();
    }

    // ==================================================== master components

    public synchronized Models.Component createMaster(String name, String rootId) {
        String id = store.nextId("comp");
        Models.Node root = new Models.Node(rootId != null ? rootId : store.nextId("n"), "frame");
        root.props.put("name", name);
        Models.Component c = new Models.Component(id, "master", null, root);
        s().components.add(c);
        persist();
        return c;
    }

    public synchronized Models.Node createNode(String componentId, String parentId,
                                               String type, String nodeId) {
        Models.Component c = getComponent(componentId);
        Models.Node parent = Models.findNode(c.root, parentId);
        if (parent == null) {
            throw new IllegalArgumentException("parent node not found: " + parentId);
        }
        Models.Node n = new Models.Node(nodeId != null ? nodeId : store.nextId("n"), type);
        n.props.put("name", type + "-" + n.id);
        n.props.put("text", "");
        n.props.put("color", "#333333");
        parent.children.add(n);
        persist();
        return n;
    }

    /** Rename = changing the "name" display property; the id never changes. */
    public synchronized void renameNode(String componentId, String nodeId, String newName) {
        Models.Node n = Models.findNode(getComponent(componentId).root, nodeId);
        if (n == null) {
            throw new IllegalArgumentException("node not found: " + nodeId);
        }
        n.props.put("name", newName);
        persist();
    }

    /** Set an inherited property on a component node, including brand-new props. */
    public synchronized void setNodeProp(String componentId, String nodeId,
                                         String prop, Object value) {
        Models.Node n = Models.findNode(getComponent(componentId).root, nodeId);
        if (n == null) {
            throw new IllegalArgumentException("node not found: " + nodeId);
        }
        n.props.put(prop, value);
        persist();
    }

    /** Remove a property from a component node; instance overrides keyed by it are untouched. */
    public synchronized void removeNodeProp(String componentId, String nodeId, String prop) {
        Models.Node n = Models.findNode(getComponent(componentId).root, nodeId);
        if (n == null) {
            throw new IllegalArgumentException("node not found: " + nodeId);
        }
        n.props.remove(prop);
        persist();
    }

    public synchronized void deleteNode(String componentId, String nodeId) {
        Models.Component c = getComponent(componentId);
        if (c.root.id.equals(nodeId)) {
            throw new IllegalArgumentException("the component root cannot be deleted");
        }
        Models.Node parent = Models.findParent(c.root, nodeId);
        if (parent == null) {
            throw new IllegalArgumentException("node not found: " + nodeId);
        }
        int index = -1;
        Models.Node removed = null;
        for (int i = 0; i < parent.children.size(); i++) {
            if (parent.children.get(i).id.equals(nodeId)) {
                removed = parent.children.remove(i);
                index = i;
                break;
            }
        }
        if (removed == null) {
            throw new IllegalArgumentException("node not found: " + nodeId);
        }
        // Overrides are deliberately NOT touched: they become orphaned while
        // the node lives in the trash, and bind again after an undo.
        s().trash.add(new Models.TrashEntry(componentId, nodeId, parent.id, index, removed));
        persist();
    }

    public synchronized void undoDelete(String componentId, String nodeId) {
        Models.Component c = getComponent(componentId);
        Models.TrashEntry entry = null;
        for (Models.TrashEntry t : s().trash) {
            if (t.masterId.equals(componentId) && t.nodeId.equals(nodeId)) {
                entry = t;
                break;
            }
        }
        if (entry == null) {
            throw new IllegalArgumentException("no trash entry for node: " + nodeId);
        }
        s().trash.remove(entry);
        Models.Node parent = Models.findNode(c.root, entry.parentId);
        if (parent == null) {
            // Original parent is itself still in the trash: park under root.
            parent = c.root;
        }
        int index = Math.min(entry.index, parent.children.size());
        parent.children.add(index, entry.subtree);
        persist();
    }

    /** Reorder the children of parentId to match the given id order. */
    public synchronized void reorderChildren(String componentId, String parentId,
                                             List<String> orderedIds) {
        Models.Component c = getComponent(componentId);
        Models.Node parent = Models.findNode(c.root, parentId);
        if (parent == null) {
            throw new IllegalArgumentException("parent node not found: " + parentId);
        }
        if (parent.children.size() != orderedIds.size()) {
            throw new IllegalArgumentException("reorder list must contain every child id once");
        }
        Map<String, Models.Node> byId = new LinkedHashMap<>();
        for (Models.Node n : parent.children) {
            byId.put(n.id, n);
        }
        List<Models.Node> reordered = new ArrayList<>();
        for (String id : orderedIds) {
            Models.Node n = byId.remove(id);
            if (n == null) {
                throw new IllegalArgumentException("child id not found under parent: " + id);
            }
            reordered.add(n);
        }
        if (!byId.isEmpty()) {
            throw new IllegalArgumentException("reorder list must contain every child id once");
        }
        parent.children = reordered;
        persist();
    }

    /** Move nodeId under targetParentId at the given index (0 = first). */
    public synchronized void moveNode(String componentId, String nodeId,
                                      String targetParentId, int index) {
        Models.Component c = getComponent(componentId);
        Models.Node node = Models.findNode(c.root, nodeId);
        Models.Node target = Models.findNode(c.root, targetParentId);
        if (node == null || target == null) {
            throw new IllegalArgumentException("node or target parent not found");
        }
        if (nodeId.equals(targetParentId) || Models.findNode(node, targetParentId) != null) {
            throw new IllegalArgumentException("cannot move a node inside itself");
        }
        Models.Node oldParent = Models.findParent(c.root, nodeId);
        if (oldParent == null) {
            throw new IllegalArgumentException("the component root cannot be moved");
        }
        oldParent.children.remove(node);
        index = Math.max(0, Math.min(index, target.children.size()));
        target.children.add(index, node);
        persist();
    }

    // ============================================================= instances

    public synchronized Models.Instance createInstance(String masterId, String name) {
        requireMaster(masterId);
        Models.Instance i = new Models.Instance(store.nextId("inst"), name, masterId);
        s().instances.add(i);
        persist();
        return i;
    }

    public synchronized void setOverride(String instanceId, String nodeId,
                                         String prop, Object value) {
        Models.Instance i = getInstance(instanceId);
        i.overrides.put(nodeId + "." + prop, value);
        persist();
    }

    public synchronized void resetOverride(String instanceId, String nodeId, String prop) {
        Models.Instance i = getInstance(instanceId);
        i.overrides.remove(nodeId + "." + prop);
        persist();
    }

    public synchronized void deleteInstance(String instanceId) {
        Models.Instance i = getInstance(instanceId);
        s().instances.remove(i);
        persist();
    }

    /**
     * Detach: materialize the current fully resolved tree into an ordinary
     * component and remove the instance. The snapshot has no masterId, so
     * later master edits can never reach it.
     */
    public synchronized Models.Component detachInstance(String instanceId, String newName) {
        Models.Instance i = getInstance(instanceId);
        Models.Component master = requireMaster(i.masterId);
        Models.Node materialized = materialize(master.root, i.overrides);
        materialized.props.put("name", newName != null ? newName : i.name);
        Models.Component detached = new Models.Component(store.nextId("comp"),
                "detached", null, materialized);
        s().components.add(detached);
        s().instances.remove(i);
        persist();
        return detached;
    }

    /** Deep copy of a master tree with every override applied by node id. */
    private Models.Node materialize(Models.Node masterNode, Map<String, Object> overrides) {
        Models.Node out = new Models.Node(masterNode.id, masterNode.type);
        out.props = new LinkedHashMap<>(masterNode.props);
        for (Map.Entry<String, Object> e : overrides.entrySet()) {
            String key = e.getKey();
            int dot = key.indexOf('.');
            if (key.substring(0, dot).equals(masterNode.id)) {
                out.props.put(key.substring(dot + 1), e.getValue());
            }
        }
        for (Models.Node child : masterNode.children) {
            out.children.add(materialize(child, overrides));
        }
        return out;
    }

    // ============================================================ resolution

    public static final class RenderedProp {
        public final String key;
        public final Object value;
        public final String source; // "inherited" | "override"

        RenderedProp(String key, Object value, String source) {
            this.key = key;
            this.value = value;
            this.source = source;
        }
    }

    public static final class RenderedNode {
        public final String id;
        public final String type;
        public final List<RenderedProp> props = new ArrayList<>();
        public final List<RenderedNode> children = new ArrayList<>();

        RenderedNode(String id, String type) {
            this.id = id;
            this.type = type;
        }
    }

    public static final class Resolution {
        public String instanceId;
        public String instanceName;
        public String masterId;
        public RenderedNode tree;
        /** nodeId -> (prop -> value) for overrides whose node is currently trashed. */
        public Map<String, Map<String, Object>> orphans = new LinkedHashMap<>();
    }

    public synchronized Map<String, Object> resolutionView(String instanceId) {
        return encodeResolution(resolveInstance(instanceId));
    }

    public synchronized Resolution resolveInstance(String instanceId) {        Models.Instance i = getInstance(instanceId);
        Models.Component master = requireMaster(i.masterId);
        Resolution r = new Resolution();
        r.instanceId = i.id;
        r.instanceName = i.name;
        r.masterId = master.id;
        r.tree = renderNode(master.root, i.overrides);

        java.util.Set<String> liveIds = new java.util.HashSet<>();
        for (Models.Node n : Models.allNodes(master.root)) {
            liveIds.add(n.id);
        }
        for (Map.Entry<String, Object> e : i.overrides.entrySet()) {
            String key = e.getKey();
            int dot = key.indexOf('.');
            String nodeId = key.substring(0, dot);
            String prop = key.substring(dot + 1);
            if (!liveIds.contains(nodeId)) {
                r.orphans.computeIfAbsent(nodeId, k -> new LinkedHashMap<>()).put(prop, e.getValue());
            }
        }
        return r;
    }

    private RenderedNode renderNode(Models.Node masterNode, Map<String, Object> overrides) {
        RenderedNode out = new RenderedNode(masterNode.id, masterNode.type);
        for (Map.Entry<String, Object> e : masterNode.props.entrySet()) {
            String key = e.getKey();
            Object override = overrides.get(masterNode.id + "." + key);
            if (override != null || overrides.containsKey(masterNode.id + "." + key)) {
                out.props.add(new RenderedProp(key, override, "override"));
            } else {
                out.props.add(new RenderedProp(key, e.getValue(), "inherited"));
            }
        }
        // Overrides on properties the master no longer declares: still shown.
        for (Map.Entry<String, Object> e : overrides.entrySet()) {
            String key = e.getKey();
            int dot = key.indexOf('.');
            if (key.substring(0, dot).equals(masterNode.id)
                    && !masterNode.props.containsKey(key.substring(dot + 1))) {
                out.props.add(new RenderedProp(key.substring(dot + 1), e.getValue(), "override"));
            }
        }
        for (Models.Node child : masterNode.children) {
            out.children.add(renderNode(child, overrides));
        }
        return out;
    }

    // ============================================================ view model

    public synchronized Map<String, Object> view() {
        Map<String, Object> view = new LinkedHashMap<>();
        List<Object> comps = new ArrayList<>();
        for (Models.Component c : s().components) {
            Map<String, Object> m = new LinkedHashMap<>();
            m.put("id", c.id);
            m.put("kind", c.kind);
            m.put("masterId", c.masterId);
            m.put("tree", plainTree(c.root));
            comps.add(m);
        }
        view.put("components", comps);

        List<Object> insts = new ArrayList<>();
        for (Models.Instance i : s().instances) {
            Resolution r = resolveInstance(i.id);
            Map<String, Object> m = new LinkedHashMap<>();
            m.put("id", i.id);
            m.put("name", i.name);
            m.put("masterId", i.masterId);
            m.put("overrides", new LinkedHashMap<>(i.overrides));
            m.put("orphanCount", countOrphanKeys(r));
            m.put("resolution", encodeResolution(r));
            insts.add(m);
        }
        view.put("instances", insts);

        List<Object> trash = new ArrayList<>();
        for (Models.TrashEntry t : s().trash) {
            Map<String, Object> m = new LinkedHashMap<>();
            m.put("masterId", t.masterId);
            m.put("nodeId", t.nodeId);
            m.put("parentId", t.parentId);
            m.put("index", t.index);
            m.put("subtree", plainTree(t.subtree));
            trash.add(m);
        }
        view.put("trash", trash);
        return view;
    }

    private int countOrphanKeys(Resolution r) {
        int n = 0;
        for (Map<String, Object> props : r.orphans.values()) {
            n += props.size();
        }
        return n;
    }

    private Map<String, Object> plainTree(Models.Node n) {
        Map<String, Object> m = new LinkedHashMap<>();
        m.put("id", n.id);
        m.put("type", n.type);
        m.put("props", new LinkedHashMap<>(n.props));
        List<Object> kids = new ArrayList<>();
        for (Models.Node kid : n.children) {
            kids.add(plainTree(kid));
        }
        m.put("children", kids);
        return m;
    }

    private Map<String, Object> encodeResolution(Resolution r) {
        Map<String, Object> m = new LinkedHashMap<>();
        m.put("instanceId", r.instanceId);
        m.put("instanceName", r.instanceName);
        m.put("masterId", r.masterId);
        m.put("tree", encodeRendered(r.tree));
        List<Object> orphans = new ArrayList<>();
        for (Map.Entry<String, Map<String, Object>> e : r.orphans.entrySet()) {
            Map<String, Object> o = new LinkedHashMap<>();
            o.put("nodeId", e.getKey());
            o.put("props", new LinkedHashMap<>(e.getValue()));
            orphans.add(o);
        }
        m.put("orphans", orphans);
        return m;
    }

    private Map<String, Object> encodeRendered(RenderedNode n) {
        Map<String, Object> m = new LinkedHashMap<>();
        m.put("id", n.id);
        m.put("type", n.type);
        List<Object> props = new ArrayList<>();
        for (RenderedProp p : n.props) {
            Map<String, Object> pm = new LinkedHashMap<>();
            pm.put("key", p.key);
            pm.put("value", p.value);
            pm.put("source", p.source);
            props.add(pm);
        }
        m.put("props", props);
        List<Object> kids = new ArrayList<>();
        for (RenderedNode kid : n.children) {
            kids.add(encodeRendered(kid));
        }
        m.put("children", kids);
        return m;
    }

    /** Demo content used when the data file does not exist yet. */
    public synchronized void seedDemo() {
        if (!s().components.isEmpty()) {
            return;
        }
        Models.Component master = createMaster("ButtonCard", "a");
        createNode(master.id, "a", "button", "b");
        createNode(master.id, "a", "label", "c");
        setNodeProp(master.id, "a", "text", "Card");
        setNodeProp(master.id, "b", "text", "OK");
        setNodeProp(master.id, "b", "color", "#2563eb");
        setNodeProp(master.id, "c", "text", "hint");
        setNodeProp(master.id, "c", "color", "#666666");
        Models.Instance i1 = createInstance(master.id, "实例-1");
        setOverride(i1.id, "b", "text", "专用按钮");
        setOverride(i1.id, "b", "color", "#dc2626");
        createInstance(master.id, "实例-2");
    }
}
