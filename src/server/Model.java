package server;

import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Deque;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.UUID;

/**
 * Application-designer model: pages, controls and shared styles.
 * Ownership forms a forest (each object has at most one owner).
 * Non-owning references form a graph whose slots carry type constraints.
 *
 * All mutating operations are synchronized on this instance, so a delete
 * commit is atomic with respect to previews and other edits.
 */
public final class Model {

    /** slot -> allowed target type, per object type */
    static final Map<String, Map<String, String>> REF_SCHEMA = Map.of(
            "page", Map.of("defaultStyle", "style"),
            "control", Map.of("style", "style", "navigateTo", "page"),
            "style", Map.of());

    static final Set<String> TYPES = REF_SCHEMA.keySet();

    public static final class Ref {
        public final String slot;
        public String target; // null when disconnected
        public final String allowedType;
        Ref(String slot, String target, String allowedType) {
            this.slot = slot;
            this.target = target;
            this.allowedType = allowedType;
        }
        Ref copy() { return new Ref(slot, target, allowedType); }
    }

    public static final class Obj {
        public final String id;
        public final String type;
        public String name;
        public String parent; // owner id, null = forest root
        public final List<String> children = new ArrayList<>();
        public final Map<String, Ref> refs = new LinkedHashMap<>();
        Obj(String id, String type, String name, String parent) {
            this.id = id; this.type = type; this.name = name; this.parent = parent;
        }
        Obj copy() {
            Obj o = new Obj(id, type, name, parent);
            o.children.addAll(children);
            for (Ref r : refs.values()) o.refs.put(r.slot, r.copy());
            return o;
        }
    }

    public static final class ApiException extends RuntimeException {
        public final int status;
        public final String code;
        public ApiException(int status, String code, String message) {
            super(message);
            this.status = status;
            this.code = code;
        }
    }

    private static final class Plan {
        String id;
        long revision;
        String root;
        List<String> closure;
        List<Map<String, Object>> dangling; // from, slot, target, allowedType, candidates
    }

    private static final class RefChange {
        String from, slot, oldTarget, newTarget;
    }

    private static final class UndoEntry {
        List<Obj> deletedObjects;   // deep copies, including the whole owned subtree
        List<RefChange> refChanges; // ref edits applied to survivors by the commit
    }

    private final Map<String, Obj> objects = new LinkedHashMap<>();
    private final Map<String, Plan> plans = new LinkedHashMap<>();
    private final Deque<UndoEntry> undoStack = new ArrayDeque<>();
    private long revision = 0;

    // ---------------------------------------------------------------- seed

    public static Model seed() {
        Model m = new Model();
        m.create("style-primary", "style", "主样式 Primary", null, null);
        m.create("style-danger", "style", "危险样式 Danger", null, null);
        m.create("page-home", "page", "首页", null,
                List.of(ref("defaultStyle", "style-primary")));
        m.create("page-about", "page", "关于页", null,
                List.of(ref("defaultStyle", "style-danger")));
        m.create("panel-main", "control", "主面板", "page-home",
                List.of(ref("style", "style-primary")));
        m.create("lbl-title", "control", "标题标签", "panel-main",
                List.of(ref("style", "style-danger")));
        m.create("btn-save", "control", "保存按钮", "panel-main",
                List.of(ref("style", "style-primary"), ref("navigateTo", "page-about")));
        return m;
    }

    private static Map<String, String> ref(String slot, String target) {
        Map<String, String> r = new LinkedHashMap<>();
        r.put("slot", slot);
        r.put("target", target);
        return r;
    }

    // ------------------------------------------------------------- queries

    public synchronized Map<String, Object> snapshot() {
        Map<String, Object> out = new LinkedHashMap<>();
        out.put("revision", revision);
        List<Object> list = new ArrayList<>();
        for (Obj o : objects.values()) list.add(objJson(o));
        out.put("objects", list);
        return out;
    }

    private static Map<String, Object> objJson(Obj o) {
        Map<String, Object> m = new LinkedHashMap<>();
        m.put("id", o.id);
        m.put("type", o.type);
        m.put("name", o.name);
        m.put("parent", o.parent);
        m.put("children", new ArrayList<>(o.children));
        List<Object> refs = new ArrayList<>();
        for (Ref r : o.refs.values()) {
            Map<String, Object> rm = new LinkedHashMap<>();
            rm.put("slot", r.slot);
            rm.put("target", r.target);
            rm.put("allowedType", r.allowedType);
            refs.add(rm);
        }
        m.put("refs", refs);
        return m;
    }

    // ------------------------------------------------------------ mutations

