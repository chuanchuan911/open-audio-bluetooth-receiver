#!/usr/bin/env python3
import sys
from translate.storage import po

FNV1_32_INIT = 0x811c9dc5
FNV_32_PRIME = 0x01000193


def fnv1a_32(data: bytes, hval: int = FNV1_32_INIT) -> int:
    for byte in data:
        hval ^= byte
        hval = (hval * FNV_32_PRIME) & 0xffffffff
    return hval


def po2ymo(infile, outfile, includefuzzy: bool = False, encoding: str = 'utf-16le') -> None:
    inputstore = po.pofile(infile)

    units = {}
    sources_by_hash = {}
    for unit in inputstore.units:
        if unit.isheader():
            continue
        if unit.istranslated() or (unit.isfuzzy() and includefuzzy and unit.target):
            source = unit.source
            context = unit.getcontext()
            if context:
                source = context + '\004' + source
            h = fnv1a_32(source.encode(encoding))
            if h in sources_by_hash and sources_by_hash[h] != source:
                raise ValueError(
                    f"FNV1a-32 hash collision ({h:#010x}): {sources_by_hash[h]!r} vs {source!r}"
                )
            sources_by_hash[h] = source
            units[h] = unit.target.encode(encoding) + bytes(2)

    byteorder = 'little'
    if len(units) > 0xFFFF:
        raise ValueError(f"Too many translation entries ({len(units)} > 65535)")

    outfile.write(len(units).to_bytes(2, byteorder))

    offset = 2 + len(units) * (4 + 2)
    for h, data in units.items():
        if offset > 0xFFFF:
            raise ValueError(f"YMO offset overflow ({offset} > 65535 bytes)")
        outfile.write(h.to_bytes(4, byteorder))
        outfile.write(offset.to_bytes(2, byteorder))
        offset += len(data)

    for data in units.values():
        outfile.write(data)


if __name__ == '__main__':
    if len(sys.argv) != 3:
        print("usage: po2ymo.py <infile> <outfile>", file=sys.stderr)
        sys.exit(1)
    with open(sys.argv[1], 'rb') as infile, open(sys.argv[2], 'wb') as outfile:
        po2ymo(infile, outfile)
