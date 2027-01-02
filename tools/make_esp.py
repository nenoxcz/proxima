import os
import re
import uuid
import zlib

def calculate_crc32(data):
    return zlib.crc32(data) & 0xFFFFFFFF

def lfn_checksum(short11):
    s = 0
    for b in short11:
        s = (((s & 1) << 7) + (s >> 1) + b) & 0xFF
    return s

# Stage 52: one VFAT long-name entry (names of up to 13 characters), put
# just before the short entry it names
def make_lfn_entry(long_name, short11):
    u = list(long_name.encode('utf-16le')) + [0, 0]
    while len(u) < 26:
        u += [0xFF, 0xFF]
    e = bytearray(32)
    e[0] = 0x41                 # the first and last piece
    e[1:11] = bytes(u[0:10])
    e[11] = 0x0F
    e[13] = lfn_checksum(short11)
    e[14:26] = bytes(u[10:22])
    e[28:32] = bytes(u[22:26])
    return e

def make_dir_entry(name, ext, attr, cluster, size):
    entry = bytearray(32)
    # FAT32 short name format
    entry[0:8] = name.ljust(8).encode('ascii')[:8]
    entry[8:11] = ext.ljust(3).encode('ascii')[:3]
    entry[11] = attr
    # High 16 bits of start cluster
    entry[20:22] = ((cluster >> 16) & 0xFFFF).to_bytes(2, 'little')
    # Low 16 bits of start cluster
    entry[26:28] = (cluster & 0xFFFF).to_bytes(2, 'little')
    entry[28:32] = size.to_bytes(4, 'little')
    return entry

# Stage 81: a long name (XAUDIO2_9.DLL does not fit 8.3): its long-name entries, then
# the short entry (a ~1 alias), as Windows writes them; the kernel reads long names (stage 33)
def make_long_entries(longname, alias11, attr, cluster, size):
    short = bytearray(make_dir_entry(alias11[:8].rstrip(), alias11[8:].rstrip(), attr, cluster, size))
    short[0:11] = alias11.encode('ascii')
    ck = 0
    for b in short[0:11]:
        ck = (((ck & 1) << 7) + (ck >> 1) + b) & 0xFF
    u = [ord(c) for c in longname] + ([0] if len(longname) % 13 else [])   # a NUL only where it fits, as Windows does
    while len(u) % 13: u.append(0xFFFF)
    parts = [u[i:i + 13] for i in range(0, len(u), 13)]
    out = bytearray()
    for n in range(len(parts), 0, -1):
        e = bytearray(32)
        e[0] = n | (0x40 if n == len(parts) else 0)
        ch = parts[n - 1]
        for i, c in enumerate(ch):
            off = 1 + 2 * i if i < 5 else 14 + 2 * (i - 5) if i < 11 else 28 + 2 * (i - 11)
            e[off:off + 2] = c.to_bytes(2, 'little')
        e[11] = 0x0F
        e[13] = ck
        out += e
    return out + short

# Stage 44: every program goes on the disk signed (tools/pxsign.c, tools/apps.txt)
ENT_BITS = {"fs-read": 0x01, "fs-write": 0x02, "spawn": 0x04, "net": 0x08,
            "kill": 0x10, "admin": 0x20, "all": 0x1F, "fs-all": 0x100,
            "keys": 0x200, "mouse": 0x400, "screen": 0x800}   # "all" leaves admin out (stage 45); devices: stage 55

def load_apps():
    apps = {}
    with open("tools/apps.txt") as f:
        for line in f:
            line = line.split("#")[0].split()
            if not line:
                continue
            ent = 0
            for w in line[2:]:
                ent |= ENT_BITS[w]
            apps[line[0]] = (line[1], ent)
    return apps

def sign(fname, data):
    import subprocess, tempfile
    apps = load_apps()
    app_id, ent = apps.get(fname, apps["*"])
    app_id = app_id.replace("<name>", fname.rsplit(".", 1)[0].lower())
    with tempfile.TemporaryDirectory() as d:
        src = os.path.join(d, "in")
        dst = os.path.join(d, "out")
        with open(src, "wb") as f:
            f.write(data)
        tool = os.path.join("build", "pxsign.exe" if os.name == "nt" else "pxsign")
        # Programs carry a hash per page (stage 46); the kernel, which the
        # boot loader reads and checks whole, keeps the one-digest block
        mode = "sign" if fname == "kernel.elf" else "signp"
        subprocess.run([tool, mode, os.path.join("keys", "dev.key"),
                        app_id, hex(ent), src, dst], check=True)
        with open(dst, "rb") as f:
            return f.read()

def read_signed(plain, signed):
    if os.path.exists(signed) and os.path.getmtime(signed) >= os.path.getmtime(plain):
        with open(signed, "rb") as f:
            return f.read()
    print("[make_esp] " + plain + " goes on the disk without a Secure Boot signature")
    with open(plain, "rb") as f:
        return f.read()

