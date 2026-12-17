#!/bin/bash
# lsrv.sh OUT : starts Linux (lsrv.c as init) at 10.0.2.2 with its e1000 on a
# QEMU socket netdev listening at 127.0.0.1:5555, so a Proxima QEMU can join
# it and run tcpb.elf against a full TCP stack (window scaling, SACK):
#   qemu-system-x86_64 ... -netdev socket,id=n0,connect=127.0.0.1:5555 -device e1000,netdev=n0
# Proxima gets no DHCP answer there and keeps 10.0.2.15 after about 10 s.
# `tcp drop N` in Proxima's shell then loses every Nth segment each way.
# Needs the same Ubuntu kernel and modules as ltcp.sh.
set -e
D=/tmp/lnx/tcp; mkdir -p $D
K=/tmp/lnx/mods/lib/modules/$(ls /tmp/lnx/mods/lib/modules | head -1)/kernel/drivers/net/ethernet/intel/e1000
gcc -O2 -Wall -Wextra -static -o $D/lsrv "$(dirname "$0")/lsrv.c"
python3 "$(dirname "$0")/mkcpio.py" $D/srvinit.gz init=$D/lsrv e1000.ko.zst=$K/e1000.ko.zst
exec qemu-system-x86_64 -M q35 -m 512M -smp 1 -kernel /tmp/lnx/vmlinuz -initrd $D/srvinit.gz \
  -netdev socket,id=n0,listen=127.0.0.1:5555 -device e1000,netdev=n0,mac=52:54:00:12:34:99 \
  -append "console=ttyS0 quiet" -display none -serial file:$1 -no-reboot
