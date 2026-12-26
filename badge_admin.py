#!/usr/bin/env python3
# Convenience copy for the repository owner: download this file from
# the main branch, run `python badge_admin.py genkey` once locally.
# The canonical copy used by the build lives in desktop-plugins/
# inside the source tree (features.patch.gz).
"""Issue and manage signed BetterGram badges (supporter / admin / verified).

The owner generates an RSA-2048 keypair once:

    python badge_admin.py genkey

It writes bettergram_badges.key (keep it secret, never commit it) and
prints the public modulus. Send the printed hex modulus to the client
maintainer to embed in the client (bettergram_badges.cpp).

Issue a badge (validity in days, 0 = unlimited):

    python badge_admin.py issue --uid 123456789 --level supporter --days 365

Revoke and list:

    python badge_admin.py revoke --uid 123456789 --level admin
    python badge_admin.py list

The registry file (default badges.json, committed to the badges
folder of the public repository) holds one RSA signature per entry
over "BetterGramBadge|<uid>|<level>|<exp>". Clients verify the
signature with the embedded public key, so entries cannot be forged
or altered without the private key.
"""

import argparse
import base64
import hashlib
import hmac
import json
import secrets
import sys
import time

LEVELS = ("supporter", "admin", "verified")
DIGEST_INFO_PREFIX = bytes.fromhex(
    "3031300d060960864801650304020105000420")
MESSAGE_TEMPLATE = "BetterGramBadge|{uid}|{level}|{exp}"


def _small_primes(limit=1000):
    sieve = bytearray(b"\x01") * (limit + 1)
    sieve[0:2] = b"\x00\x00"
    for i in range(2, int(limit ** 0.5) + 1):
        if sieve[i]:
            sieve[i * i::i] = b"\x00" * len(sieve[i * i::i])
    return [i for i, is_p in enumerate(sieve) if is_p]


_SMALL_PRIMES = _small_primes()


def _is_probable_prime(n, rounds=16):
    if n < 2:
        return False
    for p in _SMALL_PRIMES:
        if n % p == 0:
            return n == p
    d = n - 1
    r = 0
    while d % 2 == 0:
        d //= 2
        r += 1
    for _ in range(rounds):
        a = secrets.randbelow(n - 3) + 2
        x = pow(a, d, n)
        if x in (1, n - 1):
            continue
        for _ in range(r - 1):
            x = x * x % n
            if x == n - 1:
                break
        else:
            return False
    return True


def _gen_prime(bits, e):
    while True:
        candidate = secrets.randbits(bits) | (1 << (bits - 1)) | 1
        if candidate % e == 1:
            continue
        if _is_probable_prime(candidate):
            return candidate