# Stage 61: KERNEL.ELF on the disk always has this many bytes (stage 60's
# size): its symbols are left out (nothing reads them there) and zeros fill
# it up to here before it is signed. The size moved three things that the
# kernel's speed under QEMU swings with: the loader's memory for the file
# (and so where everything after it goes), the clusters of every file after
# it, and the kernel's own read of it at boot (heap). 12 KB more kernel made
# stat in an encrypted home 13% slower with no code changed.
KERNEL_FILE_BYTES = 600000

def kernel_fixed(data):
    import subprocess, tempfile
    with tempfile.TemporaryDirectory() as d:
        src = os.path.join(d, "k.elf")
        dst = os.path.join(d, "s.elf")
        with open(src, "wb") as f:
            f.write(data)
        subprocess.run([os.environ.get("STRIP", "llvm-strip-20"), "--strip-all", "-o", dst, src], check=True)
        with open(dst, "rb") as f:
            stripped = f.read()
    trailer = len(sign("kernel.elf", stripped)) - len(stripped)
    pad = KERNEL_FILE_BYTES - trailer - len(stripped)
    assert pad >= 0, "kernel.elf without symbols is over %d bytes: raise KERNEL_FILE_BYTES" % KERNEL_FILE_BYTES
    out = sign("kernel.elf", stripped + bytes(pad))
    assert len(out) == KERNEL_FILE_BYTES
    print("[make_esp] KERNEL.ELF: %d bytes of kernel, %d of filler" % (len(stripped), pad))
    return out

def read_program(fname):
    with open(fname, "rb") as f:
        data = f.read()
    if fname == "kernel.elf":
        return kernel_fixed(data)
    return sign(fname, data)

