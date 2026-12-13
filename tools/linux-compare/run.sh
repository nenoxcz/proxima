#!/bin/bash
# run.sh NCPU NSTORMS OUT
S=$(date +%s.%N)
timeout 400 qemu-system-x86_64 -M q35 -m 512M -smp $1 -kernel /tmp/lnx/vmlinuz -initrd /tmp/lnx/initrd.gz \
  -append "console=ttyS0 quiet storms=$2 mitigations=${MIT:-auto}" -display none -serial file:$3 -no-reboot
E=$(date +%s.%N); echo "wall $(python3 -c "print(round($E-$S,1))") s" >> $3
