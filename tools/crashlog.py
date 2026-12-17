#!/usr/bin/env python3
"""Record a power-cut test run for tools/crashcheck.py (Order Hop, stage 39).

Boots a copy of IMG in QEMU without a screen (the shell is on the serial
port), with QEMU's blklogwrites driver logging every disk write and cache
flush, runs PROGRAM (ccrash.elf by default) and stops QEMU without shutting
down. Then checks the log:

  tools/crashlog.py proxima.img /tmp/crash [--smp 1] [--program ccrash.elf]
                    [--ovmf ovmf.fd] [--secs 40]
  tools/crashcheck.py /tmp/crash/base.img /tmp/crash/w.log --skip $(cat /tmp/crash/boot.n)

boot.n is the number of log entries written before PROGRAM started (the
firmware and the boot write to the disk too); crashcheck treats them as
already on the disk.
"""
import os, shutil, struct, subprocess, sys, threading, time


def log_entries(path):
    """How many complete entries a blklogwrites log holds so far"""
    d = open(path, "rb").read()
    off, n = 512, 0
    while off + 32 <= len(d):
        sec, ns, flags, dl = struct.unpack_from("<QQQQ", d, off)
        if off + 512 + ns * 512 > len(d) or (ns == 0 and flags == 0) or ns > 1 << 20:
            break
        off += 512 + ns * 512
        n += 1
    return n


def main():
    a = sys.argv[1:]
    if len(a) < 2:
        sys.exit(__doc__)
    img, out = a[0], a[1]
    opt = dict(zip(a[2::2], a[3::2]))
    prog = opt.get("--program", "ccrash.elf")
    secs = float(opt.get("--secs", 40))
    os.makedirs(out, exist_ok=True)
    shutil.copyfile(img, os.path.join(out, "base.img"))
    shutil.copyfile(img, os.path.join(out, "run.img"))
    shutil.copyfile(opt.get("--ovmf", "ovmf.fd"), os.path.join(out, "ovmf.fd"))   # writable: OVMF saves variables
    wlog = os.path.join(out, "w.log")
    open(wlog, "wb").close()
    cmd = ["qemu-system-x86_64", "-M", "q35", "-m", opt.get("--mem", "512M"), "-smp", opt.get("--smp", "1"),
           "-drive", "if=pflash,format=raw,file=" + os.path.join(out, "ovmf.fd"),
           "-drive", "if=ide,driver=blklogwrites,file.driver=file,file.filename=%s,log.driver=file,log.filename=%s"
           % (os.path.join(out, "run.img"), wlog),
           "-display", "none", "-vga", "none", "-serial", "stdio", "-no-reboot",
           "-netdev", "user,id=n0", "-device", "e1000,netdev=n0"]
    q = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    text = bytearray()
    last = [time.time()]

    def reader():
        while True:
            b = q.stdout.read1(4096) if hasattr(q.stdout, "read1") else q.stdout.read(1)
            if not b:
                return
            text.extend(b)
            last[0] = time.time()

    threading.Thread(target=reader, daemon=True).start()
    t0 = time.time()
    # booted: output started and then went quiet for 3 s
    while time.time() - t0 < 120 and not (text and time.time() - last[0] > 3):
        time.sleep(0.2)
    n = log_entries(wlog)
    with open(os.path.join(out, "boot.n"), "w") as f:
        f.write("%d\n" % n)
    q.stdin.write(("run %s\r" % prog).encode())
    q.stdin.flush()
    t1 = time.time()
    while time.time() - t1 < secs and b"CCRASH done" not in text:
        time.sleep(0.2)
    q.kill()                              # the power cut: no sync, no shutdown
    q.wait()
    with open(os.path.join(out, "serial.log"), "wb") as f:
        f.write(text)
    done = [l for l in text.decode("latin-1").splitlines() if "CCRASH" in l]
    print("boot entries %d, log entries %d, %s" % (n, log_entries(wlog), done[-1] if done else "no CCRASH line"))
    return 0 if done else 1


if __name__ == "__main__":
    sys.exit(main())