def gen_key(bits=2048, e=65537):
    p = _gen_prime(bits // 2, e)
    q = _gen_prime(bits - bits // 2, e)
    while q == p:
        q = _gen_prime(bits - bits // 2, e)
    n = p * q
    phi = (p - 1) * (q - 1)
    d = pow(e, -1, phi)
    return {"v": 1, "n": format(n, "x"), "e": e, "d": format(d, "x")}


def _emsa_encode(message, k):
    digest = DIGEST_INFO_PREFIX + hashlib.sha256(message).digest()
    if k < len(digest) + 11:
        raise ValueError("Key too small")
    return b"\x00\x01" + b"\xff" * (k - len(digest) - 3) + b"\x00" + digest


def badge_message(uid, level, exp):
    return MESSAGE_TEMPLATE.format(uid=uid, level=level, exp=exp).encode()


def sign_entry(uid, level, exp, key):
    n = int(key["n"], 16)
    d = int(key["d"], 16)
    k = (n.bit_length() + 7) // 8
    em = _emsa_encode(badge_message(uid, level, exp), k)
    sig = pow(int.from_bytes(em, "big"), d, n).to_bytes(k, "big")
    return {
        "uid": int(uid),
        "level": level,
        "exp": int(exp),
        "sig": base64.b64encode(sig).decode(),
    }


def verify_entry(entry, n, e=65537):
    try:
        uid = int(entry["uid"])
        level = str(entry["level"])
        exp = int(entry["exp"])
        sig = base64.b64decode(str(entry["sig"]), validate=True)
    except Exception:
        return False
    if level not in LEVELS:
        return False
    k = (n.bit_length() + 7) // 8
    if len(sig) != k:
        return False
    m = pow(int.from_bytes(sig, "big"), e, n).to_bytes(k, "big")
    expected = _emsa_encode(badge_message(uid, level, exp), k)
    return hmac.compare_digest(m, expected)


def load_key(path):
    with open(path, "r", encoding="utf-8") as f:
        return json.load(f)


def load_registry(path):
    try:
        with open(path, "r", encoding="utf-8") as f:
            data = json.load(f)
        if isinstance(data, dict) and isinstance(data.get("badges"), list):
            return data
    except (OSError, ValueError):
        pass
    return {"v": 1, "badges": []}


def save_registry(path, data):
    data["badges"] = sorted(
        data["badges"],
        key=lambda item: (int(item["uid"]), str(item.get("level", ""))))
    with open(path, "w", encoding="utf-8") as f:
        json.dump(data, f, indent=2, ensure_ascii=False)
        f.write("\n")


def cmd_genkey(args):
    key = gen_key()
    with open(args.key, "w", encoding="utf-8") as f:
        json.dump(key, f, indent=2)
        f.write("\n")
    print("Private key written to:", args.key)
    print("KEEP IT SECRET. Never commit it to the repository.")
    print()
    print("Public modulus (send this hex to embed into the client):")
    print(key["n"])
    print()
    print("kModulusHex = \"" + key["n"] + "\"")
    return 0


def cmd_issue(args):
    if args.level not in LEVELS:
        print("Unknown level:", args.level, file=sys.stderr)
        return 2
    key = load_key(args.key)
    exp = 0 if args.days == 0 else int(time.time()) + args.days * 86400
    entry = sign_entry(args.uid, args.level, exp, key)
    registry = load_registry(args.file)
    registry["badges"] = [
        item for item in registry["badges"]
        if int(item.get("uid", -1)) != args.uid
        or item.get("level") != args.level]
    registry["badges"].append(entry)
    save_registry(args.file, registry)
    print("Issued", args.level, "badge for", args.uid,
          "expires:", exp if exp else "never")
    return 0


def cmd_revoke(args):
    registry = load_registry(args.file)
    before = len(registry["badges"])
    registry["badges"] = [
        item for item in registry["badges"]
        if int(item.get("uid", -1)) != args.uid
        or (args.level and item.get("level") != args.level)]
    save_registry(args.file, registry)
    print("Removed", before - len(registry["badges"]), "entr(ies) for", args.uid)
    return 0


def cmd_list(args):
    registry = load_registry(args.file)
    key = load_key(args.key) if args.key else None
    n = int(key["n"], 16) if key else None
    now = int(time.time())
    if not registry["badges"]:
        print("(no badges issued)")
        return 0
    for entry in registry["badges"]:
        exp = int(entry.get("exp", 0))
        state = "expired" if exp and exp <= now else "active"
        check = ""
        if n is not None:
            valid = verify_entry(entry, n, int(key.get("e", 65537)))
            check = " signature=OK" if valid else " signature=INVALID"
        print(entry.get("uid"), entry.get("level"),
              "exp=" + (str(exp) if exp else "never"), state + check)
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = parser.add_subparsers(dest="command", required=True)

    p = sub.add_parser("genkey")
    p.add_argument("--key", default="bettergram_badges.key")
    p.set_defaults(func=cmd_genkey)

    p = sub.add_parser("issue")
    p.add_argument("--key", default="bettergram_badges.key")
    p.add_argument("--file", default="badges.json")
    p.add_argument("--uid", type=int, required=True)
    p.add_argument("--level", choices=LEVELS, required=True)
    p.add_argument("--days", type=int, default=365)
    p.set_defaults(func=cmd_issue)

    p = sub.add_parser("revoke")
    p.add_argument("--file", default="badges.json")
    p.add_argument("--uid", type=int, required=True)
    p.add_argument("--level", choices=LEVELS, default=None,
                   help="revoke only this level (default: all levels)")
    p.set_defaults(func=cmd_revoke)

    p = sub.add_parser("list")
    p.add_argument("--key", default=None)
    p.add_argument("--file", default="badges.json")
    p.set_defaults(func=cmd_list)

    args = parser.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
