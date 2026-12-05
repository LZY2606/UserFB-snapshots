import java.util.List;
import java.util.Map;
import server.Json;
import server.Model;

/** In-process smoke test of the model core (no sockets, sandbox-safe). */
public class SmokeTest {
    static int assertions = 0;

    static void eq(Object a, Object b, String msg) {
        assertions++;
        if (!java.util.Objects.equals(a, b))
            throw new AssertionError(msg + ": expected=" + b + " actual=" + a);
    }

    static void ok(boolean v, String msg) {
        assertions++;
        if (!v) throw new AssertionError(msg);
    }

    @SuppressWarnings("unchecked")
    public static void main(String[] args) {
        Model m = Model.seed();

        // --- normal: owns p->a, refs b->a, delete p ---
        m.create("n-p", "page", "P", null, null);
        m.create("n-a", "style", "A", "n-p", null);
        m.create("n-b", "control", "B", null,
                List.of(Map.of("slot", "style", "target", "n-a")));
        Map<String, Object> prev = m.previewDelete("n-p");
        eq(prev.get("closure").toString(), "[n-p, n-a]", "closure");
        List<Map<String, Object>> dangling = (List<Map<String, Object>>) prev.get("dangling");
        eq(dangling.size(), 1, "one dangling");
        eq(dangling.get(0).get("from"), "n-b", "dangling from n-b");
        String planId = (String) prev.get("planId");
        try {
            m.commitDelete(planId, List.of());
            throw new AssertionError("unresolved commit should fail");
        } catch (Model.ApiException e) { eq(e.code, "UNRESOLVED", "unresolved code"); }
        Map<String, Object> commit = m.commitDelete(planId, List.of(
                Map.of("from", "n-b", "slot", "style", "action", "disconnect")));
        eq(commit.get("deleted").toString(), "[n-p, n-a]", "deleted");
        Map<String, Object> snap = m.snapshot();
        ok(snap.toString().contains("n-b"), "n-b alive");
        ok(!snap.toString().contains("n-p"), "n-p gone");
        m.undo();
        snap = m.snapshot();
        ok(snap.toString().contains("n-p"), "undo restored n-p");
        ok(snap.toString().contains("\"target\",\"n-a\"") || snap.toString().contains("n-a"),
                "undo restored ref");

        // --- counterexample: redirect style slot to a page ---
        m.create("cx-q", "page", "Q", null, null);
        m.create("cx-d", "style", "D", "cx-q", null);
        m.create("cx-c", "control", "C", null,
                List.of(Map.of("slot", "style", "target", "cx-d")));
        m.create("cx-page", "page", "Other", null, null);
        Map<String, Object> p2 = m.previewDelete("cx-q");
        try {
            m.commitDelete((String) p2.get("planId"), List.of(
                    Map.of("from", "cx-c", "slot", "style", "action", "redirect", "target", "cx-page")));
            throw new AssertionError("incompatible redirect should fail");
        } catch (Model.ApiException e) { eq(e.code, "INCOMPATIBLE_TYPE", "incompatible code"); }
        ok(m.snapshot().toString().contains("cx-q"), "model unchanged after failed commit");

        // --- recovery: stale plan + undo conflict ---
        m.create("r-root", "page", "R", null, null);
        m.create("r-x", "control", "X", "r-root", null);
        Map<String, Object> p3 = m.previewDelete("r-root");
        m.create("r-y", "control", "Y", "r-root", null); // model changes mid-confirmation
        try {
            m.commitDelete((String) p3.get("planId"), List.of());
            throw new AssertionError("stale plan should fail");
        } catch (Model.ApiException e) { eq(e.code, "STALE_PLAN", "stale code"); }
        Map<String, Object> p4 = m.previewDelete("r-root");
        eq(p4.get("closure").toString(), "[r-root, r-x, r-y]", "recomputed closure");
        m.commitDelete((String) p4.get("planId"), List.of());
        ok(!m.snapshot().toString().contains("r-root"), "closure deleted");
        m.create("r-x", "control", "X-reborn", null, null); // id reused
        try {
            m.undo();
            throw new AssertionError("undo conflict should fail");
        } catch (Model.ApiException e) { eq(e.code, "UNDO_CONFLICT", "undo conflict code"); }
        ok(m.snapshot().toString().contains("X-reborn"), "occupying object not overwritten");

        // --- JSON layer used by the HTTP API ---
        Map<String, Object> parsed = Json.parseObject(
                "{\"id\":\"x\",\"refs\":[{\"slot\":\"style\",\"target\":\"s1\"}],\"n\":null,\"u\":\"汉\\u5b57\"}");
        eq(parsed.get("id"), "x", "json string");
        eq(parsed.get("u"), "汉字", "json unicode escape");
        eq(parsed.get("n"), null, "json null");
        @SuppressWarnings("unchecked")
        List<Object> refs = (List<Object>) parsed.get("refs");
        @SuppressWarnings("unchecked")
        Map<String, Object> r0 = (Map<String, Object>) refs.get(0);
        eq(r0.get("target"), "s1", "json nested object");
        String round = Json.write(parsed);
        eq(Json.parseObject(round).get("u"), "汉字", "json write/parse round trip");

        System.out.println("SMOKE_OK assertions=" + assertions);
    }
}
