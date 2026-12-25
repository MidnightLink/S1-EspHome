#!/usr/bin/env python3
"""Print the stock calibration stored in an S1 Plus full flash backup.

Usage: python read_calibration.py s1plus_full_backup.bin

Runs locally and prints only the calibration values and preload force level.
The backup also holds Wi-Fi details and device keys, so don't share the file.
"""
import struct
import sys

WANTED = ("minHall_A", "maxHall_A", "minHall_B", "maxHall_B", "forceLevel")
NAMESPACE = "storage"
PAGE = 4096
INT_FORMATS = {0x01: "<B", 0x02: "<H", 0x04: "<I"}   # u8, u16, u32
FORCE_PERCENT = {1: 25, 2: 50, 3: 75, 4: 95}


def nvs_partitions(flash):
    """(offset, size) of every NVS partition in the table at 0x8000."""
    for pos in range(0x8000, 0x8C00, 32):
        entry = flash[pos:pos + 32]
        if entry[:2] != b"\xaa\x50":
            break
        kind, subtype, offset, size = struct.unpack_from("<BBII", entry, 2)
        if kind == 1 and subtype == 2:
            yield offset, size


def written_entries(partition):
    """Yield each live 32-byte NVS entry, oldest page first."""
    pages = []
    for start in range(0, len(partition) - PAGE + 1, PAGE):
        page = partition[start:start + PAGE]
        state, sequence = struct.unpack_from("<II", page)
        if state in (0xFFFFFFFE, 0xFFFFFFFC, 0xFFFFFFF8):   # active, full, freeing
            pages.append((sequence, page))
    for _, page in sorted(pages):
        bitmap = int.from_bytes(page[32:64], "little")
        index = 0
        while index < 126:
            if (bitmap >> (2 * index)) & 3 != 2:             # 2 = written
                index += 1
                continue
            entry = page[64 + 32 * index:96 + 32 * index]
            yield entry
            index += max(entry[2], 1)                        # skip long values


def read_values(flash):
    values = {}
    for offset, size in nvs_partitions(flash):
        namespaces, items = {}, []
        for entry in written_entries(flash[offset:offset + size]):
            ns, kind = entry[0], entry[1]
            key = entry[8:24].split(b"\0")[0].decode("ascii", "replace")
            if ns == 0:
                namespaces[key] = entry[24]
            elif kind in INT_FORMATS and key in WANTED:
                items.append((ns, key, struct.unpack_from(INT_FORMATS[kind], entry, 24)[0]))
        for ns, key, value in items:
            if ns == namespaces.get(NAMESPACE):
                values[key] = value
    return values


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    with open(sys.argv[1], "rb") as f:
        values = read_values(f.read())
    if not any(k.startswith(("min", "max")) for k in values):
        sys.exit("No calibration found. Use Calibration mode instead.")

    print("Type these into the fields under Calibration on the S1's web page:\n")
    for channel in "AB":
        for label, key in (("min", f"minHall_{channel}"), ("max", f"maxHall_{channel}")):
            print(f"  Hall {label} {channel}: {values.get(key, 'not found')}")
    level = values.get("forceLevel")
    if level in FORCE_PERCENT:
        print(f"\nPreload force: {FORCE_PERCENT[level]}% (stock level {level})")
    for channel in "AB":
        low, high = values.get(f"minHall_{channel}"), values.get(f"maxHall_{channel}")
        if low is None or high is None or high - low < 600:
            print(f"\nChannel {channel} has no usable calibration. Use Calibration mode.")


if __name__ == "__main__":
    main()
