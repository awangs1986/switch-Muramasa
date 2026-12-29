from hashlib import sha256
from pathlib import Path
from ar_compile import compile_unit
raw=b'function Twice(x) { return x * 2; }\nif (1 && !0) { Fade(Twice(3) + 1); } else { Fade(0); }\nWait(30); WaitKey();\n'
Path('sample.bin').write_bytes(compile_unit(raw,936))
Path('original.sha').write_bytes(sha256(raw).digest())
