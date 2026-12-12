#!/usr/bin/env python3
"""Generate glue/supp/s31_supp_vectors.h: the test vectors of the payload's
supplicant self-test ("wpa selftest" in /proc/s31radio).

Two kinds of vectors:

1. Published ones, copied here as constants: PBKDF2 (IEEE 802.11i-2004 H.4.3
   and RFC 6070), PRF-SHA1 (IEEE 802.11i-2004 H.6.3, the RFC 2202 inputs),
   HMAC-SHA1 and HMAC-MD5 (RFC 2202 test case 2), AES-CMAC (RFC 4493
   example 2), AES key wrap (RFC 3394 4.1). This script recomputes each with
   Python's hashlib and the "cryptography" package and stops if one differs.

2. A WPA2-PSK handshake made up for this test, built here with code that
   shares nothing with the supplicant: the access point's messages 1/4 and 3/4
   and a group key message 1/2, and what a correct station must answer
   (2/4, 4/4, 2/2) and install (TK, two GTKs). The PMK is the published one
   for passphrase "ThisIsAPassword" and SSID "ThisIsASSID"; addresses, nonces
   and group keys are fixed made-up values.

Nothing in here is secret or belongs to a real network.

Usage: gen-supp-vectors.py [output.h]
"""
import hashlib
import hmac
import os
import struct
import sys

from cryptography.hazmat.primitives import cmac
from cryptography.hazmat.primitives.ciphers import algorithms
from cryptography.hazmat.primitives.keywrap import aes_key_unwrap, aes_key_wrap

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "glue", "supp", "s31_supp_vectors.h")


def hx(s):
    return bytes.fromhex(s.replace(" ", ""))


# ---------------------------------------------------------------- published

PBKDF2 = [
    # name, passphrase, salt, iterations, expected
    ("IEEE 802.11i H.4.3 #1", b"password", b"IEEE", 4096,
     hx("f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e")),
    ("IEEE 802.11i H.4.3 #2", b"ThisIsAPassword", b"ThisIsASSID", 4096,
     hx("0dc0d6eb90555ed6419756b9a15ec3e3209b63df707dd508d14581f8982721af")),
    ("IEEE 802.11i H.4.3 #3", b"a" * 32, b"Z" * 32, 4096,
     hx("becb93866bb8c3832cb777c2f559807c8c59afcb6eae734885001300a981cc62")),
    ("RFC 6070 #1", b"password", b"salt", 1,
     hx("0c60c80f961f0e71f3a9b524af6012062fe037a6")),
    ("RFC 6070 #2", b"password", b"salt", 2,
     hx("ea6c014dc72d6f8ccd1ed92ace1d41f0d8de8957")),
    ("RFC 6070 #3", b"password", b"salt", 4096,
     hx("4b007901b765489abead49d926f721d065a429c1")),
    ("RFC 6070 #5", b"passwordPASSWORDpassword", b"saltSALTsaltSALTsaltSALTsaltSALTsalt", 4096,
     hx("3d2eec4fe41c849b80c8d83662c0e44a8b291a964cf2f07038")),
]
for name, p, s, c, want in PBKDF2:
    assert hashlib.pbkdf2_hmac("sha1", p, s, c, len(want)) == want, name


def prf_sha1(key, label, data, n):
    out = b""
    i = 0
    while len(out) < n:
        out += hmac.new(key, label + b"\0" + data + bytes([i]), hashlib.sha1).digest()
        i += 1
    return out[:n]


PRF = [
    ("IEEE 802.11i H.6.3 #1", b"\x0b" * 20, b"prefix", b"Hi There",
     hx("bcd4c650b30b9684951829e0d75f9d54b862175ed9f00606e17d8da35402ffee"
        "75df78c3d31e0f889f012120c0862beb67753e7439ae242edb8373698356cf5a")),
    ("IEEE 802.11i H.6.3 #2", b"Jefe", b"prefix", b"what do ya want for nothing?",
     hx("51f4de5b33f249adf81aeb713a3c20f4fe631446fabdfa58244759ae58ef9009"
        "a99abf4eac2ca5fa87e692c440eb40023e7babb206d61de7b92f41529092b8fc")),
]
for name, k, label, d, want in PRF:
    assert prf_sha1(k, label, d, len(want)) == want, name

HMAC_KEY, HMAC_DATA = b"Jefe", b"what do ya want for nothing?"
HMAC_SHA1 = hx("effcdf6ae5eb2fa2d27416d5f184df9c259a7c79")
HMAC_MD5 = hx("750c783e6ab0b503eaa86e310a5db738")
assert hmac.new(HMAC_KEY, HMAC_DATA, hashlib.sha1).digest() == HMAC_SHA1
assert hmac.new(HMAC_KEY, HMAC_DATA, hashlib.md5).digest() == HMAC_MD5

