import sys, os, gzip
out = sys.argv[1]; files = sys.argv[2:]  # name=path
def entry(name, data, mode, ino):
    nb = name.encode() + b'\0'
    h = '070701' + ''.join('%08X' % v for v in [ino, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(nb), 0])
    b = h.encode() + nb
    b += b'\0' * ((4 - len(b) % 4) % 4)
    b += data + b'\0' * ((4 - len(data) % 4) % 4)
    return b
buf = b''; ino = 1
for f in files:
    n, p = f.split('=', 1)
    d = open(p, 'rb').read()
    mode = 0o100755
    buf += entry(n, d, mode, ino); ino += 1
buf += entry('TRAILER!!!', b'', 0, 0)
open(out, 'wb').write(gzip.compress(buf))
