@echo off
setlocal enabledelayedexpansion

echo =========================================
echo  Proxima OS V2 Build ^& Launch Script (Phase 0)
echo =========================================

:: Paths to tools
set CLANG="C:\Program Files\LLVM\bin\clang.exe"
set LLD="C:\Program Files\LLVM\bin\ld.lld.exe"
set QEMU="C:\Program Files\qemu\qemu-system-x86_64.exe"

:: Compile bootloader.c
echo Compiling bootloader...
%CLANG% -target x86_64-unknown-windows-coff -nostdlib -fuse-ld=lld -Wl,-entry:efi_main -Wl,-subsystem:efi_application -Wl,/opt:ref -O2 -flto -mno-sse -mno-avx bootloader.c -o bootloader.efi
if %ERRORLEVEL% neq 0 (
    echo Bootloader compilation failed.
    exit /b %ERRORLEVEL%
)

:: Compile kernel.c
echo Compiling kernel...
%CLANG% -target x86_64-none-elf -ffreestanding -mcmodel=kernel -mno-red-zone -mgeneral-regs-only -O2 -Wall -Wextra -c kernel.c -o kernel.o
if %ERRORLEVEL% neq 0 (
    echo Kernel compilation failed.
    exit /b %ERRORLEVEL%
)

:: Link kernel.elf
echo Linking kernel...
%LLD% -T linker.ld -o kernel.elf kernel.o
if %ERRORLEVEL% neq 0 (
    echo Linking failed.
    exit /b %ERRORLEVEL%
)

:: Compile hello.c
echo Compiling hello.c...
%CLANG% -target x86_64-none-elf -ffreestanding -O2 -Wall -Wextra -c hello.c -o hello.o
if %ERRORLEVEL% neq 0 (
    echo hello.c compilation failed.
    exit /b %ERRORLEVEL%
)

:: Link hello.elf
echo Linking hello.elf...
%LLD% -Ttext 0x400000 -o hello.elf hello.o
if %ERRORLEVEL% neq 0 (
    echo hello.elf linking failed.
    exit /b %ERRORLEVEL%
)

:: Run Python script to build the GPT FAT32 image
echo Creating GPT FAT32 disk image (proxima.img)...
python make_esp.py
if %ERRORLEVEL% neq 0 (
    echo Disk image creation failed.
    exit /b %ERRORLEVEL%
)

echo Build complete!
echo Launching QEMU...
%QEMU% -M q35 -m 512M -drive if=pflash,format=raw,readonly=on,file=ovmf.fd -drive file=proxima.img,format=raw -serial stdio -vga std

