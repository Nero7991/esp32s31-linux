#!/usr/bin/env python3
"""Write an ed25519 SSH host key in dropbear's format, plus its public line.

Usage: gen-hostkey.py <private key file> <public key file>

Does nothing when the private key file already exists, so the board keeps the
same host key across image builds. Keep the file out of the repository.
Dropbear's ed25519 key file is: string "ssh-ed25519", string (32-byte seed
followed by the 32-byte public key), each string with a 4-byte big-endian
length in front.
"""
import base64
import os
import struct
import sys

from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

priv_path, pub_path = sys.argv[1:3]
if os.path.exists(priv_path):
    sys.exit(0)


def s(b):
    return struct.pack(">I", len(b)) + b


key = Ed25519PrivateKey.generate()
seed = key.private_bytes(serialization.Encoding.Raw, serialization.PrivateFormat.Raw,
                         serialization.NoEncryption())
pub = key.public_key().public_bytes(serialization.Encoding.Raw, serialization.PublicFormat.Raw)
os.makedirs(os.path.dirname(os.path.abspath(priv_path)), exist_ok=True)
fd = os.open(priv_path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
os.write(fd, s(b"ssh-ed25519") + s(seed + pub))
os.close(fd)
with open(pub_path, "w") as f:
    f.write("ssh-ed25519 " + base64.b64encode(s(b"ssh-ed25519") + s(pub)).decode() + " s31\n")
