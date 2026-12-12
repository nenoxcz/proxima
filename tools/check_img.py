import os

def main():
    if not os.path.exists("proxima.img"):
        print("proxima.img not found!")
        return

    with open("proxima.img", "rb") as f:
        img = f.read()

    print("=== MBR Analysis ===")
    partition_type = img[446+4]
    start_lba = int.from_bytes(img[446+8:446+12], 'little')
    size_sectors = int.from_bytes(img[446+12:446+16], 'little')
    signature = img[510:512]
    
    print(f"Boot signature: {signature.hex()}")
    print(f"Partition 1 Type: {hex(partition_type)}")
    print(f"Start LBA: {start_lba}")
    print(f"Size (sectors): {size_sectors}")
    
    if start_lba == 0:
        print("Error: Start LBA is 0.")
        return

    bpb_offset = start_lba * 512
    print(f"\n=== BPB Analysis (LBA {start_lba}) ===")
    oem_name = img[bpb_offset+3:bpb_offset+11].decode('ascii', errors='ignore')
    bytes_per_sector = int.from_bytes(img[bpb_offset+11:bpb_offset+13], 'little')
    sectors_per_cluster = img[bpb_offset+13]
    reserved_sectors = int.from_bytes(img[bpb_offset+14:bpb_offset+16], 'little')
    num_fats = img[bpb_offset+16]
    root_entries = int.from_bytes(img[bpb_offset+17:bpb_offset+19], 'little')
    total_sectors = int.from_bytes(img[bpb_offset+19:bpb_offset+21], 'little')
    sectors_per_fat = int.from_bytes(img[bpb_offset+22:bpb_offset+24], 'little')
    file_system_type = img[bpb_offset+54:bpb_offset+62].decode('ascii', errors='ignore')
    bpb_sig = img[bpb_offset+510:bpb_offset+512]
    
    print(f"OEM Name: {oem_name}")
    print(f"Bytes per sector: {bytes_per_sector}")
    print(f"Sectors per cluster: {sectors_per_cluster}")
    print(f"Reserved sectors: {reserved_sectors}")
    print(f"Num FATs: {num_fats}")
    print(f"Root entries: {root_entries}")
    print(f"Total sectors: {total_sectors}")
    print(f"Sectors per FAT: {sectors_per_fat}")
    print(f"FS Type: {file_system_type}")
    print(f"BPB Boot signature: {bpb_sig.hex()}")
    
    root_offset = bpb_offset + (reserved_sectors + num_fats * sectors_per_fat) * 512
    print(f"\n=== Root Directory Analysis (Offset {root_offset}) ===")
    
    for i in range(16):
        entry = img[root_offset + i*32 : root_offset + (i+1)*32]
        if entry[0] == 0x00:
            print(f"Entry {i}: Empty (End of Dir)")
            break
        elif entry[0] == 0xE5:
            print(f"Entry {i}: Deleted")
            continue
            
        name = entry[0:8].decode('ascii', errors='ignore').strip()
        ext = entry[8:11].decode('ascii', errors='ignore').strip()
        attr = entry[11]
        cluster = int.from_bytes(entry[26:28], 'little')
        size = int.from_bytes(entry[28:32], 'little')
        
        print(f"Entry {i}: Name='{name}.{ext}', Attr={hex(attr)}, Start Cluster={cluster}, Size={size} bytes")
        
        # If it's a directory, let's look inside it
        if attr & 0x10 and cluster != 0:
            dir_offset = bpb_offset + (reserved_sectors + num_fats * sectors_per_fat + root_entries * 32 // 512 + (cluster - 2) * sectors_per_cluster) * 512
            print(f"  --- Subdirectory '{name}' (Cluster {cluster}, Offset {dir_offset}) ---")
            for j in range(8):
                sub_entry = img[dir_offset + j*32 : dir_offset + (j+1)*32]
                if sub_entry[0] == 0x00:
                    break
                sub_name = sub_entry[0:8].decode('ascii', errors='ignore').strip()
                sub_ext = sub_entry[8:11].decode('ascii', errors='ignore').strip()
                sub_attr = sub_entry[11]
                sub_cluster = int.from_bytes(sub_entry[26:28], 'little')
                sub_size = int.from_bytes(sub_entry[28:32], 'little')
                print(f"    Sub-Entry {j}: Name='{sub_name}.{sub_ext}', Attr={hex(sub_attr)}, Start Cluster={sub_cluster}, Size={sub_size} bytes")

if __name__ == "__main__":
    main()
