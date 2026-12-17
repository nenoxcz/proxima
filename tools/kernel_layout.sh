#!/bin/sh
# kernel_layout.sh KERNEL.ELF > kernel/layout.order
#
# Writes the kernel's functions and variables in address order. The link
# (Makefile, --symbol-ordering-file) lays them out in this order first and
# puts anything not listed after them, so new code and new variables do not
# move the measured hot paths. Under QEMU a shift of a few dozen bytes in
# where the file system's code and variables sit changed open+read by 6%.
# Regenerate only after a stage re-measures cmp with the new layout.
#
# Two things to know when a change does move code (check with nm -n against
# the last stage's kernel):
#  - LTO numbers its copies of static helpers (spin_lock_slow.569), and the
#    numbers change when code is added; the order file can list a range of
#    numbers for one place.
#  - a function that changes size moves everything after it; put new code in
#    PX_COLD (kernel/include/px_cold.h), or pad (elf_loader_pad in
#    kernel/sched/elf.c) so the next function starts where it did. A rare
#    function that grew can move beside the cold code with PX_SIDE and leave
#    a PX_PAD of its old size in its place (fat32_rename_pad, stage 39).
#  - an unconditional call to a PX_COLD function marks the code after it
#    cold, and LTO then inlines less there; put such a call behind a test.
#  - compare against a clean build of the last stage (a fresh worktree):
#    stage 37's measured kernel came from an incremental build whose layout
#    a clean build of the same commit does not give.
nm -n "$1" | awk '$2 ~ /^[tTbBdD]$/ { print $3 }'
