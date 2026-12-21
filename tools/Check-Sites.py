# Checks every image offset in src/GameSites.h against JustCause2.exe, and that every stock shader checksum in
# src/Shaders.cpp names a shader the game ships. Run through Inspect-Executable.py, which provides read, u32,
# class_name, pe, BASE and the game folder:
#     python -B tools/Inspect-Executable.py tools/Check-Sites.py
# Each offset needs an entry in EXPECTED, so a new one cannot go unchecked.

import re
import struct
from pathlib import Path

SOURCE = Path(__file__).resolve().parent.parent / "src"
HEADER = SOURCE / "GameSites.h"


def section_of(rva):
    for section in pe.sections:
        if section.VirtualAddress <= rva < section.VirtualAddress + section.Misc_VirtualSize:
            return section.Name.rstrip(b"\0").decode()
    return None


def code(hex_bytes, at=0):
    """The bytes at the site, starting `at` bytes before it."""
    return lambda rva: read(BASE + rva - at, len(hex_bytes) // 2).hex() == hex_bytes


def call_to(target_rva):
    def check(rva):
        site = BASE + rva
        return read(site, 1) == b"\xe8" and (site + 5 + struct.unpack("<i", read(site + 1, 4))[0]) == BASE + target_rva
    return check


def data():
    return lambda rva: section_of(rva) == ".data"


def vtable(name):
    return lambda rva: section_of(rva) == ".rdata" and class_name(BASE + rva) == name


def text_slot(rva):
    return section_of(rva) == ".rdata" and section_of(u32(BASE + rva) - BASE) == ".text"


EXPECTED = {
    "kGameDevice": data(),
    "kNvDevice": data(),
    "kNvCreateDeviceCall": lambda rva: read(BASE + rva, 1) == b"\xe8",
    # movss xmm0, [0xE23AD4] and fld [0xE2DCF0]: the operands follow the opcodes.
    "kUltraScaleLoad": code("f30f1005d43ae200", 4),
    "kUltraInverseLoad": code("d905f0dce200", 2),
    # mov byte [ebp-1], 0: the immediate is the last byte.
    "kOutsideWindowFlag": code("c645ff00", 3),
    # mulss xmm0, [0xE4A108], which holds 2.25.
    "kNearMorphLoad": code("f30f590508a1e400", 4),
    "kFarMorphLoad": code("f30f590508a1e400", 4),
    "kEngineScenePasses": text_slot,
    "kProjectionCall": None,  # Checked with kProjectionBuilder below.
    "kProjectionBuilder": lambda rva: section_of(rva) == ".text",
    "kShadowSnapCall": None,  # Checked with kShadowMatrixMultiply below.
    "kShadowMatrixMultiply": code("538bdc83ec0883e4f0"),
    "kCameraWorld": data(),
    "kGameWorld": data(),
    "kPlayerManager": data(),
    "kSpawnManager": data(),
    "kCharacterTable": vtable(".?AVCCharacter@@"),
    "kBoatTable": vtable(".?AVCBoat@@"),
    "kSeaTable": vtable(".?AVCSeaVehicle@@"),
    "kCharacterVehicle": code("558bec"),
    # push ebp; mov ebp, esp; sub esp, 8; push esi; mov esi, [ebp+8]
    "kLodSelect": code("558bec83ec08568b7508"),
    "kLodSelectCall": None,  # Both checked with kLodSelect below.
    "kLodSelectOtherCall": None,
    "kLodCullDistances": lambda rva: struct.unpack("<6f", read(BASE + rva, 24)) == (0, 100, 625, 2500, 10000, 250000),
}

sites = {name: int(value, 16) for name, value in re.findall(r"\b(k\w+) = (0x[0-9A-Fa-f]+)", HEADER.read_text())}
EXPECTED["kProjectionCall"] = call_to(sites["kProjectionBuilder"])
EXPECTED["kShadowSnapCall"] = call_to(sites["kShadowMatrixMultiply"])
EXPECTED["kLodSelectCall"] = EXPECTED["kLodSelectOtherCall"] = call_to(sites["kLodSelect"])
failures = [name for name in sites if name not in EXPECTED or not EXPECTED[name](sites[name])]
failures += [f"{name} (not in GameSites.h)" for name in EXPECTED if name not in sites]
assert struct.unpack("<f", read(0xE4A108, 4))[0] == 2.25, "the stock terrain morph start is not 2.25"
assert not failures, "Wrong or unchecked game sites: " + ", ".join(failures)

# Shaders the game creates: the shader bundles and the HBAO shaders inside the executable.
game = _mips.find_game()
shipped = set()
for path in [game / "JustCause2.exe", *game.glob("*.shader_bundle")]:
    blob = path.read_bytes()
    shipped |= {blob[m.start() + 4:m.start() + 20].hex() for m in re.finditer(rb"DXBC", blob)}
checksums = {name: "".join(byte.strip()[2:] for byte in body.split(","))
             for name, body in re.findall(r"Checksum (\w+)\{\s*\{([^}]*)\}\}", (SOURCE / "Shaders.cpp").read_text())}
unknown = [name for name, value in checksums.items() if value not in shipped]
assert checksums and not unknown, "Shader checksums the game does not ship: " + ", ".join(unknown)
print(f"Checked {len(sites)} game sites and {len(checksums)} shader checksums.")
