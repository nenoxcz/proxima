# tcphost.py - the host side of the TCP speed tests (user/tcpb.c on Proxima,
# tools/linux-compare/ltcp.c on Linux). Listens on 127.0.0.1, which QEMU's
# user network shows the guest as 10.0.2.2:
#   7778 echo (TCP_NODELAY, so small echoes are not held back)
#   7779 sink: reads 8 MB, then answers one byte
#   7780 source: sends 8 MB of the test pattern, then closes
import socket, sys, threading

BIG = 8 * 1024 * 1024
def pat_block(start, n):
    return bytes(((i * 131 + (i >> 9)) & 255) for i in range(start, start + n))
# The pattern repeats every 128 KB (131 * 512 = 67072 = 0 mod 256 after a
# 128 KB step: i*131 and i>>9 both line up), so one block can be sent over
# and over
SRC = pat_block(0, 128 * 1024)
assert SRC == pat_block(128 * 1024, 128 * 1024)

def nodelay(c):
    c.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

def echo(c):
    nodelay(c)
    while True:
        d = c.recv(65536)
        if not d: break
        c.sendall(d)

def sink(c):
    got = 0
    while got < BIG:
        d = c.recv(1 << 20)
        if not d: return
        got += len(d)
    c.sendall(b'K')
    while c.recv(65536): pass

def source(c):
    left = BIG
    while left:
        n = min(left, len(SRC))
        c.sendall(SRC[:n]); left -= n
    c.shutdown(socket.SHUT_WR)
    while c.recv(65536): pass

def serve(port, fn):
    s = socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(('127.0.0.1', port)); s.listen(8)
    while True:
        c, _ = s.accept()
        def run(c=c):
            try: fn(c)
            except OSError: pass
            c.close()
        threading.Thread(target=run, daemon=True).start()

for p, f in ((7778, echo), (7779, sink), (7780, source)):
    threading.Thread(target=serve, args=(p, f), daemon=True).start()
print("tcphost ready", flush=True)
threading.Event().wait()