    @SuppressWarnings("unchecked")
    public synchronized Map<String, Object> create(String id, String type, String name,
                                                   String parent, List<Map<String, String>> refs) {
        if (id == null || id.isBlank()) throw new ApiException(400, "BAD_ID", "id 不能为空");
        if (!TYPES.contains(type)) throw new ApiException(400, "BAD_TYPE", "未知类型: " + type);
        if (objects.containsKey(id))
            throw new ApiException(409, "DUPLICATE_ID", "ID 已被占用: " + id);
        if (parent != null && !objects.containsKey(parent))
            throw new ApiException(404, "NO_PARENT", "拥有者不存在: " + parent);

        Obj o = new Obj(id, type, name == null ? id : name, parent);
        if (refs != null) {
            for (Map<String, String> r : refs) {
                String slot = r.get("slot");
                String target = r.get("target");
                String allowed = REF_SCHEMA.get(type).get(slot);
                if (allowed == null)
                    throw new ApiException(400, "BAD_SLOT", type + " 没有引用槽 " + slot);
                Obj t = target == null ? null : objects.get(target);
                if (target != null && t == null)
                    throw new ApiException(404, "NO_TARGET", "引用目标不存在: " + target);
                if (t != null && !t.type.equals(allowed))
                    throw new ApiException(409, "INCOMPATIBLE_TYPE",
                            "槽 " + slot + " 要求 " + allowed + "，目标是 " + t.type);
                o.refs.put(slot, new Ref(slot, target, allowed));
            }
        }
        objects.put(id, o);
        if (parent != null) objects.get(parent).children.add(id);
        revision++;
        Map<String, Object> out = new LinkedHashMap<>();
        out.put("revision", revision);
        out.put("created", id);
        return out;
    }

    /** Compute the delete closure and the dangling references survivors would hold. */
    public synchronized Map<String, Object> previewDelete(String rootId) {
        Obj root = objects.get(rootId);
        if (root == null) throw new ApiException(404, "NO_OBJECT", "对象不存在: " + rootId);

        List<String> closure = closureOf(rootId);
        Set<String> closing = new LinkedHashSet<>(closure);

        List<Map<String, Object>> dangling = new ArrayList<>();
        for (Obj o : objects.values()) {
            if (closing.contains(o.id)) continue; // only survivors can dangle
            for (Ref r : o.refs.values()) {
                if (r.target != null && closing.contains(r.target)) {
                    Map<String, Object> d = new LinkedHashMap<>();
                    d.put("from", o.id);
                    d.put("slot", r.slot);
                    d.put("target", r.target);
                    d.put("allowedType", r.allowedType);
                    List<String> candidates = new ArrayList<>();
                    for (Obj c : objects.values())
                        if (!closing.contains(c.id) && c.type.equals(r.allowedType))
                            candidates.add(c.id);
                    d.put("candidates", candidates);
                    dangling.add(d);
                }
            }
        }

        Plan p = new Plan();
        p.id = UUID.randomUUID().toString();
        p.revision = revision; // plan is bound to the full model version
        p.root = rootId;
        p.closure = closure;
        p.dangling = dangling;
        plans.put(p.id, p);

        Map<String, Object> out = new LinkedHashMap<>();
        out.put("planId", p.id);
        out.put("revision", p.revision);
        out.put("root", rootId);
        out.put("closure", closure);
        out.put("dangling", dangling);
        return out;
    }

    private List<String> closureOf(String rootId) {
        List<String> closure = new ArrayList<>();
        Deque<String> work = new ArrayDeque<>();
        work.add(rootId);
        while (!work.isEmpty()) {
            String id = work.removeFirst();
            Obj o = objects.get(id);
            if (o == null) continue;
            closure.add(id);
            work.addAll(o.children); // owned descendants only; never follow refs
        }
        return closure;
    }

