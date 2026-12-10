#!/usr/bin/env bash
set -euo pipefail

prefix="${PREFIX:-/usr/local}"
destdir="${DESTDIR:-}"
bin="${BIN:-./porthole}"
root="${destdir}${prefix}"
script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo_root="$(cd "$script_dir/../.." && pwd)"
helper_dir="$root/libexec/porthole"
docs_dir="$root/share/doc/porthole"

install -d "${root}/bin" "${root}/share/applications" "$helper_dir" "$docs_dir"
install -m 0755 "${bin}" "${root}/bin/porthole"
install -m 0755 "$repo_root/helpers/ble-bluez/porthole_ble.py" "$helper_dir/"
install -m 0644 "$repo_root/src/hid/hid_reports.c" "$repo_root/src/hid/hid_reports.h" "$helper_dir/"
install -m 0644 "${script_dir}/porthole.desktop" "${root}/share/applications/porthole.desktop"
install -m 0644 "$repo_root/LICENSE" "$docs_dir/copyright"
install -m 0644 "$repo_root/third_party/UxPlay/LICENSE" "$docs_dir/UxPlay-LICENSE"
install -m 0644 "$repo_root/src/ui/fonts/LICENSE" "$docs_dir/Geist-LICENSE"
install -m 0644 "$repo_root/src/ui/vendor/LICENSE.qrcodegen" "$docs_dir/Nayuki-QR-LICENSE"
for size in 32 48 64 128 256; do
    icon_dir="$root/share/icons/hicolor/${size}x${size}/apps"
    install -d "$icon_dir"
    install -m 0644 "$repo_root/branding/porthole/app-icons/desktop/porthole-app-${size}.png" "$icon_dir/porthole.png"
done
