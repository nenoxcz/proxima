#!/bin/bash
# cmp.sh NCPU OUT : runs user/libc/cmp.c on Linux in the same QEMU setup as
# Proxima (q35, 512 MB, AHCI disk), so the two can be compared line by line.
# Needs an Ubuntu kernel at /tmp/lnx/vmlinuz and its modules unpacked at
# /tmp/lnx/mods (ahci is a module there). The test disk is a 64 MB ext4 file.
set -e
D=/tmp/lnx/cmp; mkdir -p $D
K=/tmp/lnx/mods/lib/modules/$(ls /tmp/lnx/mods/lib/modules | head -1)/kernel/drivers/ata
gcc -O2 -Wall -Wextra -static -DCMP_LINUX -pthread -o $D/cmp-linux "$(dirname "$0")/../../user/libc/cmp.c"
python3 "$(dirname "$0")/mkcpio.py" $D/cmpinit.gz init=$D/cmp-linux \
  libahci.ko.zst=$K/libahci.ko.zst ahci.ko.zst=$K/ahci.ko.zst
[ -f $D/disk.img ] || { truncate -s 64M $D/disk.img; mkfs.ext4 -q $D/disk.img; }
timeout 400 qemu-system-x86_64 -M q35 -m 512M -smp $1 -kernel /tmp/lnx/vmlinuz -initrd $D/cmpinit.gz \
  -drive file=$D/disk.img,format=raw -append "console=ttyS0 quiet mitigations=${MIT:-auto}" \
  -display none -serial file:$2 -no-reboot
grep -a '^CMP' $2
