#!/bin/sh
# Compile Vox Studio pour macOS (Apple Silicon) : produit build-mac/VoxStudio.app et une archive .zip
set -e
cd "$(dirname "$0")"
[ -d third_party/imgui ] || git clone -q --depth 1 --branch v1.91.5 https://github.com/ocornut/imgui.git third_party/imgui
[ -d third_party/rnnoise ] || { git clone -q https://github.com/xiph/rnnoise.git third_party/rnnoise && git -C third_party/rnnoise checkout -q v0.1.1; }
VERSION=$(sed -n 's/#define VOX_VERSION "\(.*\)"/\1/p' src/updater.h)
OUT=build-mac; OBJ=$OUT/obj; APP=$OUT/VoxStudio.app
rm -rf "$APP"; mkdir -p "$OBJ" "$APP/Contents/MacOS" "$APP/Contents/Resources"
IMGUI=third_party/imgui; RN=third_party/rnnoise
ARCH="-arch arm64 -arch x86_64"
MIN="-mmacosx-version-min=14.2"
CFLAGS="-O2 $ARCH $MIN"
CXXFLAGS="-std=c++17 -O2 -DNDEBUG $ARCH $MIN -I$IMGUI -I$IMGUI/backends -I$RN/include -Wall -Wno-unused-function -Wno-deprecated-declarations"
for f in denoise celt_lpc kiss_fft pitch rnn rnn_data; do clang $CFLAGS -I$RN/include -I$RN/src -c $RN/src/$f.c -o $OBJ/rn_$f.o; done
for f in imgui imgui_draw imgui_tables imgui_widgets; do clang++ $CXXFLAGS -c $IMGUI/$f.cpp -o $OBJ/$f.o; done
for f in imgui_impl_osx imgui_impl_metal; do clang++ $CXXFLAGS -fobjc-arc -c $IMGUI/backends/$f.mm -o $OBJ/$f.o; done
for f in ui audio_common updater_common; do clang++ $CXXFLAGS -c src/$f.cpp -o $OBJ/$f.o; done
for f in main_mac mac_audio updater_mac; do clang++ $CXXFLAGS -fobjc-arc -c src/$f.mm -o $OBJ/$f.o; done
clang++ $ARCH $MIN $OBJ/*.o -o "$APP/Contents/MacOS/VoxStudio" \
  -framework Cocoa -framework Metal -framework MetalKit -framework QuartzCore -framework CoreAudio -framework AudioToolbox \
  -framework AVFoundation -framework GameController -framework Carbon -framework ServiceManagement
sed "s/__VERSION__/$VERSION/g" res/Info.plist > "$APP/Contents/Info.plist"
# Icône
ICONSET=$OUT/AppIcon.iconset; rm -rf $ICONSET; mkdir -p $ICONSET
for s in 16 32 128 256 512; do
  sips -z $s $s res/icon_1024.png --out $ICONSET/icon_${s}x${s}.png >/dev/null
  d=$((s*2)); sips -z $d $d res/icon_1024.png --out $ICONSET/icon_${s}x${s}@2x.png >/dev/null
done
iconutil -c icns $ICONSET -o "$APP/Contents/Resources/AppIcon.icns"
codesign --force --deep --sign - "$APP"
rm -f $OUT/VoxStudio-mac.zip
ditto -c -k --keepParent "$APP" $OUT/VoxStudio-mac.zip
echo "OK $VERSION"
ls -la $OUT
