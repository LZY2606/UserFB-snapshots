package com.example.draftpicker.web;

import android.content.Context;
import android.os.Handler;
import android.os.Looper;
import android.webkit.JavascriptInterface;

import com.example.draftpicker.pick.PickLedger;
import com.example.draftpicker.sample.SampleStore;
import com.example.draftpicker.store.JsonFileStore;

/**
 * 暴露给 window.AndroidBridge 的原生接口。
 * 仅做存储透传与选择器启动，所有业务规则在网页端 bridge-core.js。
 */
public class AndroidBridge {

    private final Context context;
    private final JsonFileStore store;
    private final PickLedger ledger;
    private final SampleStore samples;
    private final PickerLauncher launcher;
    private final Handler mainHandler = new Handler(Looper.getMainLooper());

    public interface PickerLauncher {
        void launch(String requestId);
    }

    public AndroidBridge(Context context, JsonFileStore store, PickLedger ledger,
                         SampleStore samples, PickerLauncher launcher) {
        this.context = context;
        this.store = store;
        this.ledger = ledger;
        this.samples = samples;
        this.launcher = launcher;
    }

    @JavascriptInterface
    public String loadState() {
        return store.readJson(JsonFileStore.STATE_FILE);
    }

    @JavascriptInterface
    public void saveState(String json) {
        store.writeJson(JsonFileStore.STATE_FILE, json);
    }

    /** JavascriptInterface 调用发生在 binder 线程，启动 Activity 必须回主线程 */
    @JavascriptInterface
    public void pickFile(final String requestId) {
        if (requestId == null || requestId.length() == 0) {
            throw new IllegalArgumentException("requestId required");
        }
        mainHandler.post(new Runnable() {
            @Override
            public void run() {
                launcher.launch(requestId);
            }
        });
    }

    @JavascriptInterface
    public String listSamples() {
        return samples.indexJson();
    }

    @JavascriptInterface
    public String loadSample(String path) {
        return samples.readText(path);
    }
}
