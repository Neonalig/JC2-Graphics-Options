"""Stage the Road Texture Mips asset deltas from a retail installation."""

import argparse
from hashlib import sha256
from io import BytesIO
from pathlib import Path
from struct import iter_unpack, pack_into, unpack_from
import sys

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
MOD, STEM = "jc2.graphics-options", "JC2GraphicsOptions"
# name: (archive key in pc0, stock size, stock SHA-256, atlas tiles across)
TEXTURES = {
    "base_atlas_dif.dds": (0x066D706D, 174992,
                           "d5c23a94c7d87b55869f8b5e0bd769c590386ed34c17279b4871b6c1b0bcc93e", 4),
    "base_dirtroad_atlas_dif.dds": (0x62653B62, 1396864,
                                    "346113fda6b8fff1e205e202e112b23f51d2d7de0ce6359621a451160d43096e", 4),
    "detail_asphalt_dif.dds": (0xD33EC284, 43832,
                               "d258a2806161a6a01670109540104e072282c92c5d27199f5a2adfa83e3d8317", 1),
}
STOCK, COMPLETE, FADE = 0, 1, 2
DDSD_MIPMAPCOUNT, DDSCAPS_COMPLEX, DDSCAPS_MIPMAP = 0x20000, 0x8, 0x400000


def find_game():
    """Returns the Just Cause 2 folder from the Steam libraries."""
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


def read_texture(game, name):
    key, size, digest, _ = TEXTURES[name]
    base = game / "archives_win32" / "pc0"
    table = base.with_suffix(".tab").read_bytes()
    entries = [(offset, length) for entry, offset, length in iter_unpack("<III", table[4:]) if entry == key]
    if len(entries) != 1 or entries[0][1] != size:
        raise ValueError(f"Expected one stock archive entry for {name}")
    with base.with_suffix(".arc").open("rb") as archive:
        archive.seek(entries[0][0])
        data = archive.read(size)
    if sha256(data).hexdigest() != digest:
        raise ValueError(f"{name} differs from the supported Steam archive")
    return data


def block_bytes(fourcc):
    return 8 if fourcc == b"DXT1" else 16


def level_sizes(width, height, count, fourcc):
    sizes = []
    for level in range(count):
        w, h = max(1, width >> level), max(1, height >> level)
        sizes.append((w, h, ((w + 3) // 4) * ((h + 3) // 4) * block_bytes(fourcc)))
    return sizes


def parse(data):
    """Returns the DDS header, fourcc, size and level byte strings."""
    height, width = unpack_from("<II", data, 12)
    count = max(1, unpack_from("<I", data, 28)[0])
    fourcc = data[84:88]
    levels, offset = [], 128
    for _, _, size in level_sizes(width, height, count, fourcc):
        levels.append(data[offset:offset + size])
        offset += size
    if offset != len(data):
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
    """Returns the texture with a complete mip chain, faded in the distance for the Fade mode."""
    header, fourcc, width, height, levels = parse(data)
    count = max(width, height).bit_length()
    sizes = level_sizes(width, height, count, fourcc)
    chain = [decode(header, fourcc, sizes[0][0], sizes[0][1], levels[0])]
    for level in range(1, count):
        w, h, _ = sizes[level]
        chain.append(decode(header, fourcc, w, h, levels[level]) if level < len(levels) else downsample(chain[-1]))
    averages = tile_averages(chain[0], tiles)
    output = []
    for level, pixels in enumerate(chain):
        w = sizes[level][0]
        weight = fade(max(1, w // tiles)) if mode == FADE and level else 0.0
        if weight == 0.0 and level < len(levels):
            output.append(levels[level])
            continue
        blended = pixels.copy()
        blended[..., :3] = pixels[..., :3] * (1.0 - weight) + spread(averages, w)[None, :, :3] * weight
        output.append(encode(blended, fourcc))
    pack_into("<I", header, 8, unpack_from("<I", header, 8)[0] | DDSD_MIPMAPCOUNT)
    pack_into("<I", header, 28, count)
    pack_into("<I", header, 108, unpack_from("<I", header, 108)[0] | DDSCAPS_COMPLEX | DDSCAPS_MIPMAP)
    return bytes(header) + b"".join(output)


def stage(game, folder):
    sys.path.insert(0, str(ROOT.parent / "Vortex Extension/tools"))
    from stage_asset_deltas import patch, source, stage_manifest
    mods = folder / "JC2AssetComposition/mods"
    deltas = mods / MOD
    deltas.mkdir(parents=True, exist_ok=True)
    variants = {str(STOCK): []}
    for mode in (COMPLETE, FADE):
        entries = []
        for name, (key, _, _, tiles) in TEXTURES.items():
            stock = read_texture(game, name)
            entries += patch(deltas, name, [source(key)], stock, rebuild(stock, tiles, mode))
        variants[str(mode)] = entries
    stage_manifest(folder, MOD, variants, {}, {"RoadMips": [STOCK, COMPLETE, FADE]}, {"RoadMips": STOCK}, STEM)
    for mode, entries in variants.items():
        print(f"Road Texture Mips {mode}: {', '.join(entry['asset'] for entry in entries) or 'stock'}")


def self_test():
    """Checks the mip chain maths on a synthetic two-tile DXT5 texture."""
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
    spreads = {}
    for mode in (COMPLETE, FADE):
        result, fourcc, _, _, levels = parse(rebuild(data, 2, mode))
        if len(levels) != 6 or levels[0] != level0 or not unpack_from("<I", result, 108)[0] & DDSCAPS_MIPMAP:
            raise AssertionError("Expected six levels with the stock top level")
        last = decode(result, fourcc, 1, 1, levels[-1])[0, 0]
        if abs(last[2] - (0.5 + 0.6) / 2) > 0.05:
            raise AssertionError(f"Expected the smallest level to average both tiles, got {last}")
        spreads[mode] = decode(result, fourcc, 16, 8, levels[1])[:, :8, 0].std()
    if not spreads[FADE] < spreads[COMPLETE] * 0.5:
        raise AssertionError(f"Expected the faded level to lose detail, spread {spreads}")
    print("Road mip self-test passed.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game", default="", help="Just Cause 2 folder, found through Steam when omitted")
    parser.add_argument("--stage", type=Path, help="Install folder that receives the manifest and deltas")
    parser.add_argument("--self-test", action="store_true")
    arguments = parser.parse_args()
    if arguments.self_test:
        return self_test()
    if not arguments.stage:
        parser.error("--stage is required")
    stage(Path(arguments.game) if arguments.game else find_game(), arguments.stage)


if __name__ == "__main__":
    main()
