#!/usr/bin/env python3
"""Add Orin macOS desktop runtime preparation LaunchDaemon to an NGPUADD2 addon."""
import argparse
import importlib.util
import os
from pathlib import Path
import plistlib


PREP_PREFIX = "Library/Application Support/UniXNU/OrinDesktop/"
PREP_SCRIPT_REL = PREP_PREFIX + "prep.sh"
PREP_PLIST_REL = "Library/LaunchDaemons/org.unixnu.orin-desktop-prep.plist"
PREP_LOG = "/private/var/log/unixnu-orin-desktop-prep.log"

PREP_SCRIPT = r"""#!/bin/sh
set -eu

APFS_UTIL=/System/Library/Filesystems/apfs.fs/Contents/Resources/apfs.util
APP_MOUNT=/System/Volumes/Preboot/Cryptexes/App
SAFARI_PLIST=/Applications/Safari.app/Contents/Info.plist
BUNDLE_BIN=/Library/GPUBundles/NativeNvidiaMetal.bundle/Contents/MacOS/NativeNvidiaMetal
STAMP_DIR=/private/var/db/unixnu
STAMP_FILE="$STAMP_DIR/orin-icon-cache-build"
FSTAB=/private/etc/fstab

ensure_fstab_line() {
    line=$1
    if ! /usr/bin/grep -Fqx "$line" "$FSTAB" 2>/dev/null; then
        /bin/echo "$line" >> "$FSTAB"
    fi
}

find_app_cryptex_dev() {
    dev=$(/sbin/mount 2>/dev/null | /usr/bin/awk '$3 == "/Volumes/AppCryptex" { print $1; exit }' || :)
    if [ -n "$dev" ]; then
        /bin/echo "$dev"
        return 0
    fi
    for d in /dev/disk*s1; do
        [ -b "$d" ] || continue
        label=$("$APFS_UTIL" -p "$d" 2>/dev/null || :)
        if [ "$label" = "AppCryptex" ]; then
            /bin/echo "$d"
            return 0
        fi
    done
    dev=$(/usr/sbin/diskutil info AppCryptex 2>/dev/null | /usr/bin/awk -F': *' '/Device Node:/ { print $2; exit }' || :)
    if [ -n "$dev" ]; then
        /bin/echo "$dev"
        return 0
    fi
    return 0
}

ensure_app_cryptex() {
    app_dev=$(find_app_cryptex_dev)
    app_uuid=""
    if [ -n "$app_dev" ]; then
        app_uuid=$("$APFS_UTIL" -k "$app_dev" 2>/dev/null || :)
    fi
    /bin/mkdir -p /private/etc
    /usr/bin/touch "$FSTAB"
    if [ -n "$app_uuid" ]; then
        ensure_fstab_line "UUID=$app_uuid $APP_MOUNT apfs ro,nobrowse"
    fi
    ensure_fstab_line "LABEL=AppCryptex $APP_MOUNT apfs ro,nobrowse"

    if [ ! -f "$SAFARI_PLIST" ] && [ -n "$app_dev" ]; then
        /bin/echo "orin-desktop-prep: mounting AppCryptex ($app_dev) at $APP_MOUNT"
        /sbin/umount -f /Volumes/AppCryptex 2>/dev/null || /usr/sbin/diskutil unmount force /Volumes/AppCryptex 2>/dev/null || :
        /bin/mkdir -p "$APP_MOUNT"
        if ! /sbin/mount_apfs -o rdonly,nobrowse "$app_dev" "$APP_MOUNT"; then
            /bin/echo "orin-desktop-prep: mount_apfs failed for $app_dev"
            return 1
        fi
    fi
    return 0
}

clear_stale_icon_caches() {
    if [ ! -f "$BUNDLE_BIN" ]; then
        /bin/echo "orin-desktop-prep: bundle binary missing: $BUNDLE_BIN"
        return 0
    fi
    identity=$(/usr/bin/shasum -a 256 < "$BUNDLE_BIN" | /usr/bin/awk '{ print $1 }')
    if [ -z "$identity" ]; then
        return 0
    fi
    previous=""
    if [ -f "$STAMP_FILE" ]; then
        previous=$(/bin/cat "$STAMP_FILE" 2>/dev/null || :)
    fi
    if [ "$identity" = "$previous" ]; then
        return 0
    fi
    /bin/echo "orin-desktop-prep: bundle changed ($previous -> $identity), clearing icon caches"
    /bin/rm -rf /Library/Caches/com.apple.iconservices.store
    for sub in /private/var/folders/*/*; do
        [ -d "$sub/C" ] || continue
        /bin/rm -rf "$sub/C/com.apple.iconservices" \
                    "$sub/C/com.apple.iconservices.store" \
                    "$sub/C/com.apple.iconservicesagent" \
                    "$sub/C/com.apple.dock.iconcache" \
                    "$sub/C/com.apple.dock.helper"
    done
    /bin/mkdir -p "$STAMP_DIR"
    tmp_stamp="$STAMP_FILE.tmp.$$"
    /bin/echo "$identity" > "$tmp_stamp"
    /bin/mv -f "$tmp_stamp" "$STAMP_FILE"
    /usr/bin/pkill -TERM -x iconservicesd 2>/dev/null || :
    /usr/bin/pkill -TERM -x iconservicesagent 2>/dev/null || :
    /usr/bin/pkill -TERM -x com.apple.dock.extra 2>/dev/null || :
    /usr/bin/killall -TERM Dock 2>/dev/null || :
    /bin/echo "orin-desktop-prep: icon-cache-cleared" >/dev/console 2>/dev/null || :
}

clear_stale_gestalt_cache() {
    removed=0
    for f in \
        /private/var/containers/Shared/SystemGroup/systemgroup.com.apple.mobilegestaltcache/Library/Caches/com.apple.MobileGestalt.plist \
        /Library/Preferences/com.apple.MobileGestalt.plist; do
        if [ -e "$f" ]; then
            /bin/rm -f "$f" 2>/dev/null || :
            removed=1
        fi
    done
    if [ "$removed" -eq 1 ]; then
        /bin/echo "orin-desktop-prep: gestalt-cache-cleared" >/dev/console 2>/dev/null || :
    fi
    return 0
}

enable_sshd() {
    plist=/System/Library/LaunchDaemons/ssh.plist
    if [ ! -f "$plist" ]; then
        /bin/echo "orin-desktop-prep: sshd-missing" >/dev/console 2>/dev/null || :
        return 0
    fi
    /bin/launchctl enable system/com.openssh.sshd 2>/dev/null || :
    if /bin/launchctl print system/com.openssh.sshd >/dev/null 2>&1; then
        /bin/echo "orin-desktop-prep: sshd-already-loaded" >/dev/console 2>/dev/null || :
        return 0
    fi
    if /bin/launchctl bootstrap system "$plist" 2>/dev/null || \
       /bin/launchctl load -w "$plist" 2>/dev/null; then
        /bin/echo "orin-desktop-prep: sshd-enabled" >/dev/console 2>/dev/null || :
    else
        /bin/echo "orin-desktop-prep: sshd-enable-failed" >/dev/console 2>/dev/null || :
    fi
    return 0
}

if /usr/sbin/sysctl -n kern.bootargs 2>/dev/null | /usr/bin/grep -q 'ci-mps=0'; then
    /bin/launchctl setenv CI_ENABLE_MPS 0 2>/dev/null || :
else
    /bin/launchctl setenv CI_ENABLE_MPS 1 2>/dev/null || :
fi
for svc in com.apple.ReportMemoryException com.apple.WorkflowKit.BackgroundShortcutRunner com.apple.BackgroundShortcutRunner com.apple.siriactionsd; do
    /bin/launchctl disable "system/$svc" 2>/dev/null || :
    /bin/launchctl disable "user/501/$svc" 2>/dev/null || :
    /bin/launchctl disable "gui/501/$svc" 2>/dev/null || :
done
/bin/launchctl bootout system/com.apple.ReportMemoryException 2>/dev/null || :
/usr/bin/pkill -9 -x BackgroundShortcutRunner 2>/dev/null || :
ensure_app_cryptex || :
clear_stale_icon_caches || :
clear_stale_gestalt_cache || :
enable_sshd || :
/bin/echo "orin-desktop-prep: ready" >/dev/console 2>/dev/null || :

(
    i=0
    while [ "$i" -lt 25 ]; do
        if [ ! -f "$SAFARI_PLIST" ]; then
            ensure_app_cryptex || :
            /usr/bin/pkill -TERM -x iconservicesagent 2>/dev/null || :
            /usr/bin/killall -TERM Dock 2>/dev/null || :
        fi
        /bin/sleep 1
        i=$((i + 1))
    done
) &
"""


