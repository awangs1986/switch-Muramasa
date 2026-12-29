"""T41 v1 binary contract for an already lowered instruction sequence."""
from hashlib import sha256
from struct import Struct

HEADER = Struct('<4s9I32s')
ROW = Struct('<4I')
CAPS = {1: 1, 2: 1, 3: 2, 4: 4, 5: 0}


def read_pack(blob, source_id, capabilities, encoding=936, rewrite=1):
    if not HEADER.size <= len(blob) <= 16 * 1024 * 1024 or blob[:4] != b'SP35':
        raise ValueError(2)
    _, version, semantics, codepage, rule, needed, original, converted, count, size, identity = HEADER.unpack_from(blob)
    if (version, semantics) != (1, 1):
        raise ValueError(3)
    if (codepage, rule) != (encoding, rewrite):
        raise ValueError(5)
    if identity != source_id:
        raise ValueError(4)
    start = HEADER.size + count * ROW.size
    if not count or start + size != len(blob):
        raise ValueError(7)
    if needed & ~capabilities:
        raise ValueError(6)
    strings = blob[start:]
    if strings and strings[-1]:
        raise ValueError(9)
    rows = list(ROW.iter_unpack(blob[HEADER.size:start]))
    actual = 0
    for op, value, src, dst in rows:
        if src >= original or dst >= converted:
            raise ValueError(10)
        if op not in CAPS:
            raise ValueError(8)
        if op == 1 and value >= 256:
            raise ValueError(9)
        if op == 2 and (value % ROW.size or value >= count * ROW.size):
            raise ValueError(9)
        if op == 3 and (value >= size or (value and strings[value-1])):
            raise ValueError(9)
        if op in (4, 5) and value:
            raise ValueError(9)
        actual |= CAPS[op]
    if rows[-1][0] != 5:
        raise ValueError(11)
    if actual != needed:
        raise ValueError(6)
    return (count, needed, original, converted), rows, strings


def encode(source, converted, rows, strings, encoding=936, rewrite=1):
    rows = tuple(rows)
    identity = sha256(source).digest()
    needed = 0
    for op, *_ in rows:
        needed |= CAPS[op]
    header = HEADER.pack(b'SP35', 1, 1, encoding, rewrite, needed, len(source),
                         len(converted), len(rows), len(strings), identity)
    blob = header + b''.join(ROW.pack(*row) for row in rows) + strings
    read_pack(blob, identity, needed, encoding, rewrite)
    return blob
