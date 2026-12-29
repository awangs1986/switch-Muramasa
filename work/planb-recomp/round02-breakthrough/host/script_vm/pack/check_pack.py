from hashlib import sha256
from pathlib import Path
from struct import pack
import subprocess
import sys
import tempfile

from script_pack import encode, read_pack

reader = Path(sys.argv[1]).resolve(strict=True)
cases = [
    (b'if visible display wait return', b'if visible displayH wait return',
     [(1, 0, 3, 3), (2, 64, 0, 0), (3, 0, 11, 11), (4, 0, 19, 20),
      (5, 0, 24, 25)], b'alpha\0'),
    (b'print two; return', b'print two; return',
     [(3, 4, 6, 6), (5, 0, 11, 11)], b'one\0two\0')
]


def verify(folder, tag, blob, identity, cap, error=0):
    sample = folder / 'sample.bin'
    src = folder / 'identity'
    sample.write_bytes(blob)
    src.write_bytes(identity)
    r = subprocess.run([reader, sample, src, str(cap)], capture_output=True, text=True)
    try:
        head, rows, strings = read_pack(blob, identity, cap)
    except ValueError as exc:
        assert error and exc.args == (error,) and r.returncode == 1 and r.stdout.strip() == f'reject {error}', (tag, exc, r)
    else:
        want = ['ok ' + ' '.join(map(str, head))]
        want += [' '.join(map(str, row)) for row in rows]
        want.append(strings.hex())
        assert not error and r.returncode == 0 and r.stdout.splitlines() == want, (tag, want, r)
    print('PASS', tag)


with tempfile.TemporaryDirectory() as tmp:
    folder = Path(tmp)
    for i, spec in enumerate(cases):
        verify(folder, f'independent-{i}', encode(*spec), sha256(spec[0]).digest(), 7)
    good = encode(*cases[0])
    identity = sha256(cases[0][0]).digest()
    verify(folder, 'different-source', good, sha256(b'changed').digest(), 7, 4)
    verify(folder, 'missing-capability', good, identity, 3, 6)
    verify(folder, 'short-header', good[:71], identity, 7, 2)
    verify(folder, 'truncation', good[:-1], identity, 7, 7)
    for tag, offset, bad, error in [
        ('version',4,2,3), ('semantics',8,8,3), ('encoding',12,65001,5),
        ('rewrite',16,2,5), ('undeclared',20,3,6), ('count-overflow',32,0xffffffff,7),
        ('pool-overflow',36,0xffffffff,7), ('opcode',72,0,8),
        ('slot',76,256,9), ('source-position',80,65535,10),
        ('converted-position',84,65535,10), ('unaligned',92,3,9),
        ('bad-jump',92,80,9), ('constant',108,6,9),
        ('mid-string',108,1,9), ('reserved',124,1,9), ('missing-end',136,4,11)]:
        verify(folder, tag, good[:offset]+pack('<I',bad)+good[offset+4:], identity, 7, error)
    verify(folder,'unterminated',good[:-1]+b'x',identity,7,9)
    verify(folder,'recovery',good,identity,7)
