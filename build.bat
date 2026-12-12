@echo off
setlocal enabledelayedexpansion

echo =========================================
echo  Proxima OS V2 Build ^& Launch Script
echo =========================================

:: Paths to tools
set CLANG="C:\Program Files\LLVM\bin\clang.exe"
set LLD="C:\Program Files\LLVM\bin\ld.lld.exe"
set QEMU="C:\Program Files\qemu\qemu-system-x86_64.exe"

set KCFLAGS=-target x86_64-none-elf -ffreestanding -mcmodel=kernel -mno-red-zone -mgeneral-regs-only -O2 -flto -Wall -Wextra -Ikernel\include

:: Compile bootloader
echo Compiling bootloader...
%CLANG% -target x86_64-unknown-windows-coff -nostdlib -fuse-ld=lld -Wl,-entry:efi_main -Wl,-subsystem:efi_application -Wl,/opt:ref -O2 -flto -mno-sse -mno-avx boot\bootloader.c -o bootloader.efi
if %ERRORLEVEL% neq 0 (
    echo Bootloader compilation failed.
    exit /b %ERRORLEVEL%
)

:: Compile every kernel source file into build\obj
echo Compiling kernel...
if not exist build\obj mkdir build\obj
set KOBJS=
for /r kernel %%F in (*.c) do (
    rem GUI and boot code are built for size, the hot paths for speed
    set "XF="
    for %%D in ("%%~dpF.") do if /i "%%~nxD"=="gui" set "XF=-Os"
    if /i "%%~nxF"=="main.c" set "XF=-Os"
    set "OBJ=build\obj\%%~nF_!RANDOM!.o"
    %CLANG% %KCFLAGS% !XF! -c "%%F" -o "!OBJ!"
    if !ERRORLEVEL! neq 0 (
        echo Kernel compilation failed: %%F
        exit /b 1
    )
    set "KOBJS=!KOBJS! !OBJ!"
)

:: Link kernel.elf
echo Linking kernel...
%LLD% --lto-O2 -T linker.ld -o kernel.elf !KOBJS!
if %ERRORLEVEL% neq 0 (
    echo Linking failed.
    exit /b %ERRORLEVEL%
)
rmdir /s /q build\obj

:: Compile and link the user programs
for %%P in (hello spin nap bench storm) do (
    echo Compiling user\%%P.c...
    %CLANG% -target x86_64-none-elf -ffreestanding -O2 -Wall -Wextra -c user\%%P.c -o %%P.o
    if !ERRORLEVEL! neq 0 (
        echo %%P.c compilation failed.
        exit /b 1
    )
    %LLD% -Ttext 0x400000 -o %%P.elf %%P.o
    if !ERRORLEVEL! neq 0 (
        echo %%P.elf linking failed.
        exit /b 1
    )
)

:: Build the GPT FAT32 image
echo Creating GPT FAT32 disk image (proxima.img)...
python tools\make_esp.py
if %ERRORLEVEL% neq 0 (
    echo Disk image creation failed.
    exit /b %ERRORLEVEL%
)

echo Build complete!
echo Launching QEMU...
%QEMU% -M q35 -m 512M -drive if=pflash,format=raw,readonly=on,file=ovmf.fd -drive file=proxima.img,format=raw -serial stdio -vga std
