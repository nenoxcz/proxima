#!/usr/bin/env python3
"""sbkeys.py - this machine's UEFI Secure Boot keys (stage 48, Lock Hop).

    python3 tools/sbkeys.py keys/sb
    python3 tools/sbkeys.py keys/sb --vars OVMF_VARS.fd OUT.fd
        (also: firmware variables for QEMU's OVMF with these keys enrolled
        and Secure Boot on, by virt-fw-vars from virt-firmware)

Makes, once, three RSA-2048 key pairs with self-signed certificates, the
same chain every UEFI firmware uses:

    PK   platform key: whoever holds it decides who may change KEK
    KEK  key exchange key: may change db
    db   signature database key: signs the boot loader (and Limine)

and the files a firmware setup screen or a key tool takes to enroll them:

    <name>.crt  PEM certificate (sbsign, virt-fw-vars)
    <name>.cer  DER certificate ("enroll from file" on most PCs)
    <name>.esl  EFI_SIGNATURE_LIST holding the certificate
    <name>.auth time-based authenticated variable, when efitools'
                sign-efi-sig-list is there (PK.auth by PK, KEK.auth by PK,
                db.auth by KEK): for setting the keys from setup mode

Private keys stay in this folder (keys/ is not in git). Needs openssl.
Existing keys are kept, only missing files are made again.
"""
import os
import shutil
import subprocess
import sys
import uuid

NAMES = (("PK", "Proxima platform key"), ("KEK", "Proxima key exchange key"), ("db", "Proxima boot signing key"))
X509_GUID = uuid.UUID("a5c059a1-94e4-4aa7-87b5-ab155c2bf072")   # EFI_CERT_X509_GUID


def run(*args):
    r = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if r.returncode:
        sys.stderr.write(r.stdout.decode(errors="replace"))
        sys.exit("sbkeys: " + args[0] + " failed")


def esl(owner, der):
    # EFI_SIGNATURE_LIST: type, list size, header size 0, signature size,
    # then one EFI_SIGNATURE_DATA (owner GUID + certificate)
    sig_size = 16 + len(der)
    total = 28 + sig_size
    return (X509_GUID.bytes_le + total.to_bytes(4, "little") + (0).to_bytes(4, "little") +
            sig_size.to_bytes(4, "little") + owner.bytes_le + der)


def main():
    if len(sys.argv) not in (2, 5) or (len(sys.argv) == 5 and sys.argv[2] != "--vars"):
        sys.exit("usage: sbkeys.py DIR [--vars OVMF_VARS.fd OUT.fd]")
    d = sys.argv[1]
    os.makedirs(d, exist_ok=True)
    try:
        os.chmod(d, 0o700)
    except OSError:
        pass
    gpath = os.path.join(d, "owner.guid")
    if not os.path.exists(gpath):
        with open(gpath, "w") as f:
            f.write(str(uuid.uuid4()) + "\n")
    owner = uuid.UUID(open(gpath).read().strip())
    for name, cn in NAMES:
        key = os.path.join(d, name + ".key")
        crt = os.path.join(d, name + ".crt")
        if not os.path.exists(key) or not os.path.exists(crt):
            run("openssl", "req", "-new", "-x509", "-newkey", "rsa:2048", "-nodes", "-sha256",
                "-days", "7300", "-subj", "/CN=" + cn + "/", "-keyout", key, "-out", crt)
            try:
                os.chmod(key, 0o600)
            except OSError:
                pass
        cer = os.path.join(d, name + ".cer")
        run("openssl", "x509", "-in", crt, "-outform", "DER", "-out", cer)
        with open(cer, "rb") as f:
            der = f.read()
        with open(os.path.join(d, name + ".esl"), "wb") as f:
            f.write(esl(owner, der))
    # Authenticated variables for setup mode (efitools, when it is there)
    tool = shutil.which("sign-efi-sig-list")
    if tool:
        signer = {"PK": "PK", "KEK": "PK", "db": "KEK"}
        for name, _ in NAMES:
            s = signer[name]
            run(tool, "-g", str(owner), "-k", os.path.join(d, s + ".key"), "-c", os.path.join(d, s + ".crt"),
                name, os.path.join(d, name + ".esl"), os.path.join(d, name + ".auth"))
    print("[sbkeys] Secure Boot keys in " + d + ("" if tool else " (no .auth files: efitools not installed)"))
    if len(sys.argv) == 5:
        g = str(owner)
        run("virt-fw-vars", "-i", sys.argv[3], "-o", sys.argv[4],
            "--set-pk", g, os.path.join(d, "PK.crt"), "--add-kek", g, os.path.join(d, "KEK.crt"),
            "--add-db", g, os.path.join(d, "db.crt"), "--secure-boot")
        print("[sbkeys] " + sys.argv[4] + ": OVMF variables with these keys, Secure Boot on")


if __name__ == "__main__":
    main()
