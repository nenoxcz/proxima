#!/bin/bash
# ltcp.sh NCPU OUT : runs ltcp.c (the Linux side of user/tcpb.c) as init in the
# same QEMU setup as Proxima (q35, 512 MB, e1000, user network). Start
# tcphost.py on the host first. Needs an Ubuntu kernel at /tmp/lnx/vmlinuz and
# its modules unpacked at /tmp/lnx/mods (e1000 is a module there).
set -e
D=/tmp/lnx/tcp; mkdir -p $D
K=/tmp/lnx/mods/lib/modules/$(ls /tmp/lnx/mods/lib/modules | head -1)/kernel/drivers/net/ethernet/intel/e1000
gcc -O2 -Wall -Wextra -static -o $D/ltcp "$(dirname "$0")/ltcp.c"
python3 "$(dirname "$0")/mkcpio.py" $D/tcpinit.gz init=$D/ltcp e1000.ko.zst=$K/e1000.ko.zst
timeout 200 qemu-system-x86_64 -M q35 -m 512M -smp $1 -kernel /tmp/lnx/vmlinuz -initrd $D/tcpinit.gz \
  -netdev user,id=n0 -device e1000,netdev=n0 -append "console=ttyS0 quiet mitigations=${MIT:-auto}" \
  -display none -serial file:$2 -no-reboot
grep -a '^TCPB' $2
