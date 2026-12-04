package com.example.draftpicker.store;

import android.util.Log;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;

/**
 * 应用内部存储上的原子 JSON 文件存储（仅平台类）。
 * state.json 由网页端 CoreState 序列化而来，Java 只做透传；
 * pick-ledger.json 是 Java 侧的选择器请求码台账，
 * 保证进程被系统回收后 onActivityResult 仍能找回请求身份。
 */
public class JsonFileStore {

    private static final String TAG = "JsonFileStore";

    public static final String STATE_FILE = "state.json";
    public static final String LEDGER_FILE = "pick-ledger.json";

    private final File dir;

    public JsonFileStore(File filesDir) {
        this.dir = new File(filesDir, "bridge");
        if (!dir.exists() && !dir.mkdirs()) {
            Log.e(TAG, "cannot create store dir " + dir);
        }
    }

    public synchronized String readJson(String name) {
        File f = new File(dir, name);
        if (!f.exists()) {
            return null;
        }
        try (FileInputStream in = new FileInputStream(f)) {
            ByteArrayOutputStream bos = new ByteArrayOutputStream();
            byte[] buf = new byte[8192];
            int n;
            while ((n = in.read(buf)) != -1) {
                bos.write(buf, 0, n);
            }
            return new String(bos.toByteArray(), StandardCharsets.UTF_8);
        } catch (IOException e) {
            Log.e(TAG, "read " + name + " failed", e);
            return null;
        }
    }

    /** 临时文件 + rename，保证不会留下写一半的 JSON */
    public synchronized void writeJson(String name, String json) {
        File target = new File(dir, name);
        File tmp = new File(dir, name + ".tmp");
        try (FileOutputStream out = new FileOutputStream(tmp)) {
            out.write(json.getBytes(StandardCharsets.UTF_8));
            out.flush();
            out.getFD().sync();
        } catch (IOException e) {
            throw new IllegalStateException("persist failed: " + name, e);
        }
        if (!tmp.renameTo(target)) {
            throw new IllegalStateException("rename failed for " + name);
        }
    }
}
