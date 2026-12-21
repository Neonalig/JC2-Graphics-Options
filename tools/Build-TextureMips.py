"""Stage the Texture Mips asset deltas from a retail installation.

Finds every DDS texture in the stock archives, loose or inside a bundle, whose mip chain stops before 1x1 and
completes it. The road atlases can also fade their distant levels towards each tile's average colour.
"""

import argparse
import os
from hashlib import sha256
from io import BytesIO
from pathlib import Path
from struct import iter_unpack, pack_into, unpack_from
import sys
import zlib

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
MOD, STEM = "jc2.graphics-options", "JC2GraphicsOptions"
# Road atlases faded in Fade mode: name to tiles across.
ROADS = {"base_atlas_dif.dds": 4, "base_dirtroad_atlas_dif.dds": 4, "detail_asphalt_dif.dds": 1}
STOCK, COMPLETE, FADE = 0, 1, 2
DDSD_MIPMAPCOUNT, DDSCAPS_COMPLEX, DDSCAPS_MIPMAP = 0x20000, 0x8, 0x400000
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


def block_bytes(fourcc):
    return 8 if fourcc == b"DXT1" else 16


def level_sizes(width, height, count, fourcc):
    sizes = []
    for level in range(count):
        w, h = max(1, width >> level), max(1, height >> level)
        sizes.append((w, h, ((w + 3) // 4) * ((h + 3) // 4) * block_bytes(fourcc)))
    return sizes


def parse(data):
    """Returns the DDS header, fourcc, size and level byte strings. Bytes after the levels are dropped."""
    height, width = unpack_from("<II", data, 12)
    count = max(1, unpack_from("<I", data, 28)[0])
    fourcc = data[84:88]
    levels, offset = [], 128
    for _, _, size in level_sizes(width, height, count, fourcc):
        levels.append(data[offset:offset + size])
        offset += size
    if offset > len(data):
        raise ValueError("Unexpected DDS layout")
    return bytearray(data[:128]), fourcc, width, height, levels


def decode(header, fourcc, width, height, level_data):
    """Decodes one block-compressed level to float RGBA."""
    single = bytearray(header)
    pack_into("<II", single, 12, max(4, height), max(4, width))
    pack_into("<I", single, 28, 1)
    image = Image.open(BytesIO(bytes(single) + level_data)).convert("RGBA")
    return np.asarray(image, dtype=np.float32)[:height, :width] / 255.0


def encode(pixels, fourcc):
    """Block-compresses float RGBA, padding levels smaller than one block."""
    height, width = pixels.shape[:2]
    padded = np.pad(pixels, ((0, (-height) % 4), (0, (-width) % 4), (0, 0)), mode="edge")
    image = Image.fromarray(np.clip(np.rint(padded * 255.0), 0, 255).astype(np.uint8), "RGBA")
    output = BytesIO()
    image.save(output, "DDS", pixel_format=fourcc.decode())
    return output.getvalue()[128:]


def downsample(pixels):
    """Box-filters a level to the next mip size."""
    height, width = pixels.shape[:2]
    if width > 1:
        pixels = (pixels[:, 0::2] + pixels[:, 1::2]) * 0.5
    if height > 1:
        pixels = (pixels[0::2] + pixels[1::2]) * 0.5
    return pixels


def fade(tile_size):
    """Share of a level's detail replaced by its tile's average colour."""
    if tile_size >= 128:
        return 0.0
    if tile_size >= 64:
        return 0.3
    if tile_size >= 32:
        return 0.6
    return 0.85


def tile_averages(pixels, tiles):
    """Returns each tile column's average RGBA."""
    height, width = pixels.shape[:2]
    return pixels.reshape(height, tiles, width // tiles, 4).mean(axis=(0, 2))


def spread(averages, width):
    """Lays the tile averages out across one row of a level."""
    tiles = len(averages)
    if width >= tiles:
        return np.repeat(averages, width // tiles, axis=0)
    return averages.reshape(width, tiles // width, 4).mean(axis=1)


def rebuild(data, tiles, mode):
    """Returns the texture with a complete mip chain. tiles fades it in the distance for the Fade mode."""
    header, fourcc, width, height, levels = parse(data)
    count = max(width, height).bit_length()
    sizes = level_sizes(width, height, count, fourcc)
    if len(levels) == count and not (mode == FADE and tiles):
        return data
    # Decode only the last stock level; the missing levels build down from it.
    last = len(levels) - 1
    chain = {last: decode(header, fourcc, sizes[last][0], sizes[last][1], levels[last])}
    for level in range(last + 1, count):
        chain[level] = downsample(chain[level - 1])
    averages = tile_averages(decode(header, fourcc, sizes[0][0], sizes[0][1], levels[0]), tiles) if tiles else None
    output = []
    for level in range(count):
        w = sizes[level][0]
        weight = fade(max(1, w // tiles)) if mode == FADE and tiles and level else 0.0
        if weight == 0.0 and level < len(levels):
            output.append(levels[level])
            continue
        pixels = chain[level] if level in chain else decode(header, fourcc, w, sizes[level][1], levels[level])
        blended = pixels.copy()
        if weight:
            blended[..., :3] = pixels[..., :3] * (1.0 - weight) + spread(averages, w)[None, :, :3] * weight
        output.append(encode(blended, fourcc))
    pack_into("<I", header, 8, unpack_from("<I", header, 8)[0] | DDSD_MIPMAPCOUNT)
    pack_into("<I", header, 28, count)
    pack_into("<I", header, 108, unpack_from("<I", header, 108)[0] | DDSCAPS_COMPLEX | DDSCAPS_MIPMAP)
    return bytes(header) + b"".join(output)


def loose(entries, tiles):
    """Lets Asset Composition rebuild the mip chain of any loose DDS that overrides the texture."""
    for entry in entries:
        entry["operations"][0]["loose"] = [{"rebuild": "dds-mips", **({"fade_tiles": tiles} if tiles else {})}]
    return entries


def stage(game, folder):
    sys.path.insert(0, str(ROOT.parent / "Vortex Extension/tools"))
    from stage_asset_deltas import patch, stage_manifest
    mods = folder / "AssetComposition/mods"
    deltas = mods / MOD
    deltas.mkdir(parents=True, exist_ok=True)
    textures = find_textures(game)
    variants = {str(STOCK): [], str(COMPLETE): [], str(FADE): []}
    for name, (sources, data) in textures.items():
        complete = rebuild(data, 0, COMPLETE)
        variants[str(COMPLETE)] += loose(patch(deltas, name, sources, data, complete), 0)
        tiles = ROADS.get(name, 0)
        faded = rebuild(data, tiles, FADE) if tiles else complete
        variants[str(FADE)] += loose(patch(deltas, name, sources, data, faded), tiles)
    stage_manifest(folder, MOD, variants, {}, {"RoadMips": [STOCK, COMPLETE, FADE]}, {"RoadMips": STOCK}, STEM)
    size = sum(path.stat().st_size for path in deltas.glob("*.bin"))
    print(f"Texture Mips: {len(variants[str(COMPLETE)])} textures completed, "
          f"{len(variants[str(FADE)])} in Fade mode, {size // 1024} KB of deltas.")


def self_test():
    """Checks the mip chain maths on synthetic DXT5 textures."""
    left = np.ones((16, 16, 4), np.float32)
    left[..., :3] = (np.arange(16, dtype=np.float32) / 15.0)[None, :, None]
    right = np.ones((16, 16, 4), np.float32) * [0.2, 0.4, 0.6, 1.0]
    level0 = encode(np.concatenate([left, right], axis=1), b"DXT5")
    header = bytearray(128)
    header[0:4] = b"DDS "
    pack_into("<IIIII", header, 4, 124, 0x1007, 16, 32, 0)
    pack_into("<I", header, 76, 32)
    pack_into("<I4s", header, 80, 4, b"DXT5")
    pack_into("<I", header, 108, 0x1000)
    data = bytes(header) + level0
    if not truncated(bytes(header[:28]) + (2).to_bytes(4, "little") + bytes(header[32:])):
        raise AssertionError("Expected a two-level 32x16 texture to count as truncated")
    spreads = {}
    for mode, tiles in ((COMPLETE, 0), (FADE, 2)):
        result, fourcc, _, _, levels = parse(rebuild(data, tiles, mode))
        if len(levels) != 6 or levels[0] != level0 or not unpack_from("<I", result, 108)[0] & DDSCAPS_MIPMAP:
            raise AssertionError("Expected six levels with the stock top level")
        last = decode(result, fourcc, 1, 1, levels[-1])[0, 0]
        if abs(last[2] - (0.5 + 0.6) / 2) > 0.05:
            raise AssertionError(f"Expected the smallest level to average both tiles, got {last}")
        spreads[mode] = decode(result, fourcc, 16, 8, levels[1])[:, :8, 0].std()
    if not spreads[FADE] < spreads[COMPLETE] * 0.5:
        raise AssertionError(f"Expected the faded level to lose detail, spread {spreads}")
    complete = rebuild(data, 0, COMPLETE)
    if rebuild(complete, 0, COMPLETE) != complete:
        raise AssertionError("Expected a complete chain to stay unchanged")
    if archive_key("base_dirtroad_atlas_dif.dds") != 0x62653B62 or archive_key("base_atlas_dif.dds") != 0x066D706D:
        raise AssertionError("Archive keys differ from the game's")
    print("Texture mip self-test passed.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game", default="", help="Just Cause 2 folder, found through Steam when omitted")
    parser.add_argument("--stage", type=Path, help="Install folder that receives the manifest and deltas")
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
