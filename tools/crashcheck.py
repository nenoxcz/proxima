#!/usr/bin/env python3
"""Power-cut check for the FAT32 writer (Order Hop, stage 39).

QEMU's blklogwrites driver logs every write and every cache flush the guest
sends to the disk, in order. A disk with a write cache may lose, after a power
cut, any write that no completed FLUSH covered yet, in any combination, and
keeps everything before the last FLUSH. So the states a power cut can leave
are: the base image, plus every write before some FLUSH, plus any subset of
the writes after it (the next "group"). This tool builds many of those states
(each whole group, each in-order prefix, each one dropped, random subsets,
every subset when the group is small) and checks each with fsck.fat -n and
with the files' own checksums (user/libc/ccrash.c writes them).

Allowed after a cut: lost clusters (space that no entry uses yet or any more),
a stale free-cluster count, orphaned long-name parts and the two FAT copies
differing (then the second copy is checked too). Anything else fsck reports,
or a PXCK file whose checksum is wrong, is a failure.

usage: crashcheck.py BASE.img W.log [--skip N] [--offset 1048576] [--samples 40] [--seed 1] [--jobs N] [--show N]
       (BASE.img: the whole disk image before the logged boot; --skip: the
       first N log entries, written while booting, firmware writes included,
       count as already on the disk)
"""
import hashlib, multiprocessing, os, random, re, struct, subprocess, sys, tempfile

LOG_FLUSH, LOG_FUA, LOG_DISCARD, LOG_MARK = 1, 2, 4, 8
MAGIC = 0x6a736677736872

ALLOWED = [
    re.compile(r"^fsck\.fat "),
    re.compile(r"^Label in boot sector is"),
    re.compile(r"^\s+Auto-removing label from boot sector"),
    re.compile(r"^Reclaimed \d+ unused clusters? \(\d+ bytes\)"),
    re.compile(r"^Free cluster summary"),
    re.compile(r"^Leaving filesystem unchanged"),
    re.compile(r"^\S+: \d+ files, \d+/\d+ clusters"),
    re.compile(r"^$"),
]
ORPHAN = re.compile(r"[Oo]rphan(ed)? long file name")
FATDIFF = re.compile(r"FATs differ")


