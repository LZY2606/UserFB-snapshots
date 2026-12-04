package com.example.ct;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/**
 * JSON-file backed store. Reads and writes the whole AppState, so saving
 * and reopening the app restores components, instances and orphaned
 * overrides exactly as they were.
 */
public final class Store {

    private final Path file;
    private Models.AppState state;

    public Store(Path file) {
        this.file = file;
        this.state = load();
    }

    public synchronized Models.AppState state() {
        return state;
    }

    public synchronized String nextId(String prefix) {
        return prefix + "-" + (state.seq++);
    }

    public synchronized void save() {
        try {
            Path parent = file.toAbsolutePath().getParent();
            if (parent != null && !Files.exists(parent)) {
                Files.createDirectories(parent);
            }
            Path tmp = file.resolveSibling(file.getFileName() + ".tmp");
            Files.write(tmp, Json.write(encode(state)).getBytes(StandardCharsets.UTF_8));
            Files.move(tmp, file, java.nio.file.StandardCopyOption.REPLACE_EXISTING);
        } catch (IOException e) {
            throw new RuntimeException("failed to save state to " + file, e);
        }
    }

    private Models.AppState load() {
        if (!Files.exists(file)) {
            return new Models.AppState();
        }
        try {
            String text = new String(Files.readAllBytes(file), StandardCharsets.UTF_8).trim();
            if (text.isEmpty()) {
                return new Models.AppState();
            }
            return decodeState((Map<?, ?>) Json.parse(text));
        } catch (IOException e) {
            throw new RuntimeException("failed to read state from " + file, e);
        }
    }

    // ------------------------------------------------------------ encoding

    private Map<String, Object> encode(Models.AppState s) {
        Map<String, Object> out = new LinkedHashMap<>();
        out.put("schema", 1);
        out.put("seq", s.seq);
        List<Object> comps = new ArrayList<>();
        for (Models.Component c : s.components) {
            Map<String, Object> m = new LinkedHashMap<>();
            m.put("id", c.id);
            m.put("kind", c.kind);
            m.put("masterId", c.masterId);
            m.put("root", encodeNode(c.root));
            comps.add(m);
        }
        out.put("components", comps);
        List<Object> insts = new ArrayList<>();
        for (Models.Instance i : s.instances) {
            Map<String, Object> m = new LinkedHashMap<>();
            m.put("id", i.id);
            m.put("name", i.name);
            m.put("masterId", i.masterId);
            m.put("overrides", new LinkedHashMap<>(i.overrides));
            insts.add(m);
        }
        out.put("instances", insts);
        List<Object> trash = new ArrayList<>();
        for (Models.TrashEntry t : s.trash) {
            Map<String, Object> m = new LinkedHashMap<>();
            m.put("masterId", t.masterId);
            m.put("nodeId", t.nodeId);
            m.put("parentId", t.parentId);
            m.put("index", t.index);
            m.put("subtree", encodeNode(t.subtree));
            trash.add(m);
        }
        out.put("trash", trash);
        return out;
    }

    private Map<String, Object> encodeNode(Models.Node n) {
        Map<String, Object> m = new LinkedHashMap<>();
        m.put("id", n.id);
        m.put("type", n.type);
        m.put("props", new LinkedHashMap<>(n.props));
        List<Object> kids = new ArrayList<>();
        for (Models.Node kid : n.children) {
            kids.add(encodeNode(kid));
        }
        m.put("children", kids);
        return m;
    }

    private Models.AppState decodeState(Map<?, ?> raw) {
        Models.AppState s = new Models.AppState();
        Object seq = raw.get("seq");
        s.seq = seq == null ? 1 : ((Number) seq).intValue();
        for (Object o : asList(raw.get("components"))) {
            Map<?, ?> m = (Map<?, ?>) o;
            Models.Component c = new Models.Component(
                    (String) m.get("id"), (String) m.get("kind"),
                    (String) m.get("masterId"), decodeNode((Map<?, ?>) m.get("root")));
            s.components.add(c);
        }
        for (Object o : asList(raw.get("instances"))) {
            Map<?, ?> m = (Map<?, ?>) o;
            Models.Instance i = new Models.Instance(
                    (String) m.get("id"), (String) m.get("name"), (String) m.get("masterId"));
            i.overrides = new LinkedHashMap<>((Map<String, Object>) m.get("overrides"));
            s.instances.add(i);
        }
        for (Object o : asList(raw.get("trash"))) {
            Map<?, ?> m = (Map<?, ?>) o;
            Object index = m.get("index");
            Models.TrashEntry t = new Models.TrashEntry((String) m.get("masterId"),
                    (String) m.get("nodeId"), (String) m.get("parentId"),
                    index == null ? 0 : ((Number) index).intValue(),
                    decodeNode((Map<?, ?>) m.get("subtree")));
            s.trash.add(t);
        }
        return s;
    }

    private Models.Node decodeNode(Map<?, ?> m) {
        Models.Node n = new Models.Node((String) m.get("id"), (String) m.get("type"));
        n.props = new LinkedHashMap<>((Map<String, Object>) m.get("props"));
        for (Object o : asList(m.get("children"))) {
            n.children.add(decodeNode((Map<?, ?>) o));
        }
        return n;
    }

    @SuppressWarnings("unchecked")
    private List<Object> asList(Object o) {
        return o == null ? new ArrayList<>() : (List<Object>) o;
    }
}
