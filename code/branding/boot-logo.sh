#!/bin/bash
# 仅适用于本机原厂位图。首次安装永久保留两份原件，不覆盖已备份的文件。
set -euo pipefail
cd "$(dirname "$0")"
backup=/boot/luster-original
expected=938a0bbef407ab80e77b55718cfb105d6176e92a33372d2a0a4037d3857eb562
logos=(logo.bmp logo_kernel.bmp)
verify() {
    test -f "$1" && test ! -L "$1" && test "$(sha256sum "$1" | cut -d' ' -f1)" = "$expected"
}
case "$1" in
  build)
    template=/boot/logo.bmp
    if test -f "$backup/logo.bmp"; then template="$backup/logo.bmp"; fi
    verify "$template"
    inc=$(qmake6 -query QT_INSTALL_HEADERS)
    g++ -O2 -std=c++17 render.cpp -o render -I"$inc" -I"$inc/QtCore" -I"$inc/QtGui" -lQt6Core -lQt6Gui
    ./render "$template" ../gui/assets/logo.png luster.bmp
    exit ;;
  install|restore) ;;
  *) echo "usage: bash boot-logo.sh build|install|restore"; exit 2 ;;
esac
mountpoint -q /boot
test ! -L "$backup"
if test "$1" = install; then
    test -f luster.bmp && test ! -L luster.bmp
    test "$(stat -c %s luster.bmp)" = 751556
    cmp -n 54 luster.bmp /boot/logo.bmp
    for name in "${logos[@]}"; do
        verify "/boot/$name" || cmp -s "/boot/$name" luster.bmp
    done
    sudo install -d -m 755 -o root -g root "$backup"
    for name in "${logos[@]}"; do
        if test ! -e "$backup/$name"; then
            verify "/boot/$name"
            sudo cp -a --no-clobber "/boot/$name" "$backup/$name"
        fi
    done
    sync -f "$backup"
fi
for name in "${logos[@]}"; do
    verify "$backup/$name"
    test ! -L "/boot/$name"
done
stage=$(sudo mktemp -d /boot/.luster.XXXXXXXX)
commit() {
    local name src
    for name in "${logos[@]}"; do
        src="$backup/$name"
        if test "$1" = install; then src=luster.bmp; fi
        sudo install -m 664 -o root -g root "$src" "$stage/$name" || return 1
        sudo cmp "$src" "$stage/$name" || return 1
    done
    sync -f /boot || return 1
    for name in "${logos[@]}"; do
        sudo mv -fT "$stage/$name" "/boot/$name" || return 1
        src="$backup/$name"
        if test "$1" = install; then src=luster.bmp; fi
        cmp "$src" "/boot/$name" || return 1
    done
    sync -f /boot
}
if ! commit "$1"; then
    echo "验证失败，尝试恢复原始位图" >&2
    commit restore
    exit 1
fi
sudo rmdir "$stage"
sha256sum /boot/logo{,_kernel}.bmp "$backup"/logo{,_kernel}.bmp
