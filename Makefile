# Proxima OS V2 build (Linux / macOS / WSL)
# Needs: clang, ld.lld, python3; qemu-system-x86_64 for `make run`.

ifeq ($(origin CC),default)
CC      := clang
endif
ifeq ($(origin LD),default)
LD      := ld.lld
endif
PYTHON  ?= python3
QEMU    ?= qemu-system-x86_64

BUILD   := build

# Files added from stage 81 on go after the rest: LTO numbers the copies it
# makes of static functions (spin_lock_slow.113 ...) in file order, and
# kernel/layout.order pins those numbers, so a new file in the middle would
# move the hot code.
KERNEL_LATE_SRCS := kernel/drivers/hda.c
KERNEL_SRCS := $(filter-out $(KERNEL_LATE_SRCS),$(shell find kernel -name '*.c' | sort)) $(KERNEL_LATE_SRCS)
KERNEL_OBJS := $(patsubst %.c,$(BUILD)/%.o,$(KERNEL_SRCS))

# Link-time optimization: the source stays split into modules, the linker
# sees the whole kernel at once and inlines across them. LTO=0 turns it off.
# (Which files are built for size: KERNEL_COLD below.)
LTO ?= 1
ifeq ($(LTO),1)
KERNEL_LTO := -flto
KERNEL_LDFLAGS := --lto-O2
endif
# Functions and variables are laid out in the order measured at the last
# stage (kernel/layout.order, see tools/kernel_layout.sh); anything new goes
# after them, so adding a feature does not move the hot paths.
KERNEL_LDFLAGS += --symbol-ordering-file=kernel/layout.order --no-warn-symbol-ordering

KERNEL_CFLAGS := -target x86_64-none-elf -ffreestanding -mcmodel=kernel \
                 -mno-red-zone -mgeneral-regs-only -O2 -Wall -Wextra \
                 -Ikernel/include -MMD -MP $(KERNEL_LTO)
# Stage 44: Monocypher for signature checks (kernel/crypto/kmono.c), and the
# build's public signing key (build/gen/px_keys.h, from keys/dev.key)
KERNEL_CFLAGS += -Ithird_party/monocypher -I$(BUILD)/gen -Iabi

# Lock counters for `locks` (taken, waited, wait cycles). make LOCKSTAT=0
# leaves them out: spin_lock is then the bare exchange. Changing it rebuilds
# the kernel.
LOCKSTAT ?= 1
ifeq ($(LOCKSTAT),0)
KERNEL_CFLAGS += -DPX_NO_LOCKSTAT
endif
LOCKSTAT_STAMP := $(BUILD)/lockstat-$(LOCKSTAT).stamp

# Stack protector for the kernel (stage 41): functions with arrays on the
# stack check a random word (arch/harden.c) before they return. Off by default
# for now: it grows almost every kernel function, which moves all of them, and
# under QEMU that alone made file opens and stat 7-9% slower in cmp. make KSSP=1
# turns it on (programs always have it).
KSSP ?= 0
ifeq ($(KSSP),1)
KERNEL_CFLAGS += -fstack-protector-strong -mstack-protector-guard=global
endif
$(LOCKSTAT_STAMP):
	@mkdir -p $(BUILD)
	@find $(BUILD) -maxdepth 1 -name 'lockstat-*.stamp' -delete
	@touch $@

BOOT_CFLAGS := -target x86_64-unknown-windows-coff -nostdlib -fuse-ld=lld \
               -Wl,-entry:efi_main -Wl,-subsystem:efi_application -Wl,/opt:ref \
               -O2 -flto -mno-sse -mno-avx

# Code that runs once at boot or only when a person types a command is built
# for size (-Os); everything a program can reach many times a second
# (system calls, scheduler, interrupts, memory, file reads) stays at -O2.
# Measured under QEMU TCG: -Os everywhere makes the kernel 32% smaller and
# file reads 25% slower, -O3 makes it 10% bigger and no faster.
KERNEL_COLD := kernel/gui/% kernel/main.c kernel/arch/acpi.c kernel/arch/cpufeat.c \
               kernel/drivers/pci.c kernel/drivers/rtc.c \
               kernel/lib/printk.c kernel/lib/lockstat.c kernel/sched/handle.c

# Programs built for one CPU level: make CPU=v2, CPU=v3, CPU=v4, or any
# -march name (CPU=znver4, CPU=alderlake, CPU=native for the build machine).
# The kernel and the libraries stay generic; programs get -march and a note
# with the level they need, and the kernel refuses to start one on an older
# CPU. The default, CPU=base, runs on every x86-64 CPU.
CPU ?= base
.DEFAULT_GOAL := all
ifeq ($(CPU),base)
CPU_FLAGS :=
else ifneq ($(filter v2 v3 v4,$(CPU)),)
CPU_FLAGS := -march=x86-64-$(CPU)
else
CPU_FLAGS := -march=$(CPU)
endif
ISA_LEVEL := $(if $(CPU_FLAGS),$(shell sh tools/isa_level.sh $(CC) $(CPU_FLAGS)),1)
# Objects remember which CPU they were built for: changing CPU rebuilds them
CPU_STAMP := $(BUILD)/cpu-$(CPU).stamp
$(CPU_STAMP):
	@mkdir -p $(BUILD)
	@find $(BUILD) -maxdepth 1 -name 'cpu-*.stamp' -delete
	@touch $@
