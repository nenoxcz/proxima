import os

def make_dir_entry(name, ext, attr, cluster, size):
    entry = bytearray(32)
    entry[0:8] = name.ljust(8).encode('ascii')[:8]
    entry[8:11] = ext.ljust(3).encode('ascii')[:3]
    entry[11] = attr
    entry[26:28] = cluster.to_bytes(2, 'little')
    entry[28:32] = size.to_bytes(4, 'little')
    return entry

def lfn_checksum(short_name_bytes):
    chk = 0
    for b in short_name_bytes:
        chk = (((chk & 1) << 7) | (chk >> 1)) + b
        chk &= 0xFF
    return chk

def make_lfn_entry(long_name, short_name_bytes):
    chk = lfn_checksum(short_name_bytes)
    
    # Pad name with 0xFFFF and terminate with 0x0000
    name_utf16 = list(long_name.encode('utf-16le'))
    name_utf16 += [0, 0] # null terminator
    while len(name_utf16) < 26:
        name_utf16 += [0xFF, 0xFF]
        
    lfn = bytearray(32)
    lfn[0] = 0x41 # Sequence number (0x01 | 0x40)
    
    # Characters 1-5 (offset 1-10)
    lfn[1:11] = name_utf16[0:10]
    lfn[11] = 0x0F # Attribute LFN
    lfn[12] = 0x00 # Type
    lfn[13] = chk
    # Characters 6-11 (offset 14-25)
    lfn[14:26] = name_utf16[10:22]
    lfn[26:28] = b'\x00\x00' # Cluster (0)
    # Characters 12-13 (offset 28-31)
    lfn[28:32] = name_utf16[22:26]
    
    return lfn

