#!/usr/bin/env bash
# Builds ar/roomscan/aether-roomscan.apk (AETHER Room Scan, the headset app start-ar.ps1 runs before the game).
# Needs: the Android SDK (build-tools, platforms), the NDK, Java (keytool/apksigner), the Khronos OpenXR loader for
# Android (libopenxr_loader.so, arm64) and the OpenXR headers. Paths can be given as environment variables:
#   ANDROID_SDK  (default %LOCALAPPDATA%/Android/Sdk)     NDK  (default: the newest under $ANDROID_SDK/ndk)
#   OPENXR_INCLUDE (default: build/_deps/openxr-src/include)   OPENXR_LOADER (path to arm64 libopenxr_loader.so)
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"; ROOT="$(cd "$HERE/../.." && pwd)"
SDK="${ANDROID_SDK:-$(cygpath -u "${LOCALAPPDATA}")/Android/Sdk}"
NDK="${NDK:-$(ls -d "$SDK"/ndk/* | sort -V | tail -1)}"
BT="$(ls -d "$SDK"/build-tools/* | grep -v rc | sort -V | tail -1)"
PLAT="$SDK/platforms/android-34/android.jar"
INC="${OPENXR_INCLUDE:-$ROOT/build/_deps/openxr-src/include}"
LOADER="${OPENXR_LOADER:-$(find "$HOME/.gradle/caches" -path '*openxr_loader*' -path '*arm64-v8a*' -name libopenxr_loader.so 2>/dev/null | head -1)}"
[ -f "$PLAT" ] && [ -d "$INC/openxr" ] && [ -f "$LOADER" ] || { echo "missing: android.jar ($PLAT), OpenXR headers ($INC) or loader ($LOADER)" >&2; exit 2; }
TC="$NDK/toolchains/llvm/prebuilt/windows-x86_64/bin"
CXX="$TC/aarch64-linux-android29-clang++.cmd"; CC="$TC/aarch64-linux-android29-clang.cmd"
OUT="$HERE/out"; rm -rf "$OUT"; mkdir -p "$OUT/lib/arm64-v8a"
GLUE="$NDK/sources/android/native_app_glue"

echo "[roomscan] compiling"
"$CC" -c -O2 -fPIC -I"$GLUE" "$GLUE/android_native_app_glue.c" -o "$OUT/glue.o"
"$CXX" -c -O2 -fPIC -std=c++17 -Wall -I"$GLUE" -I"$INC" "$HERE/main.cpp" -o "$OUT/main.o"
"$CXX" -shared -o "$OUT/lib/arm64-v8a/libroomscan.so" "$OUT/main.o" "$OUT/glue.o" -u ANativeActivity_onCreate \
    -L"$(dirname "$LOADER")" -lopenxr_loader -landroid -llog -lEGL -lGLESv3 -static-libstdc++ -Wl,--no-undefined
cp "$LOADER" "$OUT/lib/arm64-v8a/"

echo "[roomscan] packaging"
"$BT/aapt2.exe" link -o "$OUT/base.apk" --manifest "$HERE/AndroidManifest.xml" -I "$PLAT" --min-sdk-version 29 --target-sdk-version 32
( cd "$OUT" && python -I -c "
import zipfile
z = zipfile.ZipFile('base.apk', 'a', zipfile.ZIP_DEFLATED)
for n in ('libroomscan.so', 'libopenxr_loader.so'): z.write('lib/arm64-v8a/' + n, 'lib/arm64-v8a/' + n)
z.close()" )
"$BT/zipalign.exe" -f -p 4 "$OUT/base.apk" "$OUT/aligned.apk"

echo "[roomscan] signing (the PC's Android debug key)"
KS="$HOME/.android/debug.keystore"
if [ ! -f "$KS" ]; then
    mkdir -p "$HOME/.android"
    keytool -genkeypair -keystore "$KS" -storepass android -alias androiddebugkey -keypass android -keyalg RSA -keysize 2048 \
        -validity 10000 -dname "CN=Android Debug,O=Android,C=US"
fi
"$BT/apksigner.bat" sign --ks "$KS" --ks-pass pass:android --key-pass pass:android --out "$HERE/aether-roomscan.apk" "$OUT/aligned.apk"
"$BT/apksigner.bat" verify "$HERE/aether-roomscan.apk"
echo "[roomscan] done: $HERE/aether-roomscan.apk"
