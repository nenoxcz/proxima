#!/usr/bin/env python3
"""Check the FAT32 ESP in a Proxima disk image after the OS wrote to it.

Reads the image only. Checks that both FAT copies match, that every file's (in every folder)
cluster chain is as long as its size needs, that no cluster belongs to two
files, and counts clusters marked used that no file owns. Prints the root
directory tree with long names, and with --show PATH prints that file
(PATH like NAME.EXT or DIR/NAME.EXT, any case).

usage: fatcheck.py IMAGE [--show PATH]...
"""
import struct
import sys


def main():
    args = sys.argv[1:]
    if not args:
        print(__doc__)
        return 2
    img = open(args[0], "rb").read()
    shows = [args[i + 1].upper() for i, a in enumerate(args) if a == "--show" and i + 1 < len(args)]

    # GPT: partition entries at the LBA the header names, first entry is the ESP
    pe_lba = struct.unpack_from("<Q", img, 512 + 72)[0]
    part = struct.unpack_from("<Q", img, pe_lba * 512 + 32)[0] * 512
    bps, spc, rsv, nfats = struct.unpack_from("<HBHB", img, part + 11)
    total = struct.unpack_from("<I", img, part + 32)[0]
    fatsz = struct.unpack_from("<I", img, part + 36)[0]
    root = struct.unpack_from("<I", img, part + 44)[0]
    fat_off = part + rsv * bps
    data_off = fat_off + nfats * fatsz * bps
    csize = spc * bps
    nclus = min((total - rsv - nfats * fatsz) // spc + 2, fatsz * bps // 4)

    fats = [img[fat_off + i * fatsz * bps: fat_off + (i + 1) * fatsz * bps] for i in range(nfats)]
    problems = []
    if any(f != fats[0] for f in fats[1:]):
        diff = sum(1 for i in range(0, len(fats[0]), 4) if fats[0][i:i + 4] != fats[1][i:i + 4])
        problems.append("FAT copies differ in %d entries" % diff)
    fat = [struct.unpack_from("<I", fats[0], 4 * c)[0] & 0x0FFFFFFF for c in range(nclus)]

    owner = {}

    def chain(start, who):
        out = []
        c = start
        while 2 <= c < 0x0FFFFFF8:
            if c >= nclus:
                problems.append("%s: cluster %d past the end" % (who, c))
                break
            if c in owner:
                problems.append("%s: cluster %d also belongs to %s" % (who, c, owner[c]))
                break
            if fat[c] == 0:
                problems.append("%s: cluster %d is marked free" % (who, c))
                break
            owner[c] = who
            out.append(c)
            c = fat[c]
        return out

    def read_dir(start, who):
        """Entries of a folder as (long name or 8.3 name, entry)."""
        ents = []
        lfn = {}
        for c in chain(start, who):
            base = data_off + (c - 2) * csize
            for i in range(0, csize, 32):
                e = img[base + i: base + i + 32]
                if e[0] == 0:
                    return ents
                if e[0] == 0xE5:
                    lfn = {}
                    continue
                if e[11] == 0x0F:
                    if e[0] & 0x40:
                        lfn = {}
                    lfn[e[0] & 0x3F] = e[1:11] + e[14:26] + e[28:32]
                    continue
                name = e[0:8].decode("latin1").rstrip()
                if name[:1] == "\x05":
                    name = "\xe5" + name[1:]
                ext = e[8:11].decode("latin1").rstrip()
                if e[12] & 0x08:
                    name = name.lower()
                if e[12] & 0x10:
                    ext = ext.lower()
                short = name + ("." + ext if ext else "")
                if lfn:
                    raw = b"".join(lfn[k] for k in sorted(lfn))
                    longn = raw.decode("utf-16le", "replace").split("\x00")[0]
                    ents.append((longn or short, e))
                else:
                    ents.append((short, e))
                lfn = {}
        return ents

    files = {}

    def walk(start, path, depth):
        for name, e in read_dir(start, path or "<root>"):
            full = (path + "/" if path else "") + name
            attr = e[11]
            first = struct.unpack_from("<H", e, 20)[0] << 16 | struct.unpack_from("<H", e, 26)[0]
            size = struct.unpack_from("<I", e, 28)[0]
            flags = "".join(ch for ch, bit in (("r", 1), ("h", 2), ("s", 4), ("d", 16), ("a", 32)) if attr & bit)
            pad = "  " * (depth + 1)
            if attr & 0x08:
                print("%s%-12s (volume label)" % (pad, name))
                continue
            if name in (".", ".."):
                continue
            if attr & 0x10:
                print("%s%s/" % (pad, name))
                if depth > 32:
                    problems.append("%s: folders nested too deep (loop?)" % full)
                    continue
                walk(first, full, depth + 1)
                continue
            clus = chain(first, full) if first else []
            need = (size + csize - 1) // csize
            if len(clus) != need:
                problems.append("%s: size %d needs %d clusters, chain has %d" % (full, size, need, len(clus)))
            data = b"".join(img[data_off + (c - 2) * csize: data_off + (c - 1) * csize] for c in clus)[:size]
            files[full.upper()] = data
            print("%s%-12s %8d B  %-3s first cluster %d" % (pad, name, size, flags, first))

    print("Root directory:")
    walk(root, "", 0)

    used = [c for c in range(2, nclus) if fat[c] != 0]
    lost = [c for c in used if c not in owner]
    print("Clusters: %d total, %d used, %d free, %d used by nobody" %
          (nclus - 2, len(used), nclus - 2 - len(used), len(lost)))
    if lost:
        problems.append("%d clusters marked used but owned by no file" % len(lost))
    for s in shows:
        print("--- %s ---" % s)
        if s in files:
            sys.stdout.write(files[s].decode("latin1"))
            if files[s] and not files[s].endswith(b"\n"):
                print()
        else:
            print("(not there)")
    if problems:
        print("PROBLEMS:")
        for p in problems:
            print("  " + p)
        return 1
    print("FAT check: OK (both FATs match, no cross-links, no lost clusters)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
