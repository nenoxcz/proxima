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

KERNEL_SRCS := $(shell find kernel -name '*.c' | sort)
KERNEL_OBJS := $(patsubst %.c,$(BUILD)/%.o,$(KERNEL_SRCS))

# Link-time optimization: the source stays split into modules, the linker
# sees the whole kernel at once and inlines across them. LTO=0 turns it off.
# (Which files are built for size: KERNEL_COLD below.)
LTO ?= 1
ifeq ($(LTO),1)
KERNEL_LTO := -flto
KERNEL_LDFLAGS := --lto-O2
endif

KERNEL_CFLAGS := -target x86_64-none-elf -ffreestanding -mcmodel=kernel \
                 -mno-red-zone -mgeneral-regs-only -O2 -Wall -Wextra \
                 -Ikernel/include -MMD -MP $(KERNEL_LTO)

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
               kernel/lib/printk.c kernel/lib/lockstat.c

USER_CFLAGS := -target x86_64-none-elf -ffreestanding -O2 -Wall -Wextra

.PHONY: all image run run-headless clean test

all: image

bootloader.efi: boot/bootloader.c
	$(CC) $(BOOT_CFLAGS) $< -o $@

$(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(KERNEL_CFLAGS) $(if $(filter $(KERNEL_COLD),$<),-Os) -c $< -o $@

kernel.elf: $(KERNEL_OBJS) linker.ld
	$(LD) $(KERNEL_LDFLAGS) -T linker.ld -o $@ $(KERNEL_OBJS)

USER_PROGS := hello.elf spin.elf nap.elf bench.elf storm.elf perm.elf udp.elf netwait.elf tcp.elf tcpb.elf httpd.elf matmul.elf pages.elf vmtest.elf

$(BUILD)/user/%.o: user/%.c user/proxima.h user/matmul_core.h
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

%.elf: $(BUILD)/user/%.o
	$(LD) -Ttext 0x400000 -o $@ $<

# Programs on mlibc (build it first: third_party/mlibc-proxima/build.sh).
# Skipped when the sysroot is not there.
SYSROOT ?= build/sysroot
LIBC_DIR := $(SYSROOT)/usr
LIBC_PROGS := $(if $(wildcard $(LIBC_DIR)/lib/libc.a),chello.elf cthread.elf cbig.elf cbench.elf cdisk.elf cwrite.elf cmp.elf cdir.elf)
LIBC_CC ?= clang-20
LIBC_CFLAGS := --target=x86_64-unknown-none-elf -nostdinc -isystem $(LIBC_DIR)/include \
               -isystem $(shell $(LIBC_CC) -print-resource-dir)/include -O2 -Wall -Wextra \
               -fno-stack-protector -mno-red-zone -fno-pic
$(BUILD)/user/libc/%.o: user/libc/%.c
	@mkdir -p $(dir $@)
	$(LIBC_CC) $(LIBC_CFLAGS) -c $< -o $@
$(LIBC_PROGS): %.elf: $(BUILD)/user/libc/%.o
	$(LD) -static -Ttext 0x400000 -o $@ $(LIBC_DIR)/lib/crt1.o $(LIBC_DIR)/lib/crti.o $< \
	      $(LIBC_DIR)/lib/libc.a $(LIBC_DIR)/lib/crtn.o

# C++ programs: LLVM libc++ on mlibc, when third_party/libcxx-proxima/build.sh
# has installed it. Static, with libunwind for exceptions and compiler-rt's
# builtins for the few helper routines the compiler calls.
LIBCXX_PROGS := $(if $(wildcard $(LIBC_DIR)/lib/libc++.a),cxxtest.elf)
LIBCXX_CXX ?= clang++-20
LIBCXX_FLAGS := --target=x86_64-unknown-none-elf --sysroot=$(SYSROOT) -nostdinc++ \
                -isystem $(LIBC_DIR)/include/c++/v1 -D_GNU_SOURCE \
                -O2 -Wall -Wextra -fno-stack-protector -fno-pic -std=c++20
CLANG_RT := $(shell $(LIBC_CC) --rtlib=compiler-rt --target=x86_64-linux-gnu -print-libgcc-file-name)
$(BUILD)/user/libcxx/%.o: user/libcxx/%.cpp
	@mkdir -p $(dir $@)
	$(LIBCXX_CXX) $(LIBCXX_FLAGS) -c $< -o $@
$(LIBCXX_PROGS): %.elf: $(BUILD)/user/libcxx/%.o
	$(LD) -static --eh-frame-hdr -Ttext 0x400000 -L$(LIBC_DIR)/lib -o $@ $(LIBC_DIR)/lib/crt1.o $(LIBC_DIR)/lib/crti.o $< \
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
$(BUILD)/user/vulkan/%.o: user/vulkan/%.cpp $(wildcard user/vulkan/*.h)
	@mkdir -p $(dir $@)
	$(LIBCXX_CXX) $(LIBCXX_FLAGS) -Wno-missing-field-initializers -I$(VK_SRC)/include -Iuser/vulkan -c $< -o $@
$(VK_PROGS): %.elf: $(BUILD)/user/vulkan/%.o $(VK_LIBS)
	$(LD) -static --eh-frame-hdr -Ttext 0x400000 -L$(LIBC_DIR)/lib -o $@ $(LIBC_DIR)/lib/crt1.o $(LIBC_DIR)/lib/crti.o $< \
	      --start-group $(VK_LIBS) $(LIBC_DIR)/lib/libc++.a $(LIBC_DIR)/lib/libc++abi.a \
	      $(LIBC_DIR)/lib/libunwind.a $(LIBC_DIR)/lib/libc.a $(LIBC_DIR)/lib/libm.a $(CLANG_RT) --end-group \
	      $(LIBC_DIR)/lib/crtn.o

limine/BOOTX64.EFI:
	@echo "limine/BOOTX64.EFI is missing. Run: git submodule update --init" && exit 1

proxima.img: bootloader.efi kernel.elf $(USER_PROGS) $(LIBC_PROGS) $(LIBCXX_PROGS) $(VK_PROGS) limine/BOOTX64.EFI limine.cfg limine.conf tools/make_esp.py
	$(PYTHON) tools/make_esp.py

image: proxima.img

SMP ?= 4
QEMU_FLAGS := -M q35 -m 512M -smp $(SMP) -drive if=pflash,format=raw,readonly=on,file=ovmf.fd \
              -drive file=proxima.img,format=raw

run: proxima.img
	$(QEMU) $(QEMU_FLAGS) -serial stdio -vga std

run-headless: proxima.img
	$(QEMU) $(QEMU_FLAGS) -serial stdio -display none

# Host unit tests for pure kernel code (built with the host compiler)
HOSTCC ?= cc
test: $(BUILD)/sched_plan_test $(BUILD)/hailmary_test $(BUILD)/fatname_test
	$(BUILD)/sched_plan_test
	$(BUILD)/hailmary_test
	$(BUILD)/fatname_test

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
	rm -rf $(BUILD) bootloader.efi kernel.elf $(USER_PROGS) $(LIBC_PROGS) $(LIBCXX_PROGS) $(VK_PROGS) proxima.img

-include $(KERNEL_OBJS:.o=.d)