CMAC_KEY = hx("2b7e151628aed2a6abf7158809cf4f3c")
CMAC_DATA = hx("6bc1bee22e409f96e93d7e117393172a")
CMAC_OUT = hx("070a16b46b4d4144f79bdd9dd04a287c")
c = cmac.CMAC(algorithms.AES(CMAC_KEY))
c.update(CMAC_DATA)
assert c.finalize() == CMAC_OUT

KW_KEK = hx("000102030405060708090a0b0c0d0e0f")
KW_PLAIN = hx("00112233445566778899aabbccddeeff")
KW_WRAPPED = hx("1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5")
assert aes_key_wrap(KW_KEK, KW_PLAIN) == KW_WRAPPED
assert aes_key_unwrap(KW_KEK, KW_WRAPPED) == KW_PLAIN

# ------------------------------------------------------- made-up handshake

HS_PASS, HS_SSID = b"ThisIsAPassword", b"ThisIsASSID"
PMK = hashlib.pbkdf2_hmac("sha1", HS_PASS, HS_SSID, 4096, 32)
AA = hx("020000000100")     # the simulated access point
SPA = hx("020000000200")    # the station
ANONCE = bytes(range(0x20, 0x40))
SNONCE = bytes(range(0x40, 0x60))
GNONCE = bytes(range(0x80, 0xa0))
GTK1 = bytes(range(0x60, 0x70))
GTK2 = bytes(range(0x70, 0x80))
RSC = hx("0100000000000000")
# WPA2-PSK, CCMP for both, no capabilities: what the access point announces.
AP_RSN_IE = hx("30140100000fac040100000fac040100000fac020000")
# What ESP-IDF's supplicant sends for that network with management frame
# protection off: the same suites, capability "extended key ID" (bit 13).
STA_RSN_IE = hx("30140100000fac040100000fac040100000fac020020")

ptk = prf_sha1(PMK, b"Pairwise key expansion",
               min(AA, SPA) + max(AA, SPA) + min(ANONCE, SNONCE) + max(ANONCE, SNONCE), 48)
KCK, KEK, TK = ptk[0:16], ptk[16:32], ptk[32:48]


def eapol_key(version, key_info, key_len, replay, nonce, rsc, data, kck):
    """An EAPOL-Key frame (802.1X header included), MIC with HMAC-SHA1 if kck."""
    body = struct.pack(">BHHQ", 2, key_info, key_len, replay) + nonce + bytes(16) + rsc + bytes(8)
    frame = struct.pack(">BBH", version, 3, len(body) + 16 + 2 + len(data))
    head = frame + body
    tail = struct.pack(">H", len(data)) + data
    mic = bytes(16)
    if kck:
        mic = hmac.new(kck, head + mic + tail, hashlib.sha1).digest()[:16]
    return head + mic + tail


def kde_gtk(keyid, gtk):
    return bytes([0xdd, 6 + len(gtk)]) + hx("000fac01") + bytes([keyid, 0]) + gtk


def wrap(kek, plain):
    if len(plain) % 8:
        plain += b"\xdd"
        plain += bytes(-len(plain) % 8)
    return aes_key_wrap(kek, plain)


def eth(dst, src, payload):
    return dst + src + b"\x88\x8e" + payload


# key info bits: version 2 (HMAC-SHA1, AES wrap), pairwise 0x8, install 0x40,
# ack 0x80, mic 0x100, secure 0x200, encrypted key data 0x1000.
M1 = eapol_key(2, 0x008a, 16, 1, ANONCE, bytes(8), b"", None)
M2 = eth(AA, SPA, eapol_key(1, 0x010a, 0, 1, SNONCE, bytes(8), STA_RSN_IE, KCK))
M3 = eapol_key(2, 0x13ca, 16, 2, ANONCE, RSC, wrap(KEK, AP_RSN_IE + kde_gtk(1, GTK1)), KCK)
M3_BADMIC = bytearray(M3)
M3_BADMIC[4 + 77 + 15] ^= 0x01          # last byte of the MIC
M3_BADMIC = bytes(M3_BADMIC)
# The same message from an access point that was given another passphrase.
WRONG_PMK = hashlib.pbkdf2_hmac("sha1", b"password", HS_SSID, 4096, 32)
wptk = prf_sha1(WRONG_PMK, b"Pairwise key expansion",
                min(AA, SPA) + max(AA, SPA) + min(ANONCE, SNONCE) + max(ANONCE, SNONCE), 48)
M3_WRONGKEY = eapol_key(2, 0x13ca, 16, 2, ANONCE, RSC,
                        wrap(wptk[16:32], AP_RSN_IE + kde_gtk(1, GTK1)), wptk[0:16])
M4 = eth(AA, SPA, eapol_key(1, 0x030a, 0, 2, bytes(32), bytes(8), b"", KCK))
G1 = eapol_key(2, 0x1382, 16, 3, GNONCE, RSC, wrap(KEK, kde_gtk(2, GTK2)), KCK)
G2 = eth(AA, SPA, eapol_key(1, 0x0302, 0, 3, bytes(32), bytes(8), b"", KCK))


