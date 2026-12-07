package app;

import java.util.LinkedHashMap;
import java.util.Map;

/**
 * 首次启动 / 重置时的内置演示数据：
 * 一个“主按钮”组件（含稳定身份节点 btn-root / btn-label / btn-check），
 * 三个实例，其中 ins-legacy 故意保留一条指向已删除节点 btn-badge 的孤立覆写，
 * 用来在界面上演示“孤立覆写保留但不生效”。
 */
public final class Seed {

    private Seed() {
    }

    public static Map<String, Object> demoDocument() {
        Map<String, Object> doc = new LinkedHashMap<>();

        // ---------- 主组件：主按钮 ----------
        Map<String, Object> button = new LinkedHashMap<>();
        button.put("id", "cmp-button");
        button.put("name", "主按钮（Button）");
        button.put("rootId", "btn-root");

        Map<String, Object> btnRoot = node("btn-root", "按钮容器", "button",
                props(
                        "text", "确认提交",
                        "color", "#ffffff",
                        "background", "#2563eb",
                        "fontSize", 15,
                        "fontWeight", 600,
                        "radius", 8,
                        "padding", "10px 20px"
                ),
                "btn-label", "btn-check");

        Map<String, Object> btnLabel = node("btn-label", "按钮文案", "text",
                props(
                        "text", "确认提交",
                        "color", "#ffffff",
                        "fontSize", 15,
                        "fontWeight", 600
                ));

        Map<String, Object> btnCheck = node("btn-check", "勾选图标", "icon",
                props(
                        "glyph", "✓",
                        "color", "#ffffff",
                        "fontSize", 16
                ));

        Map<String, Object> buttonNodes = new LinkedHashMap<>();
        buttonNodes.put("btn-root", btnRoot);
        buttonNodes.put("btn-label", btnLabel);
        buttonNodes.put("btn-check", btnCheck);
        button.put("nodes", buttonNodes);

        // ---------- 主组件：信息卡片 ----------
        Map<String, Object> card = new LinkedHashMap<>();
        card.put("id", "cmp-card");
        card.put("name", "信息卡片（Card）");
        card.put("rootId", "card-root");

        Map<String, Object> cardRoot = node("card-root", "卡片容器", "box",
                props(
                        "background", "#ffffff",
                        "radius", 12,
                        "padding", 16,
                        "border", "1px solid #e5e7eb",
                        "gap", 12
                ),
                "card-title", "card-body", "card-btn");

        Map<String, Object> cardTitle = node("card-title", "卡片标题", "text",
                props("text", "订单详情", "color", "#111827", "fontSize", 18, "fontWeight", 700));

        Map<String, Object> cardBody = node("card-body", "卡片正文", "text",
                props("text", "请核对收货信息后再提交。", "color", "#6b7280", "fontSize", 13));

        Map<String, Object> cardBtn = node("card-btn", "卡片按钮", "button",
                props("text", "去支付", "color", "#ffffff", "background", "#16a34a",
                        "fontSize", 14, "radius", 8, "padding", "8px 14px"));

        Map<String, Object> cardNodes = new LinkedHashMap<>();
        cardNodes.put("card-root", cardRoot);
        cardNodes.put("card-title", cardTitle);
        cardNodes.put("card-body", cardBody);
        cardNodes.put("card-btn", cardBtn);
        card.put("nodes", cardNodes);

        // ---------- 实例 1：首页立即购买（文案 + 颜色都改过） ----------
        Map<String, Object> insBuy = new LinkedHashMap<>();
        insBuy.put("id", "ins-buy");
        insBuy.put("name", "首页 · 立即购买按钮");
        insBuy.put("masterId", "cmp-button");
        Map<String, Object> ovBuy = new LinkedHashMap<>();
        ovBuy.put("btn-root", props("background", "#0d9488"));
        ovBuy.put("btn-label", props("text", "立即购买", "color", "#fef3c7"));
        ovBuy.put("btn-check", props("color", "#fde68a"));
        insBuy.put("overrides", ovBuy);

        // ---------- 实例 2：列表删除按钮 ----------
        Map<String, Object> insDelete = new LinkedHashMap<>();
        insDelete.put("id", "ins-delete");
        insDelete.put("name", "列表 · 删除按钮");
        insDelete.put("masterId", "cmp-button");
        Map<String, Object> ovDelete = new LinkedHashMap<>();
        ovDelete.put("btn-root", props("background", "#dc2626"));
        ovDelete.put("btn-label", props("text", "删除"));
        insDelete.put("overrides", ovDelete);

        // ---------- 实例 3：带孤立覆写（btn-badge 已在主组件中被删除） ----------
        Map<String, Object> insLegacy = new LinkedHashMap<>();
        insLegacy.put("id", "ins-legacy");
        insLegacy.put("name", "旧版 · 含孤立覆写");
        insLegacy.put("masterId", "cmp-button");
        Map<String, Object> ovLegacy = new LinkedHashMap<>();
        ovLegacy.put("btn-label", props("text", "旧版文案"));
        ovLegacy.put("btn-badge", props("text", "限时", "background", "#f59e0b", "color", "#111827"));
        insLegacy.put("overrides", ovLegacy);

        doc.put("components", new java.util.ArrayList<>(java.util.List.of(button, card)));
        doc.put("instances", new java.util.ArrayList<>(java.util.List.of(insBuy, insDelete, insLegacy)));
        return doc;
    }

    /** 构造一个节点：id / 显示名称 name（与身份 id 分离）/ 类型 / 属性 / 子节点有序 id。 */
    static Map<String, Object> node(String id, String name, String kind,
                                     Map<String, Object> props, String... children) {
        Map<String, Object> n = new LinkedHashMap<>();
        n.put("id", id);
        n.put("name", name);
        n.put("kind", kind);
        n.put("props", props);
        n.put("children", new java.util.ArrayList<>(java.util.List.of(children)));
        return n;
    }

    /** 按 key,value,key,value... 构造 LinkedHashMap，保持插入顺序。 */
    static Map<String, Object> props(Object... kv) {
        Map<String, Object> m = new LinkedHashMap<>();
        for (int i = 0; i + 1 < kv.length; i += 2) {
            m.put(String.valueOf(kv[i]), kv[i + 1]);
        }
        return m;
    }
}
