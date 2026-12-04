package com.example.draftpicker;

import android.annotation.SuppressLint;
import android.app.Activity;
import android.content.Intent;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.webkit.WebView;
import android.webkit.WebViewClient;

import com.example.draftpicker.pick.DocumentTextReader;
import com.example.draftpicker.pick.PickEvent;
import com.example.draftpicker.pick.PickLedger;
import com.example.draftpicker.sample.SampleStore;
import com.example.draftpicker.store.JsonFileStore;
import com.example.draftpicker.web.AndroidBridge;

import org.json.JSONObject;

import java.util.ArrayDeque;
import java.util.Deque;

/**
 * 纯平台类宿主（android.app.Activity，无 AndroidX）：
 *  - 一个全屏 WebView 加载 file:///android_asset/web/index.html
 *  - 接收网页发起的选择请求，启动 SAF ACTION_OPEN_DOCUMENT
 *  - 选择器结果经请求码台账找回 requestId 后回投网页
 *  - 旋转/进程重建后网页自行从 state.json 恢复并重新握手
 */
public class MainActivity extends Activity {

    private static final String TAG = "DraftPicker";

    private WebView webView;
    private PickLedger ledger;
    private DocumentTextReader reader;
    private final Handler mainHandler = new Handler(Looper.getMainLooper());

    /* 页面尚未加载完成时先排队，onPageFinished 后统一投递 */
    private final Deque<String> pendingJsEvents = new ArrayDeque<>();
    private boolean pageReady = false;

    @SuppressLint("SetJavaScriptEnabled")
    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        JsonFileStore store = new JsonFileStore(getFilesDir());
        ledger = new PickLedger(store);
        reader = new DocumentTextReader(this);
        SampleStore samples = new SampleStore(getAssets());

        webView = new WebView(this);
        webView.getSettings().setJavaScriptEnabled(true);
        webView.getSettings().setDomStorageEnabled(true);
        webView.getSettings().setAllowFileAccess(false);
        webView.getSettings().setAllowContentAccess(false);
        webView.addJavascriptInterface(
                new AndroidBridge(getApplicationContext(), store, ledger, samples,
                        new AndroidBridge.PickerLauncher() {
                            @Override
                            public void launch(String requestId) {
                                launchPicker(requestId);
                            }
                        }),
                "AndroidBridge");
        webView.setWebViewClient(new WebViewClient() {
            @Override
            public void onPageFinished(WebView view, String url) {
                pageReady = true;
                flushPendingEvents();
            }
        });
        setContentView(webView);

        /* 每次（重新）创建都重新加载页面：新实例必须先握手才能收结果 */
        webView.loadUrl("file:///android_asset/web/index.html");
    }

    private void launchPicker(String requestId) {
        /* 先落盘台账，再启动选择器；进程被杀也能凭 requestCode 找回发起者 */
        int requestCode = ledger.allocate(requestId);
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("text/*");
        try {
            startActivityForResult(intent, requestCode);
        } catch (Exception e) {
            ledger.remove(requestCode);
            dispatchEvent(PickEvent.error(requestId, "NO_PICKER",
                    "系统没有可处理文档选择的应用：" + e.getMessage()));
        }
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        final String requestId = ledger.resolve(requestCode);
        if (requestId == null) {
            Log.w(TAG, "orphan picker result, requestCode=" + requestCode);
            return;
        }
        try {
            if (resultCode == RESULT_CANCELED || data == null || data.getData() == null) {
                /* 用户取消：交给网页标记 cancelled，网页保证不清空草稿 */
                dispatchEvent(PickEvent.cancel(requestId));
                return;
            }
            Uri uri = data.getData();
            /* 立即读取：SAF 本次回调已带临时读取授权，不依赖长期 URI 权限 */
            DocumentTextReader.Result result = reader.read(uri);
            dispatchEvent(PickEvent.result(requestId, result.fileName, result.text));
        } catch (DocumentTextReader.ReadException e) {
            /* 权限缺失/文件失效：明确错误码，不产生任何“插入完成”状态 */
            dispatchEvent(PickEvent.error(requestId, e.code, e.getMessage()));
        } catch (Exception e) {
            dispatchEvent(PickEvent.error(requestId, "READ_FAILED", e.getMessage()));
        } finally {
            ledger.remove(requestCode);
        }
    }

    private void dispatchEvent(final PickEvent event) {
        final String json;
        try {
            JSONObject o = event.toJson();
            json = "window.__app && window.__app.onHostEvent(" + o.toString() + ");";
        } catch (Exception e) {
            Log.e(TAG, "bad event", e);
            return;
        }
        mainHandler.post(new Runnable() {
            @Override
            public void run() {
                if (!pageReady) {
                    pendingJsEvents.addLast(json);
                    return;
                }
                webView.evaluateJavascript(json, null);
            }
        });
    }

    private void flushPendingEvents() {
        while (!pendingJsEvents.isEmpty()) {
            webView.evaluateJavascript(pendingJsEvents.removeFirst(), null);
        }
    }
}
