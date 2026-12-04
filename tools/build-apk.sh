#!/usr/bin/env bash
#
# 仅用 Android SDK 平台类与官方构建工具打包，不需要 Gradle、不联网拉依赖。
# 前提：已安装 platform-tools、platforms;android-35、build-tools;35.0.0
#   sdkmanager "platforms;android-35" "build-tools;35.0.0" "platform-tools"
#
# 用法：
#   ANDROID_HOME=~/Library/Android/sdk ./tools/build-apk.sh
# 产物：build/draftpicker.apk（已用调试密钥签名，可直接 adb install）
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SDK="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-}}"
if [[ -z "$SDK" ]]; then
  echo "请先设置 ANDROID_HOME（或 ANDROID_SDK_ROOT）指向 Android SDK" >&2
  exit 2
fi
if [[ ! -f "$SDK/platforms/android-35/android.jar" ]]; then
  echo "缺少 $SDK/platforms/android-35/android.jar，请执行：" >&2
  echo "  sdkmanager \"platforms;android-35\"" >&2
  exit 2
fi
BT_DIR="$(ls -d "$SDK"/build-tools/*/ 2>/dev/null | sort | tail -1)"
if [[ -z "$BT_DIR" ]]; then
  echo "缺少 build-tools，请执行： sdkmanager \"build-tools;35.0.0\"" >&2
  exit 2
fi
BT_DIR="${BT_DIR%/}"
AAPT2="$BT_DIR/aapt2"
D8="$BT_DIR/d8"
ZIPALIGN="$BT_DIR/zipalign"
APKSIGNER="$BT_DIR/apksigner"
ANDROID_JAR="$SDK/platforms/android-35/android.jar"

BUILD="$ROOT/build"
OUT="$BUILD/draftpicker.apk"
rm -rf "$BUILD"
mkdir -p "$BUILD/classes" "$BUILD/dex" "$BUILD/compiled-res" "$BUILD/keystore"

# 1) 编译 Java（仅平台类，classpath 只有 android.jar；java.* 由 JDK 引导类提供）
JAVA_SOURCES=()
while IFS= read -r f; do JAVA_SOURCES+=("$f"); done \
  < <(find "$ROOT/app/src/main/java" -name '*.java')
javac -source 17 -target 17 -Xlint:-options \
  -classpath "$ANDROID_JAR" \
  -d "$BUILD/classes" "${JAVA_SOURCES[@]}"

# 2) 链接清单与 assets（本工程无自定义 res，平台主题已够用）
"$AAPT2" link \
  -I "$ANDROID_JAR" \
  --manifest "$ROOT/app/src/main/AndroidManifest.xml" \
  -A "$ROOT/app/src/main/assets" \
  --min-sdk-version 26 --target-sdk-version 35 \
  -o "$BUILD/unsigned.apk"

# 3) dex 并并入 APK（jar 是 JDK 自带工具）
"$D8" --min-api 26 --output "$BUILD/dex" \
  $(find "$BUILD/classes" -name '*.class')
( cd "$BUILD/dex" && jar uf "$BUILD/unsigned.apk" classes.dex )

# 4) 对齐 + 调试密钥签名
KS="$BUILD/keystore/debug.keystore"
if [[ ! -f "$KS" ]]; then
  keytool -genkeypair -keystore "$KS" -alias androiddebugkey \
    -storepass android -keypass android -keyalg RSA -keysize 2048 -validity 10000 \
    -dname "CN=Android Debug,O=Android,C=US" >/dev/null
fi
"$ZIPALIGN" -f -p 4 "$BUILD/unsigned.apk" "$BUILD/aligned.apk"
"$APKSIGNER" sign --ks "$KS" --ks-pass pass:android --key-pass pass:android \
  --out "$OUT" "$BUILD/aligned.apk"
"$APKSIGNER" verify --verbose "$OUT" | head -3

echo
echo "构建完成：$OUT"
echo "安装并启动："
echo "  \"$SDK/platform-tools/adb\" install -r \"$OUT\""
echo "  \"$SDK/platform-tools/adb\" shell am start -n com.example.draftpicker/.MainActivity"
