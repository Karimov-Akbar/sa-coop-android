"""
APK Signature Scheme v2 (RSA 2048, SHA-256) in plain Python, for tools/android_patch.py: a player's PC has no Java and
no crypto package, and signing in one pass needs no second copy of a 2.6 GB APK.

The key is a JSON file (n, e, d in hex) made on first use. Android installs an update of an app only when its key is
the same, so the key is kept: losing it means uninstalling the game (and its saves) before the next install.

Format: https://source.android.com/docs/security/features/apksigning/v2. Checked against apksigner verify.
"""
import hashlib
import json
import secrets
import struct
from pathlib import Path

CHUNK = 1 << 20
ALG_RSA_PKCS1_SHA256 = 0x0103
V2_BLOCK_ID = 0x7109871A
SHA256_DIGEST_INFO = bytes.fromhex("3031300d060960864801650304020105000420")


# ---- RSA ----

def _probable_prime(n, rounds=40):
    if n < 4:
        return n in (2, 3)
    for p in (2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37):
        if n % p == 0:
            return n == p
    d, s = n - 1, 0
    while d % 2 == 0:
        d //= 2
        s += 1
    for _ in range(rounds):
        x = pow(secrets.randbelow(n - 3) + 2, d, n)
        if x in (1, n - 1):
            continue
        for _ in range(s - 1):
            x = pow(x, 2, n)
            if x == n - 1:
                break
        else:
            return False
    return True


def _prime(bits):
    while True:
        p = secrets.randbits(bits) | (3 << (bits - 2)) | 1  # two top bits: the product has all its bits
        if _probable_prime(p):
            return p


def make_key(bits=2048):
    e = 65537
    while True:
        p, q = _prime(bits // 2), _prime(bits // 2)
        phi = (p - 1) * (q - 1)
        if p != q and phi % e:
            return {"n": p * q, "e": e, "d": pow(e, -1, phi)}


def load_or_make_key(path):
    path = Path(path)
    if path.exists():
        k = json.loads(path.read_text())
        return {name: int(k[name], 16) for name in ("n", "e", "d")}
    k = make_key()
    path.write_text(json.dumps({name: format(v, "x") for name, v in k.items()}))
    return k


def rsa_sign(key, data: bytes) -> bytes:
    size = (key["n"].bit_length() + 7) // 8
    t = SHA256_DIGEST_INFO + hashlib.sha256(data).digest()
    em = b"\x00\x01" + b"\xff" * (size - 3 - len(t)) + b"\x00" + t
    return pow(int.from_bytes(em, "big"), key["d"], key["n"]).to_bytes(size, "big")


# ---- DER ----

def _tlv(tag, body):
    n = len(body)
    if n < 0x80:
        size = bytes([n])
    else:
        raw = n.to_bytes((n.bit_length() + 7) // 8, "big")
        size = bytes([0x80 | len(raw)]) + raw
    return bytes([tag]) + size + body


def _int(v):
    raw = v.to_bytes(v.bit_length() // 8 + 1, "big")  # one more byte than needed: a positive number's sign bit stays 0
    while len(raw) > 1 and raw[0] == 0 and raw[1] < 0x80:
        raw = raw[1:]
    return _tlv(0x02, raw)


def _oid(dotted):
    parts = [int(x) for x in dotted.split(".")]
    body = bytes([parts[0] * 40 + parts[1]])
    for p in parts[2:]:
        chunk = [p & 0x7F]
        while p > 0x7F:
            p >>= 7
            chunk.insert(0, 0x80 | (p & 0x7F))
        body += bytes(chunk)
    return _tlv(0x06, body)


def _seq(*items):
    return _tlv(0x30, b"".join(items))


NULL = b"\x05\x00"
RSA_ENCRYPTION = _seq(_oid("1.2.840.113549.1.1.1"), NULL)
SHA256_WITH_RSA = _seq(_oid("1.2.840.113549.1.1.11"), NULL)


def public_key_der(key):
    rsa = _seq(_int(key["n"]), _int(key["e"]))
    return _seq(RSA_ENCRYPTION, _tlv(0x03, b"\x00" + rsa))


def certificate_der(key, name="SA-COOP"):
    who = _seq(_tlv(0x31, _seq(_oid("2.5.4.3"), _tlv(0x0C, name.encode()))))
    validity = _seq(_tlv(0x17, b"250101000000Z"), _tlv(0x18, b"21250101000000Z"))
    serial = int.from_bytes(hashlib.sha256(public_key_der(key)).digest()[:8], "big") >> 1
    tbs = _seq(_int(serial), SHA256_WITH_RSA, who, validity, who, public_key_der(key))
    return _seq(tbs, SHA256_WITH_RSA, _tlv(0x03, b"\x00" + rsa_sign(key, tbs)))


# ---- v2 block ----

class ChunkDigest:
    """SHA-256 of 1 MB chunks of the APK's three parts, fed as they are written."""

    def __init__(self):
        self.digests = []
        self.buf = bytearray()

    def _chunk(self, data):
        self.digests.append(hashlib.sha256(b"\xa5" + struct.pack("<I", len(data)) + data).digest())

    def update(self, data):
        self.buf += data
        while len(self.buf) >= CHUNK:
            self._chunk(bytes(self.buf[:CHUNK]))
            del self.buf[:CHUNK]

    def end_part(self):
        if self.buf:
            self._chunk(bytes(self.buf))
            self.buf.clear()

    def top(self):
        return hashlib.sha256(b"\x5a" + struct.pack("<I", len(self.digests)) + b"".join(self.digests)).digest()


def _lp(data: bytes) -> bytes:
    return struct.pack("<I", len(data)) + data


def signing_block(key, digest: bytes) -> bytes:
    """The APK Signing Block with one v2 signer over `digest` (ChunkDigest.top of entries, central directory and an
    end record whose central directory offset is where this block will start)."""
    cert = certificate_der(key)
    signed = _lp(_lp(struct.pack("<I", ALG_RSA_PKCS1_SHA256) + _lp(digest))) + _lp(_lp(cert)) + _lp(b"")
    signature = _lp(_lp(struct.pack("<I", ALG_RSA_PKCS1_SHA256) + _lp(rsa_sign(key, signed))))
    signer = _lp(signed) + signature + _lp(public_key_der(key))
    value = _lp(_lp(signer))
    pair = struct.pack("<QI", 4 + len(value), V2_BLOCK_ID) + value
    size = len(pair) + 8 + 16
    return struct.pack("<Q", size) + pair + struct.pack("<Q", size) + b"APK Sig Block 42"
