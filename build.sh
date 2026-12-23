#!/bin/sh
# Cross-compile PS4FTPStudio.exe (Windows x64) with MinGW-w64. Run from the project folder.
set -e
CXX=${CXX:-x86_64-w64-mingw32-g++-posix}
SDL=third_party/SDL2-2.30.9/x86_64-w64-mingw32
IMGUI=third_party/imgui
mkdir -p build
x86_64-w64-mingw32-windres src/resources.rc build/resources.o
$CXX -std=c++17 -O2 -DNDEBUG -mwindows \
  -Isrc -I$IMGUI -I$IMGUI/backends -Ithird_party -I$SDL/include/SDL2 -Dmain=SDL_main \
  src/*.cpp $IMGUI/imgui.cpp $IMGUI/imgui_draw.cpp $IMGUI/imgui_tables.cpp $IMGUI/imgui_widgets.cpp \
  $IMGUI/backends/imgui_impl_sdl2.cpp $IMGUI/backends/imgui_impl_sdlrenderer2.cpp \
  build/resources.o -L$SDL/lib -lmingw32 -lSDL2main -lSDL2 \
  -lws2_32 -lsetupapi -lwinmm -limm32 -lversion -lole32 -loleaut32 -luuid -lgdi32 -lshell32 -lcomdlg32 -ladvapi32 -luser32 \
  -static -static-libgcc -static-libstdc++ \
  -o build/PS4FTPStudio.exe
x86_64-w64-mingw32-strip build/PS4FTPStudio.exe
echo "Built build/PS4FTPStudio.exe"
