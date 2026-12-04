#!/usr/bin/env bash
#
# 本地 JVM 语法/类型检查：本机没有 Android SDK 时，
# 在临时目录生成最小平台桩（android.* / org.json），用 javac 编译
# app/src/main/java 全部源码。桩仅用于此检查，不会进入 APK。
# 真正的 APK 编译仍以 android-35/android.jar 为准，见 build-apk.sh。
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/jvm-lint.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
STUBS="$WORK/stubs"; OUT="$WORK/out"; mkdir -p "$OUT"

mkdir -p "$STUBS/android/annotation" "$STUBS/android/app" \
  "$STUBS/android/content" "$STUBS/android/content/res" \
  "$STUBS/android/database" "$STUBS/android/net" "$STUBS/android/os" \
  "$STUBS/android/provider" "$STUBS/android/util" "$STUBS/android/view" \
  "$STUBS/android/webkit" "$STUBS/org/json"

cat > "$STUBS/android/annotation/SuppressLint.java" <<'EOF'
package android.annotation;
import java.lang.annotation.*;
@Retention(RetentionPolicy.SOURCE) @Target({ElementType.TYPE,ElementType.METHOD})
public @interface SuppressLint { String[] value(); }
EOF

cat > "$STUBS/android/annotation/Nullable.java" <<'EOF'
package android.annotation;
import java.lang.annotation.*;
@Retention(RetentionPolicy.SOURCE)
public @interface Nullable {}
EOF

cat > "$STUBS/android/os/Bundle.java" <<'EOF'
package android.os;
public class Bundle {}
EOF

cat > "$STUBS/android/os/Looper.java" <<'EOF'
package android.os;
public class Looper { public static Looper getMainLooper(){return new Looper();} }
EOF

cat > "$STUBS/android/os/Handler.java" <<'EOF'
package android.os;
public class Handler {
  public Handler(Looper l){}
  public boolean post(Runnable r){return true;}
}
EOF

cat > "$STUBS/android/util/Log.java" <<'EOF'
package android.util;
public class Log {
  public static int e(String t,String m){return 0;}
  public static int e(String t,String m,Throwable e){return 0;}
  public static int w(String t,String m){return 0;}
  public static int i(String t,String m){return 0;}
}
EOF

cat > "$STUBS/android/net/Uri.java" <<'EOF'
package android.net;
public class Uri { public String getLastPathSegment(){return null;} }
EOF

cat > "$STUBS/android/view/View.java" <<'EOF'
package android.view;
public class View {}
EOF

cat > "$STUBS/android/content/Intent.java" <<'EOF'
package android.content;
import android.net.Uri;
public class Intent {
  public static final String ACTION_OPEN_DOCUMENT="android.intent.action.OPEN_DOCUMENT";
  public static final String CATEGORY_OPENABLE="android.intent.category.OPENABLE";
  public static final int FLAG_GRANT_READ_URI_PERMISSION=1;
  public Intent(String action){}
  public Intent addCategory(String c){return this;}
  public Intent setType(String t){return this;}
  public Uri getData(){return null;}
}
EOF

cat > "$STUBS/android/content/res/AssetManager.java" <<'EOF'
package android.content.res;
import java.io.IOException;
import java.io.InputStream;
public class AssetManager {
  public InputStream open(String path) throws IOException { return null; }
}
EOF

cat > "$STUBS/android/database/Cursor.java" <<'EOF'
package android.database;
public interface Cursor extends AutoCloseable {
  boolean moveToFirst();
  int getColumnIndex(String name);
  boolean isNull(int i);
  String getString(int i);
  @Override void close();
}
EOF

cat > "$STUBS/android/content/ContentResolver.java" <<'EOF'
package android.content;
import android.database.Cursor;
import android.net.Uri;
import java.io.InputStream;
public class ContentResolver {
  public InputStream openInputStream(Uri uri){return null;}
  public Cursor query(Uri uri,String[] p,String s,String[] a,String o){return null;}
  public void takePersistableUriPermission(Uri uri,int flags){}
}
EOF