ISA_NOTE := $(if $(filter-out 1,$(ISA_LEVEL)),$(BUILD)/user/isa_note.o)
$(BUILD)/user/isa_note.o: user/isa_note.c $(CPU_STAMP)
	@mkdir -p $(dir $@)
	$(CC) -target x86_64-none-elf -ffreestanding -O2 -DISA_LEVEL=$(ISA_LEVEL) -c $< -o $@

USER_CFLAGS := -target x86_64-none-elf -ffreestanding -O2 -Wall -Wextra $(CPU_FLAGS)
# Programs for level 3 or newer get the C library's 32-byte string functions:
# the same file built with -DPX_AVX2, linked ahead of libc.a (whose copies
# are weak). The default build links nothing extra and runs no CPU check.
STRING_SRC := third_party/mlibc-proxima/sysdeps/proxima/string-x86_64.c
STRING_AVX2 := $(if $(filter 3 4,$(ISA_LEVEL)),$(BUILD)/user/string_avx2.o)
$(BUILD)/user/string_avx2.o: $(STRING_SRC) $(CPU_STAMP)
	@mkdir -p $(dir $@)
	$(CC) -target x86_64-none-elf -ffreestanding -fno-builtin -nostdinc \
	      -isystem $(shell $(CC) -print-resource-dir)/include -O3 -Wall -Wextra -fPIE \
	      -mno-red-zone $(CPU_FLAGS) -DPX_AVX2 -c $< -o $@

.PHONY: all image run run-headless clean test

all: image

# Stage 45: the loader checks kernel.elf's signature (boot/bootsig.c, with
# Monocypher and the build's public key) and measures its signer into the TPM
BOOT_SRCS := boot/bootloader.c boot/bootsig.c third_party/monocypher/monocypher.c \
             third_party/monocypher/optional/monocypher-ed25519.c
bootloader.efi: $(BOOT_SRCS) abi/appsig.h $(BUILD)/gen/px_keys.h
	$(CC) $(BOOT_CFLAGS) -ffreestanding -mno-stack-arg-probe -Iabi -Ithird_party/monocypher -I$(BUILD)/gen $(BOOT_SRCS) -o $@

$(BUILD)/%.o: %.c $(LOCKSTAT_STAMP)
	@mkdir -p $(dir $@)
	$(CC) $(KERNEL_CFLAGS) $(if $(filter $(KERNEL_COLD),$<),-Os) -c $< -o $@

$(BUILD)/kernel/drivers/keyboard.o $(BUILD)/kernel/sched/handle.o: abi/pxdesk.h kernel/include/handle.h
kernel.elf: $(KERNEL_OBJS) linker.ld kernel/layout.order
	$(LD) $(KERNEL_LDFLAGS) -T linker.ld -o $@ $(KERNEL_OBJS)

USER_PROGS := hello.elf spin.elf nap.elf bench.elf storm.elf perm.elf udp.elf netwait.elf tcp.elf tcpb.elf httpd.elf matmul.elf pages.elf vmtest.elf

$(BUILD)/user/%.o: user/%.c user/proxima.h user/matmul_core.h $(CPU_STAMP)
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

%.elf: $(BUILD)/user/%.o $(ISA_NOTE)
	$(LD) -Ttext 0x400000 -o $@ $< $(ISA_NOTE)

# Programs on mlibc (build it first: third_party/mlibc-proxima/build.sh).
# Skipped when the sysroot is not there.
SYSROOT ?= build/sysroot
LIBC_DIR := $(SYSROOT)/usr
# libpxcrypto (stage 43): Proxima's crypto layer over Monocypher 4.0.3 and
# BLAKE3 1.8.9 (third_party/, unchanged), plus our SHA-256. BLAKE3 picks
# portable, SSE4.1 or AVX2 code at run time.
PXCRYPTO := $(BUILD)/user/crypto/libpxcrypto.a
LIBC_PROGS := $(if $(wildcard $(LIBC_DIR)/lib/libc.a),chello.elf cthread.elf cbig.elf cbench.elf cdisk.elf cwrite.elf cmp.elf cdir.elf cmem.elf ccrash.elf cguard.elf csmash.elf chandle.elf ccrypt.elf capp.elf capps.elf cdev.elf cask.elf)
LIBC_CC ?= clang-20
LIBC_CFLAGS := --target=x86_64-unknown-none-elf -nostdinc -isystem $(LIBC_DIR)/include \
               -isystem $(shell $(LIBC_CC) -print-resource-dir)/include -O2 -Wall -Wextra \
               -fstack-protector-strong -mno-red-zone -fPIE $(CPU_FLAGS)
