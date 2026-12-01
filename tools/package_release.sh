#!/bin/sh
# Builds the release zip: tools/package_release.sh <path to stock DXVK 3.2 d3d9.dll>
# Output: dist/AlbionReforged-<version>.zip, laid out to be extracted into the folder with Fable.exe.
set -e
DXVK="$1"
[ -f "$DXVK" ] || { echo "usage: $0 <dxvk d3d9.dll>"; exit 1; }
ROOT=$(cd "$(dirname "$0")/.." && pwd)
VERSION=$(sed -n 's/^project([A-Za-z]* VERSION \([0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt")
cmake -S "$ROOT" -B "$ROOT/build" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/mingw-i686.cmake" -DCMAKE_BUILD_TYPE=Release >/dev/null
ninja -C "$ROOT/build"
STAGE="$ROOT/dist/AlbionReforged-$VERSION"
rm -rf "$STAGE" "$STAGE.zip"
mkdir -p "$STAGE/FableVulkanEnhanced/licenses"
cp "$ROOT/build/d3d9.dll" "$STAGE/"
cp "$DXVK" "$STAGE/FableVulkanEnhanced/dxvk_d3d9.dll"
cat > "$STAGE/FableVulkanEnhanced/dxvk.conf" <<'CONF'
# DXVK configuration managed by Albion Reforged.
# Frame pacing / limiting is done by the mod itself (Options > Video Options).
# Keep DXVK's own limiter off so the two never fight.
d3d9.maxFrameRate = 0
CONF
cp "$ROOT/third_party/DXVK-LICENSE" "$STAGE/FableVulkanEnhanced/licenses/DXVK-LICENSE.txt"
cp "$ROOT/third_party/ZLIB-NG-LICENSE.md" "$STAGE/FableVulkanEnhanced/licenses/ZLIB-NG-LICENSE.md"
cp "$ROOT/tools/release_readme.txt" "$STAGE/Albion Reforged - README.txt"
cp "$ROOT/CHANGELOG.md" "$STAGE/Albion Reforged - CHANGELOG.md"
(cd "$STAGE" && zip -q -r -X "../AlbionReforged-$VERSION.zip" .)
echo "dist/AlbionReforged-$VERSION.zip"