def carr(name, data, comment=None):
    lines = []
    if comment:
        lines.append("/* %s */" % comment)
    lines.append("static const uint8_t %s[%d] = {" % (name, len(data)))
    for i in range(0, len(data), 12):
        lines.append("\t" + " ".join("0x%02x," % b for b in data[i:i + 12]))
    lines.append("};")
    return "\n".join(lines)


out = ["""/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Test vectors of the supplicant self-test. Generated by
 * tools/radio-payload/gen-supp-vectors.py; do not edit. Published vectors
 * (IEEE 802.11i-2004 Annex H, RFC 2202, RFC 3394, RFC 4493, RFC 6070) and a
 * made-up WPA2-PSK handshake computed with Python's hashlib and the
 * "cryptography" package. No real network, address or key is in here.
 */
#ifndef S31_SUPP_VECTORS_H
#define S31_SUPP_VECTORS_H

#include <stdint.h>

struct s31v_pbkdf2 {
	const char *name, *pass, *salt;
	uint16_t iterations, len;
	uint8_t out[32];
};

static const struct s31v_pbkdf2 s31v_pbkdf2[] = {"""]
for name, p, s, c_, want in PBKDF2:
    out.append('\t{ "%s", "%s", "%s", %d, %d,\n\t  { %s } },' % (
        name, p.decode(), s.decode(), c_, len(want), " ".join("0x%02x," % b for b in want)))
out.append("};\n")
out.append("""struct s31v_prf {
	const char *name, *key, *label, *data;
	uint8_t out[64];
};

static const struct s31v_prf s31v_prf[] = {""")
for name, k, label, d, want in PRF:
    out.append('\t{ "%s", "%s", "%s", "%s",\n\t  { %s } },' % (
        name, "".join("\\x%02x" % b for b in k), label.decode(), d.decode(),
        " ".join("0x%02x," % b for b in want)))
out.append("};\n")
out.append('#define S31V_HMAC_KEY\t"%s"\n#define S31V_HMAC_DATA\t"%s"' % (HMAC_KEY.decode(), HMAC_DATA.decode()))
for name, data, comment in [
    ("s31v_hmac_sha1", HMAC_SHA1, "RFC 2202, HMAC-SHA1 test case 2"),
    ("s31v_hmac_md5", HMAC_MD5, "RFC 2202, HMAC-MD5 test case 2"),
    ("s31v_cmac_key", CMAC_KEY, "RFC 4493, example 2"),
    ("s31v_cmac_data", CMAC_DATA, None),
    ("s31v_cmac_out", CMAC_OUT, None),
    ("s31v_kw_kek", KW_KEK, "RFC 3394, 4.1: 128 bits of key data, 128-bit KEK"),
    ("s31v_kw_plain", KW_PLAIN, None),
    ("s31v_kw_wrapped", KW_WRAPPED, None),
    ("s31v_hs_pmk", PMK, "The made-up handshake. PMK of the passphrase and SSID below (H.4.3 #2)"),
    ("s31v_hs_aa", AA, "access point address"),
    ("s31v_hs_spa", SPA, "station address"),
    ("s31v_hs_anonce", ANONCE, None),
    ("s31v_hs_snonce", SNONCE, None),
    ("s31v_hs_ap_rsn_ie", AP_RSN_IE, "RSN element of the access point: WPA2-PSK, CCMP"),
    ("s31v_hs_kck", KCK, "PTK = PRF-384(PMK, \"Pairwise key expansion\", addresses, nonces)"),
    ("s31v_hs_kek", KEK, None),
    ("s31v_hs_tk", TK, None),
    ("s31v_hs_gtk1", GTK1, "group key of message 3/4, key index 1"),
    ("s31v_hs_gtk2", GTK2, "group key of the rekey, key index 2"),
    ("s31v_hs_m1", M1, "message 1/4, from the access point (802.1X header on)"),
    ("s31v_hs_m2", M2, "message 2/4, what the station must send (Ethernet header on)"),
    ("s31v_hs_m3", M3, "message 3/4"),
    ("s31v_hs_m3_badmic", M3_BADMIC, "message 3/4 with one MIC bit flipped"),
    ("s31v_hs_m3_wrongkey", M3_WRONGKEY, "message 3/4 from an access point with another passphrase"),
    ("s31v_hs_m4", M4, "message 4/4, what the station must send"),
    ("s31v_hs_g1", G1, "group key message 1/2"),
    ("s31v_hs_g2", G2, "group key message 2/2, what the station must send"),
]:
    out.append(carr(name, data, comment))
    out.append("")
out.append('#define S31V_HS_PASS\t"%s"\n#define S31V_HS_SSID\t"%s"\n' % (HS_PASS.decode(), HS_SSID.decode()))
out.append("#endif")
os.makedirs(os.path.dirname(OUT), exist_ok=True)
with open(OUT, "w") as f:
    f.write("\n".join(out) + "\n")
print("wrote %s: kck %s kek %s tk %s" % (OUT, KCK.hex(), KEK.hex(), TK.hex()))
