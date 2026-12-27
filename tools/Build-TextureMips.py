"""Index retail DDS sources for mip generation at startup."""

import argparse
import os
from hashlib import sha256
from pathlib import Path
from struct import iter_unpack, pack_into, unpack_from
import sys
import zlib

ROOT = Path(__file__).resolve().parents[1]
MOD, STEM = "jc2.graphics-options", "JC2GraphicsOptions"
# Road atlases faded in Fade mode: name to tiles across.
ROADS = {"base_atlas_dif.dds": 4, "base_dirtroad_atlas_dif.dds": 4, "detail_asphalt_dif.dds": 1}
STOCK, COMPLETE, FADE = 0, 1, 2
SARC = b"\x04\0\0\0SARC\x02\0\0\0"
FOURCCS = (b"DXT1", b"DXT3", b"DXT5")


def find_game():
    """Returns the Just Cause 2 folder from the Steam libraries."""
    if os.environ.get("JC2_GAME_PATH"):
        return Path(os.environ["JC2_GAME_PATH"])
    import re
    import winreg
    with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam") as key:
        steam = Path(winreg.QueryValueEx(key, "SteamPath")[0])
    libraries = [steam] + [Path(match.replace("\\\\", "\\")) for match in re.findall(
        r'"path"\s+"([^"]+)"', (steam / "steamapps/libraryfolders.vdf").read_text(encoding="utf-8"))]
    for library in libraries:
        game = library / "steamapps/common/Just Cause 2"
        if (game / "JustCause2.exe").is_file():
            return game
    raise FileNotFoundError("Just Cause 2 is not installed in a Steam library. Pass --game.")


def archive_key(name):
    """JC2's archive key: lookup3 hashlittle of the lowercase basename."""
    def rot(x, k):
        return ((x << k) | (x >> (32 - k))) & 0xFFFFFFFF
    data, mask = name.lower().encode("ascii"), 0xFFFFFFFF
    length = len(data)
    a = b = c = (0xDEADBEEF + length) & mask
    i = 0
    while length > 12:
        a = (a + int.from_bytes(data[i:i + 4], "little")) & mask
        b = (b + int.from_bytes(data[i + 4:i + 8], "little")) & mask
        c = (c + int.from_bytes(data[i + 8:i + 12], "little")) & mask
        a = (a - c) & mask; a ^= rot(c, 4); c = (c + b) & mask
        b = (b - a) & mask; b ^= rot(a, 6); a = (a + c) & mask
        c = (c - b) & mask; c ^= rot(b, 8); b = (b + a) & mask
        a = (a - c) & mask; a ^= rot(c, 16); c = (c + b) & mask
        b = (b - a) & mask; b ^= rot(a, 19); a = (a + c) & mask
        c = (c - b) & mask; c ^= rot(b, 4); b = (b + a) & mask
        length -= 12
        i += 12
    if length == 0:
        return c
    tail = data[i:] + b"\0" * 12
    a = (a + int.from_bytes(tail[0:4], "little")) & mask
    b = (b + int.from_bytes(tail[4:8], "little")) & mask
    c = (c + int.from_bytes(tail[8:12], "little")) & mask
    c ^= b; c = (c - rot(b, 14)) & mask
    a ^= c; a = (a - rot(c, 11)) & mask
    b ^= a; b = (b - rot(a, 25)) & mask
    c ^= b; c = (c - rot(b, 16)) & mask
    a ^= c; a = (a - rot(c, 4)) & mask
    b ^= a; b = (b - rot(a, 14)) & mask
    c ^= b; c = (c - rot(b, 24)) & mask
    return c


