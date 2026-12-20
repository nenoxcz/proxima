#define ENABLE_KASLR        0
#define ENABLE_COALESCING   0
#define ENABLE_AVX          1

#define EFIAPI __attribute__((ms_abi))

typedef unsigned long long UINTN;
typedef long long INTN;
typedef unsigned char UINT8;
typedef unsigned short UINT16;
typedef unsigned int UINT32;
typedef unsigned long long UINT64;
typedef void* EFI_HANDLE;
typedef INTN EFI_STATUS;
typedef unsigned short CHAR16;
typedef unsigned char BOOLEAN;

typedef struct {
    UINT8  e_ident[16];
    UINT16 e_type;
    UINT16 e_machine;
    UINT32 e_version;
    UINT64 e_entry;
    UINT64 e_phoff;
    UINT64 e_shoff;
    UINT32 e_flags;
    UINT16 e_ehsize;
    UINT16 e_phentsize;
    UINT16 e_phnum;
    UINT16 e_shentsize;
    UINT16 e_shnum;
    UINT16 e_shstrndx;
} Elf64_Ehdr;

typedef struct {
    UINT32 p_type;
    UINT32 p_flags;
    UINT64 p_offset;
    UINT64 p_vaddr;
    UINT64 p_paddr;
    UINT64 p_filesz;
    UINT64 p_memsz;
    UINT64 p_align;
} Elf64_Phdr;

struct limine_framebuffer {
    UINT64 address;
    UINT64 width;
    UINT64 height;
    UINT64 pitch;
    UINT16 bpp;
    UINT8  memory_model;
    UINT8  red_mask_size;
    UINT8  red_mask_shift;
    UINT8  green_mask_size;
    UINT8  green_mask_shift;
    UINT8  blue_mask_size;
    UINT8  blue_mask_shift;
    UINT8  unused[7];
    UINT64 edid_size;
    UINT64 edid;
    UINT64 mode_count;
    UINT64 modes;
};

struct limine_framebuffer_response {
    UINT64 revision;
    UINT64 framebuffer_count;
    UINT64 framebuffers;
};

struct limine_memmap_entry {
    UINT64 base;
    UINT64 length;
    UINT64 type;
};

struct limine_memmap_response {
    UINT64 revision;
    UINT64 entry_count;
    UINT64 entries;
};

void* find_signature(void* start, void* end, const void* signature, UINTN sig_len) {
    UINT8* ptr = (UINT8*)start;
    UINT8* limit = (UINT8*)end - sig_len;
    for (; ptr <= limit; ptr++) {
        int match = 1;
        for (UINTN i = 0; i < sig_len; i++) {
            if (ptr[i] != ((UINT8*)signature)[i]) {
                match = 0;
                break;
            }
        }
        if (match) {
            return ptr;
        }
    }
    return 0;
}

void enable_sse_avx() {
    UINT64 cr0, cr4;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    cr0 &= ~(1ULL << 2);
    cr0 |= (1ULL << 1);
    __asm__ volatile("mov %0, %%cr0" : : "r"(cr0));

    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    cr4 |= (1ULL << 9);
    cr4 |= (1ULL << 10);
    
#if ENABLE_AVX
    UINT32 eax = 0, ebx = 0, ecx = 0, edx = 0;
    __asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(1), "c"(0));
    // CPUID.1:ECX bit 26 says the CPU has XSAVE; bit 27 (OSXSAVE) only says
    // whether CR4.OSXSAVE is already on, which it is not yet. Checking 27 left
    // OSXSAVE off on CPUs with AVX, and the xsetbv below then faulted (#UD).
    if (ecx & (1 << 26)) {
        cr4 |= (1ULL << 18);
    }
#endif

    __asm__ volatile("mov %0, %%cr4" : : "r"(cr4));

#if ENABLE_AVX
    if ((ecx & (1 << 26)) && (ecx & (1 << 28))) {
        UINT64 xcr0 = 7;
        __asm__ volatile("xsetbv" : : "c"(0), "a"((UINT32)xcr0), "d"((UINT32)(xcr0 >> 32)));
    }
#endif
}


#define PORT 0x3F8

// --- Simple Serial I/O Driver ---
static inline void outb(unsigned short port, unsigned char val) {
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}

static inline unsigned char inb(unsigned short port) {
    unsigned char val;
    __asm__ volatile("inb %1, %0" : "=a"(val) : "Nd"(port));
    return val;
}

void init_serial() {
    outb(PORT + 1, 0x00);    // Disable all interrupts
    outb(PORT + 3, 0x80);    // Enable DLAB (set baud rate divisor)
    outb(PORT + 0, 0x03);    // Set divisor to 3 (lo byte) 38400 baud
    outb(PORT + 1, 0x00);    //                  (hi byte)
    outb(PORT + 3, 0x03);    // 8 bits, no parity, one stop bit
    outb(PORT + 2, 0xC7);    // Enable FIFO, clear them, with 14-byte threshold
    outb(PORT + 4, 0x0B);    // IRQs enabled, RTS/DSR set
}

int is_transmit_empty() {
    return inb(PORT + 5) & 0x20;
}

void write_serial(char a) {
    while (is_transmit_empty() == 0);
    outb(PORT, a);
}

void print_serial(const char* s) {
    for (int i = 0; s[i] != '\0'; i++) {
        if (s[i] == '\n') {
            write_serial('\r');
        }
        write_serial(s[i]);
    }
}

void print_hex(UINT64 val) {
    char buf[19];
    buf[0] = '0';
    buf[1] = 'x';
    for (int i = 0; i < 16; i++) {
        int nibble = (val >> ((15 - i) * 4)) & 0xF;
        buf[i+2] = (nibble < 10) ? ('0' + nibble) : ('a' + nibble - 10);
    }
    buf[18] = '\0';
    print_serial(buf);
}

// --- UEFI Definitions ---
typedef struct {
    UINT32 Data1;
    UINT16 Data2;
    UINT16 Data3;
    UINT8  Data4[8];
} __attribute__((packed)) EFI_GUID;

typedef struct {
    UINT64 Signature;
    UINT32 Revision;
    UINT32 HeaderSize;
    UINT32 CRC32;
    UINT32 Reserved;
} EFI_TABLE_HEADER;

typedef struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL {
    void* Reset;
    void* OutputString;
    void* TestString;
    void* ClearScreen;
    void* SetAttribute;
    void* SetCursorPosition;
    void* EnableCursor;
    void* Mode;
} EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL;

