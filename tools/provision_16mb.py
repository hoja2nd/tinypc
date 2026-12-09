"""Provision the unused upper flash on a TinyPC with the legacy layout."""

import argparse
import binascii
import hashlib
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


SECTOR = 0x1000
BOOTLOADER = 0x1000
TABLE = 0x8000
BOOT_RECORDS = (0xE000, 0xF000)
APP2 = 0x400000
FILES = 0x700000
FLASH_SIZE = 0x1000000
LEGACY_LAYOUT = {
    "nvs": (1, 2, 0x9000, 0x5000),
    "otadata": (1, 0, 0xE000, 0x2000),
    "app0": (0, 0x10, 0x10000, 0x140000),
    "app1": (0, 0x11, 0x150000, 0x130000),
    "tinypc_nvs": (1, 2, 0x280000, 0x10000),
    "spiffs": (1, 0x82, 0x290000, 0x170000),
}
EXPANDED_LAYOUT = {
    **LEGACY_LAYOUT,
    "app2": (0, 0x12, APP2, FILES - APP2),
    "tinypc_fs": (1, 0x83, FILES, FLASH_SIZE - FILES),
}


def parse_table(data):
    entries = {}
    for offset in range(0, len(data), 32):
        entry = data[offset : offset + 32]
        if entry[:2] == b"\xeb\xeb":
            if entry[16:] != hashlib.md5(data[:offset]).digest():
                raise ValueError("Partition table MD5 mismatch")
            return entries
        magic, kind, subtype, start, size, name, flags = struct.unpack("<HBBII16sI", entry)
        label = name.rstrip(b"\0").decode("ascii")
        if magic != 0x50AA or flags != 0 or label in entries:
            raise ValueError("Unexpected partition entry")
        entries[label] = kind, subtype, start, size
    raise ValueError("Missing partition table MD5")


def boot_record(backup):
    records = []
    for offset in BOOT_RECORDS:
        seq, state, crc = struct.unpack_from("<I20xII", backup, offset)
        if 0 < seq < 0xFFFFFFFF and state not in (3, 4) and crc == binascii.crc32(backup[offset:offset + 4], 0xFFFFFFFF):
            records.append((seq, offset))
    if not records:
        raise ValueError("No valid boot record")
    seq, current = max(records)
    if (seq - 1) % 2 != 1:
        raise ValueError("Expected the legacy app1 to be active")
    destination = BOOT_RECORDS[0] if current == BOOT_RECORDS[1] else BOOT_RECORDS[1]
    record = bytearray(backup[destination:destination + SECTOR])
    new_seq = (seq // 3 + 1) * 3
    if new_seq >= 0xFFFFFFFF:
        raise ValueError("Cannot increment the boot record sequence")
    struct.pack_into("<I", record, 0, new_seq)
    struct.pack_into("<II", record, 24, 0xFFFFFFFF, binascii.crc32(record[:4], 0xFFFFFFFF))
    return destination, record


def flash(port, *args, baud=460800):
    subprocess.run(
        [sys.executable, "-m", "esptool", "--chip", "esp32", "--port", port,
         "--baud", str(baud), *map(str, args)],
        check=True,
    )


def make_bootloader(backup, directory):
    original = backup[BOOTLOADER:TABLE]
    if original[0] != 0xE9 or original[3] >> 4 != 2:
        raise ValueError("Expected a 4 MiB ESP32 bootloader")

    source = directory / "bootloader-original.bin"
    source.write_bytes(original)
    target = directory / "bootloader-16mb.bin"
    subprocess.run(
        [sys.executable, "-m", "esptool", "--chip", "esp32", "merge_bin", "--target-offset",
         hex(BOOTLOADER), "--flash_size", "16MB", "-o", str(target), hex(BOOTLOADER), str(source)],
        check=True,
    )
    updated = target.read_bytes()
    expected = original[:3] + bytes([(original[3] & 0xF) | 0x40]) + original[4:]
    if original[23] == 1:
        offset = 24
        for _ in range(original[1]):
            offset += 8 + struct.unpack_from("<I", original, offset + 4)[0]
        end = (offset + 16) // 16 * 16
        if original[end:end + 32] != hashlib.sha256(original[:end]).digest():
            raise ValueError("Original bootloader digest mismatch")
        expected = expected[:end] + hashlib.sha256(expected[:end]).digest() + expected[end + 32:]
    if updated != expected:
        raise ValueError("Bootloader patch changed more than the flash size and digest")
    return target


def provision(port, backup_path, build):
    backup = backup_path.read_bytes()
    table = build / "partition_table" / "partition-table.bin"
    app = build / "tinypc.bin"
    files = (build / "tinypc_fs.bin").read_bytes()
    if len(backup) != FLASH_SIZE or parse_table(backup[TABLE:TABLE + SECTOR]) != LEGACY_LAYOUT:
        raise ValueError("Backup must contain the 16 MiB device with its legacy TinyPC layout")
    if backup.count(0xFF, APP2) != FLASH_SIZE - APP2:
        raise ValueError("The upper 12 MiB already contains data")
    if parse_table(table.read_bytes()) != EXPANDED_LAYOUT:
        raise ValueError("Build does not use the expanded partition layout")
    app_bytes = app.read_bytes()
    if not 24 <= len(app_bytes) <= FILES - APP2 or app_bytes[0] != 0xE9 or app_bytes[3] >> 4 != 4:
        raise ValueError("Build must be an ESP32 app image configured for 16 MiB")
    if len(files) != FLASH_SIZE - FILES or files.count(0xFF) == len(files):
        raise ValueError("Build does not contain a LittleFS provisioning image")

    destination, record = boot_record(backup)
    # The current backup must match this device before the first write.
    flash(port, "verify_flash", "0x0", backup_path)
    with tempfile.TemporaryDirectory(prefix="tinypc-provision-") as temporary:
        temporary = Path(temporary)
        bootloader = make_bootloader(backup, temporary)
        filesystem_image = temporary / "filesystem.bin"
        used_end = len(files.rstrip(b"\xff"))
        filesystem_image.write_bytes(files[:(used_end + SECTOR - 1) // SECTOR * SECTOR])
        selector = temporary / "selector.bin"
        selector.write_bytes(record)
        flash(port, "--after", "no_reset", "write_flash", hex(APP2), app, hex(FILES), filesystem_image)
        flash(port, "--after", "no_reset", "write_flash", hex(BOOTLOADER), bootloader)
        flash(port, "--after", "no_reset", "write_flash", hex(TABLE), table)
        flash(port, "write_flash", hex(destination), selector)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True)
    parser.add_argument("--backup", required=True, type=Path)
    parser.add_argument("--build", default="build-16mb", type=Path)
    options = parser.parse_args()
    try:
        provision(options.port, options.backup, options.build)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"Provisioning stopped: {error}\n")