def parse_log(path):
    d = open(path, "rb").read()
    magic, ver, nr, ss = struct.unpack_from("<QQQI", d, 0)
    if magic != MAGIC:
        sys.exit("not a blklogwrites log")
    off, out = ss, []
    for _ in range(nr):
        sec, ns, flags, _dl = struct.unpack_from("<QQQQ", d, off)
        data = d[off + ss: off + ss + ns * ss]
        out.append((sec * ss // 512, ns * ss // 512, flags, data))
        off += ss + ns * ss
    return out


def groups(entries):
    """Writes split at each FLUSH: [(writes before the 1st flush), ...]"""
    gs, cur = [], []
    for sec, ns, flags, data in entries:
        if flags & LOG_DISCARD or flags & LOG_MARK:
            continue
        if ns:
            cur.append((sec, ns, data))
            if flags & LOG_FUA:          # durable on its own: a group by itself
                gs.append(cur); cur = []
        if flags & LOG_FLUSH:
            gs.append(cur); cur = []
    gs.append(cur)
    return gs


def units(group, meta_lo, meta_hi):
    """Pieces that may persist on their own: one sector for FAT writes and for
    small writes (directories and small files), a whole command otherwise"""
    out = []
    for sec, ns, data in group:
        if ns <= 8 or (sec < meta_hi and sec + ns > meta_lo):
            for k in range(ns):
                out.append((sec + k, data[k * 512:(k + 1) * 512]))
        else:
            out.append((sec, data))
    return out


def subsets(n, rng, samples):
    if n == 0:
        return [[]]
    if n <= 8:
        return [[i for i in range(n) if m >> i & 1] for m in range(1 << n)]
    s = [list(range(n)), []]
    step = max(1, n // 24)
    s += [list(range(k)) for k in range(step, n, step)]                    # in-order prefixes
    drops = range(n) if n <= 40 else rng.sample(range(n), 40)
    s += [[i for i in range(n) if i != j] for j in drops]                 # one lost
    s += [[i for i in range(n) if rng.random() < p] for p in (0.5, 0.2, 0.8) for _ in range(samples)]
    return s


def fsck(path):
    r = subprocess.run(["fsck.fat", "-n", path], capture_output=True, text=True)
    bad, notes = [], set()
    for line in (r.stdout + r.stderr).splitlines():
        if any(p.search(line) for p in ALLOWED):
            if line.startswith("Reclaimed"):
                notes.add("lost clusters")
            continue
        if ORPHAN.search(line):
            notes.add("orphan long name"); continue
        if FATDIFF.search(line):
            notes.add("FAT copies differ"); continue
        if re.match(r"^\s+(\d\)|\[)", line) or "Using first FAT" in line or line.strip().startswith("Leave"):
            continue
        bad.append(line)
    return bad, notes


def bpb(img, off):
    b = img[off:off + 512]
    bps, spc, res, nf = struct.unpack_from("<HBHB", b, 11)
    fsz = struct.unpack_from("<I", b, 36)[0]
    return bps, spc, res, nf, fsz


_SEEN = {}


def pxck_ok(d):
    k = hashlib.sha1(d).digest()
    r = _SEEN.get(k)
    if r is None:
        ln, seed, sm = struct.unpack_from("<III", d, 4)
        h = 2166136261
        for ch in d[16:]:
            h = ((h ^ ch) * 16777619) & 0xFFFFFFFF
        r = _SEEN[k] = ln == len(d) and h == sm
    return r


def check_tree(p):
    """Every folder's "." must point at itself and ".." at its parent (0 for
    the root), which fsck.fat does not look at, and every PXCK file must
    carry its own checksum"""
    bps, spc, res, nf, fsz = bpb(p, 0)
    root = struct.unpack_from("<I", p, 44)[0]
    fat = res * bps
    data = (res + nf * fsz) * bps
    csz = spc * bps
    ncl = (len(p) - data) // csz + 2

    def chain(c):
        out, seen = [], set()
        while 2 <= c < ncl and c not in seen and len(out) < 65536:
            seen.add(c); out.append(c)
            c = struct.unpack_from("<I", p, fat + c * 4)[0] & 0x0FFFFFFF
        return out

    def entries(c):
        for cl in chain(c):
            base = data + (cl - 2) * csz
            for o in range(base, base + csz, 32):
                e = p[o:o + 32]
                if e[0] == 0:
                    return
                if e[0] == 0xE5 or e[11] == 0x0F or e[11] & 0x08:
                    continue
                yield e

    bad, todo, seen = [], [(root, 0, "/")], set()
    while todo:
        c, parent, path = todo.pop()
        if c in seen:
            continue
        seen.add(c)
        for e in entries(c):
            nm = e[:11]
            cl = struct.unpack_from("<H", e, 20)[0] << 16 | struct.unpack_from("<H", e, 26)[0]
            if not e[11] & 0x10:
                size = struct.unpack_from("<I", e, 28)[0]
                if size < 16 or not 2 <= cl < ncl:
                    continue
                d = b"".join(bytes(p[data + (x - 2) * csz: data + (x - 1) * csz]) for x in chain(cl))[:size]
                if d[:4] != b"PXCK":
                    continue
                if not pxck_ok(d):
                    bad.append("%s%s: %d bytes, checksum off" % (path, nm.decode("latin-1").strip(), len(d)))
                continue
            if nm in (b".          ", b"..         "):
                continue
            name = path + nm.decode("latin-1").strip()
            if not 2 <= cl < ncl:
                bad.append("%s: folder with no clusters" % name); continue
            first = list(entries(cl))[:2]
            want_up = 0 if c == root else c
            got = [(f[:11], struct.unpack_from("<H", f, 20)[0] << 16 | struct.unpack_from("<H", f, 26)[0]) for f in first]
            if len(got) < 2 or got[0] != (b".          ", cl) or got[1] != (b"..         ", want_up):
                bad.append("%s: . or .. wrong (%s)" % (name, got))
            todo.append((cl, c, name + "/"))
    return bad


G = None
_TMP = None


def one_state(sub):
    """One crash state: the image as of the last FLUSH plus the pieces in sub"""
    global _TMP
    img, us, off, res, fsz = G
    if _TMP is None:
        _TMP = os.path.join("/dev/shm" if os.path.isdir("/dev/shm") else tempfile.gettempdir(),
                            "crashcheck.%d.img" % os.getpid())
    st = bytearray(img[off:])
    for i in sub:
        sec, data = us[i]
        st[sec * 512 - off: sec * 512 - off + len(data)] = data
    with open(_TMP, "wb") as f:
        f.write(st)
    bad, notes = fsck(_TMP)
    if "FAT copies differ" in notes and not bad:
        p2 = bytearray(st)
        f1 = res * 512
        p2[f1:f1 + fsz * 512] = p2[f1 + fsz * 512: f1 + 2 * fsz * 512]
        with open(_TMP, "wb") as f:
            f.write(p2)
        bad += ["(second FAT) " + x for x in fsck(_TMP)[0]]
    if not bad:
        bad = check_tree(st)
    os.unlink(_TMP)
    return sub, bad, notes


def main():
    a = sys.argv[1:]
    if len(a) < 2:
        sys.exit(__doc__)
    base, logp = a[0], a[1]
    opt = dict(zip(a[2::2], a[3::2]))
    off = int(opt.get("--offset", 1048576))
    samples = int(opt.get("--samples", 40))
    rng = random.Random(int(opt.get("--seed", 1)))
    img = bytearray(open(base, "rb").read())
    bps, spc, res, nf, fsz = bpb(img, off)
    meta_lo = off // 512 + res
    meta_hi = meta_lo + nf * fsz
    ents = parse_log(logp)
    skip = int(opt.get("--skip", 0))
    for sec, ns, flags, data in ents[:skip]:
        img[sec * 512: sec * 512 + len(data)] = data
    gs = groups(ents[skip:])
    print("%d writes, %d flushes" % (sum(len(g) for g in gs), len(gs) - 1))
    states = fails = 0
    seen_notes = set()
    global G
    for gi, g in enumerate(gs):
        us = units(g, meta_lo, meta_hi)
        subs = subsets(len(us), rng, samples)
        G = (img, us, off, res, fsz)
        with multiprocessing.get_context("fork").Pool(int(opt.get("--jobs", os.cpu_count() or 1))) as pool:
            for sub, bad, notes in pool.imap(one_state, subs, chunksize=4):
                states += 1
                seen_notes |= notes
                if bad:
                    fails += 1
                    if fails <= int(opt.get("--show", 5)):
                        print("FAIL group %d, %d of %d pieces kept (sectors %s, lost %s):" % (gi, len(sub), len(us),
                              [us[i][0] for i in sub][:8], [us[i][0] for i in range(len(us)) if i not in sub][:8]))
                        for x in bad[:6]:
                            print("   ", x)
        print("group %d: %d pieces, %d states so far, %d broken" % (gi, len(us), states, fails), flush=True)
        for sec, ns, data in g:                  # the group is durable after its FLUSH
            img[sec * 512: sec * 512 + len(data)] = data
    print("crash states checked: %d, broken: %d%s" % (states, fails,
          (" (seen: " + ", ".join(sorted(seen_notes)) + ")") if seen_notes else ""))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
