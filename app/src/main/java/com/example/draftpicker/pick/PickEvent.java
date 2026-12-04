package com.example.draftpicker.pick;

import org.json.JSONException;
import org.json.JSONObject;

/**
 * 发回网页的宿主事件。type 取值：result / cancel / error。
 */
public class PickEvent {

    public final String type;
    public final String requestId;
    public final String fileName;
    public final String text;
    public final String code;
    public final String message;

    private PickEvent(String type, String requestId, String fileName, String text,
                      String code, String message) {
        this.type = type;
        this.requestId = requestId;
        this.fileName = fileName;
        this.text = text;
        this.code = code;
        this.message = message;
    }

    public static PickEvent result(String requestId, String fileName, String text) {
        return new PickEvent("result", requestId, fileName, text, null, null);
    }

    public static PickEvent cancel(String requestId) {
        return new PickEvent("cancel", requestId, null, null, null, null);
    }

    public static PickEvent error(String requestId, String code, String message) {
        return new PickEvent("error", requestId, null, null, code, message);
    }

    public JSONObject toJson() throws JSONException {
        JSONObject o = new JSONObject();
        o.put("type", type);
        o.put("requestId", requestId);
        if (fileName != null) {
            o.put("fileName", fileName);
        }
        if (text != null) {
            o.put("text", text);
        }
        if (code != null) {
            o.put("code", code);
        }
        if (message != null) {
            o.put("message", message);
        }
        return o;
    }
}
