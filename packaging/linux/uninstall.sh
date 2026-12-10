#!/usr/bin/env bash
set -euo pipefail

prefix="${PREFIX:-/usr/local}"
destdir="${DESTDIR:-}"
root="${destdir}${prefix}"
docs_dir="$root/share/doc/porthole"

rm -f "${root}/bin/porthole" "${root}/share/applications/porthole.desktop"
rm -f "$root/libexec/porthole/porthole_ble.py" "$root/libexec/porthole/hid_reports.c" "$root/libexec/porthole/hid_reports.h"
rmdir "$root/libexec/porthole" 2>/dev/null || true
rm -f "$docs_dir/copyright" "$docs_dir/UxPlay-LICENSE" "$docs_dir/Geist-LICENSE" "$docs_dir/Nayuki-QR-LICENSE"
rmdir "$docs_dir" 2>/dev/null || true
for size in 32 48 64 128 256; do
    rm -f "$root/share/icons/hicolor/${size}x${size}/apps/porthole.png"
done
