#!/bin/bash
# Builds RDR Mali Fix (Android app + native fix library) without Gradle.
# Works in Git Bash on Windows and in bash on Linux/macOS.
#
# Needs (set the variables or edit the defaults):
#   ANDROID_JAR   android.jar of platform 35           e.g. $ANDROID_HOME/platforms/android-35/android.jar
#   BUILD_TOOLS   build-tools 35 folder (aapt2, d8, zipalign, apksigner)
#   NDK_BIN       NDK r27 llvm/prebuilt/<host>/bin
#   APKSIG_JAR    apksig 8.7.x jar (com.android.tools.build:apksig), bundled into the app
#   JAVA_HOME     JDK 17+
#   KEYSTORE / KEYSTORE_PASS / KEY_ALIAS   your own signing key (created on first build if missing)
set -e
cd "$(dirname "$0")"
: "${ANDROID_JAR:?set ANDROID_JAR}" "${BUILD_TOOLS:?set BUILD_TOOLS}" "${NDK_BIN:?set NDK_BIN}" "${APKSIG_JAR:?set APKSIG_JAR}" "${JAVA_HOME:?set JAVA_HOME}"
KEYSTORE=${KEYSTORE:-keys/release.jks}; KEYSTORE_PASS=${KEYSTORE_PASS:-changeit}; KEY_ALIAS=${KEY_ALIAS:-rdrfix}
VERSION=$(sed -n 's/.*android:versionName="\([^"]*\)".*/\1/p' app/AndroidManifest.xml)
X=""; CMD=""; SEP=":"; case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) X=".exe"; CMD=".cmd"; SEP=";";; esac
if [ -n "$X" ] && command -v cygpath >/dev/null; then # Windows tools need Windows paths inside ';' lists
  ANDROID_JAR=$(cygpath -m "$ANDROID_JAR"); APKSIG_JAR=$(cygpath -m "$APKSIG_JAR"); BUILD_TOOLS=$(cygpath -m "$BUILD_TOOLS"); fi
J=$JAVA_HOME/bin
rm -rf out && mkdir -p out/classes out/dex out/res app/build-assets

# 1) native fix library (arm64, 16 KB pages)
$NDK_BIN/aarch64-linux-android29-clang$CMD -O2 -fPIC -shared -fvisibility=hidden -Wall \
  -o app/build-assets/librdx.so native/rdx.c -llog -ldl -Wl,-z,max-page-size=16384
cp app/assets/testkey.pk8 app/assets/testkey.x509.pem app/build-assets/

# 2) resources + manifest
$BUILD_TOOLS/aapt2$X compile --dir app/res -o out/res/res.zip
$BUILD_TOOLS/aapt2$X link -o out/base.apk -I "$ANDROID_JAR" --manifest app/AndroidManifest.xml \
  -A app/build-assets out/res/res.zip --min-sdk-version 26 --target-sdk-version 34

# 3) java -> dex (apksig included)
$J/javac$X -encoding UTF-8 -source 8 -target 8 -nowarn -Xlint:-options -d out/classes -cp "$ANDROID_JAR$SEP$APKSIG_JAR" \
  app/src/com/revkore/rdrfix/Patcher.java app/src/com/revkore/rdrfix/MainActivity.java
$J/java$X -cp "$BUILD_TOOLS/lib/d8.jar" com.android.tools.r8.D8 --release --min-api 26 --lib "$ANDROID_JAR" \
  --output out/dex $(find out/classes -name '*.class') "$APKSIG_JAR"
(cd out/dex && python3 -c "import zipfile;z=zipfile.ZipFile('../base.apk','a');z.write('classes.dex');z.close()" 2>/dev/null \
  || python -c "import zipfile;z=zipfile.ZipFile('../base.apk','a');z.write('classes.dex');z.close()")

# 4) align + sign with your own key
if [ ! -f "$KEYSTORE" ]; then mkdir -p "$(dirname "$KEYSTORE")"
  $J/keytool$X -genkeypair -keystore "$KEYSTORE" -storepass "$KEYSTORE_PASS" -keypass "$KEYSTORE_PASS" -alias "$KEY_ALIAS" \
    -keyalg RSA -keysize 3072 -validity 20000 -dname "CN=RDR Mali Fix"; fi
$BUILD_TOOLS/zipalign$X -f -p 4 out/base.apk out/aligned.apk
$J/java$X -jar "$BUILD_TOOLS/lib/apksigner.jar" sign --ks "$KEYSTORE" --ks-pass "pass:$KEYSTORE_PASS" --ks-key-alias "$KEY_ALIAS" \
  --out "out/RDR_Mali_Fix_$VERSION.apk" out/aligned.apk
ls -la "out/RDR_Mali_Fix_$VERSION.apk"