def load_codec():
    codec_path = Path(__file__).resolve().parents[2] / "UniXNU" / "scripts" / "addon-add-dir.py"
    if not codec_path.is_file():
        raise FileNotFoundError(f"addon codec not found: {codec_path}")
    spec = importlib.util.spec_from_file_location("addon_add_dir", codec_path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path, help="Input NGPUADD2 addon file")
    parser.add_argument("output", type=Path, help="Output NGPUADD2 addon file")
    args = parser.parse_args()

    if args.output.exists() or args.input.resolve() == args.output.resolve():
        parser.error("choose a new output file")

    codec = load_codec()
    files = codec.read(args.input)

    job = {
        "Label": "org.unixnu.orin-desktop-prep",
        "RunAtLoad": True,
        "ProgramArguments": ["/bin/sh", "/" + PREP_SCRIPT_REL],
        "StandardOutPath": PREP_LOG,
        "StandardErrorPath": PREP_LOG,
    }
    additions = [
        (PREP_SCRIPT_REL, 0o700, PREP_SCRIPT.encode()),
        (PREP_PLIST_REL, 0o644, plistlib.dumps(job)),
    ]
    names = {name for name, _, _ in additions}
    files = [entry for entry in files if entry[0] not in names] + additions

    os.umask(0o077)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    codec.write(args.output, files)
    assert [f[0] for f in codec.read(args.output)] == [f[0] for f in files]
    print(f"{args.output}: added Orin desktop prep ({len(files)} files)")


if __name__ == "__main__":
    main()