    /**
     * Atomically apply a delete plan plus the user's resolutions for every
     * dangling reference. Any validation failure leaves the model untouched.
     */
    @SuppressWarnings("unchecked")
    public synchronized Map<String, Object> commitDelete(String planId, List<Map<String, Object>> resolutions) {
        Plan plan = plans.get(planId);
        if (plan == null) throw new ApiException(404, "NO_PLAN", "删除计划不存在或已消费: " + planId);
        if (plan.revision != revision)
            throw new ApiException(409, "STALE_PLAN",
                    "计划基于版本 " + plan.revision + "，当前版本 " + revision + "；请重新预览");

        // ---- validate everything before touching the model ----
        Map<String, Map<String, Object>> needed = new LinkedHashMap<>();
        for (Map<String, Object> d : plan.dangling)
            needed.put(d.get("from") + "" + d.get("slot"), d);

        Map<String, Map<String, Object>> given = new LinkedHashMap<>();
        if (resolutions != null) {
            for (Map<String, Object> r : resolutions) {
                String from = str(r.get("from"));
                String slot = str(r.get("slot"));
                String key = from + "" + slot;
                if (!needed.containsKey(key))
                    throw new ApiException(400, "BAD_RESOLUTION",
                            "决议不对应任何悬空引用: " + key);
                given.put(key, r);
            }
        }
        for (String key : needed.keySet())
            if (!given.containsKey(key))
                throw new ApiException(409, "UNRESOLVED",
                        "悬空引用未全部解决，缺少: " + key);

        Set<String> closing = new LinkedHashSet<>(plan.closure);
        List<RefChange> changes = new ArrayList<>();
        List<Object> refUpdates = new ArrayList<>();
        for (Map.Entry<String, Map<String, Object>> e : given.entrySet()) {
            Map<String, Object> d = needed.get(e.getKey());
            Map<String, Object> r = e.getValue();
            String from = (String) d.get("from");
            String slot = (String) d.get("slot");
            String oldTarget = (String) d.get("target");
            String action = str(r.get("action"));
            String newTarget;
            if ("disconnect".equals(action)) {
                newTarget = null;
            } else if ("redirect".equals(action)) {
                newTarget = str(r.get("target"));
                Obj t = newTarget == null ? null : objects.get(newTarget);
                if (t == null)
                    throw new ApiException(409, "NO_TARGET", "重定向目标不存在: " + newTarget);
                if (closing.contains(newTarget))
                    throw new ApiException(409, "TARGET_IN_CLOSURE",
                            "重定向目标在删除闭包内: " + newTarget);
                if (!t.type.equals(d.get("allowedType")))
                    throw new ApiException(409, "INCOMPATIBLE_TYPE",
                            "槽 " + slot + " 要求 " + d.get("allowedType") + "，目标是 " + t.type);
            } else {
                throw new ApiException(400, "BAD_ACTION", "未知动作: " + action);
            }
            RefChange ch = new RefChange();
            ch.from = from; ch.slot = slot; ch.oldTarget = oldTarget; ch.newTarget = newTarget;
            changes.add(ch);
            Map<String, Object> up = new LinkedHashMap<>();
            up.put("from", from);
            up.put("slot", slot);
            up.put("oldTarget", oldTarget);
            up.put("newTarget", newTarget);
            refUpdates.add(up);
        }

        // ---- apply: refs and ownership tree in one commit ----
        for (RefChange ch : changes)
            objects.get(ch.from).refs.get(ch.slot).target = ch.newTarget;

        UndoEntry undo = new UndoEntry();
        undo.deletedObjects = new ArrayList<>();
        for (String id : plan.closure) undo.deletedObjects.add(objects.get(id).copy());
        undo.refChanges = changes;

        Obj root = objects.get(plan.root);
        if (root.parent != null && objects.containsKey(root.parent))
            objects.get(root.parent).children.remove(plan.root);
        for (String id : plan.closure) objects.remove(id);

        plans.remove(planId);
        undoStack.push(undo);
        revision++;

        Map<String, Object> out = new LinkedHashMap<>();
        out.put("revision", revision);
        out.put("deleted", plan.closure);
        out.put("refUpdates", refUpdates);
        return out;
    }

    /**
     * Restore the most recently committed delete: original identities and
     * references. Refuses (without overwriting) if a later create reused an id.
     */
    public synchronized Map<String, Object> undo() {
        if (undoStack.isEmpty())
            throw new ApiException(409, "NOTHING_TO_UNDO", "没有可撤销的删除");
        UndoEntry entry = undoStack.peek();

        List<String> conflicts = new ArrayList<>();
        for (Obj o : entry.deletedObjects)
            if (objects.containsKey(o.id)) conflicts.add(o.id);
        if (!conflicts.isEmpty())
            throw new ApiException(409, "UNDO_CONFLICT",
                    "以下 ID 已被后续创建占用，拒绝覆盖: " + conflicts);

        undoStack.pop();
        for (Obj stored : entry.deletedObjects) {
            Obj o = stored.copy();
            objects.put(o.id, o);
        }
        // re-attach roots whose owner survived the delete
        for (Obj stored : entry.deletedObjects) {
            Obj o = objects.get(stored.id);
            if (o.parent != null) {
                Obj p = objects.get(o.parent);
                if (p != null) {
                    if (!p.children.contains(o.id)) p.children.add(o.id);
                } else {
                    o.parent = null; // owner is gone; restore as forest root
                }
            }
        }
        for (RefChange ch : entry.refChanges) {
            Obj from = objects.get(ch.from);
            if (from != null && from.refs.containsKey(ch.slot))
                from.refs.get(ch.slot).target = ch.oldTarget;
        }
        revision++;

        Map<String, Object> out = new LinkedHashMap<>();
        out.put("revision", revision);
        List<String> restored = new ArrayList<>();
        for (Obj o : entry.deletedObjects) restored.add(o.id);
        out.put("restored", restored);
        return out;
    }

    private static String str(Object o) {
        return o == null ? null : o.toString();
    }
}