def resolved_entries(game):
    """Returns each archive key's entry from the first stock table Asset Composition searches."""
    entries = {}
    # Asset Composition searches tables in descending path order and takes the first match.
    for table in sorted((game / "archives_win32").glob("pc*.tab"), key=lambda path: str(path), reverse=True):
        data = table.read_bytes()
        for key, offset, size in iter_unpack("<III", data[4:4 + (len(data) - 4) // 12 * 12]):
            entries.setdefault(key, (table.with_suffix(".arc"), offset, size))
    return entries


def bundle_members(data):
    """Returns (name, bytes) for each member of a SARC v2 bundle, or nothing for other data."""
    if not data.startswith(SARC):
        return []
    pos, members = 16, []
    end = pos + unpack_from("<I", data, 12)[0]
    while pos + 4 <= end and (size := unpack_from("<I", data, pos)[0]):
        name = data[pos + 4:pos + 4 + size].decode("ascii").lower()
        offset, length = unpack_from("<II", data, pos + 4 + size)
        pos += 12 + size
        members.append((name, data[offset:offset + length]))
    return members


def truncated(data):
    """Returns true for a block-compressed DDS whose mip chain stops before 1x1."""
    if len(data) < 128 or data[:4] != b"DDS " or data[84:88] not in FOURCCS:
        return False
    height, width = unpack_from("<II", data, 12)
    count = max(1, unpack_from("<I", data, 28)[0])
    return 1 < count < max(width, height).bit_length()


def find_textures(game):
    """Returns {name: (sources, data)} for every truncated texture, preferring a loose archive entry."""
    entries = resolved_entries(game)
    found, conflicts = {}, set()
    readers = {}
    for key, (archive, offset, size) in entries.items():
        reader = readers.setdefault(archive, archive.open("rb"))
        reader.seek(offset)
        head = reader.read(2)
        if head not in (b"\x04\0", b"\x78\x9c", b"\x78\xda", b"\x78\x01"):
            continue
        reader.seek(offset)
        data, inflate = reader.read(size), False
        if not data.startswith(SARC):
            try:
                data, inflate = zlib.decompress(data), True
            except zlib.error:
                continue
        for name, member in bundle_members(data):
            if not truncated(member):
                continue
            digest = sha256(member).hexdigest()
            current = found.get(name)
            if current and current[2] != digest:
                conflicts.add(name)
            elif not current or size < current[3]:
                found[name] = ([{"hash": key, **({"inflate": True} if inflate else {}), "member": name}], member, digest,
                               size)
    for name in list(found):
        loose = entries.get(archive_key(name))
        if loose:
            reader = readers[loose[0]] if loose[0] in readers else readers.setdefault(loose[0], loose[0].open("rb"))
            reader.seek(loose[1])
            data = reader.read(loose[2])
            if sha256(data).hexdigest() == found[name][2]:
                found[name] = ([{"hash": archive_key(name)}], data, found[name][2], loose[2])
    for reader in readers.values():
        reader.close()
    for name in sorted(conflicts):
        print(f"Skipped {name}: bundles hold different versions")
        found.pop(name, None)
    # Road atlases with complete chains still fade in Fade mode.
    for name in ROADS:
        if name not in found and (loose := entries.get(archive_key(name))):
            with loose[0].open("rb") as reader:
                reader.seek(loose[1])
                data = reader.read(loose[2])
            found[name] = ([{"hash": archive_key(name)}], data, sha256(data).hexdigest(), loose[2])
    return {name: (sources, data) for name, (sources, data, _, _) in sorted(found.items())}


def recipes(textures):
    variants = {str(STOCK): [], str(COMPLETE): [], str(FADE): []}
    for name, (sources, data) in textures.items():
        operation = {"op": "dds-mips", "sources": sources, "expect_sha256": sha256(data).hexdigest()}
        for mode in (COMPLETE, FADE):
            tiles = ROADS.get(name, 0) if mode == FADE else 0
            if tiles or truncated(data):
                variants[str(mode)].append({"asset": name, "schema": "jc2.asset-delta/1",
                                            "operations": [{**operation, "fade_tiles": tiles}]})
    return variants


def stage(game, folder):
    sys.path.insert(0, str(ROOT.parent / "Vortex Extension/tools"))
    from stage_asset_deltas import stage_manifest
    (folder / "AssetComposition/mods").mkdir(parents=True, exist_ok=True)
    variants = recipes(find_textures(game))
    rates = (0, 24, 30, 40, 45, 48, 50, 60, 72, 75, 80, 90, 100, 117, 120, 135, 141, 144,
             157, 160, 162, 165, 177, 180, 200, 237, 240, 300, 360, 480)
    cap = {"op": "add-control", "id": "FRAME_LIMIT", "kind": "dropdown", "page": "resolution",
           "label": "Frame Rate Cap (Restart)", "default": "0",
           "choices": [{"value": str(rate), "label": f"{rate} FPS" if rate else "Off"} for rate in rates]}
    for entries in variants.values():
        entries.append({"asset": "gui/frontend.blz", "schema": "jc2.frontend.pages/1", "operations": [cap]})
    stage_manifest(folder, MOD, variants, {}, {"RoadMips": [STOCK, COMPLETE, FADE]}, {"RoadMips": STOCK}, STEM)
    print(f"Texture Mips: {len(variants[str(COMPLETE)]) - 1} Complete, {len(variants[str(FADE)]) - 1} Fade recipes.")


def self_test():
    name = "base_atlas_dif.dds"
    source = [{"hash": archive_key(name)}]
    data = bytearray(128)
    data[:4], data[84:88] = b"DDS ", b"DXT5"
    pack_into("<II", data, 12, 16, 32)
    for count in (2, 6):
        pack_into("<I", data, 28, count)
        variants = recipes({name: (source, data)})
        if variants["0"] or len(variants["1"]) != int(count == 2):
            raise AssertionError("Incorrect stock or complete mip target selection")
        if variants["2"][0]["operations"] != [{"op": "dds-mips", "sources": source,
                                               "expect_sha256": sha256(data).hexdigest(), "fade_tiles": 4}]:
            raise AssertionError("Expected a payload-free road fade recipe")
    if archive_key("base_dirtroad_atlas_dif.dds") != 0x62653B62 or archive_key("base_atlas_dif.dds") != 0x066D706D:
        raise AssertionError("Archive keys differ from the game's")
    print("Texture mip self-test passed.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game", default="", help="Just Cause 2 folder, found through Steam when omitted")
    parser.add_argument("--stage", type=Path, help="Install folder that receives the manifest")
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--print-game", action="store_true", help="Print the Just Cause 2 folder and stop")
    arguments = parser.parse_args()
    if arguments.self_test:
        return self_test()
    if arguments.print_game:
        print(find_game())
        return None
    if not arguments.stage:
        parser.error("--stage is required")
    stage(Path(arguments.game) if arguments.game else find_game(), arguments.stage)


if __name__ == "__main__":
    main()
