package com.example.draftpicker.sample;

import android.content.res.AssetManager;

import com.example.draftpicker.pick.DocumentTextReader;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;

/**
 * 随包本地文本样例（assets/web/samples，不经过任何网络）。
 * 样例与 SAF 选择结果走完全相同的网页路由，只是来源不同。
 */
public class SampleStore {

    public static final String SAMPLE_ASSET_DIR = "web/samples";

    private final AssetManager assets;

    public SampleStore(AssetManager assets) {
        this.assets = assets;
    }

    public String indexJson() {
        return readAsset(SAMPLE_ASSET_DIR + "/index.json");
    }

    public String readText(String relativePath) {
        if (relativePath == null || relativePath.length() == 0
                || relativePath.contains("..") || relativePath.startsWith("/")) {
            throw new IllegalArgumentException("illegal sample path: " + relativePath);
        }
        return readAsset(SAMPLE_ASSET_DIR + "/" + relativePath);
    }

    private String readAsset(String path) {
        try (InputStream in = assets.open(path)) {
            ByteArrayOutputStream bos = new ByteArrayOutputStream();
            byte[] buf = new byte[8192];
            int total = 0;
            int n;
            while ((n = in.read(buf)) != -1) {
                total += n;
                if (total > DocumentTextReader.MAX_BYTES) {
                    throw new IllegalStateException("sample too large: " + path);
                }
                bos.write(buf, 0, n);
            }
            return new String(bos.toByteArray(), StandardCharsets.UTF_8);
        } catch (IOException e) {
            throw new IllegalStateException("missing asset: " + path, e);
        }
    }
}
