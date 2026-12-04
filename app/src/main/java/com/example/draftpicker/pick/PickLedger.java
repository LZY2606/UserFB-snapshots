package com.example.draftpicker.pick;

import com.example.draftpicker.store.JsonFileStore;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.util.HashMap;
import java.util.Iterator;
import java.util.Map;

/**
 * 选择器请求码台账：requestCode -> requestId。
 *
 * 发起 ACTION_OPEN_DOCUMENT 前写入并落盘；这样即使宿主进程在
 * 选择器界面期间被系统回收，恢复后 onActivityResult 仍能凭
 * requestCode 找回网页侧已持久化的请求身份（requestId 同时记录了
 * 发起草稿与草稿版本）。
 */
public class PickLedger {

    private static final int REQUEST_CODE_BASE = 4000;

    private final JsonFileStore store;
    private final Map<Integer, String> codeToRequest = new HashMap<>();
    private int nextCode = REQUEST_CODE_BASE;

    public PickLedger(JsonFileStore store) {
        this.store = store;
        load();
        /* 进程恢复后从台账最大值之后继续分配，避免复用未完成选择器的旧码 */
        for (Integer code : codeToRequest.keySet()) {
            if (code + 1 > nextCode) {
                nextCode = code + 1;
            }
        }
    }

    private void load() {
        String raw = store.readJson(JsonFileStore.LEDGER_FILE);
        if (raw == null) {
            return;
        }
        try {
            JSONObject root = new JSONObject(raw);
            Iterator<String> keys = root.keys();
            while (keys.hasNext()) {
                String key = keys.next();
                codeToRequest.put(Integer.parseInt(key), root.getString(key));
            }
        } catch (JSONException e) {
            throw new IllegalStateException("ledger corrupt: " + JsonFileStore.LEDGER_FILE, e);
        }
    }

    /** 分配并登记一个新的请求码（同步落盘） */
    public synchronized int allocate(String requestId) {
        int requestCode = nextCode++;
        register(requestCode, requestId);
        return requestCode;
    }

    public synchronized void register(int requestCode, String requestId) {
        codeToRequest.put(requestCode, requestId);
        persist();
    }

    public synchronized String resolve(int requestCode) {
        return codeToRequest.get(requestCode);
    }

    public synchronized void remove(int requestCode) {
        if (codeToRequest.remove(requestCode) != null) {
            persist();
        }
    }

    private void persist() {
        JSONObject root = new JSONObject();
        for (Map.Entry<Integer, String> e : codeToRequest.entrySet()) {
            try {
                root.put(String.valueOf(e.getKey()), e.getValue());
            } catch (JSONException ex) {
                throw new IllegalStateException(ex);
            }
        }
        store.writeJson(JsonFileStore.LEDGER_FILE, root.toString());
    }

    /** 测试/调试用 */
    public synchronized int size() {
        return codeToRequest.size();
    }

    public synchronized JSONArray snapshot() {
        JSONArray a = new JSONArray();
        for (Map.Entry<Integer, String> e : codeToRequest.entrySet()) {
            JSONObject o = new JSONObject();
            try {
                o.put("requestCode", e.getKey());
                o.put("requestId", e.getValue());
            } catch (JSONException ex) {
                throw new IllegalStateException(ex);
            }
            a.put(o);
        }
        return a;
    }
}