typedef struct {
    EFI_TABLE_HEADER Hdr;
    void* RaiseTPL;
    void* RestoreTPL;
    EFI_STATUS (EFIAPI *AllocatePages)(UINTN Type, UINTN MemoryType, UINTN Pages, UINT64* Memory);
    EFI_STATUS (EFIAPI *FreePages)(UINT64 Memory, UINTN Pages);
    EFI_STATUS (EFIAPI *GetMemoryMap)(UINTN* MemoryMapSize, void* MemoryMap, UINTN* MapKey, UINTN* DescriptorSize, UINT32* DescriptorVersion);
    EFI_STATUS (EFIAPI *AllocatePool)(UINTN PoolType, UINTN Size, void** Buffer);
    EFI_STATUS (EFIAPI *FreePool)(void* Buffer);
    void* CreateEvent;
    void* SetTimer;
    void* WaitForEvent;
    void* SignalEvent;
    void* CloseEvent;
    void* CheckEvent;
    void* InstallProtocolInterface;
    void* ReinstallProtocolInterface;
    void* UninstallProtocolInterface;
    EFI_STATUS (EFIAPI *HandleProtocol)(EFI_HANDLE Handle, EFI_GUID* Protocol, void** Interface);
    void* Reserved;
    void* RegisterProtocolNotify;
    void* LocateHandle;
    void* LocateDevicePath;
    void* InstallConfigurationTable;
    // Image Services
    EFI_STATUS (EFIAPI *LoadImage)(BOOLEAN BootPolicy, EFI_HANDLE ParentImageHandle, void* DevicePath, void* SourceBuffer, UINTN SourceSize, EFI_HANDLE* ImageHandle);
    EFI_STATUS (EFIAPI *StartImage)(EFI_HANDLE ImageHandle, UINTN* ExitDataSize, CHAR16** ExitData);
    void* Exit;
    void* UnloadImage;
    EFI_STATUS (EFIAPI *ExitBootServices)(EFI_HANDLE ImageHandle, UINTN MapKey);
    void* GetNextMonotonicCount;
    void* Stall;
    void* SetWatchdogTimer;
    EFI_STATUS (EFIAPI *ConnectController)(EFI_HANDLE ControllerHandle, EFI_HANDLE* DriverImageHandle, void* RemainingDevicePath, BOOLEAN Recursive);
    void* DisconnectController;
    // Open and Close Protocol Services
    void* OpenProtocol;
    void* CloseProtocol;
    void* OpenProtocolInformation;
    // Library Services
    void* ProtocolsPerHandle;
    EFI_STATUS (EFIAPI *LocateHandleBuffer)(UINTN SearchType, EFI_GUID* Protocol, void* SearchKey, UINTN* NoHandles, EFI_HANDLE** Buffer);
    EFI_STATUS (EFIAPI *LocateProtocol)(EFI_GUID* Protocol, void* Registration, void** Interface);
    void* InstallMultipleProtocolInterfaces;
    void* UninstallMultipleProtocolInterfaces;
    void* CalculateCrc32;
    void (EFIAPI *CopyMem)(void* Destination, void* Source, UINTN Length);
    void (EFIAPI *SetMem)(void* Buffer, UINTN Size, UINT8 Value);
} EFI_BOOT_SERVICES;

typedef struct {
    EFI_TABLE_HEADER Hdr;
    CHAR16* FirmwareVendor;
    UINT32 FirmwareRevision;
    EFI_HANDLE ConsoleInHandle;
    void* ConIn;
    EFI_HANDLE ConsoleOutHandle;
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL* ConOut;
    EFI_HANDLE StandardErrorHandle;
    void* StdErr;
    void* RuntimeServices;
    EFI_BOOT_SERVICES* BootServices;
    UINTN NumberOfTableEntries;
    void* ConfigurationTable;
} EFI_SYSTEM_TABLE;

// The kernel reads everything the loader hands it through the window at
// 0xffffffff80000000, which covers the first 2 GB of physical memory. On a
// machine with more RAM, UEFI may put pool memory above that, so these
// allocations ask for pages below 2 GB.
#define LOW_LIMIT 0x7FFFFFFFULL
static EFI_STATUS alloc_low_pages(EFI_SYSTEM_TABLE* st, UINTN pages, UINT64* out) {
    UINT64 addr = LOW_LIMIT;
    EFI_STATUS s = st->BootServices->AllocatePages(1 /* AllocateMaxAddress */, 2, pages, &addr);
    *out = s == 0 ? addr : 0;
    return s;
}
static void alloc_low(EFI_SYSTEM_TABLE* st, UINTN size, void** out) {
    UINT64 a = 0;
    alloc_low_pages(st, (size + 4095) / 4096, &a);
    *out = (void*)a;
}


typedef struct {
    EFI_GUID VendorGuid;
    void* VendorTable;
} EFI_CONFIGURATION_TABLE;

static int guid_eq(const EFI_GUID* a, const EFI_GUID* b) {
    const UINT8* x = (const UINT8*)a;
    const UINT8* y = (const UINT8*)b;
    for (int i = 0; i < 16; i++) if (x[i] != y[i]) return 0;
    return 1;
}

// ACPI 2.0 RSDP if the firmware has one, else ACPI 1.0
static UINT64 find_acpi_rsdp(EFI_SYSTEM_TABLE* st) {
    EFI_GUID acpi20 = { 0x8868e871, 0xe4f1, 0x11d3, { 0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81 } };
    EFI_GUID acpi10 = { 0xeb9d2d30, 0x2d88, 0x11d3, { 0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d } };
    EFI_CONFIGURATION_TABLE* tables = (EFI_CONFIGURATION_TABLE*)st->ConfigurationTable;
    UINT64 found = 0;
    for (UINTN i = 0; i < st->NumberOfTableEntries; i++) {
        if (guid_eq(&tables[i].VendorGuid, &acpi20)) return (UINT64)tables[i].VendorTable;
        if (guid_eq(&tables[i].VendorGuid, &acpi10)) found = (UINT64)tables[i].VendorTable;
    }
    return found;
}

typedef struct _EFI_FILE_PROTOCOL EFI_FILE_PROTOCOL;
typedef struct _EFI_SIMPLE_FILE_SYSTEM_PROTOCOL EFI_SIMPLE_FILE_SYSTEM_PROTOCOL;

struct _EFI_SIMPLE_FILE_SYSTEM_PROTOCOL {
    UINT64 Revision;
    EFI_STATUS (EFIAPI *OpenVolume)(EFI_SIMPLE_FILE_SYSTEM_PROTOCOL* This, EFI_FILE_PROTOCOL** Root);
};

typedef struct {
    UINT32 Revision;
    EFI_HANDLE ParentImage;
    EFI_SYSTEM_TABLE* SystemTable;
    EFI_HANDLE DeviceHandle;
} EFI_LOADED_IMAGE_PROTOCOL;

typedef struct {
    UINT64 Size;
    UINT64 FileSize;
    UINT64 PhysicalSize;
} EFI_FILE_INFO;

typedef struct {
    UINT32 Type;
    UINT32 Padding; // Alignment padding
    UINT64 PhysicalStart;
    UINT64 VirtualStart;
    UINT64 NumberOfPages;
    UINT64 Attribute;
} EFI_MEMORY_DESCRIPTOR;

struct _EFI_FILE_PROTOCOL {
    UINT64 Revision;
    EFI_STATUS (EFIAPI *Open)(EFI_FILE_PROTOCOL* This, EFI_FILE_PROTOCOL** NewHandle, CHAR16* FileName, UINT64 OpenMode, UINT64 Attributes);
    EFI_STATUS (EFIAPI *Close)(EFI_FILE_PROTOCOL* This);
    void* Delete;
    EFI_STATUS (EFIAPI *Read)(EFI_FILE_PROTOCOL* This, UINTN* BufferSize, void* Buffer);
    void* Write;
    void* GetPosition;
    void* SetPosition;
    EFI_STATUS (EFIAPI *GetInfo)(EFI_FILE_PROTOCOL* This, EFI_GUID* InformationType, UINTN* BufferSize, void* Buffer);
    void* SetInfo;
    void* Flush;
};


