#!/usr/bin/env python3
"""PLANB-49 T1 build-time guard check for the Switch ELF.

Ryujinx 1.4.0 KThread.GetThreadName() reads the guest thread's ThreadVars:

    p      = CpuMemory.Read<ulong>(TlsAddress + 0x1F8);   // libnx tls_tp
    version= CpuMemory.Read<ushort>(p + 70);              // compiler TLS + 54
    name   = CpuMemory.Read<ulong>(p + 424);              // compiler TLS + 408

If compiler-TLS offsets 54 and 408 are not both zero, the emulator builds a
64-bit "name" pointer out of live emulated registers and dereferences it: the
guest never schedules a thread again and Ryujinx itself dies with
STATUS_STACK_OVERFLOW.  PLANB-47 fixed that with a zero .tdata block; PLANB-49
moved the block into the first member of the single B04CpuState TLS object, so
the check now has to be made against the object's linker-assigned TLS offset.

This script proves, on the built .elf and from the actual .tdata bytes:

  1. b04_nx_tls_name_guard (g_b04_cpu + 0) covers TLS offsets 54 and 408;
  2. the .tdata image really holds 0x00 at those two offsets (not just "the
     symbol is in range"), and 0x01 at the guard's first byte;
  3. .tdata is non-empty (a .tbss-only guard would be reordered freely).

Exit status 0 = safe, 1 = the .nro must not be deployed.
Usage: python b04_check_tls_guard.py <elf>
"""
import struct
import subprocess
import sys

DK = r"D:\muramasa-android-port\work\toolchain-mirror\extracted\opt\devkitpro"
READELF = DK + r"\devkitA64\bin\aarch64-none-elf-readelf.exe"

READ_A = 54          # version (2 bytes)
READ_B = 408         # thread-name pointer (8 bytes)
GUARD_SIZE = 1024


def readelf(args):
    return subprocess.run([READELF] + args, capture_output=True, text=True,
                          errors="replace").stdout


def sections(elf):
    out = {}
    for line in readelf(["-SW", elf]).splitlines():
        parts = line.split()
        if len(parts) < 7 or not parts[0].startswith("["):
            continue
        try:
            idx = int(parts[0].strip("[]"))
        except ValueError:
            continue
        name = parts[1]
        try:
            addr, off, size = int(parts[3], 16), int(parts[4], 16), int(parts[5], 16)
        except ValueError:
            continue
        out[name] = {"addr": addr, "off": off, "size": size, "index": idx}
    return out


def tls_symbol(elf, name):
    """Return (tls_offset, size, section_index) for a TLS symbol."""
    for line in readelf(["-sW", elf]).splitlines():
        parts = line.split()
        if len(parts) < 8 or parts[3] != "TLS" or parts[7] != name:
            continue
        # readelf prints the value in hex and the size in hex without 0x.
        return int(parts[1], 16), int(parts[2], 16), int(parts[6])
    return None, None, None


def main(argv):
    if len(argv) != 2:
        print(__doc__)
        return 2
    elf = argv[1]
    secs = sections(elf)
    cpu_off, cpu_size, cpu_sec = tls_symbol(elf, "g_b04_cpu")
    tdata = secs.get(".tdata")
    print("TLSGUARD_CHECK elf=%s g_b04_cpu=tls+0x%x size=0x%x tdata=0x%x bytes at file 0x%x"
          % (elf, cpu_off or 0, cpu_size or 0,
             tdata["size"] if tdata else 0, tdata["off"] if tdata else 0))
    if cpu_off is None:
        print("TLSGUARD_FAIL g_b04_cpu is not a TLS symbol")
        return 1
    if not tdata or tdata["size"] == 0:
        print("TLSGUARD_FAIL .tdata is empty")
        return 1
    if cpu_sec != tdata["index"]:
        print("TLSGUARD_FAIL g_b04_cpu is not in .tdata (section %d)" % cpu_sec)
        return 1
    # The guard is the first member of the struct, so it starts at cpu_off.
    guard_off = cpu_off
    covers_a = guard_off <= READ_A and guard_off + GUARD_SIZE >= READ_A + 2
    covers_b = guard_off <= READ_B and guard_off + GUARD_SIZE >= READ_B + 8
    with open(elf, "rb") as fh:
        fh.seek(tdata["off"])
        image = fh.read(tdata["size"])
    def at(off, n):
        if off < 0 or off + n > len(image):
            return None
        return image[off:off + n]
    a_bytes = at(guard_off + READ_A, 2)
    b_bytes = at(guard_off + READ_B, 8)
    first = at(guard_off, 1)
    ok = (covers_a and covers_b and a_bytes == b"\0\0" and
          b_bytes == b"\0" * 8 and first == b"\x01")
    print("TLSGUARD guard_tls_off=0x%x covers_a=%d covers_b=%d "
          "bytes_a=%s bytes_b=%s first=%s ok=%d"
          % (guard_off, covers_a, covers_b,
             a_bytes.hex() if a_bytes else "?",
             b_bytes.hex() if b_bytes else "?",
             first.hex() if first else "?", ok))
    if not ok:
        print("TLSGUARD_FAIL refusing to hand out an .nro that can crash Ryujinx")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