cat > "$STUBS/android/provider/OpenableColumns.java" <<'EOF'
package android.provider;
public class OpenableColumns { public static final String DISPLAY_NAME="_display_name"; }
EOF

cat > "$STUBS/android/content/Context.java" <<'EOF'
package android.content;
import android.content.res.AssetManager;
import java.io.File;
public class Context {
  public File getFilesDir(){return null;}
  public AssetManager getAssets(){return null;}
  public ContentResolver getContentResolver(){return null;}
  public Context getApplicationContext(){return this;}
}
EOF

cat > "$STUBS/android/app/Activity.java" <<'EOF'
package android.app;
import android.content.Context;
import android.content.Intent;
import android.os.Bundle;
import android.view.View;
public class Activity extends Context {
  public static final int RESULT_CANCELED=0;
  protected void onCreate(Bundle b){}
  protected void onActivityResult(int requestCode,int resultCode,Intent data){}
  public void setContentView(View v){}
  public void startActivityForResult(Intent intent,int requestCode){}
}
EOF

cat > "$STUBS/android/webkit/JavascriptInterface.java" <<'EOF'
package android.webkit;
import java.lang.annotation.*;
@Retention(RetentionPolicy.RUNTIME)
public @interface JavascriptInterface {}
EOF

cat > "$STUBS/android/webkit/ValueCallback.java" <<'EOF'
package android.webkit;
public interface ValueCallback<T> { void onReceiveValue(T value); }
EOF

cat > "$STUBS/android/webkit/WebSettings.java" <<'EOF'
package android.webkit;
public class WebSettings {
  public void setJavaScriptEnabled(boolean e){}
  public void setDomStorageEnabled(boolean e){}
  public void setAllowFileAccess(boolean e){}
  public void setAllowContentAccess(boolean e){}
}
EOF

cat > "$STUBS/android/webkit/WebViewClient.java" <<'EOF'
package android.webkit;
public class WebViewClient {
  public void onPageFinished(WebView view,String url){}
}
EOF

cat > "$STUBS/android/webkit/WebView.java" <<'EOF'
package android.webkit;
import android.content.Context;
import android.view.View;
public class WebView extends View {
  public WebView(Context c){}
  public WebSettings getSettings(){return null;}
  public void addJavascriptInterface(Object o,String name){}
  public void setWebViewClient(WebViewClient c){}
  public void loadUrl(String url){}
  public void evaluateJavascript(String js,ValueCallback<String> cb){}
}
EOF

cat > "$STUBS/org/json/JSONException.java" <<'EOF'
package org.json;
public class JSONException extends Exception { public JSONException(String m){super(m);} }
EOF

cat > "$STUBS/org/json/JSONObject.java" <<'EOF'
package org.json;
import java.util.Iterator;
public class JSONObject {
  public JSONObject(){}
  public JSONObject(String s) throws JSONException {}
  public JSONObject put(String k,Object v) throws JSONException {return this;}
  public String getString(String k) throws JSONException {return null;}
  public Iterator<String> keys(){return null;}
  public String toString(){return "{}";}
}
EOF

cat > "$STUBS/org/json/JSONArray.java" <<'EOF'
package org.json;
public class JSONArray {
  public JSONArray(){}
  public JSONArray put(Object v){return this;}
}
EOF

SOURCES=()
while IFS= read -r f; do SOURCES+=("$f"); done < <(find "$ROOT/app/src/main/java" -name '*.java')
javac -Xlint:all -d "$OUT" "${SOURCES[@]}" $(find "$STUBS" -name '*.java')
CLASS_COUNT="$(find "$OUT" -name '*.class' | wc -l | tr -d ' ')"
echo "JVM_LINT_OK compiled ${#SOURCES[@]} sources -> $CLASS_COUNT classes against platform stubs"
