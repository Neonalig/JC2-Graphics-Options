"""Disassembly helpers for locating JustCause2.exe render hooks.

Run a Python expression or script with the helpers in scope, for example:
    python -B tools/Inspect-Executable.py "print(dis(u32(vtables_of('.?AVCGuiPass@@')[0][0] + 0x3C)))"
Addresses are virtual addresses with the 0x400000 image base. Needs pefile and capstone.
"""

import re
import struct
import sys
from pathlib import Path

import capstone
import pefile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from importlib import import_module

_mips = import_module("Build-TextureMips")
pe = pefile.PE(str(_mips.find_game() / "JustCause2.exe"), fast_load=True)
BASE = pe.OPTIONAL_HEADER.ImageBase
image = pe.get_memory_mapped_image()
text = next(section for section in pe.sections if section.Name.rstrip(b"\0") == b".text")
TEXT = (BASE + text.VirtualAddress, BASE + text.VirtualAddress + text.Misc_VirtualSize)
disassembler = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)


def read(address, size):
    return image[address - BASE:address - BASE + size]


def u32(address):
    return struct.unpack_from("<I", image, address - BASE)[0]


def dis(address, count=60, stop_at_ret=True):
    """Lists instructions from an address, ending at the first ret unless told otherwise."""
    lines = []
    for instruction in disassembler.disasm(read(address, count * 15), address):
        lines.append(f"{instruction.address:08X}: {instruction.mnemonic} {instruction.op_str}")
        count -= 1
        if count <= 0 or (stop_at_ret and instruction.mnemonic == "ret"):
            break
    return "\n".join(lines)


def code():
    return read(TEXT[0], TEXT[1] - TEXT[0])


def references(value):
    """Code addresses whose bytes hold the 32-bit value, such as a global or vtable address."""
    data, pattern = code(), struct.pack("<I", value)
    return [TEXT[0] + match.start() for match in re.finditer(re.escape(pattern), data)]


def calls_to(target):
    """Addresses of direct E8 calls to the target."""
    data = code()
    return [TEXT[0] + offset for offset in (match.start() for match in re.finditer(b"\xE8", data))
            if offset + 5 <= len(data) and TEXT[0] + offset + 5 + struct.unpack_from("<i", data, offset + 1)[0] == target]


def strings(value):
    data = bytes(image)
    return [BASE + match.start() for match in re.finditer(re.escape(value.encode()), data)]


def class_name(vtable):
    """RTTI name of the class owning a vtable."""
    return read(u32(u32(vtable - 4) + 12) + 8, 200).split(b"\0")[0].decode("latin1")


def vtables_of(name):
    """(vtable, offset) pairs for an RTTI class name such as '.?AVCGuiPass@@'."""
    data, found = bytes(image), []
    for name_address in strings(name + "\0"):
        descriptor = struct.pack("<I", name_address - 8)
        for match in re.finditer(re.escape(descriptor), data):
            locator = BASE + match.start() - 12
            if u32(locator) != 0:
                continue
            for use in re.finditer(re.escape(struct.pack("<I", locator)), data):
                found.append((BASE + use.start() + 4, u32(locator + 4)))
    return found


def classes(pattern):
    """RTTI class names matching a regular expression."""
    return sorted({match.group().decode() for match in re.finditer(rb"\.\?AV[A-Za-z0-9_@]+", bytes(image))
                   if re.search(pattern, match.group().decode())})


if __name__ == "__main__":
    argument = sys.argv[1]
    exec(Path(argument).read_text() if argument.endswith(".py") else argument)