def limine_pinned(kernel_data):
    """Stage 48: Limine with the kernel's BLAKE2B written into limine.conf
    and that config's BLAKE2B enrolled into the Limine binary, then signed
    with this machine's db key. Limine starts only from this loader after it
    has checked the kernel, but a firmware boot menu can start LIMINE.EFI
    directly, and Limine does not check our signature trailer: pinned this
    way it refuses a changed kernel or a changed config, so signing it for
    Secure Boot opens no way around the kernel check. Limine finds
    LIMINE.CFG (the disk has no long names, so it never sees limine.conf),
    so that one is enrolled; both carry the kernel hash. Without the host
    tool (build/limine-tool) or sbsign the old files go on the disk.
    Stage 52: limine.conf now has its long name on the disk, so Limine
    reads it (no 20-second warning about the old format) and its hash is
    the one enrolled; LIMINE.CFG stays in /EFI/BOOT, with the kernel hash,
    for old tools. The kernel keeps its short name: a new-format config
    matches names case by case, so the path says KERNEL.ELF."""
    import hashlib, shutil, subprocess
    with open("limine.conf", "rb") as f:
        conf = f.read()
    with open("limine.cfg", "rb") as f:
        cfg = f.read()
    with open(os.path.join("limine", "BOOTX64.EFI"), "rb") as f:
        efi = f.read()
    tool = os.path.join("build", "limine-tool.exe" if os.name == "nt" else "limine-tool")
    if not os.path.exists(tool):
        print("[make_esp] build/limine-tool not found: Limine goes on the disk without the kernel hash")
        return conf, cfg, efi
    khash = hashlib.blake2b(kernel_data).hexdigest()
    conf_t, n1 = re.subn(r"(path:\s*boot\(\):/KERNEL\.ELF)\S*", r"\1#" + khash, conf.decode())   # stage 52: Limine 8 path form
    cfg_t, n2 = re.subn(r"(KERNEL_PATH=boot:///kernel\.elf)\S*", r"\1#" + khash, cfg.decode())
    if n1 != 1 or n2 != 1:
        print("[make_esp] limine.conf or limine.cfg has no single kernel path: Limine goes on the disk without the kernel hash")
        return conf, cfg, efi
    conf, cfg = conf_t.encode(), cfg_t.encode()
    d = os.path.join("build", "sb")
    os.makedirs(d, exist_ok=True)
    raw = os.path.join(d, "LIMINE.raw.EFI")
    with open(raw, "wb") as f:
        f.write(efi)
    subprocess.run([tool, "enroll-config", raw, hashlib.blake2b(conf).hexdigest()],
                   check=True, stdout=subprocess.DEVNULL)
    key = os.path.join("keys", "sb", "db.key")
    crt = os.path.join("keys", "sb", "db.crt")
    if shutil.which("sbsign") and os.path.exists(key) and os.path.exists(crt):
        out = os.path.join(d, "LIMINE.EFI")
        subprocess.run(["sbsign", "--key", key, "--cert", crt, "--output", out, raw],
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        raw = out
    else:
        print("[make_esp] Limine goes on the disk without a Secure Boot signature")
    with open(raw, "rb") as f:
        return conf, cfg, f.read()

def main():
    # PX_DISK_MB sets the disk's size (stage 67: room for big Windows programs).
    # Stage 74: 128 MB by default (64 MB = 131072 sectors was the size before): the
    # desktop's apps and music left 64 MB all but full, and vulkan-1.dll is 6 MB
    disk_mb = int(os.environ.get("PX_DISK_MB", "128"))
    print("[make_esp] Creating %dMB GPT disk image with FAT32 ESP (proxima.img)..." % disk_mb)
    sector_size = 512
    total_sectors = disk_mb * 2048
    disk = bytearray(total_sectors * sector_size)
    
    # --- 1. LBA 0: Protective MBR ---
    pmbr = bytearray(512)
    # Partition entry 1 starting at offset 446
    partition = bytearray(16)
    partition[0] = 0x00 # Bootable flag (0 for GPT)
    partition[1] = 0x00 # CHS Start
    partition[2] = 0x02
    partition[3] = 0x00
    partition[4] = 0xEE # GPT Protective Partition Type
    partition[5] = 0xFF # CHS End
    partition[6] = 0xFF
    partition[7] = 0xFF
    partition[8:12] = (1).to_bytes(4, 'little') # Starting LBA = 1
    partition[12:16] = (total_sectors - 1).to_bytes(4, 'little') # Size of partition = total - 1
    pmbr[446:462] = partition
    pmbr[510] = 0x55
    pmbr[511] = 0xAA
    disk[0:512] = pmbr
    
    # --- 2. LBA 2-33: GPT Partition Entries ---
    partition_entries = bytearray(32 * 512) # 32 sectors for 128 entries * 128 bytes
    
    # Unique GUIDs for Disk and Partition
    disk_guid = uuid.uuid4().bytes
    part_guid = uuid.uuid4().bytes
    
    # Partition Entry 0 (EFI System Partition)
    entry = bytearray(128)
    # Type GUID: C12A7328-F81F-11D2-BA4B-00A0C93EC93B (リトルエンディアン変換に注意)
    entry[0:4] = (0xC12A7328).to_bytes(4, 'little')
    entry[4:6] = (0xF81F).to_bytes(2, 'little')
    entry[6:8] = (0x11D2).to_bytes(2, 'little')
    entry[8:10] = b'\xba\x4b'
    entry[10:16] = b'\x00\xa0\xc9\x3e\xc9\x3b'
    
    # Unique Partition GUID
    entry[16:32] = part_guid
    
    # Starting LBA = 2048 (1MB alignment)
    start_lba = 2048
    # Ending LBA = total_sectors - 35 (to leave room for Backup GPT headers at the end)
    end_lba = total_sectors - 35 # 131072 - 35 = 131037
    entry[32:40] = start_lba.to_bytes(8, 'little')
    entry[40:48] = end_lba.to_bytes(8, 'little')
    entry[48:56] = (0).to_bytes(8, 'little') # Attributes
    
    # Partition Name: UTF-16LE "EFI System Partition"
    name = "EFI System Partition".encode('utf-16le')
    entry[56:56+len(name)] = name
    
    partition_entries[0:128] = entry
    
    # --- 3. LBA 1: GPT Primary Header ---
    gpt_header = bytearray(512)
    gpt_header[0:8] = b'EFI PART' # Signature
    gpt_header[8:12] = (0x00010000).to_bytes(4, 'little') # Revision 1.0
    gpt_header[12:16] = (92).to_bytes(4, 'little') # Header size (92 bytes)
    gpt_header[16:20] = (0).to_bytes(4, 'little') # CRC32 placeholder
    gpt_header[20:24] = (0).to_bytes(4, 'little') # Reserved
    gpt_header[24:32] = (1).to_bytes(8, 'little') # Current LBA = 1
    gpt_header[32:40] = (total_sectors - 1).to_bytes(8, 'little') # Backup LBA = total_sectors - 1 (131071)
    gpt_header[40:48] = (34).to_bytes(8, 'little') # First usable LBA
    gpt_header[48:56] = (end_lba).to_bytes(8, 'little') # Last usable LBA
    gpt_header[56:72] = disk_guid
    gpt_header[72:80] = (2).to_bytes(8, 'little') # Partition Entry LBA = 2
    gpt_header[80:84] = (128).to_bytes(4, 'little') # Number of Partition Entries = 128
    gpt_header[84:88] = (128).to_bytes(4, 'little') # Size of Partition Entry = 128
    
    # Calculate Partition Entry CRC32 and write to header
    pe_crc = calculate_crc32(partition_entries)
    gpt_header[88:92] = pe_crc.to_bytes(4, 'little')
    
    # Calculate Header CRC32 (with CRC field as zero) and write
    header_crc = calculate_crc32(gpt_header[0:92])
    gpt_header[16:20] = header_crc.to_bytes(4, 'little')
    
    # Copy Primary GPT into disk
    disk[512:1024] = gpt_header
    disk[2*512:34*512] = partition_entries
    
    # --- 4. Format FAT32 inside Partition (LBA 2048 to 131037) ---
    # Partition Size = end_lba - start_lba + 1 = 131037 - 2048 + 1 = 128990 sectors
    partition_sectors = end_lba - start_lba + 1
    part_offset = start_lba * 512
    
    # Boot Sector (Sector 2048)
    bs = bytearray(512)
    bs[0:3] = b'\xeb\x58\x90' # JMP instruction
    bs[3:11] = b'MSDOS5.0'    # OEM Name
    bs[11:13] = (512).to_bytes(2, 'little') # Bytes per sector
    bs[13] = 1 # Sectors per cluster (1 sector = 512 bytes clusters for 128k clusters)
    bs[14:16] = (32).to_bytes(2, 'little') # Reserved sectors = 32
    bs[16] = 2 # Number of FATs
    bs[17:19] = (0).to_bytes(2, 'little') # Root entries (0 for FAT32)
    bs[19:21] = (0).to_bytes(2, 'little') # Total sectors 16 (0 for FAT32)
    bs[21] = 0xF8 # Media descriptor
    bs[22:24] = (0).to_bytes(2, 'little') # Sectors per FAT 16 (0 for FAT32)
    bs[24:26] = (32).to_bytes(2, 'little') # Sectors per track
    bs[26:28] = (64).to_bytes(2, 'little') # Number of heads
    bs[28:32] = (start_lba).to_bytes(4, 'little') # Hidden sectors
    bs[32:36] = (partition_sectors).to_bytes(4, 'little') # Large total sectors
    
    # FAT32 specific BPB fields
    sectors_per_fat32 = 1000 # 1000 sectors per FAT (covering up to 128000 clusters)
    if disk_mb > 64:
        sectors_per_fat32 = (partition_sectors + 127) // 128 + 8
    DATA = 32 + 2 * sectors_per_fat32     # first data sector (2032 on the 64MB disk)
    bs[36:40] = sectors_per_fat32.to_bytes(4, 'little')
    bs[40:42] = (0).to_bytes(2, 'little') # Ext flags (Mirroring active)
    bs[42:44] = (0).to_bytes(2, 'little') # FS Version
    bs[44:48] = (2).to_bytes(4, 'little') # Root cluster = 2
    bs[48:50] = (1).to_bytes(2, 'little') # FSInfo sector = 1
    bs[50:52] = (6).to_bytes(2, 'little') # Backup boot sector = 6
    bs[64] = 0x80 # Physical Drive Number
    bs[66] = 0x29 # Extended signature
    bs[67:71] = (0x12345678).to_bytes(4, 'little') # Volume Serial
    bs[71:82] = b'PROXIMA ESP' # Volume Label
    bs[82:90] = b'FAT32   ' # FS Type
    
    bs[510] = 0x55
    bs[511] = 0xAA
    disk[part_offset : part_offset + 512] = bs
    
    # FSInfo Sector (Sector 2049)
    fsinfo = bytearray(512)
    fsinfo[0:4] = b'RRaA' # Lead signature
    fsinfo[484:488] = b'rrAa' # Struct signature
    fsinfo[488:492] = (0xFFFFFFFF).to_bytes(4, 'little') # Free cluster count (unknown)
    fsinfo[492:496] = (0xFFFFFFFF).to_bytes(4, 'little') # Next free cluster (unknown)
    fsinfo[508:512] = b'\x00\x00\x55\xaa' # Trail signature
    disk[part_offset + 512 : part_offset + 1024] = fsinfo
    
    # Backup Boot Sector (Sector 2054 = 6) and Backup FSInfo (Sector 2055 = 7)
    disk[part_offset + 6 * 512 : part_offset + 7 * 512] = bs
    disk[part_offset + 7 * 512 : part_offset + 8 * 512] = fsinfo
    
    # Initialize FAT32 table (1000 sectors * 512 bytes = 512,000 bytes)
    fat = bytearray(sectors_per_fat32 * 512)
    fat[0:4] = (0x0FFFFFF8).to_bytes(4, 'little') # Media descriptor
    fat[4:8] = (0x0FFFFFFF).to_bytes(4, 'little') # Clean shutdown/EOF
    fat[8:12] = (0x0FFFFFFF).to_bytes(4, 'little') # Root cluster 2 EOF
    
    next_cluster = 3
    
    # Load files to copy
    # Stage 48: the copies signed for UEFI Secure Boot (Makefile, build/sb),
    # when they are there and not older than what they were signed from
    bootloader_data = read_signed("bootloader.efi", os.path.join("build", "sb", "BOOTX64.EFI"))
    kernel_data = read_program("kernel.elf")   # stage 45: the loader checks it
    conf_data, cfg_data, limine_data = limine_pinned(kernel_data)
    hello_data = read_program("hello.elf")
    spin_data = read_program("spin.elf")
    nap_data = read_program("nap.elf")
    bench_data = read_program("bench.elf")
    storm_data = read_program("storm.elf")
    perm_data = read_program("perm.elf")
    udp_data = read_program("udp.elf")
    netwait_data = read_program("netwait.elf")
    tcp_data = read_program("tcp.elf")
    httpd_data = read_program("httpd.elf")
    matmul_data = read_program("matmul.elf")
    pages_data = read_program("pages.elf")
    vmtest_data = read_program("vmtest.elf")
        
    def allocate_file(data):
        nonlocal next_cluster
        size = len(data)
        cluster_size = 512 # 1 sector per cluster
        clusters_needed = (size + cluster_size - 1) // cluster_size
        if clusters_needed == 0:
            clusters_needed = 1
            
        start_cluster = next_cluster
        for i in range(clusters_needed):
            curr = next_cluster + i
            # Data area begins at LBA: start_lba + Reserved(32) + FATs(2 * 1000) = start_lba + DATA
            # For Cluster curr, offset = start_lba + DATA + (curr - 2) * sectors_per_cluster
            offset = start_lba + DATA + (curr - 2)
            data_offset = offset * 512
            chunk = data[i*cluster_size : (i+1)*cluster_size]
            disk[data_offset : data_offset + len(chunk)] = chunk
            
            if i == clusters_needed - 1:
                fat[curr*4 : curr*4+4] = (0x0FFFFFFF).to_bytes(4, 'little')
            else:
                fat[curr*4 : curr*4+4] = (curr + 1).to_bytes(4, 'little')
                
        next_cluster += clusters_needed
        return start_cluster, size

    # Allocate clusters for files
    print("[make_esp] Allocating space for files in FAT32...")
    kernel_cluster, kernel_size = allocate_file(kernel_data)
    conf_cluster, conf_size = allocate_file(conf_data)
    cfg_cluster, cfg_size = allocate_file(cfg_data)
    bootloader_cluster, bootloader_size = allocate_file(bootloader_data)
    limine_cluster, limine_size = allocate_file(limine_data)
    hello_cluster, hello_size = allocate_file(hello_data)
    spin_cluster, spin_size = allocate_file(spin_data)
    nap_cluster, nap_size = allocate_file(nap_data)
    bench_cluster, bench_size = allocate_file(bench_data)
    storm_cluster, storm_size = allocate_file(storm_data)
    perm_cluster, perm_size = allocate_file(perm_data)
    udp_cluster, udp_size = allocate_file(udp_data)
    netwait_cluster, netwait_size = allocate_file(netwait_data)
    tcp_cluster, tcp_size = allocate_file(tcp_data)
    httpd_cluster, httpd_size = allocate_file(httpd_data)
    matmul_cluster, matmul_size = allocate_file(matmul_data)
    pages_cluster, pages_size = allocate_file(pages_data)
    vmtest_cluster, vmtest_size = allocate_file(vmtest_data)
    
    # Create BOOT directory data (Cluster next_cluster)
    boot_dir_cluster = next_cluster
    boot_dir_data = bytearray(512)
    boot_dir_data[0:32] = make_dir_entry(".", "", 0x10, boot_dir_cluster, 0)
    boot_dir_data[32:64] = make_dir_entry("..", "", 0x10, 0, 0) # will be updated
    boot_dir_data[64:96] = make_dir_entry("BOOTX64", "EFI", 0x05, bootloader_cluster, bootloader_size)
    boot_dir_data[96:128] = make_dir_entry("LIMINE", "EFI", 0x05, limine_cluster, limine_size)
    # Stage 52: the old-format config, kept for old tools (Limine reads limine.conf)
    boot_dir_data[128:160] = make_dir_entry("LIMINE", "CFG", 0x05, cfg_cluster, cfg_size)
    _, _ = allocate_file(boot_dir_data)
    
    # Create EFI directory data (Cluster next_cluster)
    efi_dir_cluster = next_cluster
    efi_dir_data = bytearray(512)
    efi_dir_data[0:32] = make_dir_entry(".", "", 0x10, efi_dir_cluster, 0)
    efi_dir_data[32:64] = make_dir_entry("..", "", 0x10, 0, 0) # Parent is the root: cluster 0 by the FAT spec
    efi_dir_data[64:96] = make_dir_entry("BOOT", "", 0x15, boot_dir_cluster, 0)
    _, _ = allocate_file(efi_dir_data)
    
    # Update BOOT directory's parent pointer to point to EFI directory (efi_dir_cluster)
    boot_dir_offset = (start_lba + DATA + (boot_dir_cluster - 2)) * 512
    disk[boot_dir_offset + 32 : boot_dir_offset + 64] = make_dir_entry("..", "", 0x10, efi_dir_cluster, 0)
    
    # Create Root Directory data (Cluster 2)
    root_dir_data = bytearray(512)
    root_dir_data[0:32] = make_dir_entry("EFI", "", 0x15, efi_dir_cluster, 0)
    # Stage 45, read-only system: the kernel and the boot files are read-only
    # system files (only admin may read or change them), programs read-only
    # (anyone reads them, only admin changes them). No program gets admin
    # unless tools/apps.txt gives it.
    root_dir_data[32:64] = make_dir_entry("KERNEL", "ELF", 0x05, kernel_cluster, kernel_size)
    # Stage 52: limine.conf under its long name, which is what Limine looks
    # for; the old-format LIMINE.CFG went to /EFI/BOOT to make room, so the
    # root holds as many entries as before (programs make files here)
    root_dir_data[64:96] = make_lfn_entry("limine.conf", b"LIMINE  CON")
    root_dir_data[96:128] = make_dir_entry("LIMINE", "CON", 0x05, conf_cluster, conf_size)
    root_dir_data[128:160] = make_dir_entry("HELLO", "ELF", 0x01, hello_cluster, hello_size)
    root_dir_data[160:192] = make_dir_entry("SPIN", "ELF", 0x01, spin_cluster, spin_size)
    root_dir_data[192:224] = make_dir_entry("NAP", "ELF", 0x01, nap_cluster, nap_size)
    root_dir_data[224:256] = make_dir_entry("BENCH", "ELF", 0x01, bench_cluster, bench_size)
    root_dir_data[256:288] = make_dir_entry("STORM", "ELF", 0x01, storm_cluster, storm_size)
    root_dir_data[288:320] = make_dir_entry("PERM", "ELF", 0x01, perm_cluster, perm_size)
    root_dir_data[320:352] = make_dir_entry("UDP", "ELF", 0x01, udp_cluster, udp_size)
    root_dir_data[352:384] = make_dir_entry("NETWAIT", "ELF", 0x01, netwait_cluster, netwait_size)
    root_dir_data[384:416] = make_dir_entry("TCP", "ELF", 0x01, tcp_cluster, tcp_size)
    root_dir_data[416:448] = make_dir_entry("HTTPD", "ELF", 0x01, httpd_cluster, httpd_size)
    root_dir_data[448:480] = make_dir_entry("MATMUL", "ELF", 0x01, matmul_cluster, matmul_size)
    root_dir_data[480:512] = make_dir_entry("PAGES", "ELF", 0x01, pages_cluster, pages_size)
    
    root_dir_offset = (start_lba + DATA) * 512
    disk[root_dir_offset : root_dir_offset + 512] = root_dir_data

    # The root's first cluster holds 16 entries; the rest go in a second
    # cluster chained after it (cluster 2 -> root2)
    root2_data = bytearray(512)
    root2_data[0:32] = make_dir_entry("VMTEST", "ELF", 0x01, vmtest_cluster, vmtest_size)
    # Stage 68: the desktop (user/desk) sits at the end of the disk, just
    # before the Windows libraries, so every other file (and every file a
    # program makes) is where stage 67 had it
    win_files = [f for f in ("ntdll.dll", "kernel32.dll", "msvcrt.dll", "msvcp140.dll", "ws2_32.dll", "gdi32.dll", "user32.dll", "msimg32.dll", "vulkan-1.dll", "dxgi.dll", "d3d11.dll", "d3d9.dll", "d3d12.dll",
                                "ole32.dll", "mmdevapi.dll", "avrt.dll", "winmm.dll", "xaudio2_9.dll", "xaudio2_8.dll", "dsound.dll") if os.path.exists(os.path.join("build", "win", f.upper()))]
    # stage 81: more libraries than one sector of directory holds (14): the folder grows a sector at a time
    win_dir_secs = (32 * (len(win_files) + 2 + 2 * sum(1 for f in win_files if len(f.split('.')[0]) > 8)) + 511) // 512
    win_need = win_dir_secs + sum((len(sign(f, open(os.path.join("build", "win", f.upper()), "rb").read())) + 511) // 512 for f in win_files) if win_files else 0
    desk_entry = None
    if os.path.exists("desktop.elf"):
        desk_data = read_program("desktop.elf")
        saved_next = next_cluster
        next_cluster = 2 + (partition_sectors - DATA) - 1 + 1 - win_need - (len(desk_data) + 511) // 512
        assert next_cluster > saved_next + 1024, "no room at the end of the disk"
        cl, sz = allocate_file(desk_data)
        desk_entry = make_dir_entry("DESKTOP", "ELF", 0x01, cl, sz)
        next_cluster = saved_next
    # Programs built on mlibc, when they were built (see the Makefile)
    slot = 1
    for fname in ("tcpb.elf", "chello.elf", "cthread.elf", "cbig.elf", "cxxtest.elf", "cbench.elf", "cdisk.elf", "cwrite.elf", "cmp.elf", "cdir.elf", "cmem.elf", "ccrash.elf", "vkdemo.elf", "cguard.elf", "csmash.elf", "chandle.elf", "ccrypt.elf", "capp.elf", "capps.elf", "cdev.elf", "cask.elf"):
        if os.path.exists(fname):
            cl, sz = allocate_file(read_program(fname))
            base, ext = fname.upper().split(".")
            root2_data[slot * 32:(slot + 1) * 32] = make_dir_entry(base, ext, 0x01, cl, sz)
            slot += 1
    if desk_entry:
        root2_data[slot * 32:(slot + 1) * 32] = desk_entry
        slot += 1
    # Optional desktop backgrounds, available in /WALLS for Settings.
    from pathlib import Path
    gallery = Path("user/desk/wallpapers")
    wallpapers = sorted(gallery.glob("*.JPG")) + sorted(gallery.glob("*.PNG"))
    if wallpapers:
        entries = []
        for image in wallpapers[:14]:
            cl, sz = allocate_file(image.read_bytes())
            entries.append(make_dir_entry(image.stem[:8].upper(), image.suffix[1:].upper(), 0x01, cl, sz))
        folder_cluster = next_cluster
        folder = bytearray(512)
        folder[0:32] = make_dir_entry(".", "", 0x10, folder_cluster, 0)
        folder[32:64] = make_dir_entry("..", "", 0x10, 0, 0)
        for i, entry in enumerate(entries): folder[64+i*32:96+i*32] = entry
        allocate_file(folder)
        root2_data[slot*32:(slot+1)*32] = make_dir_entry("WALLS", "", 0x10, folder_cluster, 0)
        slot += 1
    # Native library (readable without any host bridge).
    music = bytearray(512)
    music[:32] = make_dir_entry(".", "", 0x10, next_cluster, 0)
    music[32:64] = make_dir_entry("..", "", 0x10, 0, 0)
    music_cl, _ = allocate_file(music)
    root2_data[slot*32:(slot+1)*32] = make_dir_entry("MUSIC", "", 0x10, music_cl, 0)
    slot += 1
    # Optional original camera files. Preserve both the JPEG bytestream and
    # the full camera filename, including its EXIF orientation.
    photo_dir = os.environ.get("PX_CAMERA_DIR")
    if photo_dir:
        camera = bytearray(1024)
        index = 2
        for name in ("20250809_200127.jpg", "20250809_201851.jpg", "20250809_201855.jpg",
                     "20250811_205733.jpg", "20250811_205929.jpg", "20250811_210444.jpg"):
            photo = Path(photo_dir) / name
            cl, sz = allocate_file(photo.read_bytes())
            short = make_dir_entry("P"+name[9:15], "JPG", 0x01, cl, sz)
            check = 0
            for ch in short[:11]:
                check = (((check >> 1) | ((check & 1) << 7)) + ch) & 255
            words = (name.encode("utf-16-le")+b"\0\0").ljust(52,b"\xff")
            for seq in (2,1):
                entry = bytearray(32)
                entry[0],entry[11],entry[13] = seq | (64 if seq==2 else 0),15,check
                part = words[(seq-1)*26:seq*26]
                entry[1:11],entry[14:26],entry[28:32] = part[:10],part[10:22],part[22:]
                camera[index*32:(index+1)*32] = entry
                index += 1
            camera[index*32:(index+1)*32] = short
            index += 1
        camera[:32] = make_dir_entry(".", "", 0x10, next_cluster, 0)
        camera[32:64] = make_dir_entry("..", "", 0x10, 0, 0)
        camera_cl, _ = allocate_file(camera)
        root2_data[slot*32:(slot+1)*32] = make_dir_entry("CAMERA", "", 0x10, camera_cl, 0)
        slot += 1
        limit = 2 + partition_sectors - DATA - win_need
        if desk_entry: limit -= (len(desk_data)+511)//512
        if next_cluster + 128 >= limit: raise ValueError("Increase PX_DISK_MB for the camera originals")
    root2_cluster, _ = allocate_file(root2_data)
    fat[8:12] = root2_cluster.to_bytes(4, 'little')
    # Stage 66: the Windows layer's libraries (win/build.sh), signed like the
    # programs; the kernel loads them for every .exe. They live in /EFI/WIN (the
    # root keeps the entries it had) and in the last clusters of the disk, so the
    # disk is laid out as in stage 65 everywhere else and the files programs make
    # land where they did. /EFI is never sealed (stage 65), and they are public.
    # Stage 67: MSVCP140.DLL (win/stl/build.sh) joins them, for Visual C++ programs.
    if win_files:
        win_data = []
        for fname in win_files:
            with open(os.path.join("build", "win", fname.upper()), "rb") as f:
                win_data.append((fname, sign(fname, f.read())))
        need = win_dir_secs + sum((len(d) + 511) // 512 for _, d in win_data)
        last_cluster = 2 + (partition_sectors - DATA) - 1
        saved_next = next_cluster
        next_cluster = last_cluster + 1 - need
        assert next_cluster > saved_next + 1024, "no room at the end of the disk"
        win_entries = []
        for fname, data in win_data:
            cl, sz = allocate_file(data)
            base, ext = fname.upper().split(".")
            if len(base) > 8:
                alias = (base[:6] + "~" + str(1 + sum(1 for f, _ in win_data if f.upper()[:6] == base[:6] and f.upper() < fname.upper()))).ljust(8) + ext.ljust(3)
                win_entries.append(make_long_entries(fname.upper(), alias, 0x01, cl, sz))
            else:
                win_entries.append(make_dir_entry(base, ext, 0x01, cl, sz))
        win_dir = bytearray(512 * win_dir_secs)
        win_cluster = next_cluster
        win_dir[0:32] = make_dir_entry(".", "", 0x11, win_cluster, 0)
        win_dir[32:64] = make_dir_entry("..", "", 0x10, efi_dir_cluster, 0)
        at = 64
        for e in win_entries:
            win_dir[at:at + len(e)] = e
            at += len(e)
        allocate_file(win_dir)
        efi_dir_data[96:128] = make_dir_entry("WIN", "", 0x11, win_cluster, 0)
        efi_off = (start_lba + DATA + (efi_dir_cluster - 2)) * 512
        disk[efi_off:efi_off + 512] = efi_dir_data
        assert next_cluster == last_cluster + 1
        next_cluster = saved_next
    # Stage 68: PX_NODESK=1 puts an empty /EFI/NODESK on the disk: the kernel
    # then keeps its own console and starts no desktop (tests type there)
    if os.environ.get("PX_NODESK") == "1":
        # The WIN subdirectory is optional. A zero slot ends the FAT listing.
        entry = 128 if efi_dir_data[96] else 96
        efi_dir_data[entry:entry + 32] = make_dir_entry("NODESK", "", 0x01, 0, 0)
        efi_off = (start_lba + DATA + (efi_dir_cluster - 2)) * 512
        disk[efi_off:efi_off + 512] = efi_dir_data
    
    # Write FAT tables back to disk
    fat1_offset = part_offset + 32 * 512
    fat2_offset = part_offset + (32 + sectors_per_fat32) * 512
    disk[fat1_offset : fat1_offset + len(fat)] = fat
    disk[fat2_offset : fat2_offset + len(fat)] = fat
    
    # --- 5. LBA total_sectors - 33 to total_sectors - 1: GPT Backup Structures ---
    backup_entries_offset = (total_sectors - 33) * 512
    disk[backup_entries_offset : backup_entries_offset + 32*512] = partition_entries
    
    # Backup Header (LBA total_sectors - 1)
    backup_header = bytearray(512)
    backup_header[0:8] = b'EFI PART'
    backup_header[8:12] = (0x00010000).to_bytes(4, 'little')
    backup_header[12:16] = (92).to_bytes(4, 'little')
    backup_header[16:20] = (0).to_bytes(4, 'little') # CRC32 placeholder
    backup_header[20:24] = (0).to_bytes(4, 'little')
    backup_header[24:32] = (total_sectors - 1).to_bytes(8, 'little') # Current LBA = backup LBA
    backup_header[32:40] = (1).to_bytes(8, 'little') # Backup LBA = primary LBA (1)
    backup_header[40:48] = (34).to_bytes(8, 'little') # First usable LBA
    backup_header[48:56] = (end_lba).to_bytes(8, 'little') # Last usable LBA
    backup_header[56:72] = disk_guid
    backup_header[72:80] = (total_sectors - 33).to_bytes(8, 'little') # Partition Entry LBA = backup entries LBA
    backup_header[80:84] = (128).to_bytes(4, 'little')
    backup_header[84:88] = (128).to_bytes(4, 'little')
    backup_header[88:92] = pe_crc.to_bytes(4, 'little') # Partition Entry CRC is the same
    
    # Calculate Backup Header CRC
    b_header_crc = calculate_crc32(backup_header[0:92])
    backup_header[16:20] = b_header_crc.to_bytes(4, 'little')
    disk[(total_sectors - 1) * 512 : ] = backup_header
    
    # Write image
    print("[make_esp] Writing to proxima.img...")
    with open("proxima.img", "wb") as f:
        f.write(disk)
        
    print("[make_esp] Disk image build complete.")

if __name__ == "__main__":
    main()