// --- GOP Protocol Structures ---
typedef enum {
    PixelRedGreenBlueReserved8BitPerColor,
    PixelBlueGreenRedReserved8BitPerColor,
    PixelBitMask,
    PixelBltOnly,
    PixelFormatMax
} EFI_GRAPHICS_PIXEL_FORMAT;

typedef struct {
    UINT32 Version;
    UINT32 HorizontalResolution;
    UINT32 VerticalResolution;
    EFI_GRAPHICS_PIXEL_FORMAT PixelFormat;
    UINT32 PixelInformation[4];
    UINT32 PixelsPerScanLine;
} EFI_GRAPHICS_OUTPUT_MODE_INFORMATION;

typedef struct {
    UINT32 MaxMode;
    UINT32 Mode;
    EFI_GRAPHICS_OUTPUT_MODE_INFORMATION* Info;
    UINTN SizeOfInfo;
    UINT64 FrameBufferBase;
    UINTN FrameBufferSize;
} EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE;

typedef struct _EFI_GRAPHICS_OUTPUT_PROTOCOL {
    void* QueryMode;
    void* SetMode;
    void* Blt;
    EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE* Mode;
} EFI_GRAPHICS_OUTPUT_PROTOCOL;

void connect_all_controllers(EFI_SYSTEM_TABLE* SystemTable) {
    UINTN no_handles = 0;
    EFI_HANDLE* handles = 0;
    // SearchType 0 = AllHandles
    EFI_STATUS status = SystemTable->BootServices->LocateHandleBuffer(0, 0, 0, &no_handles, &handles);
    if (status == 0 && handles != 0) {
        for (UINTN i = 0; i < no_handles; i++) {
            SystemTable->BootServices->ConnectController(handles[i], 0, 0, 1);
        }
        SystemTable->BootServices->FreePool(handles);
    }
}

// --- Verified and measured boot (stage 45, Boot Hop) -------------------------

// boot/bootsig.c: 0 good (body length, signer key), -1 no signature, -2 bad
int bl_verify_kernel(const UINT8* buf, UINT64 size, UINT64* body, UINT8 key[32]);

// EFI_TCG2_PROTOCOL (TCG EFI Protocol Specification): only HashLogExtendEvent
typedef struct EFI_TCG2_PROTOCOL {
    void* GetCapability;
    void* GetEventLog;
    EFI_STATUS (EFIAPI *HashLogExtendEvent)(struct EFI_TCG2_PROTOCOL* This, UINT64 Flags,
                                            UINT64 DataToHash, UINT64 DataToHashLen, void* EfiTcgEvent);
    void* SubmitCommand;
    void* GetActivePcrBanks;
    void* SetActivePcrBanks;
    void* GetResultOfSetActivePcrBanks;
} EFI_TCG2_PROTOCOL;

#pragma pack(push, 1)
typedef struct {
    UINT32 Size;
    UINT32 HeaderSize;
    UINT16 HeaderVersion;
    UINT32 PCRIndex;
    UINT32 EventType;
    UINT8  Event[32];
} PX_TCG2_EVENT;
#pragma pack(pop)

#define PX_KERNEL_PCR 8
#define EV_IPL 0x0D

// The TPM's PCR 8 gets the key that signed the kernel this loader just
// checked. Secrets the kernel seals to PCR 4 (this loader, as the firmware
// measured it) and PCR 8 come back only while this loader boots a kernel
// signed with this key; any other loader, or this one with another key,
// gives the TPM other values. No TPM: nothing to do.
static void measure_kernel_signer(EFI_SYSTEM_TABLE* st, const UINT8 key[32]) {
    __attribute__((aligned(16))) EFI_GUID tcg2_guid = { 0x607F766C, 0x7455, 0x42BE, { 0x93, 0x0B, 0xE4, 0xD7, 0x6D, 0xB2, 0x72, 0x0F } };
    EFI_TCG2_PROTOCOL* tcg2 = 0;
    if (st->BootServices->LocateProtocol(&tcg2_guid, 0, (void**)&tcg2) != 0 || !tcg2) {
        print_serial("[BL] No TPM: kernel signer not measured\n");
        return;
    }
    static UINT8 what[64] = "proxima verified kernel signer v1";
    for (int i = 0; i < 32; i++) what[32 + i] = key[i];
    static PX_TCG2_EVENT ev;
    static const char desc[32] = "Proxima kernel signer";
    ev.Size = sizeof ev;
    ev.HeaderSize = 14;
    ev.HeaderVersion = 1;
    ev.PCRIndex = PX_KERNEL_PCR;
    ev.EventType = EV_IPL;
    for (int i = 0; i < 32; i++) ev.Event[i] = (UINT8)desc[i];
    EFI_STATUS r = tcg2->HashLogExtendEvent(tcg2, 0, (UINT64)(UINTN)what, sizeof what, &ev);
    print_serial(r == 0 ? "[BL] Kernel signer measured into PCR 8\n" : "[BL] Warning: TPM measurement failed\n");
}

// Stage 48 (Lock Hop): is UEFI Secure Boot on? The firmware has already
// checked this loader's signature against db before starting it, and it
// checks LIMINE.EFI the same way at LoadImage. The kernel this loader then
// reads itself is checked by bl_verify_kernel, with or without Secure Boot.
typedef struct {
    EFI_TABLE_HEADER Hdr;
    void* GetTime;
    void* SetTime;
    void* GetWakeupTime;
    void* SetWakeupTime;
    void* SetVirtualAddressMap;
    void* ConvertPointer;
    EFI_STATUS (EFIAPI *GetVariable)(CHAR16* Name, EFI_GUID* Vendor, UINT32* Attributes, UINTN* DataSize, void* Data);
} PX_EFI_RUNTIME_SERVICES;

static int efi_byte_var(EFI_SYSTEM_TABLE* st, CHAR16* name) {
    __attribute__((aligned(16))) EFI_GUID global = { 0x8BE4DF61, 0x93CA, 0x11D2, { 0xAA, 0x0D, 0x00, 0xE0, 0x98, 0x03, 0x2B, 0x8C } };
    PX_EFI_RUNTIME_SERVICES* rt = (PX_EFI_RUNTIME_SERVICES*)st->RuntimeServices;
    if (!rt || !rt->GetVariable) return -1;
    UINT8 v = 0;
    UINTN n = 1;
    UINT32 attr = 0;
    if (rt->GetVariable(name, &global, &attr, &n, &v) != 0 || n != 1) return -1;
    return v;
}

