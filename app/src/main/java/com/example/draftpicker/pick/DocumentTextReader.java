package com.example.draftpicker.pick;

import android.content.ContentResolver;
import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.provider.OpenableColumns;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;

/**
 * 只使用平台 ContentResolver 读取 SAF 文档文本。
 * 所有失败都转成明确的错误码，绝不返回半截“成功”。
 */
public class DocumentTextReader {

    public static final int MAX_BYTES = 2 * 1024 * 1024;

    public static class Result {
        public final String fileName;
        public final String text;

        Result(String fileName, String text) {
            this.fileName = fileName;
            this.text = text;
        }
    }

    public static class ReadException extends Exception {
        private static final long serialVersionUID = 1L;
        public final String code;

        ReadException(String code, String message, Throwable cause) {
            super(message, cause);
            this.code = code;
        }
    }

    private final ContentResolver resolver;

    public DocumentTextReader(Context context) {
        this.resolver = context.getContentResolver();
    }

    public Result read(Uri uri) throws ReadException {
        String name = queryDisplayName(uri);
        try (InputStream in = resolver.openInputStream(uri)) {
            if (in == null) {
                throw new ReadException("UNREADABLE_URI",
                        "系统无法为该文档打开输入流：" + uri, null);
            }
            ByteArrayOutputStream bos = new ByteArrayOutputStream();
            byte[] buf = new byte[8192];
            int total = 0;
            int n;
            while ((n = in.read(buf)) != -1) {
                total += n;
                if (total > MAX_BYTES) {
                    throw new ReadException("FILE_TOO_LARGE",
                            "文本超过 " + MAX_BYTES + " 字节上限，已拒绝读取", null);
                }
                bos.write(buf, 0, n);
            }
            return new Result(
                    name != null ? name : "picked.txt",
                    new String(bos.toByteArray(), StandardCharsets.UTF_8));
        } catch (SecurityException e) {
            throw new ReadException("PERMISSION_DENIED",
                    "拿不到该文档的读取权限，请重新选择或在系统设置中授权", e);
        } catch (IOException e) {
            /* 文档被删除/移动、提供方失效等都会走这里 */
            throw new ReadException("DOCUMENT_UNAVAILABLE",
                    "文件已失效或无法读取：" + e.getMessage(), e);
        } catch (ReadException e) {
            throw e;
        } catch (Exception e) {
            throw new ReadException("READ_FAILED", "读取失败：" + e.getMessage(), e);
        }
    }

    private String queryDisplayName(Uri uri) {
        try (Cursor cursor = resolver.query(
                uri, new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (cursor != null && cursor.moveToFirst()) {
                int idx = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME);
                if (idx >= 0 && !cursor.isNull(idx)) {
                    return cursor.getString(idx);
                }
            }
        } catch (Exception e) {
            /* 名称拿不到不算致命错误，读取本身仍可尝试 */
        }
        String last = uri.getLastPathSegment();
        return last != null ? last : "picked.txt";
    }
}
