#!/bin/sh
# Build PS4FTPStudio.apk without Gradle: NDK clang for the native code, javac + d8 for SDL's Java layer,
# aapt2 + zipalign + apksigner for packaging. Run from the project root:
#   ANDROID_HOME=... ANDROID_NDK=... SDL_SRC=.../SDL2-2.30.9 KEYSTORE=release.jks KSPASS=... sh android/build.sh
set -e
: "${ANDROID_HOME:?set ANDROID_HOME}" "${ANDROID_NDK:?set ANDROID_NDK}" "${SDL_SRC:?set SDL_SRC (SDL2 2.30.9 source)}"
: "${KEYSTORE:?set KEYSTORE}" "${KSPASS:?set KSPASS}"
BT=$ANDROID_HOME/build-tools/36.0.0
JAR=$ANDROID_HOME/platforms/android-34/android.jar
TC=$ANDROID_NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
OUT=build/android
IMGUI=third_party/imgui
rm -rf $OUT/apk $OUT/classes $OUT/res.zip; mkdir -p $OUT/apk/lib $OUT/classes

for ABI in arm64-v8a armeabi-v7a; do
  case $ABI in arm64-v8a) TRIPLE=aarch64-linux-android21;; armeabi-v7a) TRIPLE=armv7a-linux-androideabi21;; esac
  if [ ! -f $OUT/sdl-$ABI/libSDL2.so ]; then
    cmake -S $SDL_SRC -B $OUT/sdl-$ABI -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK/build/cmake/android.toolchain.cmake -DANDROID_ABI=$ABI -DANDROID_PLATFORM=android-21 \
      -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TEST=OFF >/dev/null
    ninja -C $OUT/sdl-$ABI >/dev/null
  fi
  mkdir -p $OUT/apk/lib/$ABI
  cp $OUT/sdl-$ABI/libSDL2.so $OUT/apk/lib/$ABI/
  $TC/$TRIPLE-clang++ -std=c++17 -O2 -DNDEBUG -shared -fPIC -Wl,--no-undefined -Wl,-z,max-page-size=16384 \
    -Isrc -I$IMGUI -I$IMGUI/backends -Ithird_party -I$SDL_SRC/include \
    src/*.cpp $IMGUI/imgui.cpp $IMGUI/imgui_draw.cpp $IMGUI/imgui_tables.cpp $IMGUI/imgui_widgets.cpp \
    $IMGUI/backends/imgui_impl_sdl2.cpp $IMGUI/backends/imgui_impl_sdlrenderer2.cpp \
    -L$OUT/sdl-$ABI -lSDL2 -llog -landroid -static-libstdc++ -o $OUT/apk/lib/$ABI/libmain.so
  $TC/llvm-strip $OUT/apk/lib/$ABI/libmain.so $OUT/apk/lib/$ABI/libSDL2.so
done

javac -nowarn --release 8 -encoding UTF-8 -classpath $JAR -d $OUT/classes \
  $SDL_SRC/android-project/app/src/main/java/org/libsdl/app/*.java android/java/com/ps4ftpstudio/app/*.java 2>&1 | grep -v "^warning\|^Note:" || true
(cd $OUT/classes && jar cf ../classes.jar .)
$BT/d8 --release --min-api 21 --lib $JAR --output $OUT/apk $OUT/classes.jar

$BT/aapt2 compile --dir android/res -o $OUT/res.zip
$BT/aapt2 link -I $JAR --manifest android/AndroidManifest.xml -o $OUT/base.apk $OUT/res.zip
(cd $OUT/apk && zip -qr ../base.apk classes.dex lib)
$BT/zipalign -f -p 4 $OUT/base.apk $OUT/aligned.apk
$BT/apksigner sign --ks "$KEYSTORE" --ks-pass "pass:$KSPASS" --out build/PS4FTPStudio.apk $OUT/aligned.apk
$BT/apksigner verify build/PS4FTPStudio.apk
echo "Built build/PS4FTPStudio.apk"
