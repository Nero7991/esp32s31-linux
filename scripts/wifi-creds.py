#!/usr/bin/env python3
"""Store Wi-Fi credentials for the radio image, outside the repository.

Usage: wifi-creds.py [--remove]

Asks for the network name and the WPA2 passphrase (not shown), derives the
256-bit PSK (PBKDF2-HMAC-SHA1, 4096 rounds, as WPA2 does) and writes
out/wifi/wifi.conf (gitignored, mode 600) with the name and the PSK. The
passphrase itself is not stored. board/radio/post-build.sh copies the file
into the image as /etc/s31wifi.conf, where s31wifi joins the network at boot.
The PSK is as good as the passphrase for joining this one network: anyone who
can read the board's flash can read it.
"""
import getpass
import hashlib
import os
import sys

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
path = os.path.join(root, "out", "wifi", "wifi.conf")
if "--remove" in sys.argv:
    if os.path.exists(path):
        os.remove(path)
    print("removed; rebuild the image to take it out of the board")
    sys.exit(0)
ssid = input("Network name: ").strip()
pw = getpass.getpass("WPA2 passphrase (not shown): ")
if not 1 <= len(ssid.encode()) <= 32 or not 8 <= len(pw) <= 63:
    sys.exit("a name has 1 to 32 bytes, a passphrase 8 to 63 characters")
psk = hashlib.pbkdf2_hmac("sha1", pw.encode(), ssid.encode(), 4096, 32).hex()
del pw
os.makedirs(os.path.dirname(path), exist_ok=True)
fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
os.write(fd, f"ssid={ssid}\npsk={psk}\n".encode())
os.close(fd)
print(f"wrote {path}; rebuild and flash the root filesystem to use it")
