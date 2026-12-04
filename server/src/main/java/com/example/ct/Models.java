package com.example.ct;

import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/**
 * Persistence model. Identity (node id) and display name (the "name"
 * property) are deliberately separate fields: overrides are keyed by id,
 * never by name or tree path, so renaming or reordering a master node can
 * never move an override onto a neighbour.
 */
public final class Models {

    private Models() {
    }

    /** A tree node. props is an insertion-ordered map of property name -> value. */
    public static final class Node {
        public String id;
        public String type;
        public Map<String, Object> props = new LinkedHashMap<>();
        public List<Node> children = new ArrayList<>();

        public Node() {
        }

        public Node(String id, String type) {
            this.id = id;
            this.type = type;
        }

        public Node deepCopy() {
            Node copy = new Node();
            copy.id = id;
            copy.type = type;
            copy.props = new LinkedHashMap<>(props);
            for (Node child : children) {
                copy.children.add(child.deepCopy());
            }
            return copy;
        }
    }

    /**
     * A component. Masters (kind="master") define the canonical tree.
     * Detached instances become ordinary components (kind="detached",
     * masterId=null) holding a fully materialized snapshot.
     */
    public static final class Component {
        public String id;
        public String kind;        // "master" | "detached"
        public String masterId;    // null for masters and detached components
        public Node root;

        public Component() {
        }

        public Component(String id, String kind, String masterId, Node root) {
            this.id = id;
            this.kind = kind;
            this.masterId = masterId;
            this.root = root;
        }
    }

    /**
     * An instance of a master. Only overridden attributes are stored:
     * overrides maps "nodeId.propName" -> overridden value. Orphaned
     * overrides (their master node is currently in the trash) stay here so
     * that undoing the deletion restores them.
     */
    public static final class Instance {
        public String id;
        public String name;
        public String masterId;
        public Map<String, Object> overrides = new LinkedHashMap<>();

        public Instance() {
        }

        public Instance(String id, String name, String masterId) {
            this.id = id;
            this.name = name;
            this.masterId = masterId;
        }
    }

    /** A deleted master subtree kept for undo; node ids stay stable while in trash. */
    public static final class TrashEntry {
        public String masterId;
        public String nodeId;
        public String parentId;
        public int index;
        public Node subtree;

        public TrashEntry() {
        }

        public TrashEntry(String masterId, String nodeId, String parentId, int index, Node subtree) {
            this.masterId = masterId;
            this.nodeId = nodeId;
            this.parentId = parentId;
            this.index = index;
            this.subtree = subtree;
        }
    }

    /** Everything the store persists to disk. */
    public static final class AppState {
        public List<Component> components = new ArrayList<>();
        public List<Instance> instances = new ArrayList<>();
        public List<TrashEntry> trash = new ArrayList<>();
        public int seq = 1;
    }

    // ------------------------------------------------------------- traversal

    public static Node findNode(Node root, String id) {
        if (root == null) {
            return null;
        }
        if (id.equals(root.id)) {
            return root;
        }
        for (Node child : root.children) {
            Node found = findNode(child, id);
            if (found != null) {
                return found;
            }
        }
        return null;
    }

    /** Parent of the node with the given id; null when id is the root itself. */
    public static Node findParent(Node root, String id) {
        for (Node child : root.children) {
            if (id.equals(child.id)) {
                return root;
            }
            Node found = findParent(child, id);
            if (found != null) {
                return found;
            }
        }
        return null;
    }

    public static List<Node> allNodes(Node root) {
        List<Node> out = new ArrayList<>();
        collect(root, out);
        return out;
    }

    private static void collect(Node node, List<Node> out) {
        if (node == null) {
            return;
        }
        out.add(node);
        for (Node child : node.children) {
            collect(child, out);
        }
    }
}