static void report_secure_boot(EFI_SYSTEM_TABLE* st) {
    static CHAR16 sb_name[] = { 'S','e','c','u','r','e','B','o','o','t',0 };
    static CHAR16 setup_name[] = { 'S','e','t','u','p','M','o','d','e',0 };
    int sb = efi_byte_var(st, sb_name), setup = efi_byte_var(st, setup_name);
    if (sb == 1) print_serial("[BL] Secure Boot: on (this loader's signature was checked by the firmware)\n");
    else if (setup == 1) print_serial("[BL] Secure Boot: off, firmware in setup mode (keys can be enrolled)\n");
    else if (sb == 0) print_serial("[BL] Secure Boot: off\n");
    else print_serial("[BL] Secure Boot: not offered by this firmware\n");
}

static void halt_forever(const char* why) {
    print_serial(why);
    while (1) __asm__ volatile("cli; hlt");
}

void fallback_to_limine(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE* SystemTable, EFI_SIMPLE_FILE_SYSTEM_PROTOCOL* sfsp) {
    print_serial("[BL] Initiating fallback to Limine...\n");
    if (!sfsp) {
        print_serial("[BL] Error: SFSP not available for fallback!\n");
        return;
    }
    EFI_FILE_PROTOCOL* root = 0;
    EFI_STATUS status = sfsp->OpenVolume(sfsp, &root);
    if (status != 0 || root == 0) {
        print_serial("[BL] Error: OpenVolume failed for fallback\n");
        return;
    }
    
    EFI_FILE_PROTOCOL* file = 0;
    status = root->Open(root, &file, L"EFI\\BOOT\\LIMINE.EFI", 1, 0);
    if (status != 0 || file == 0) {
        print_serial("[BL] Error: Open LIMINE.EFI failed\n");
        root->Close(root);
        return;
    }
    
    __attribute__((aligned(16))) EFI_GUID file_info_guid = { 0x09576E92, 0x6D3F, 0x11D2, { 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };
    UINTN info_size = 0;
    file->GetInfo(file, &file_info_guid, &info_size, 0);
    
    void* info_buf = 0;
    SystemTable->BootServices->AllocatePool(2, info_size, &info_buf);
    if (info_buf == 0) {
        print_serial("[BL] Error: AllocatePool for file info failed\n");
        file->Close(file);
        root->Close(root);
        return;
    }
    
    file->GetInfo(file, &file_info_guid, &info_size, info_buf);
    EFI_FILE_INFO* file_info = (EFI_FILE_INFO*)info_buf;
    UINTN file_size = file_info->FileSize;
    SystemTable->BootServices->FreePool(info_buf);
    
    print_serial("[BL] LIMINE.EFI size: ");
    print_hex(file_size);
    print_serial("\n");
    
    void* limine_buf = 0;
    status = SystemTable->BootServices->AllocatePool(2, file_size, &limine_buf);
    if (status != 0 || limine_buf == 0) {
        print_serial("[BL] Error: AllocatePool for LIMINE.EFI failed\n");
        file->Close(file);
        root->Close(root);
        return;
    }
    
    UINTN read_size = file_size;
    status = file->Read(file, &read_size, limine_buf);
    file->Close(file);
    root->Close(root);
    
    if (status != 0) {
        print_serial("[BL] Error: Read LIMINE.EFI failed\n");
        SystemTable->BootServices->FreePool(limine_buf);
        return;
    }
    
    print_serial("[BL] LIMINE.EFI loaded, calling LoadImage...\n");
    EFI_HANDLE limine_image = 0;
    status = SystemTable->BootServices->LoadImage(0, ImageHandle, 0, limine_buf, file_size, &limine_image);
    SystemTable->BootServices->FreePool(limine_buf);
    
    if (status != 0) {
        print_serial("[BL] Error: LoadImage of LIMINE.EFI failed (");
        print_hex(status);
        print_serial(")\n");
        return;
    }
    
    print_serial("[BL] StartImage on LIMINE.EFI...\n");
    UINTN exit_data_size = 0;
    CHAR16* exit_data = 0;
    status = SystemTable->BootServices->StartImage(limine_image, &exit_data_size, &exit_data);
    print_serial("[BL] Limine exited with status: ");
    print_hex(status);
    print_serial("\n");
}

// --- Entry Point ---

EFI_STATUS EFIAPI efi_main(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable) {
    int kernel_verified = 0;     // stage 45: kernel.elf signature checked
    EFI_HANDLE entry_image_handle = ImageHandle;
    EFI_SYSTEM_TABLE* entry_system_table = SystemTable;
    EFI_BOOT_SERVICES* entry_boot_services = SystemTable ? SystemTable->BootServices : 0;

    init_serial();
    print_serial("[BL] hello\n");
    if (entry_system_table) report_secure_boot(entry_system_table);
    
    print_serial("ImageHandle: ");
    print_hex((UINT64)entry_image_handle);
    print_serial("\n");
    
    print_serial("SystemTable: ");
    print_hex((UINT64)entry_system_table);
    print_serial("\n");
    
    print_serial("sizeof(EFI_GUID): ");
    print_hex(sizeof(EFI_GUID));
    print_serial("\n");
    
    if (entry_system_table) {
        print_serial("Signature: ");
        print_hex(entry_system_table->Hdr.Signature);
        print_serial("\n");
        
        print_serial("BootServices: ");
        print_hex((UINT64)entry_boot_services);
        print_serial("\n");
    }

    // Define GOP GUID locally with 16-byte alignment to avoid relocation/alignment issues
    __attribute__((aligned(16))) EFI_GUID gop_guid = { 0x9042a9de, 0x23dc, 0x4a38, { 0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a } };

    print_serial("gop_guid address: ");
    print_hex((UINT64)&gop_guid);
    print_serial("\n");

    UINT64* guid_ptr = (UINT64*)&gop_guid;
    print_serial("GUID low: ");
    print_hex(guid_ptr[0]);
    print_serial("\n");
    print_serial("GUID high: ");
    print_hex(guid_ptr[1]);
    print_serial("\n");

    // Force bind driver to all controllers (e.g. initialize GOP graphics)
    // Commented out to prevent SimpleFileSystem handle disconnection
    // print_serial("[BL] Connecting all controllers...\n");
    // connect_all_controllers(SystemTable);
    // print_serial("[BL] Controllers connected\n");

    // Initialize Graphics Output Protocol (GOP)
    EFI_GRAPHICS_OUTPUT_PROTOCOL* gop = 0;
    
    // 1. Try finding via LocateHandleBuffer (ByProtocol)
    UINTN no_gop_handles = 0;
    EFI_HANDLE* gop_handles = 0;
    EFI_STATUS status = SystemTable->BootServices->LocateHandleBuffer(2, &gop_guid, 0, &no_gop_handles, &gop_handles);
    print_serial("LocateHandleBuffer GOP Status: ");
    print_hex(status);
    print_serial("\n");
    
    if (status == 0 && gop_handles != 0) {
        print_serial("Found GOP Handles: ");
        print_hex(no_gop_handles);
        print_serial("\n");
        if (no_gop_handles > 0) {
            status = SystemTable->BootServices->HandleProtocol(gop_handles[0], &gop_guid, (void**)&gop);
            print_serial("GOP HandleProtocol Status: ");
            print_hex(status);
            print_serial("\n");
        }
        SystemTable->BootServices->FreePool(gop_handles);
    }
    
    // 2. Try ConsoleOutHandle
    if (gop == 0) {
        status = SystemTable->BootServices->HandleProtocol(SystemTable->ConsoleOutHandle, &gop_guid, (void**)&gop);
        print_serial("ConsoleOutHandle HandleProtocol Status: ");
        print_hex(status);
        print_serial("\n");
    }
    
    // 3. Try LocateProtocol
    if (gop == 0) {
        status = SystemTable->BootServices->LocateProtocol(&gop_guid, 0, (void**)&gop);
        print_serial("LocateProtocol Status: ");
        print_hex(status);
        print_serial("\n");
    }

    // 4. Exhaustive Scan of ALL Handles in the system
    if (gop == 0) {
        print_serial("[BL] Scanning all system handles for GOP...\n");
        UINTN all_handles_count = 0;
        EFI_HANDLE* all_handles = 0;
        status = SystemTable->BootServices->LocateHandleBuffer(0, 0, 0, &all_handles_count, &all_handles);
        if (status == 0 && all_handles != 0) {
            print_serial("All handles count: ");
            print_hex(all_handles_count);
            print_serial("\n");
            for (UINTN i = 0; i < all_handles_count; i++) {
                EFI_GRAPHICS_OUTPUT_PROTOCOL* test_gop = 0;
                EFI_STATUS test_status = SystemTable->BootServices->HandleProtocol(all_handles[i], &gop_guid, (void**)&test_gop);
                if (test_status == 0 && test_gop != 0) {
                    print_serial("Found GOP on handle index: ");
                    print_hex(i);
                    print_serial("\n");
                    gop = test_gop;
                    break;
                }
            }
            SystemTable->BootServices->FreePool(all_handles);
        }
    }

    // 5. Try UGA Draw Protocol as fallback
    if (gop == 0) {
        print_serial("[BL] Trying UGA Draw Protocol fallback...\n");
        EFI_GUID uga_guid = { 0x607F766C, 0x4374, 0x11D4, { 0x9A, 0x34, 0x00, 0x90, 0x27, 0x3F, 0xC1, 0x4D } };
        void* uga = 0;
        status = SystemTable->BootServices->LocateProtocol(&uga_guid, 0, &uga);
        print_serial("LocateProtocol UGA Status: ");
        print_hex(status);
        print_serial("\n");
    }
    if (gop == 0) {
        print_serial("[BL] Warning: GOP not found, graphics rendering skipped.\n");
    } else {
        UINT32 width = gop->Mode->Info->HorizontalResolution;
        UINT32 height = gop->Mode->Info->VerticalResolution;
        UINT32* fb_base = (UINT32*)gop->Mode->FrameBufferBase;
        UINTN fb_size = gop->Mode->FrameBufferSize;

        print_serial("[BL] GOP initialized successfully\n");

        // Allocate Backbuffer in System RAM
        UINT32* backbuffer = 0;
        status = SystemTable->BootServices->AllocatePool(2, fb_size, (void**)&backbuffer);
        if (status == 0 && backbuffer != 0) {
            // Draw test pattern (gradient) to backbuffer
            for (UINT32 y = 0; y < height; y++) {
                for (UINT32 x = 0; x < width; x++) {
                    UINT32 r = (x * 255) / width;
                    UINT32 g = (y * 255) / height;
                    UINT32 b = 128;
                    backbuffer[y * width + x] = (r << 16) | (g << 8) | b;
                }
            }
            // Flush to physical GOP Framebuffer
            SystemTable->BootServices->CopyMem(fb_base, backbuffer, fb_size);
            print_serial("[BL] GOP Flush completed\n");
            SystemTable->BootServices->FreePool(backbuffer);
        } else {
            print_serial("[BL] Error: Backbuffer allocation failed!\n");
        }
    }

    // --- Step 3: EDID Mode Setting ---
    __attribute__((aligned(16))) EFI_GUID edid_guid = { 0xBD8C26AD, 0x24EB, 0x4E48, { 0x8F, 0x9F, 0xCC, 0xA4, 0x40, 0xEE, 0xE1, 0x7C } };
    typedef struct {
        UINT32 SizeOfEdid;
        UINT8* Edid;
    } EFI_EDID_ACTIVE_PROTOCOL;

    EFI_EDID_ACTIVE_PROTOCOL* edid = 0;
    status = SystemTable->BootServices->LocateProtocol(&edid_guid, 0, (void**)&edid);
    if (status == 0 && edid != 0) {
        print_serial("[BL] EDID active size: ");
        print_hex(edid->SizeOfEdid);
        print_serial("\n");
        // UX305CA Native Mode Setting logic would run here if GOP & EDID were present.
    } else {
        print_serial("[BL] Warning: EDID Active Protocol not found\n");
    }

    // --- Step 4: Memory Map Retrieval ---
    UINTN map_size = 0;
    UINTN map_key = 0;
    UINTN desc_size = 0;
    UINT32 desc_ver = 0;

    // Get size
    SystemTable->BootServices->GetMemoryMap(&map_size, 0, &map_key, &desc_size, &desc_ver);
    map_size += desc_size * 4; // Add extra padding

    void* mmap = 0;
    status = SystemTable->BootServices->AllocatePool(2, map_size, &mmap);
    if (status == 0 && mmap != 0) {
        status = SystemTable->BootServices->GetMemoryMap(&map_size, mmap, &map_key, &desc_size, &desc_ver);
        if (status == 0) {
            UINTN entries = map_size / desc_size;
            print_serial("[BL] Memory map entries: ");
            print_hex(entries);
            print_serial("\n");
        } else {
            print_serial("[BL] Error: GetMemoryMap failed\n");
        }
        SystemTable->BootServices->FreePool(mmap);
    } else {
        print_serial("[BL] Error: Memory map pool allocation failed\n");
    }

    // --- Step 5: ESP FAT32 File Access & Bulk Read ---
    __attribute__((aligned(16))) EFI_GUID loaded_image_guid = { 0x5B1B31A1, 0x9562, 0x11D2, { 0x8E, 0x3F, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };
    __attribute__((aligned(16))) EFI_GUID sfsp_guid = { 0x964E5B22, 0x6459, 0x11D2, { 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };

    // Dump GUIDs to verify
    UINT64* li_ptr = (UINT64*)&loaded_image_guid;
    print_serial("LoadedImage GUID low: ");
    print_hex(li_ptr[0]);
    print_serial("\n");
    print_serial("LoadedImage GUID high: ");
    print_hex(li_ptr[1]);
    print_serial("\n");

    UINT64* sf_ptr = (UINT64*)&sfsp_guid;
    print_serial("sfsp GUID low: ");
    print_hex(sf_ptr[0]);
    print_serial("\n");
    print_serial("sfsp GUID high: ");
    print_hex(sf_ptr[1]);
    print_serial("\n");

    // Test if LocateProtocol works at all using a guaranteed protocol (DevicePathToText)
    __attribute__((aligned(16))) EFI_GUID test_dp_guid = { 0x8B843E20, 0x8188, 0x41D4, { 0xAE, 0x2B, 0xFE, 0x00, 0x14, 0x58, 0xBC, 0x11 } };
    void* test_dp = 0;
    EFI_STATUS test_dp_status = SystemTable->BootServices->LocateProtocol(&test_dp_guid, 0, &test_dp);
    print_serial("DevicePathToText LocateProtocol status: ");
    print_hex(test_dp_status);
    print_serial("\n");

    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL* sfsp = 0;
    
    // First, try standard LoadedImage DeviceHandle query
    EFI_LOADED_IMAGE_PROTOCOL* loaded_image = 0;
    status = SystemTable->BootServices->HandleProtocol(entry_image_handle, &loaded_image_guid, (void**)&loaded_image);
    print_serial("LoadedImage HandleProtocol status: ");
    print_hex(status);
    print_serial("\n");
    if (status == 0 && loaded_image != 0) {
        status = SystemTable->BootServices->HandleProtocol(loaded_image->DeviceHandle, &sfsp_guid, (void**)&sfsp);
        print_serial("DeviceHandle sfsp HandleProtocol status: ");
        print_hex(status);
        print_serial("\n");
    }
    
    // If not found, fall back to locating via LocateProtocol
    if (sfsp == 0) {
        status = SystemTable->BootServices->LocateProtocol(&sfsp_guid, 0, (void**)&sfsp);
        print_serial("LocateProtocol sfsp status: ");
        print_hex(status);
        print_serial("\n");
    }
    
    // If still not found, do exhaustive scan over all handles
    if (sfsp == 0) {
        print_serial("[BL] Scanning all handles for SimpleFileSystemProtocol...\n");
        UINTN all_handles_count = 0;
        EFI_HANDLE* all_handles = 0;
        status = SystemTable->BootServices->LocateHandleBuffer(0, 0, 0, &all_handles_count, &all_handles);
        if (status == 0 && all_handles != 0) {
            print_serial("All handles count: ");
            print_hex(all_handles_count);
            print_serial("\n");
            for (UINTN i = 0; i < all_handles_count; i++) {
                EFI_SIMPLE_FILE_SYSTEM_PROTOCOL* test_sfsp = 0;
                EFI_STATUS test_status = SystemTable->BootServices->HandleProtocol(all_handles[i], &sfsp_guid, (void**)&test_sfsp);
                if (test_status == 0 && test_sfsp != 0) {
                    print_serial("Found SimpleFileSystemProtocol on handle index: ");
                    print_hex(i);
                    print_serial("\n");
                    sfsp = test_sfsp;
                    break;
                }
            }
            SystemTable->BootServices->FreePool(all_handles);
        }
    }
    
    if (sfsp != 0) {
        EFI_FILE_PROTOCOL* root = 0;
        status = sfsp->OpenVolume(sfsp, &root);
        if (status == 0 && root != 0) {
            EFI_FILE_PROTOCOL* file = 0;
            // Open kernel.elf in Read Mode (1)
            status = root->Open(root, &file, L"kernel.elf", 1, 0);
            if (status == 0 && file != 0) {
                __attribute__((aligned(16))) EFI_GUID file_info_guid = { 0x09576E92, 0x6D3F, 0x11D2, { 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };
                UINTN info_size = 0;
                file->GetInfo(file, &file_info_guid, &info_size, 0);
                
                void* info_buf = 0;
                SystemTable->BootServices->AllocatePool(2, info_size, &info_buf);
                if (info_buf != 0) {
                    file->GetInfo(file, &file_info_guid, &info_size, info_buf);
                    EFI_FILE_INFO* file_info = (EFI_FILE_INFO*)info_buf;
                    UINTN file_size = file_info->FileSize;
                    SystemTable->BootServices->FreePool(info_buf);

                    print_serial("[BL] kernel.elf size: ");
                    print_hex(file_size);
                    print_serial("\n");

                    // Staged loader allocation (bulk read)
                    UINTN pages = (file_size + 4095) / 4096;
                    UINT64 staging_buffer_phys = 0;
                    status = SystemTable->BootServices->AllocatePages(0, 2, pages, &staging_buffer_phys);
                    if (status == 0) {
                        void* staging_buffer = (void*)staging_buffer_phys;
                        UINTN read_size = file_size;
                        status = file->Read(file, &read_size, staging_buffer);
                        if (status == 0) {
                            print_serial("[BL] kernel.elf loaded in bulk\n");
                            UINT64 kbody = 0;
                            UINT8 kkey[32];
                            int kv = bl_verify_kernel((const UINT8*)staging_buffer, read_size, &kbody, kkey);
                            if (kv != 0)
                                halt_forever(kv == -1 ? "[BL] kernel.elf is not signed: not booting it\n"
                                                      : "[BL] kernel.elf signature does not check out: not booting it\n");
                            print_serial("[BL] kernel.elf signature good\n");
                            kernel_verified = 1;
                            measure_kernel_signer(SystemTable, kkey);
                            
                            Elf64_Ehdr* ehdr = (Elf64_Ehdr*)staging_buffer;
                            if (ehdr->e_ident[0] == 0x7F && ehdr->e_ident[1] == 'E' && ehdr->e_ident[2] == 'L' && ehdr->e_ident[3] == 'F' && ehdr->e_ident[4] == 2) {
                                print_serial("[BL] ELF header verified. Entry: ");
                                print_hex(ehdr->e_entry);
                                print_serial("\n");
                                
                                Elf64_Phdr* phdrs = (Elf64_Phdr*)((UINT8*)staging_buffer + ehdr->e_phoff);
                                UINT64 min_paddr = 0xFFFFFFFFFFFFFFFF;
                                UINT64 max_paddr = 0;
                                
                                for (UINT16 i = 0; i < ehdr->e_phnum; i++) {
                                    Elf64_Phdr* phdr = &phdrs[i];
                                    if (phdr->p_type == 1) { // PT_LOAD
                                        UINT64 dest_phys = phdr->p_paddr;
                                        if (dest_phys < min_paddr) min_paddr = dest_phys;
                                        if (dest_phys + phdr->p_memsz > max_paddr) max_paddr = dest_phys + phdr->p_memsz;
                                        
                                        if (phdr->p_filesz > 0) {
                                            SystemTable->BootServices->CopyMem((void*)dest_phys, (UINT8*)staging_buffer + phdr->p_offset, phdr->p_filesz);
                                        }
                                        if (phdr->p_memsz > phdr->p_filesz) {
                                            SystemTable->BootServices->SetMem((void*)(dest_phys + phdr->p_filesz), phdr->p_memsz - phdr->p_filesz, 0);
                                        }
                                    }
                                }
                                
                                print_serial("[BL] Kernel segments copied. Range: ");
                                print_hex(min_paddr);
                                print_serial(" - ");
                                print_hex(max_paddr);
                                print_serial("\n");
                                
                                // Emulate Limine protocol responses
                                UINT64 base_rev_sig[2] = { 0xf9562b2d5c95a6c8, 0x6a7b384944536bdc };
                                UINT8* base_rev_ptr = find_signature((void*)min_paddr, (void*)max_paddr, base_rev_sig, 16);
                                if (base_rev_ptr != 0) {
                                    print_serial("[BL] Found Limine base revision request. Overwriting to 0.\n");
                                    UINT64* rev_val = (UINT64*)(base_rev_ptr + 16);
                                    *rev_val = 0;
                                }
                                
                                UINT64 fb_req_sig[4] = {
                                    0xc7b1dd30df4c8b88, 0x0a82e883a194f07b,
                                    0x9d5827dcd881dd75, 0xa3148604f6fab11b
                                };
                                UINT8* fb_req_ptr = find_signature((void*)min_paddr, (void*)max_paddr, fb_req_sig, 32);
                                if (fb_req_ptr != 0) {
                                    print_serial("[BL] Found Limine framebuffer request.\n");
                                    struct limine_framebuffer_response* fb_resp = 0;
                                    struct limine_framebuffer* fb_info = 0;
                                    struct limine_framebuffer** fb_list = 0;
                                    
                                    alloc_low(SystemTable, sizeof(struct limine_framebuffer_response), (void**)&fb_resp);
                                    alloc_low(SystemTable, sizeof(struct limine_framebuffer), (void**)&fb_info);
                                    alloc_low(SystemTable, sizeof(struct limine_framebuffer*), (void**)&fb_list);
                                    
                                    if (fb_resp && fb_info && fb_list) {
                                        SystemTable->BootServices->SetMem(fb_resp, sizeof(struct limine_framebuffer_response), 0);
                                        SystemTable->BootServices->SetMem(fb_info, sizeof(struct limine_framebuffer), 0);
                                        
                                        fb_resp->revision = 0;
                                        fb_resp->framebuffer_count = 1;
                                        
                                        if (gop) {
                                            fb_info->address = gop->Mode->FrameBufferBase;
                                            fb_info->width = gop->Mode->Info->HorizontalResolution;
                                            fb_info->height = gop->Mode->Info->VerticalResolution;
                                            fb_info->pitch = gop->Mode->Info->PixelsPerScanLine * 4;
                                            fb_info->bpp = 32;
                                            fb_info->memory_model = 1;
                                            fb_info->red_mask_size = 8;
                                            fb_info->red_mask_shift = 16;
                                            fb_info->green_mask_size = 8;
                                            fb_info->green_mask_shift = 8;
                                            fb_info->blue_mask_size = 8;
                                            fb_info->blue_mask_shift = 0;
                                        }
                                        
                                        fb_list[0] = (struct limine_framebuffer*)((UINT64)fb_info + 0xffffffff80000000);
                                        fb_resp->framebuffers = (UINT64)fb_list + 0xffffffff80000000;
                                        
                                        UINT64* response_field = (UINT64*)(fb_req_ptr + 40);
                                        *response_field = (UINT64)fb_resp + 0xffffffff80000000;
                                        print_serial("[BL] Limine framebuffer response set up.\n");
                                    } else {
                                        print_serial("[BL] Error: Failed to allocate framebuffer structures\n");
                                    }
                                }
                                
                                // Everything the kernel keeps using (its first stack, the
                                // boot page tables, the RSDP answer) is allocated before the
                                // memory map is read, so the map shows it as taken. Read
                                // later, the map called the boot stack free and the kernel
                                // handed it out as program memory.
                                UINT64* pml4 = 0;
                                UINT64* pdpt = 0;
                                UINT64* pd = 0;
                                UINT64* pd_hi = 0;
                                EFI_STATUS pt_status = alloc_low_pages(SystemTable, 1, (UINT64*)&pml4);
                                pt_status |= alloc_low_pages(SystemTable, 1, (UINT64*)&pdpt);
                                pt_status |= alloc_low_pages(SystemTable, 1, (UINT64*)&pd);
                                pt_status |= alloc_low_pages(SystemTable, 1, (UINT64*)&pd_hi);
                                UINT64 stack_phys = 0;
                                EFI_STATUS stack_status = alloc_low_pages(SystemTable, 16, &stack_phys);
                                UINT64* rsdp_resp = 0;
                                alloc_low(SystemTable, 16, (void**)&rsdp_resp);

                                UINT64 memmap_req_sig[4] = {
                                    0xc7b1dd30df4c8b88, 0x0a82e883a194f07b,
                                    0x67cf3d9d378a806f, 0xe304acdfc50c3c62
                                };
                                UINT8* memmap_req_ptr = find_signature((void*)min_paddr, (void*)max_paddr, memmap_req_sig, 32);
                                if (memmap_req_ptr != 0) {
                                    print_serial("[BL] Found Limine memmap request.\n");
                                    
                                    UINTN mmap_sz = 0;
                                    UINTN mmap_key = 0;
                                    UINTN d_sz = 0;
                                    UINT32 d_ver = 0;
                                    
                                    SystemTable->BootServices->GetMemoryMap(&mmap_sz, 0, &mmap_key, &d_sz, &d_ver);
                                    mmap_sz += d_sz * 4;
                                    
                                    // The answer's own storage is taken before the map is read
                                    // too, sized with room for the entries these allocations add
                                    UINTN max_entries = mmap_sz / d_sz + 16;
                                    struct limine_memmap_response* mm_resp = 0;
                                    struct limine_memmap_entry* mm_entries_pool = 0;
                                    struct limine_memmap_entry** mm_list = 0;
                                    alloc_low(SystemTable, sizeof(struct limine_memmap_response), (void**)&mm_resp);
                                    alloc_low(SystemTable, sizeof(struct limine_memmap_entry) * max_entries, (void**)&mm_entries_pool);
                                    alloc_low(SystemTable, sizeof(struct limine_memmap_entry*) * max_entries, (void**)&mm_list);

                                    void* mmap_buf = 0;
                                    SystemTable->BootServices->AllocatePool(2, mmap_sz + d_sz * 16, &mmap_buf);
                                    mmap_sz += d_sz * 16;
                                    if (mmap_buf != 0) {
                                        status = SystemTable->BootServices->GetMemoryMap(&mmap_sz, mmap_buf, &mmap_key, &d_sz, &d_ver);
                                        if (status == 0) {
                                            UINTN num_entries = mmap_sz / d_sz;
                                            if (num_entries > max_entries) num_entries = max_entries;
                                            
                                            if (mm_resp && mm_entries_pool && mm_list) {
                                                SystemTable->BootServices->SetMem(mm_resp, sizeof(struct limine_memmap_response), 0);
                                                SystemTable->BootServices->SetMem(mm_entries_pool, sizeof(struct limine_memmap_entry) * num_entries, 0);
                                                
                                                mm_resp->revision = 0;
                                                mm_resp->entry_count = num_entries;
                                                
                                                for (UINTN i = 0; i < num_entries; i++) {
                                                    EFI_MEMORY_DESCRIPTOR* desc = (EFI_MEMORY_DESCRIPTOR*)((UINT8*)mmap_buf + i * d_sz);
                                                    struct limine_memmap_entry* entry = &mm_entries_pool[i];
                                                    
                                                    entry->base = desc->PhysicalStart;
                                                    entry->length = desc->NumberOfPages * 4096;
                                                    
                                                    UINT64 l_type = 1;
                                                    if (desc->Type == 7) {
                                                        l_type = 0;
                                                    } else if (desc->Type == 1 || desc->Type == 2 || desc->Type == 3 || desc->Type == 4) {
                                                        l_type = 5;
                                                    } else if (desc->Type == 9) {
                                                        l_type = 2;
                                                    } else if (desc->Type == 10) {
                                                        l_type = 3;
                                                    } else if (desc->Type == 8) {
                                                        l_type = 4;
                                                    }
                                                    entry->type = l_type;
                                                    
                                                    mm_list[i] = (struct limine_memmap_entry*)((UINT64)entry + 0xffffffff80000000);
                                                }
                                                
                                                mm_resp->entries = (UINT64)mm_list + 0xffffffff80000000;
                                                
                                                UINT64* response_field = (UINT64*)(memmap_req_ptr + 40);
                                                *response_field = (UINT64)mm_resp + 0xffffffff80000000;
                                                
                                                print_serial("[BL] Limine memory map response set up.\n");
                                            } else {
                                                print_serial("[BL] Error: Failed to allocate Limine memmap structures\n");
                                            }
                                        } else {
                                            print_serial("[BL] Error: Failed to query memory map inside request handler\n");
                                        }
                                        SystemTable->BootServices->FreePool(mmap_buf);
                                    }
                                }
                                
                                // RSDP request: hand the kernel the ACPI root table from the UEFI configuration table
                                UINT64 rsdp_req_sig[4] = {
                                    0xc7b1dd30df4c8b88, 0x0a82e883a194f07b,
                                    0xc5e77b6b397e7b43, 0x27637845accdcf3c
                                };
                                UINT8* rsdp_req_ptr = find_signature((void*)min_paddr, (void*)max_paddr, rsdp_req_sig, 32);
                                if (rsdp_req_ptr != 0) {
                                    UINT64 rsdp_phys = find_acpi_rsdp(SystemTable);
                                    if (rsdp_phys != 0 && rsdp_resp != 0) {
                                        rsdp_resp[0] = 0;          // revision
                                        rsdp_resp[1] = rsdp_phys;  // physical address
                                        UINT64* response_field = (UINT64*)(rsdp_req_ptr + 40);
                                        *response_field = (UINT64)rsdp_resp + 0xffffffff80000000;
                                        print_serial("[BL] Limine RSDP response set up: ");
                                        print_hex(rsdp_phys);
                                        print_serial("\n");
                                    } else {
                                        print_serial("[BL] No ACPI RSDP in the configuration table\n");
                                    }
                                }

                                // Set up page tables (allocated above, before the memory map)
                                status = pt_status;
                                if (status == 0) {
                                    SystemTable->BootServices->SetMem(pml4, 4096, 0);
                                    SystemTable->BootServices->SetMem(pdpt, 4096, 0);
                                    SystemTable->BootServices->SetMem(pd, 4096, 0);
                                    
                                    UINT64 current_cr3;
                                    __asm__ volatile("mov %%cr3, %0" : "=r"(current_cr3));
                                    UINT64* active_pml4 = (UINT64*)(current_cr3 & ~0xFFF);
                                    SystemTable->BootServices->CopyMem(pml4, active_pml4, 4096);
                                    
                                    pml4[511] = ((UINT64)pdpt) | 3;
                                    pdpt[510] = ((UINT64)pd) | 3;
                                    pdpt[511] = ((UINT64)pd_hi) | 3;
                                    
                                    // 0xffffffff80000000 + phys for the first 2 GB
                                    for (UINT64 i = 0; i < 512; i++) {
                                        pd[i] = (i * 2 * 1024 * 1024) | 0x83;
                                        pd_hi[i] = ((512 + i) * 2 * 1024 * 1024) | 0x83;
                                    }
                                    
                                    status = stack_status;
                                    if (status == 0) {
                                        UINT64 stack_top_phys = stack_phys + 16 * 4096;
                                        UINT64 stack_top_virt = 0xffffffff80000000 + stack_top_phys;
                                        
                                        enable_sse_avx();
                                        
                                        UINTN mmap_sz = 0;
                                        UINTN mmap_key = 0;
                                        UINTN d_sz = 0;
                                        UINT32 d_ver = 0;
                                        
                                        SystemTable->BootServices->GetMemoryMap(&mmap_sz, 0, &mmap_key, &d_sz, &d_ver);
                                        mmap_sz += d_sz * 4;
                                        
                                        void* mmap_buf = 0;
                                        SystemTable->BootServices->AllocatePool(2, mmap_sz, &mmap_buf);
                                        if (mmap_buf != 0) {
                                            status = SystemTable->BootServices->GetMemoryMap(&mmap_sz, mmap_buf, &mmap_key, &d_sz, &d_ver);
                                            if (status == 0) {
                                                status = SystemTable->BootServices->ExitBootServices(entry_image_handle, mmap_key);
                                                if (status != 0) {
                                                    SystemTable->BootServices->GetMemoryMap(&mmap_sz, mmap_buf, &mmap_key, &d_sz, &d_ver);
                                                    status = SystemTable->BootServices->ExitBootServices(entry_image_handle, mmap_key);
                                                }
                                                
                                                if (status == 0) {
                                                    void (*kernel_entry)(void) = (void(*)(void))ehdr->e_entry;
                                                    
                                                    __asm__ volatile(
                                                        "cli\n\t"
                                                        "mov %0, %%cr3\n\t"
                                                        "mov %1, %%rsp\n\t"
                                                        "push %2\n\t"
                                                        "ret"
                                                        :
                                                        : "r"((UINT64)pml4), "r"(stack_top_virt), "r"((UINT64)kernel_entry)
                                                        : "memory"
                                                    );
                                                } else {
                                                    print_serial("[BL] Error: ExitBootServices failed\n");
                                                }
                                            } else {
                                                print_serial("[BL] Error: GetMemoryMap before exit failed\n");
                                            }
                                        }
                                    } else {
                                        print_serial("[BL] Error: AllocatePages for stack failed\n");
                                    }
                                } else {
                                    print_serial("[BL] Error: AllocatePages for page tables failed\n");
                                }
                            } else {
                                print_serial("[BL] Error: Invalid ELF machine/class/magic\n");
                            }
                        } else {
                            print_serial("[BL] Error: file Read failed\n");
                        }
                        SystemTable->BootServices->FreePages(staging_buffer_phys, pages);
                    } else {
                        print_serial("[BL] Error: AllocatePages for staging buffer failed\n");
                    }
                }
                file->Close(file);
            } else {
                print_serial("[BL] Error: Open kernel.elf failed\n");
            }
            root->Close(root);
        } else {
            print_serial("[BL] Error: OpenVolume failed\n");
        }
    } else {
        print_serial("[BL] Error: SimpleFileSystemProtocol not found anywhere\n");
    }

    // Limine would load kernel.elf again without checking it: only when
    // this loader already found it signed (and failed later for another reason)
    if (kernel_verified) fallback_to_limine(entry_image_handle, entry_system_table, sfsp);
    else print_serial("[BL] kernel.elf was not checked: not handing it to Limine\n");

    // Halt
    while (1) {
        __asm__ volatile("hlt");
    }

    return 0;
}
