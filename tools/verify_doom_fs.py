"""Read-only comparison of a 16 MiB backup and doom_shrink output. Requires littlefs-python."""
import argparse
import hashlib
from pathlib import Path

import littlefs

START = 0x700000
BLOCK = 4096


def inventory(image):
    context = littlefs.UserContext(buffer=bytearray(image))
    fs = littlefs.LittleFS(context=context, block_size=BLOCK, block_count=0, mount=False)
    fs.mount()
    result = {}
    try:
        stat = fs.fs_stat()
        if stat.block_count * stat.block_size != len(image):
            raise ValueError("Unexpected volume size")
        for name in fs.listdir("/"):
            with fs.open(name, "rb") as file:
                digest = hashlib.sha256(file.read()).digest()
            attrs = {}
            for key in range(256):
                try:
                    attrs[key] = fs.getattr(name, key)
                except littlefs.LittleFSError as error:
                    if error.code != -61:  # LFS_ERR_NOATTR
                        raise
            result[name] = digest, attrs
    finally:
        fs.unmount()
    return result


def compare(backup, repacked):
    old = backup.read_bytes()[START:]
    new = repacked.read_bytes()
    if len(old) != 0x900000 or len(new) != 0x5E0000:
        raise ValueError("Wrong image length")
    files = inventory(old)
    if files != inventory(new):
        raise ValueError("File names, content or attributes changed")
    print(f"Matched {len(files)} files, SHA-256 and attributes")
    changes = [i for i in range(0, len(new), BLOCK) if old[i:i+BLOCK] != new[i:i+BLOCK]]
    roots = [i for i in changes if i < 2*BLOCK]
    if len(roots) != 1:
        raise ValueError("Expected one root update")
    for i in changes:
        if i not in roots:
            print(f"Data sector {START+i:#x}")
    print(f"Root sector {START+roots[0]:#x}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("backup", type=Path)
    parser.add_argument("repacked", type=Path)
    args = parser.parse_args()
    compare(args.backup, args.repacked)
