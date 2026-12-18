#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""
Replace the XBL Core (UEFI) segment of a Qualcomm xbl.elf with U-Boot

On platforms where XBL Core is not a partition of its own but one of the
segments of xbl.elf, XBL Loader finds it by its load address and checks it
against the hash table of the image. This tool swaps the contents of that
segment and refreshes its entry in the hash table.

The segment keeps its file offset and size (the payload is padded with
zeroes), so the ELF and program headers and all other hashes stay as they
are. The signature of the hash table is not updated: the result only boots
on devices which have secure boot disabled.
"""

import argparse
import hashlib
import struct
import sys

# Hash table segment marker in the program header flags
SEGMENT_TYPE_MASK = 7 << 24
SEGMENT_TYPE_HASH = 2 << 24

PT_LOAD = 1

parser = argparse.ArgumentParser(description=__doc__.strip().splitlines()[0])
parser.add_argument("xbl", help="original xbl.elf (or a dump of the XBL partition)")
parser.add_argument("payload", help="binary to put in place of XBL Core, e.g. u-boot.bin")
parser.add_argument("output", help="resulting image")
parser.add_argument(
    "--addr",
    type=lambda s: int(s, 0),
    default=0x9F000000,
    help="load address of the XBL Core segment (default: %(default)#x)",
)
args = parser.parse_args()


def die(msg: str):
    print(f"mkxbl: {msg}", file=sys.stderr)
    sys.exit(1)


with open(args.xbl, "rb") as f:
    image = bytearray(f.read())

if image[:4] != b"\x7fELF" or image[4] != 2:
    die(f"{args.xbl} is not a 64-bit ELF")

(phoff,) = struct.unpack_from("<Q", image, 0x20)
phentsize, phnum = struct.unpack_from("<HH", image, 0x36)
# p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align
phdrs = [struct.unpack_from("<IIQQQQQQ", image, phoff + i * phentsize) for i in range(phnum)]

core = [i for i, p in enumerate(phdrs) if p[0] == PT_LOAD and p[4] == args.addr]
if len(core) != 1:
    die(f"no unique segment loaded at {args.addr:#x}")
core = core[0]

hash_segs = [p for p in phdrs if p[1] & SEGMENT_TYPE_MASK == SEGMENT_TYPE_HASH]
if len(hash_segs) != 1:
    die("no unique hash table segment")
hash_off = hash_segs[0][2]

# MBN v6 header: 48 bytes, followed by the QTI and OEM metadata and then one
# SHA-384 digest per program header
(version,) = struct.unpack_from("<I", image, hash_off + 4)
if version != 6:
    die(f"unsupported MBN header version {version}")
qti_md_size, oem_md_size = struct.unpack_from("<II", image, hash_off + 40)
table = hash_off + 48 + qti_md_size + oem_md_size
digest_size = hashlib.sha384().digest_size

offset, filesz = phdrs[core][2], phdrs[core][5]
entry = table + core * digest_size
if image[entry : entry + digest_size] != hashlib.sha384(image[offset : offset + filesz]).digest():
    die("hash table doesn't match the image, unknown layout")

with open(args.payload, "rb") as f:
    payload = f.read()
if len(payload) > filesz:
    die(f"payload ({len(payload):#x} bytes) doesn't fit the segment ({filesz:#x} bytes)")

image[offset : offset + filesz] = payload + bytes(filesz - len(payload))
image[entry : entry + digest_size] = hashlib.sha384(image[offset : offset + filesz]).digest()

with open(args.output, "wb") as f:
    f.write(image)
