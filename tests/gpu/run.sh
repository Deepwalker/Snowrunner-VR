#!/bin/sh
# Run a D3D11 test under plain Wine with DXVK: no Steam, no OpenXR, safe while the game is running.
# sh run.sh <folder with the test's files> ./test.exe [arguments]
# PROTON: a Proton build's "files" folder. WINEPREFIX: a prefix of its own, made on the first run.
here=$(cd "$(dirname "$0")" && pwd)
P=${PROTON:-$HOME/.local/share/Steam/compatibilitytools.d/Proton-FFB/files}
[ -x "$P/bin/wine64" ] && W=$P/bin/wine64 || W=$P/bin/wine
export WINEPREFIX=${WINEPREFIX:-$here/prefix}
mkdir -p "$WINEPREFIX"
cd "$1" || exit 1; shift
cp -n "$P"/lib/wine/dxvk/x86_64-windows/d3d11.dll "$P"/lib/wine/dxvk/x86_64-windows/dxgi.dll "$P"/lib/vkd3d/x86_64-windows/libvkd3d*.dll . 2>/dev/null
WINEDEBUG=${WINEDEBUG:--all} WINEFSYNC=1 WINEDLLOVERRIDES="d3dcompiler_46=n;dxgi,d3d11=n,b;winemenubuilder.exe=" timeout 60 "$W" "$@" 2>&1