# ccrypt.c takes in tests/crypto_test.c
$(BUILD)/user/libc/ccrypt.o: tests/crypto_test.c tests/crypto_test_b3.h
$(BUILD)/user/libc/%.o: user/libc/%.c $(CPU_STAMP)
	@mkdir -p $(dir $@)
	$(LIBC_CC) $(LIBC_CFLAGS) -Iuser/crypto -Itests -Iabi -c $< -o $@
$(LIBC_PROGS): %.elf: $(BUILD)/user/libc/%.o $(ISA_NOTE) $(STRING_AVX2) $(PXCRYPTO)
	$(LD) -static -pie --no-dynamic-linker -z text -o $@ $(LIBC_DIR)/lib/crt1.o $(LIBC_DIR)/lib/crti.o $< $(ISA_NOTE) $(STRING_AVX2) \
	      $(PXCRYPTO) $(LIBC_DIR)/lib/libc.a $(LIBC_DIR)/lib/crtn.o

# Stage 68 (Glass Hop): the desktop, user/desk. plutovg 1.x (MIT, with
# FreeType's rasterizer under the FreeType License) draws the shapes,
# stb_truetype (public domain / MIT) the text, in Inter and JetBrains Mono
# (SIL OFL 1.1, third_party/fonts).
DESK_SRCS := $(addprefix user/desk/,shell.c gfx.c text.c icons.c sys.c apps.c browser.c lock.c player.c music_decode.c music_cover.c music_mix.c youtube.c notes.c planner.c calc.c photos.c clock.c progwin.c shelf.c mixer.c)
PLUTOVG_SRCS := $(wildcard third_party/plutovg/source/*.c)
DESK_OBJS := $(patsubst %.c,$(BUILD)/%.o,$(DESK_SRCS)) $(patsubst third_party/plutovg/source/%.c,$(BUILD)/plutovg/%.o,$(PLUTOVG_SRCS)) $(BUILD)/user/desk/assets.o
WEBP_SRCS := $(wildcard third_party/libwebp/src/*/*.c)
DESK_OBJS += $(BUILD)/user/desk/pcm_x64.o
$(BUILD)/user/desk/pcm_x64.o: user/desk/pcm_x64.S
	@mkdir -p $(dir $@)
	$(LIBC_CC) --target=x86_64-unknown-none-elf -fPIE -c $< -o $@
$(BUILD)/user/desk/music_decode.o: user/desk/music_decode.h third_party/dr_libs/dr_wav.h third_party/dr_libs/dr_mp3.h
$(BUILD)/user/desk/player.o: user/desk/music_decode.h user/desk/music_cover.h user/desk/music_mix.h
$(BUILD)/user/desk/music_mix.o: user/desk/music_mix.h
$(BUILD)/user/desk/shell.o $(BUILD)/user/desk/apps.o $(BUILD)/user/desk/shelf.o: user/desk/shelf.h user/desk/desk.h
$(BUILD)/user/desk/player.o $(BUILD)/user/desk/progwin.o $(BUILD)/user/desk/mixer.o: user/desk/mixer.h abi/pxwnd.h
$(BUILD)/user/desk/notes.o $(BUILD)/user/desk/planner.o: user/desk/korean.h
$(BUILD)/user/desk/music_cover.o: user/desk/music_cover.h
JPEG_SRCS := $(addprefix third_party/jpeg/,$(shell cat third_party/jpeg/sources.txt))
DESK_OBJS += $(patsubst third_party/jpeg/%.c,$(BUILD)/jpeg/%.o,$(JPEG_SRCS))
$(BUILD)/jpeg/%.o: third_party/jpeg/%.c $(CPU_STAMP)
	@mkdir -p $(dir $@)
	$(LIBC_CC) $(LIBC_CFLAGS) -Ithird_party/jpeg -c $< -o $@
DESK_OBJS += $(patsubst third_party/libwebp/%.c,$(BUILD)/libwebp/%.o,$(WEBP_SRCS))
DESK_INC := -Ithird_party/plutovg/include -Ithird_party/stb -Ithird_party/libwebp -Ithird_party/jpeg -Iabi -Iuser/desk -DPLUTOVG_BUILD_STATIC
$(BUILD)/libwebp/%.o: third_party/libwebp/%.c $(CPU_STAMP)
	@mkdir -p $(dir $@)
	$(LIBC_CC) $(LIBC_CFLAGS) -msse2 -mno-sse4.1 -mno-avx -Ithird_party/libwebp -c $< -o $@
