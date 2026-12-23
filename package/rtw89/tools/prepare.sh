#!/bin/bash
set -euo pipefail
# Lays out the generated include and source trees for Rtw89Wifi (RTL8852BE):
#   out/pinned, out/rtw89-src, out/mac80211, out/cfg80211, out/crypto,
#   out/cfg80211-native-protocol.c, out/cfg80211-native-events.c.
cd "$(dirname "$0")/.."
bash tools/pin-headers.sh
L=$PWD/deps/linux
R=$L/drivers/net/wireless/realtek/rtw89
O=out/rtw89-src
rm -rf "$O"; mkdir -p "$O"
for f in "$R"/*.c "$R"/*.h; do
  [ -e "$f" ] && ln -sf "$f" "$O/"
done
# Expose rtw89_8852be_driver_init/exit entrypoint from rtw8852be.c so nw_wifi.c
# can probe and tear down the driver cleanly without Linux module initcall sections.
rm -f "$O/rtw8852be.c"
python3 - "$R/rtw8852be.c" "$O/rtw8852be.c" <<'PY'
import sys
src, dst = sys.argv[1], sys.argv[2]
s = open(src).read()
needle = "module_pci_driver(rtw89_8852be_driver);"
assert needle in s, "rtw8852be.c missing module_pci_driver"
replacement = (
    "int rtw89_8852be_nw_init(void) { return pci_register_driver(&rtw89_8852be_driver); }\n"
    "void rtw89_8852be_nw_exit(void) { pci_unregister_driver(&rtw89_8852be_driver); }\n"
)
s = s.replace(needle, replacement, 1)
open(dst, "w").write(s)
PY
# Notify nw_wifi_hw_ready(hw) right after ieee80211_register_hw() succeeds in rtw89/core.c.
rm -f "$O/core.c"
python3 - "$R/core.c" "$O/core.c" <<'PY'
import sys
src, dst = sys.argv[1], sys.argv[2]
s = open(src).read()
needle = "\tret = ieee80211_register_hw(hw);"
assert needle in s, "rtw89/core.c missing ieee80211_register_hw"
hook = (
    "\tret = ieee80211_register_hw(hw);\n"
    "\tif (!ret) { extern void nw_wifi_hw_ready(struct ieee80211_hw *); nw_wifi_hw_ready(hw); }"
)
s = s.replace(needle, hook, 1)
open(dst, "w").write(s)
PY
python3 tools/prepare-mac80211.py
python3 tools/prepare-mac80211.py --subsystem cfg80211
python3 tools/prepare-crypto.py
python3 tools/prepare-cfg80211-native.py
python3 tools/prepare-cfg80211-events.py