def main():
    print("[make_fat16] Creating partitioned MBR disk image with 32MB FAT16 (proxima.img)...")
    sector_size = 512
    # MBR (63 sectors) + FAT16 partition (64000 sectors) = 64063 sectors total (about 31.25MB)
    total_sectors = 64063
    image = bytearray(total_sectors * sector_size)
    
    # 1. Create MBR (Sector 0)
    mbr = bytearray(512)
    partition = bytearray(16)
    partition[0] = 0x80 # Bootable
    partition[4] = 0xEF # EFI System Partition (type 0xEF)
    partition[8:12] = (63).to_bytes(4, 'little') # Starting LBA = 63
    partition[12:16] = (64000).to_bytes(4, 'little') # Number of sectors = 64000
    
    mbr[446:462] = partition
    mbr[510] = 0x55
    mbr[511] = 0xAA
    image[0:512] = mbr

    # 2. Create BPB (Sector 63)
    bpb_offset = 63 * 512
    bpb = bytearray(512)
    bpb[0:3] = b'\xeb\x3c\x90' # JMP short + NOP
    bpb[3:11] = b'MSDOS5.0'    # OEM Name
    bpb[11:13] = (512).to_bytes(2, 'little') # Bytes per sector
    bpb[13] = 4 # Sectors per cluster (2KB clusters)
    bpb[14:16] = (1).to_bytes(2, 'little') # Reserved sectors = 1
    bpb[16] = 2 # Number of FATs
    bpb[17:19] = (512).to_bytes(2, 'little') # Root entries (512 entries = 32 sectors)
    bpb[19:21] = (0).to_bytes(2, 'little') # Total sectors (0 means use large total sectors for >32MB or custom)
    bpb[21] = 0xF8 # Media descriptor
    bpb[22:24] = (64).to_bytes(2, 'little') # Sectors per FAT (64 sectors)
    bpb[24:26] = (18).to_bytes(2, 'little') # Sectors per track
    bpb[26:28] = (2).to_bytes(2, 'little') # Number of heads
    bpb[28:32] = (63).to_bytes(4, 'little') # Hidden sectors = 63
    bpb[32:36] = (64000).to_bytes(4, 'little') # Large total sectors = 64000
    bpb[36] = 0x80 # Physical Drive number
    bpb[37] = 0x00 # Reserved
    bpb[38] = 0x29 # Signature
    bpb[39:43] = (0x12345678).to_bytes(4, 'little') # Volume ID
    bpb[43:54] = b'PROXIMA OS ' # Volume Label
    bpb[54:62] = b'FAT16   ' # File System Type
    bpb[510] = 0x55
    bpb[511] = 0xAA
    image[bpb_offset : bpb_offset + 512] = bpb

    # Initialize FAT16 table (size: 64 sectors * 512 bytes = 32768 bytes)
    fat = bytearray(64 * 512)
    fat[0:2] = (0xFFF8).to_bytes(2, 'little')
    fat[2:4] = (0xFFFF).to_bytes(2, 'little')
    
    next_cluster = 2
    
    def allocate_file(data):
        nonlocal next_cluster
        size = len(data)
        cluster_size = 4 * sector_size
        clusters_needed = (size + cluster_size - 1) // cluster_size
        if clusters_needed == 0:
            clusters_needed = 1
            
        start_cluster = next_cluster
        for i in range(clusters_needed):
            curr = next_cluster + i
            # Reserved = 1, FAT1 = 64, FAT2 = 64, Root Dir = 32. Total = 161 sectors.
            # Cluster starts at LBA 63 + 161 = 224.
            # Each cluster has 4 sectors.
            offset = 63 + 161 + (curr - 2) * 4
            data_offset = offset * sector_size
            chunk = data[i*cluster_size : (i+1)*cluster_size]
            image[data_offset : data_offset + len(chunk)] = chunk
            
            if i == clusters_needed - 1:
                fat[curr*2 : curr*2+2] = (0xFFFF).to_bytes(2, 'little')
            else:
                fat[curr*2 : curr*2+2] = (curr + 1).to_bytes(2, 'little')
                
        next_cluster += clusters_needed
        return start_cluster, size

    # Load files
    print("[make_fat16] Loading files...")
    with open("limine.conf", "rb") as f:
        conf_data = f.read()
    with open("kernel.elf", "rb") as f:
        kernel_data = f.read()
    with open("limine/BOOTX64.EFI", "rb") as f:
        boot_data = f.read()

    # Allocate clusters
    print("[make_fat16] Allocating space in FAT...")
    conf_cluster, conf_size = allocate_file(conf_data)
    kernel_cluster, kernel_size = allocate_file(kernel_data)
    boot_cluster, boot_size = allocate_file(boot_data)
    
    # Allocate cluster for BOOT directory
    boot_dir_data = bytearray(512)
    boot_dir_data[0:32] = make_dir_entry(".", "", 0x10, next_cluster, 0)
    boot_dir_data[32:64] = make_dir_entry("..", "", 0x10, next_cluster + 1, 0)
    boot_dir_data[64:96] = make_dir_entry("BOOTX64", "EFI", 0x00, boot_cluster, boot_size)
    boot_dir_cluster, _ = allocate_file(boot_dir_data)
    
    # Allocate cluster for EFI directory
    efi_dir_data = bytearray(512)
    efi_dir_data[0:32] = make_dir_entry(".", "", 0x10, boot_dir_cluster + 1, 0)
    efi_dir_data[32:64] = make_dir_entry("..", "", 0x10, 0, 0)
    efi_dir_data[64:96] = make_dir_entry("BOOT", "", 0x10, boot_dir_cluster, 0)
    efi_dir_cluster, _ = allocate_file(efi_dir_data)

    # Correct parent pointer in boot_dir_data
    boot_dir_sect = 63 + 161 + (boot_dir_cluster - 2) * 4
    image[boot_dir_sect * 512 + 32 : boot_dir_sect * 512 + 64] = make_dir_entry("..", "", 0x10, efi_dir_cluster, 0)

    # 3. Create Root Directory entries (starts at sector 63+1+128 = 192, size 32 sectors)
    root_dir = bytearray(32 * 512)
    root_dir[0:32] = make_dir_entry("EFI", "", 0x10, efi_dir_cluster, 0)
    
    short_name_bytes = b"LIMINE  CON"
    lfn_entry = make_lfn_entry("limine.conf", short_name_bytes)
    root_dir[32:64] = lfn_entry
    root_dir[64:96] = make_dir_entry("LIMINE", "CON", 0x00, conf_cluster, conf_size)
    root_dir[96:128] = make_dir_entry("KERNEL", "ELF", 0x00, kernel_cluster, kernel_size)
    
    # Write FAT tables back to image
    # FAT1 is at partition sector 1 (LBA 64), FAT2 is at partition sector 65 (LBA 128)
    image[(63 + 1)*512 : (63 + 65)*512] = fat
    image[(63 + 65)*512 : (63 + 129)*512] = fat
    
    # Write Root Directory to image (LBA 63+129=192)
    image[(63 + 129)*512 : (63 + 161)*512] = root_dir
    
    # Write image file
    print("[make_fat16] Writing proxima.img...")
    with open("proxima.img", "wb") as f:
        f.write(image)
    print("[make_fat16] Disk image built successfully.")

if __name__ == "__main__":
    main()