DESK_PROG := $(if $(wildcard $(LIBC_DIR)/lib/libc.a),desktop.elf)
$(BUILD)/user/desk/%.o: user/desk/%.c user/desk/desk.h user/desk/lock.h abi/pxdesk.h abi/pxwnd.h $(CPU_STAMP)
	@mkdir -p $(dir $@)
	$(LIBC_CC) $(LIBC_CFLAGS) $(DESK_INC) -Wno-unused-parameter -c $< -o $@
$(BUILD)/plutovg/%.o: third_party/plutovg/source/%.c $(CPU_STAMP)
	@mkdir -p $(dir $@)
	$(LIBC_CC) $(LIBC_CFLAGS) $(DESK_INC) -w -c $< -o $@
$(BUILD)/user/desk/assets.o: user/desk/assets.S $(wildcard third_party/fonts/*.ttf) $(wildcard third_party/fonts/clock/*.ttf) $(wildcard user/desk/wallpaper.jpg)
	@mkdir -p $(dir $@)
	$(LIBC_CC) --target=x86_64-unknown-none-elf -fPIE $(if $(wildcard user/desk/wallpaper.jpg),-DHAVE_WALL) -c $< -o $@
desktop.elf: $(DESK_OBJS) $(ISA_NOTE) $(STRING_AVX2)
	$(LD) -static -pie --no-dynamic-linker -z text -o $@ $(LIBC_DIR)/lib/crt1.o $(LIBC_DIR)/lib/crti.o $(DESK_OBJS) $(ISA_NOTE) $(STRING_AVX2) \
	      $(LIBC_DIR)/lib/libc.a $(LIBC_DIR)/lib/crtn.o

CRYPTO_INC := -Iuser/crypto -Ithird_party/monocypher -Ithird_party/blake3 -Iabi
B3_DEFS := -DBLAKE3_NO_AVX512
PXCRYPTO_OBJS := $(addprefix $(BUILD)/user/crypto/,px_crypto.o sha256.o monocypher.o monocypher-ed25519.o \
                 blake3.o blake3_dispatch.o blake3_portable.o blake3_sse2.o blake3_sse41.o blake3_avx2.o)
$(BUILD)/user/crypto/%.o: user/crypto/%.c user/crypto/px_crypto.h $(CPU_STAMP)
	@mkdir -p $(dir $@)
	$(LIBC_CC) $(LIBC_CFLAGS) $(CRYPTO_XFLAGS) $(CRYPTO_INC) $(B3_DEFS) -c $< -o $@
$(BUILD)/user/crypto/monocypher.o: third_party/monocypher/monocypher.c $(CPU_STAMP)
	@mkdir -p $(dir $@)
	$(LIBC_CC) $(LIBC_CFLAGS) $(CRYPTO_XFLAGS) $(CRYPTO_INC) -c $< -o $@
$(BUILD)/user/crypto/monocypher-ed25519.o: third_party/monocypher/optional/monocypher-ed25519.c $(CPU_STAMP)
	@mkdir -p $(dir $@)
	$(LIBC_CC) $(LIBC_CFLAGS) $(CRYPTO_XFLAGS) $(CRYPTO_INC) -c $< -o $@
$(BUILD)/user/crypto/%.o: third_party/blake3/%.c $(CPU_STAMP)
	@mkdir -p $(dir $@)
	$(LIBC_CC) $(LIBC_CFLAGS) $(CRYPTO_XFLAGS) $(CRYPTO_INC) $(B3_DEFS) $(if $(findstring sse2,$@),-msse2)$(if $(findstring sse41,$@),-msse4.1)$(if $(findstring avx2,$@),-mavx2) -c $< -o $@
$(PXCRYPTO): $(PXCRYPTO_OBJS)
	rm -f $@
	llvm-ar-20 rcs $@ $^

# C++ programs: LLVM libc++ on mlibc, when third_party/libcxx-proxima/build.sh
# has installed it. Static, with libunwind for exceptions and compiler-rt's
# builtins for the few helper routines the compiler calls.
LIBCXX_PROGS := $(if $(wildcard $(LIBC_DIR)/lib/libc++.a),cxxtest.elf)
LIBCXX_CXX ?= clang++-20
LIBCXX_FLAGS := --target=x86_64-unknown-none-elf --sysroot=$(SYSROOT) -nostdinc++ \
                -isystem $(LIBC_DIR)/include/c++/v1 -D_GNU_SOURCE \
                -O2 -Wall -Wextra -fstack-protector-strong -fno-pic -std=c++20 $(CPU_FLAGS)
CLANG_RT := $(shell $(LIBC_CC) --rtlib=compiler-rt --target=x86_64-linux-gnu -print-libgcc-file-name)
$(BUILD)/user/libcxx/%.o: user/libcxx/%.cpp $(CPU_STAMP)
	@mkdir -p $(dir $@)
	$(LIBCXX_CXX) $(LIBCXX_FLAGS) -c $< -o $@
$(LIBCXX_PROGS): %.elf: $(BUILD)/user/libcxx/%.o $(ISA_NOTE) $(STRING_AVX2)
	$(LD) -static --eh-frame-hdr -Ttext 0x400000 -L$(LIBC_DIR)/lib -o $@ $(LIBC_DIR)/lib/crt1.o $(LIBC_DIR)/lib/crti.o $< $(ISA_NOTE) $(STRING_AVX2) \
	      $(LIBC_DIR)/lib/libc++.a $(LIBC_DIR)/lib/libc++abi.a $(LIBC_DIR)/lib/libunwind.a \
	      $(LIBC_DIR)/lib/libc.a $(CLANG_RT) $(LIBC_DIR)/lib/crtn.o

# Vulkan programs: SwiftShader (Vulkan 1.3 on the CPU) linked in statically,
# when third_party/swiftshader-proxima/build.sh has built it. No loader:
# the program calls vkCreateInstance and the rest straight into the library.
VK_BUILD ?= build/swiftshader-build
VK_SRC ?= build/swiftshader-src
VK_PROGS := $(if $(wildcard $(VK_BUILD)/src/Vulkan/libvk_swiftshader.a),vkdemo.elf)
VK_LIBS = $(VK_BUILD)/src/Vulkan/libvk_swiftshader.a $(VK_BUILD)/src/Pipeline/libvk_pipeline.a \
          $(VK_BUILD)/src/Device/libvk_device.a $(VK_BUILD)/src/WSI/libvk_wsi.a \
          $(VK_BUILD)/src/System/libvk_system.a $(VK_BUILD)/src/Reactor/libReactorSubzero.a \
          $(VK_BUILD)/third_party/subzero/libsubzero.a $(VK_BUILD)/third_party/llvm-subzero/libllvm-subzero.a \
          $(VK_BUILD)/third_party/marl/libmarl.a \
          $(VK_BUILD)/third_party/SPIRV-Tools/source/opt/libSPIRV-Tools-opt.a \
          $(VK_BUILD)/third_party/SPIRV-Tools/source/libSPIRV-Tools.a
$(BUILD)/user/vulkan/%.o: user/vulkan/%.cpp $(wildcard user/vulkan/*.h) $(CPU_STAMP)
	@mkdir -p $(dir $@)
	$(LIBCXX_CXX) $(LIBCXX_FLAGS) -Wno-missing-field-initializers -I$(VK_SRC)/include -Iuser/vulkan -c $< -o $@
$(VK_PROGS): %.elf: $(BUILD)/user/vulkan/%.o $(VK_LIBS) $(ISA_NOTE) $(STRING_AVX2)
	$(LD) -static --eh-frame-hdr -Ttext 0x400000 -L$(LIBC_DIR)/lib -o $@ $(LIBC_DIR)/lib/crt1.o $(LIBC_DIR)/lib/crti.o $< $(ISA_NOTE) $(STRING_AVX2) \
	      --start-group $(VK_LIBS) $(LIBC_DIR)/lib/libc++.a $(LIBC_DIR)/lib/libc++abi.a \
	      $(LIBC_DIR)/lib/libunwind.a $(LIBC_DIR)/lib/libc.a $(LIBC_DIR)/lib/libm.a $(CLANG_RT) --end-group \
	      $(LIBC_DIR)/lib/crtn.o

limine/BOOTX64.EFI:
	@echo "limine/BOOTX64.EFI is missing. Run: git submodule update --init" && exit 1

# Stage 44: every program on the disk is signed (tools/pxsign.c) with the
# build's own key, made on the first build and kept out of git (keys/). The
# kernel trusts that key's public half (build/gen/px_keys.h). Which app id
# and entitlements each program gets: tools/apps.txt.
PXSIGN := $(BUILD)/pxsign
SIGN_KEY := keys/dev.key
$(PXSIGN): tools/pxsign.c abi/appsig.h third_party/monocypher/monocypher.c third_party/monocypher/optional/monocypher-ed25519.c
	@mkdir -p $(BUILD)
	$(HOSTCC) -O2 -std=c11 -Wall -Wextra -Iabi -Ithird_party/monocypher -o $@ \
	    tools/pxsign.c third_party/monocypher/monocypher.c third_party/monocypher/optional/monocypher-ed25519.c
$(SIGN_KEY): | $(PXSIGN)
	@mkdir -p keys
	$(PXSIGN) keygen $@
	@echo "New signing key in $@ (keep it private; it is not in git)"
$(BUILD)/gen/px_keys.h: $(SIGN_KEY) $(PXSIGN)
	@mkdir -p $(BUILD)/gen
	$(PXSIGN) pubhdr $(SIGN_KEY) $@
# Stage 56: the one kernel file allowed vector registers (ChaCha20 for the
# home folder encryption); it runs only between sched_simd_begin and _end
$(BUILD)/kernel/crypto/chacha_simd.o: KERNEL_CFLAGS := $(filter-out -mgeneral-regs-only,$(KERNEL_CFLAGS)) -msse2
$(BUILD)/kernel/sched/appsig.o: $(BUILD)/gen/px_keys.h

# Stage 48 (Lock Hop): UEFI Secure Boot. This machine's own PK, KEK and db
# (keys/sb, not in git; tools/sbkeys.py) and the boot loader and Limine
# signed with db for the ESP (build/sb). Needs openssl and sbsign
# (sbsigntool); without them the loader goes on the disk unsigned, which
# boots with Secure Boot off as before.
SB_DIR := keys/sb
SB_KEY := $(SB_DIR)/db.key
SBSIGN := $(shell command -v sbsign 2>/dev/null)
OPENSSL := $(shell command -v openssl 2>/dev/null)
ifneq ($(and $(SBSIGN),$(OPENSSL)),)
SB_BOOT := $(BUILD)/sb/BOOTX64.EFI
else
SB_BOOT :=
$(info [sb] sbsign or openssl not found: the boot loader is not signed for Secure Boot)
endif
$(SB_KEY):
	$(PYTHON) tools/sbkeys.py $(SB_DIR)
sbkeys: $(SB_KEY)
$(BUILD)/sb/BOOTX64.EFI: bootloader.efi $(SB_KEY)
	@mkdir -p $(BUILD)/sb
	sbsign --key $(SB_DIR)/db.key --cert $(SB_DIR)/db.crt --output $@ bootloader.efi
# Limine's own host tool, to enroll the BLAKE2B of limine.conf (which
# pins the kernel's BLAKE2B) into LIMINE.EFI; make_esp.py does that and
# signs the result with db when the key and sbsign are there
LIMINE_TOOL := $(BUILD)/limine-tool
$(LIMINE_TOOL): limine/limine.c
	@mkdir -p $(BUILD)
	$(HOSTCC) -O2 -o $@ limine/limine.c
# Firmware variables with these keys enrolled and Secure Boot on, for QEMU
OVMF_SB_CODE ?= /usr/share/OVMF/OVMF_CODE_4M.secboot.fd
OVMF_SB_VARS ?= /usr/share/OVMF/OVMF_VARS_4M.fd
$(BUILD)/sb/OVMF_VARS_SB.fd: $(SB_KEY)
	@mkdir -p $(BUILD)/sb
	$(PYTHON) tools/sbkeys.py $(SB_DIR) --vars $(OVMF_SB_VARS) $@

# Stage 66 (Win Hop): the Windows layer. Our NTDLL.DLL, KERNEL32.DLL and
# MSVCRT.DLL (win/), built as Windows DLLs with clang and lld-link; the kernel
# (kernel/sched/pe.c) maps them under every .exe it starts.
WIN_SRC := win/build.sh win/pxw.h abi/pxwin.h win/ntdll.c win/kernel32.c win/msvcrt.c win/unwind.c win/eh.c win/pxeh.h \
           $(wildcard win/crt/include/*.h) $(wildcard win/crt/musl/*.c) $(wildcard win/crt/musl/math/*.c) $(wildcard win/crt/musl/math/*.h)
# (MSVCP140.DLL needs clang 20 and the mingw-w64 C headers; without them the image has no C++ library)
HAVE_MSSTL := $(shell command -v clang++-20 >/dev/null 2>&1 && test -f /usr/x86_64-w64-mingw32/include/wchar.h && echo 1)
WIN_DLLS := $(BUILD)/win/NTDLL.DLL $(if $(HAVE_MSSTL),$(BUILD)/win/MSVCP140.DLL)
# Stage 74: Vulkan for Windows programs: the same SwiftShader built as a Windows library
# (third_party/swiftshader-proxima/build-win.sh, mingw-w64), when that has been run
VK_WIN_DLL ?= build/swiftshader-win/libvk_swiftshader.dll
WIN_DLLS += $(if $(wildcard $(VK_WIN_DLL)),$(BUILD)/win/VULKAN-1.DLL)
$(BUILD)/win/VULKAN-1.DLL: $(VK_WIN_DLL) $(BUILD)/win/NTDLL.DLL
	cp $(VK_WIN_DLL) $@
# Stage 75: Direct3D 9 and 11 and DXGI: DXVK 1.10.3 on that Vulkan (third_party/dxvk-proxima/build.sh)
DXVK_WIN ?= build/dxvk-win
WIN_DLLS += $(if $(wildcard $(DXVK_WIN)/src/d3d11/d3d11.dll),$(BUILD)/win/DXGI.DLL $(BUILD)/win/D3D11.DLL $(BUILD)/win/D3D9.DLL)
# (built by that script; make's own rules must not try, since each has a .p folder beside it)
$(DXVK_WIN)/src/dxgi/dxgi.dll $(DXVK_WIN)/src/d3d11/d3d11.dll $(DXVK_WIN)/src/d3d9/d3d9.dll: ;
$(BUILD)/win/DXGI.DLL: $(DXVK_WIN)/src/dxgi/dxgi.dll $(BUILD)/win/NTDLL.DLL
	cp $< $@
$(BUILD)/win/D3D11.DLL: $(DXVK_WIN)/src/d3d11/d3d11.dll $(BUILD)/win/NTDLL.DLL
	cp $< $@
$(BUILD)/win/D3D9.DLL: $(DXVK_WIN)/src/d3d9/d3d9.dll $(BUILD)/win/NTDLL.DLL
	cp $< $@
# Stage 77: Proxima's own Direct3D 12 (third_party/dxvk-proxima/d3d12), built by the same script
WIN_DLLS += $(if $(wildcard $(DXVK_WIN)/src/d3d12/d3d12.dll),$(BUILD)/win/D3D12.DLL)
$(DXVK_WIN)/src/d3d12/d3d12.dll: ;
$(BUILD)/win/D3D12.DLL: $(DXVK_WIN)/src/d3d12/d3d12.dll $(BUILD)/win/NTDLL.DLL
	cp $< $@
$(BUILD)/win/NTDLL.DLL: $(WIN_SRC) win/vcrt.cpp win/ws2_32.c win/gdi32.c win/user32.c win/msimg32.c win/pxgui.h win/font8.h abi/pxwnd.h \
                        win/pxcom.h win/pxaudio.h win/ole32.c win/mmdevapi.c win/winmm.c win/xaudio2.c win/dsound.c
	sh win/build.sh $(BUILD)/win
# Stage 67: MSVCP140.DLL from Microsoft's STL (third_party/msstl, Apache-2.0 WITH
# LLVM-exception), for programs built with Visual C++
MSSTL_SRC := win/stl/build.sh win/stl/dllcrt.c win/stl/px_excptptr.cpp $(wildcard win/stl/include/*.h) \
             $(wildcard third_party/msstl/src/*) $(wildcard third_party/msstl/inc/*)
$(BUILD)/win/MSVCP140.DLL: $(BUILD)/win/NTDLL.DLL $(MSSTL_SRC)
	sh win/stl/build.sh $(BUILD)/win

proxima.img: bootloader.efi $(SB_BOOT) $(LIMINE_TOOL) kernel.elf $(USER_PROGS) $(LIBC_PROGS) $(LIBCXX_PROGS) $(VK_PROGS) $(DESK_PROG) $(WIN_DLLS) limine/BOOTX64.EFI limine.cfg limine.conf tools/make_esp.py tools/apps.txt $(PXSIGN) $(SIGN_KEY)
	$(PYTHON) tools/make_esp.py

image: proxima.img

SMP ?= 4
# make run SB=1: firmware with Secure Boot on and this machine's keys
# enrolled (stage 48); it starts only a loader signed with db
SB ?= 0
ifeq ($(SB),1)
QEMU_FLAGS := -M q35,smm=on -global driver=cfi.pflash01,property=secure,value=on -m 512M -smp $(SMP) \
              -drive if=pflash,format=raw,unit=0,readonly=on,file=$(OVMF_SB_CODE) \
              -drive if=pflash,format=raw,unit=1,file=$(BUILD)/sb/OVMF_VARS_SB.fd \
              -drive file=proxima.img,format=raw
SB_RUN := $(BUILD)/sb/OVMF_VARS_SB.fd
else
QEMU_FLAGS := -M q35 -m 512M -smp $(SMP) -drive if=pflash,format=raw,readonly=on,file=ovmf.fd \
              -drive file=proxima.img,format=raw
SB_RUN :=
endif

# make run TPM=1: with a software TPM 2.0 (swtpm), so the machine key is
# sealed to the boot chain (stage 45). Its state stays in build/tpm.
TPM ?= 0
ifeq ($(TPM),1)
QEMU_FLAGS += -chardev socket,id=chrtpm,path=$(BUILD)/tpm/sock -tpmdev emulator,id=tpm0,chardev=chrtpm \
              -device tpm-tis,tpmdev=tpm0
TPM_START = mkdir -p $(BUILD)/tpm && (swtpm socket --tpmstate dir=$(BUILD)/tpm \
            --ctrl type=unixio,path=$(BUILD)/tpm/sock --tpm2 --flags not-need-init,startup-clear &) && sleep 1
else
TPM_START = true
endif

run: proxima.img $(SB_RUN)
	$(TPM_START)
	$(QEMU) $(QEMU_FLAGS) -serial stdio -vga std

# No screen at all (-vga none): the kernel boots headless and the shell is
# on this terminal, over the serial port.
run-headless: proxima.img $(SB_RUN)
	$(TPM_START)
	$(QEMU) $(QEMU_FLAGS) -serial stdio -display none -vga none

# Host unit tests for pure kernel code (built with the host compiler)
HOSTCC ?= cc
test: $(BUILD)/sched_plan_test $(BUILD)/hailmary_test $(BUILD)/fatname_test $(BUILD)/string_test $(BUILD)/chacha_test $(BUILD)/crypto_test $(BUILD)/chacha_fast_test $(BUILD)/poly1305_test
	$(BUILD)/sched_plan_test
	$(BUILD)/hailmary_test
	$(BUILD)/fatname_test
	$(BUILD)/string_test
	$(BUILD)/chacha_test
	$(BUILD)/crypto_test
	$(BUILD)/chacha_fast_test
	$(BUILD)/poly1305_test

# Stage 58: the 64-bit Poly1305 of sealed home files against Monocypher
$(BUILD)/poly1305_test: tests/poly1305_test.c kernel/include/poly1305_64.h third_party/monocypher/monocypher.c
	@mkdir -p $(BUILD)
	$(HOSTCC) -O2 -std=gnu11 -Wall -Wextra -Ikernel/include -Ithird_party/monocypher \
	    tests/poly1305_test.c third_party/monocypher/monocypher.c -o $@

# Stage 56: the kernel's vector ChaCha20 against Monocypher
$(BUILD)/chacha_fast_test: tests/chacha_fast_test.c kernel/crypto/chacha_simd.c kernel/include/chacha_fast.h third_party/monocypher/monocypher.c
	@mkdir -p $(BUILD)
	$(HOSTCC) -O2 -msse2 -std=gnu11 -Wall -Wextra -Wno-attributes -Ikernel/include -Ithird_party/monocypher \
	    tests/chacha_fast_test.c third_party/monocypher/monocypher.c -o $@

# libpxcrypto against published test vectors (tests/crypto_test.c)
CRYPTO_TEST_SRC := tests/crypto_test.c user/crypto/px_crypto.c user/crypto/sha256.c \
                   third_party/monocypher/monocypher.c third_party/monocypher/optional/monocypher-ed25519.c \
                   third_party/blake3/blake3.c third_party/blake3/blake3_dispatch.c third_party/blake3/blake3_portable.c
$(BUILD)/crypto_test: $(CRYPTO_TEST_SRC) tests/crypto_test_b3.h user/crypto/px_crypto.h
	@mkdir -p $(BUILD)/crypto_test.d
	$(HOSTCC) -O2 -msse2 $(CRYPTO_INC) $(B3_DEFS) -c third_party/blake3/blake3_sse2.c -o $(BUILD)/crypto_test.d/sse2.o
	$(HOSTCC) -O2 -msse4.1 $(CRYPTO_INC) $(B3_DEFS) -c third_party/blake3/blake3_sse41.c -o $(BUILD)/crypto_test.d/sse41.o
	$(HOSTCC) -O2 -mavx2 $(CRYPTO_INC) $(B3_DEFS) -c third_party/blake3/blake3_avx2.c -o $(BUILD)/crypto_test.d/avx2.o
	$(HOSTCC) -O2 -std=c11 -Wall -Wextra -DPX_CRYPTO_HOST -D_DEFAULT_SOURCE $(CRYPTO_INC) $(B3_DEFS) -Itests \
	    $(CRYPTO_TEST_SRC) $(BUILD)/crypto_test.d/sse2.o $(BUILD)/crypto_test.d/sse41.o $(BUILD)/crypto_test.d/avx2.o -o $@

# The kernel's ChaCha20 block against RFC 8439
$(BUILD)/chacha_test: tests/chacha_test.c kernel/arch/random.c
	@mkdir -p $(BUILD)
	$(HOSTCC) -std=c11 -Wall -Wextra -Wno-attributes -Ikernel/include tests/chacha_test.c -o $@

# The C library's string functions (SSE2 and AVX2 versions) against the host's
$(BUILD)/string_test: tests/string_test.c $(STRING_SRC)
	@mkdir -p $(BUILD)
	$(LIBC_CC) -O2 -Wall -Wextra -DPX_HOST_TEST tests/string_test.c $(STRING_SRC) -o $@

$(BUILD)/fatname_test: tests/fatname_test.c kernel/fs/fatname.c kernel/include/fatname.h
	@mkdir -p $(BUILD)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -Ikernel/include tests/fatname_test.c kernel/fs/fatname.c -o $@

$(BUILD)/sched_plan_test: tests/sched_plan_test.c kernel/sched/plan.c kernel/include/sched_plan.h
	@mkdir -p $(BUILD)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -Ikernel/include tests/sched_plan_test.c kernel/sched/plan.c -o $@

$(BUILD)/hailmary_test: tests/hailmary_test.c kernel/sched/hailmary.c kernel/sched/plan.c kernel/include/hailmary.h kernel/include/sched_plan.h
	@mkdir -p $(BUILD)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -Ikernel/include tests/hailmary_test.c kernel/sched/hailmary.c kernel/sched/plan.c -o $@

clean:
	rm -rf $(BUILD) bootloader.efi kernel.elf $(USER_PROGS) $(LIBC_PROGS) $(LIBCXX_PROGS) $(VK_PROGS) desktop.elf proxima.img

-include $(KERNEL_OBJS:.o=.d)
