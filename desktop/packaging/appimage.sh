#!/usr/bin/env bash
set -euo pipefail

exe=$(realpath "$1")
output=$(realpath -m "$2")
qt=$(realpath "$3")
qwt_license=$(realpath "$4")
files=$(cd -- "$(dirname -- "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
app="$work/PhaseChord.AppDir"

# 按 ELF 的 SONAME 部署 Qwt；构建时使用的 libqwt.so 只是链接名。
qwt=$(ldd "$exe" | awk '$1 ~ /^libqwt/ && $3 ~ /^\// {print $3}')
test -f "$qwt"
mkdir -p "$app/usr/bin" "$app/usr/lib" "$app/usr/plugins" "$app/usr/share/doc/phasechord"
install -m 755 "$exe" "$app/usr/bin/phasechord"
"$5" --remove-rpath "$app/usr/bin/phasechord"
cp -L -- "$qwt" "$qt"/lib/libQt6*.so.6 "$app/usr/lib/"
for icu in "$qt"/lib/libicu*.so.[0-9]*; do
    if [[ -L "$icu" && ${icu##*.so.} != *.* ]]; then
        cp -L -- "$icu" "$app/usr/lib/"
    fi
done
for plugins in platforms platforminputcontexts xcbglintegrations imageformats canbus; do
    if [[ -d "$qt/plugins/$plugins" ]]; then
        cp -a -- "$qt/plugins/$plugins" "$app/usr/plugins/"
    fi
done
install -m 644 "$files/org.phasechord.Workbench.desktop" "$files/org.phasechord.Workbench.svg" "$app/"
install -m 755 "$files/AppRun" "$app/AppRun"
printf '[Paths]\nPrefix=..\nPlugins=plugins\n' > "$app/usr/bin/qt.conf"
cp -- "$qwt_license" "$app/usr/share/doc/phasechord/Qwt-LICENSE.txt"
if [[ -d "$qt/sbom" ]]; then cp -a -- "$qt/sbom" "$app/usr/share/doc/phasechord/"; fi
printf '%s\n' 'Qt 6.12.0: https://download.qt.io/official_releases/qt/6.12/6.12.0/' \
    'Qwt 6.3.0: https://sourceforge.net/projects/qwt/files/qwt/6.3.0/' > "$app/usr/share/doc/phasechord/sources.txt"

cd "$work"
curl -fsSL --retry 3 --retry-all-errors -o appimagetool https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-x86_64.AppImage
echo 'ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0  appimagetool' | sha256sum --check
chmod +x appimagetool
# 复用固定版本 AppImage 自带的 runtime，避免打包工具下载可变的 continuous 版本。
head -c "$(./appimagetool --appimage-offset)" appimagetool > runtime
ARCH=x86_64 ./appimagetool --appimage-extract-and-run --runtime-file "$work/runtime" "$app" "$output"
