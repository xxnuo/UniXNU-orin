#!/usr/bin/env python3
"""Thin wrapper forwarding to package/rtw89/build-orin-wifi.py."""
import os, sys
from pathlib import Path
target = Path(__file__).resolve().parents[1] / 'kits/orin/rtw89/build-orin-wifi.py'
if not target.is_file():
    target = Path(__file__).resolve().parents[1] / 'package/rtw89/build-orin-wifi.py'
os.execv(sys.executable, [sys.executable, str(target), *sys.argv[1:]])
