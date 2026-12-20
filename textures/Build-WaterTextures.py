"""Build the Base water texture pack for Graphics Options.

Every texture is generated from fixed seeds, so the output is the same on every run. Writes the pack (DDS, pack.json,
LICENSES.txt) to build/Base and preview PNGs to build/preview. Pass --pack to write the pack elsewhere.
"""

import argparse
import json
from pathlib import Path
import re

import numpy as np
from PIL import Image
from scipy import ndimage

import dds
import fields

HERE = Path(__file__).resolve().parent
PROJECT = HERE.parent
AUTHOR = "Neonalig"
LICENCE = "MIT"


def version():
    """Returns Graphics Options' version from CMakeLists.txt."""
    text = (PROJECT / "CMakeLists.txt").read_text(encoding="utf-8")
    return re.search(r"project\(\w+ VERSION ([\d.]+)", text).group(1)


# Value histograms of the matching Just Cause 3 textures at 0, 1, 2, 5, 10, 20, ..., 90, 95, 98, 99, 100 percent.
# Only these statistics are used; no reference pixels.
PERCENT = np.array([0, 1, 2, 5, 10, 20, 30, 40, 50, 60, 70, 80, 90, 95, 98, 99, 100]) / 100.0
HISTOGRAMS = {
    "foam": (0.000, 0.020, 0.063, 0.133, 0.220, 0.341, 0.443, 0.541, 0.624, 0.702, 0.780, 0.859, 0.925, 0.961,
             0.984, 0.984, 1.000),
    "foam_shore": (0.000, 0.000, 0.000, 0.000, 0.000, 0.000, 0.000, 0.000, 0.000, 0.031, 0.089, 0.188, 0.346, 0.505,
                   0.699, 0.835, 1.000),
    "caustics": (0.000, 0.039, 0.043, 0.051, 0.059, 0.075, 0.090, 0.110, 0.137, 0.173, 0.227, 0.333, 0.557, 0.761,
                 0.933, 0.984, 1.000),
    "noise": (0.094, 0.137, 0.161, 0.192, 0.224, 0.298, 0.388, 0.427, 0.459, 0.518, 0.549, 0.612, 0.678, 0.741,
              0.808, 0.839, 0.937),
    "foam_body": (0.612, 0.776, 0.784, 0.808, 0.816, 0.839, 0.847, 0.859, 0.871, 0.882, 0.906, 0.914, 0.937, 0.957,
                  0.969, 0.976, 1.000),
    "foam_detail": (0.000, 0.159, 0.191, 0.234, 0.284, 0.340, 0.384, 0.422, 0.461, 0.508, 0.550, 0.609, 0.680, 0.739,
                     0.804, 0.837, 0.969),
    "underwater_rays": (0.000, 0.000, 0.000, 0.000, 0.020, 0.031, 0.082, 0.157, 0.222, 0.289, 0.395, 0.545, 0.737, 0.804,
                0.843, 0.867, 0.906),
}


def histogram(field, name):
    """Remaps a field to the named target histogram."""
    return fields.match(field, (PERCENT, np.array(HISTOGRAMS[name])))


def with_tilt(slopes, target):
    """Scales slopes so the RMS length of the normals' XY equals target."""
    low, high = 0.0, 20.0
    for _ in range(40):
        gain = 0.5 * (low + high)
        m2 = (slopes ** 2).sum(2) * gain * gain
        if np.sqrt((m2 / (1 + m2)).mean()) < target:
            low = gain
        else:
            high = gain
    return slopes * gain


def normal_detail_a():
    """Small wind ripples: bold crescent wavelets aligned to a diagonal wind, in busy patches between calm ones."""
    rng = np.random.default_rng(101)
    wind = np.radians(-45)
    wavelets = fields.ocean_slopes(1024, rng, cycles=(10, 200), peak=20, spread=0.7, chop=0.8, sharpness=3.5,
                                   angle=wind)
    swell = fields.ocean_slopes(1024, rng, cycles=(2, 10), peak=3, spread=0.4, angle=wind + 0.3)
    grain = fields.ocean_slopes(1024, rng, cycles=(40, 400), peak=90, spread=0.2, sharpness=2.0)
    envelope = fields.equalize(fields.spectral_noise((1024, 1024), rng, 150, 600))[..., None] ** 2
    slopes = wavelets * (0.12 + envelope) + 0.12 * swell + 0.05 * grain
    return with_tilt(slopes, 0.68)


def normal_detail_b():
    """Medium chop at about a third of A's frequency, with a different wind direction and sharper crests."""
    rng = np.random.default_rng(202)
    wind = np.radians(30)
    chop = fields.ocean_slopes(1024, rng, cycles=(3, 90), peak=8, spread=0.75, chop=0.8, sharpness=3.0, angle=wind)
    envelope = fields.equalize(fields.spectral_noise((1024, 1024), rng, 200, 700))[..., None]
    return with_tilt(chop * (0.4 + envelope), 0.5)


def warp_noise(shape, rng, field_low, field_high, warp_low, warp_high, amount, **kwargs):
    """Returns band noise sampled through a smooth tileable domain warp of the given pixel amount."""
    base = fields.spectral_noise(shape, rng, field_low, field_high, **kwargs)
    wx = fields.spectral_noise(shape, rng, warp_low, warp_high)
    wy = fields.spectral_noise(shape, rng, warp_low, warp_high)
    gy, gx = np.mgrid[0:shape[0], 0:shape[1]].astype(np.float64)
    return fields.sample(base, gx + amount * wx, gy + amount * wy)


def foam():
    """Open-water foam: a dark-to-mid cloudy field crossed by wandering veins with a wide soft glow.

    Veins cluster into soft bright zones. Tuned by eye against the reference, so the histogram is only close.
    """
    shape = (2048, 2048)
    rng = np.random.default_rng(303)
    streak = dict(stretch=1.4, angle=np.radians(-50))
    clouds = warp_noise(shape, rng, 100, 700, 200, 650, 5, beta=1.8, **streak)
    zones = fields.equalize(fields.spectral_noise(shape, rng, 250, 1000, beta=1.5))
    webs = [warp_noise(shape, rng, low, high, 20, 80, 2.0, beta=1.2, **streak)
            for low, high in ((160, 700), (110, 440), (220, 900))]
    contour = 0.8 * (clouds + 0.5) + 0.6 * webs[2]
    gy, gx = np.mgrid[0:shape[0], 0:shape[1]].astype(np.float64)
    jx, jy = (2.5 * fields.spectral_noise(shape, rng, 16, 50) for _ in range(2))
    sets = ((webs[0], 1.0), (webs[1], 0.7), (contour, 0.25))
    lines = [(fields.sample(e, gx + jx, gy + jy), w) for e, w in sets]  # crinkle the veins
    veins = sum(w * (np.exp(-(e / 0.2) ** 2) + 0.8 * np.exp(-(e / 0.9) ** 2)) for e, w in lines)
    mottle = fields.spectral_noise(shape, rng, 12, 100, beta=0.8, stretch=2.5, angle=np.radians(-50))
    grain = fields.spectral_noise(shape, rng, 3, 14, beta=0.3, stretch=3.0, angle=np.radians(-50))
    field = 0.5 * clouds + 0.1 * mottle + 1.8 * veins * (0.35 + 1.3 * zones) + 0.04 * grain + 0.8 * zones
    low, high = np.percentile(field, [0.5, 99.0])
    return np.clip((field - low) / (high - low), 0, 1) ** 0.8


def foam_shore():
    """Shore break foam. Tiles along U. The wave front runs near the bottom; spray and bubbles fade upward."""
    shape = (512, 1024)
    rng = np.random.default_rng(404)
    v = np.linspace(0, 1, shape[0])[:, None]
    front = 0.86 + 0.035 * fields.spectral_noise((1, shape[1]), rng, 200, 1024, beta=1.5)
    above = front - v + 0.008 * fields.spectral_noise(shape, rng, 6, 40, beta=0.5)  # in V, positive above the front
    density = np.exp(-np.maximum(above, 0) / 0.3) * np.clip(above / 0.01, 0, 1)
    rim = np.exp(-np.maximum(above, 0) / 0.025) * np.clip(above / 0.006, 0, 1)
    patches = fields.equalize(fields.spectral_noise(shape, rng, 30, 400, stretch=0.7))
    bubbles = 1.0 - np.minimum(fields.cellular_edges(shape, rng, (96, 192)) / 0.15, 1.0)
    speckle = fields.equalize(fields.spectral_noise(shape, rng, 2, 10, beta=0.2))
    texture = (0.4 * bubbles + 0.6 * speckle) * (0.25 + 0.75 * patches ** 3)
    field = density * texture * (1.0 + 2.0 * np.exp(-np.maximum(above, 0) / 0.08)) + rim * (0.7 + 0.3 * speckle)
    return histogram(field - 0.2 * (above < 0), "foam_shore")


def caustics():
    """Seabed caustics: a bright filament network from refraction through a wavy surface."""
    irradiance = fields.refraction_caustics(1024, np.random.default_rng(505), cycles=(3, 45), peak=11, depth=23,
                                            supersample=3, blur=1.0)
    return histogram(irradiance, "caustics")


def noise():
    """Low-frequency breakup mask: a few soft blobs across the tile."""
    rng = np.random.default_rng(606)
    return histogram(fields.spectral_noise((256, 256), rng, 110, 256, beta=2.0), "noise")


def rain_ripples():
    """Rain drop atlas. RG: unit direction from the drop centre (x * 0.5 + 0.5). B: per-drop time offset.
    A: falloff from 1 at the drop centre to 0 at its rim. Outside drops RG are 0.5 and B, A are 0.
    """
    size = 512
    rng = np.random.default_rng(707)
    out = np.zeros((size, size, 4))
    out[..., :2] = 0.5
    gy, gx = np.mgrid[0:size, 0:size].astype(np.float64)
    drops = []
    while len(drops) < 150:
        x, y, r = rng.random() * size, rng.random() * size, rng.uniform(6, 15)
        if all(np.hypot((x - a + size / 2) % size - size / 2, (y - b + size / 2) % size - size / 2) > r + c + 2
               for a, b, c in drops):
            drops.append((x, y, r))
    for x, y, r in drops:
        dx = (gx - x + size / 2) % size - size / 2
        dy = (gy - y + size / 2) % size - size / 2
        dist = np.maximum(np.hypot(dx, dy), 1e-6)
        inside = dist < r
        falloff = 1.0 - dist / r
        out[inside, 0] = (dx / dist * 0.5 + 0.5)[inside]
        out[inside, 1] = (dy / dist * 0.5 + 0.5)[inside]
        out[inside, 2] = rng.random()
        out[inside, 3] = (falloff * falloff * (3 - 2 * falloff))[inside]
    return out


def foam_body():
    """Soft foam body under the lace: pale, packed small bubbles with dark pores and faint mottling."""
    shape = (1024, 1024)
    rng = np.random.default_rng(1111)
    pores = 1.0 - np.minimum(fields.cellular_edges(shape, rng, (128, 128)) / 0.5, 1.0)
    mottle = fields.spectral_noise(shape, rng, 30, 300, beta=1.0)
    grain = fields.spectral_noise(shape, rng, 2, 10, beta=0.2)
    return histogram(-0.8 * pores + 0.35 * mottle + 0.3 * grain, "foam_body")


def shore_wave_mask():
    """Shore wave silhouette: dark above a soft lumpy crest line, white body below. Tiles along U."""
    h, w = 128, 256
    rng = np.random.default_rng(808)
    crest = 26.0 + 7.0 * fields.spectral_noise((1, w), rng, 40, 256, beta=1.5)[0]
    crest += 1.0 * fields.spectral_noise((1, w), rng, 10, 40, beta=0.5)[0]
    y = np.arange(h)[:, None]
    body = np.clip((y - crest[None, :]) / 30.0, 0, 1)
    mask = body * body * (3 - 2 * body) * 0.82 + 0.15 * np.clip((y - 40) / 88.0, 0, 1) * (y > crest)
    return np.clip(ndimage.gaussian_filter(mask, 3.0, mode=("nearest", "wrap")), 0, 1)


def foam_detail():
    """Tileable grainy foam and bubble noise for breaking waves, with clumps and a few dark cracks."""
    shape = (256, 256)
    rng = np.random.default_rng(909)
    cells = 1.0 - np.minimum(fields.cellular_edges(shape, rng, (24, 24)) / 0.2, 1.0)
    cracks = np.exp(-(fields.spectral_noise(shape, rng, 30, 200, stretch=2.5, angle=np.radians(15)) / 0.12) ** 2)
    field = fields.spectral_noise(shape, rng, 4, 200, beta=1.0) + 0.5 * cells - 0.9 * cracks
    return histogram(field + 0.35 * fields.spectral_noise(shape, rng, 2, 6, beta=0.2), "foam_detail")


def underwater_rays():
    """Underwater light shafts: two rows of vertical bands fading downward. Tiles along U."""
    h, w = 128, 128
    rng = np.random.default_rng(1010)
    rows = []
    for _ in range(2):
        bands = np.clip(fields.spectral_noise((1, w), rng, 12, 128, beta=1.3)[0], -0.6, None)
        y = np.arange(h // 2)[:, None] / (h // 2)
        fade = np.clip(y / 0.06, 0, 1) * np.exp(-y / 0.45) * np.clip((1 - y) / 0.06, 0, 1)
        rows.append(fade * (bands - bands.min())[None, :])
    return histogram(np.concatenate(rows, 0), "underwater_rays")


def slopes_level0(slopes):
    """Returns BC5 input (X, Y in [0, 1]) for every mip of a slope field."""
    return [n[..., :2] * 0.5 + 0.5 for n in dds.normal_chain(slopes)]


SLOTS = {
    "normal_detail_a": (normal_detail_a, dds.BC5_UNORM, "Small wind ripples"),
    "normal_detail_b": (normal_detail_b, dds.BC5_UNORM, "Medium chop"),
    "foam": (foam, dds.BC4_UNORM, "Open-water foam lace"),
    "foam_shore": (foam_shore, dds.BC4_UNORM, "Shore break foam"),
    "caustics": (caustics, dds.BC4_UNORM, "Seabed caustics"),
    "noise": (noise, dds.BC4_UNORM, "Breakup noise"),
    "rain_ripples": (rain_ripples, dds.RGBA8_UNORM, "Rain drop atlas"),
    "foam_body": (foam_body, dds.BC4_UNORM, "Soft foam body"),
    "shore_wave_mask": (shore_wave_mask, dds.BC4_UNORM, "Shore wave silhouette"),
    "foam_detail": (foam_detail, dds.BC4_UNORM, "Bubble noise"),
    "underwater_rays": (underwater_rays, dds.BC4_UNORM, "Underwater light rays"),
}


def to_png(image, path):
    """Saves a [0, 1] float image (H, W) or (H, W, 3/4) as an 8-bit PNG."""
    Image.fromarray(np.round(np.clip(image, 0, 1) * 255).astype(np.uint8)).save(path)


def normal_rgb(xy):
    """Returns RGB for a decoded BC5 level, reconstructing Z."""
    n = xy * 2 - 1
    z = np.sqrt(np.clip(1 - (n ** 2).sum(2), 0, 1))
    return np.concatenate([xy, z[..., None]], 2)


def lit(xy):
    """Returns a top-down shaded view of decoded normals under a low sun with a specular glint."""
    n = normal_rgb(xy) * 2 - 1
    n[..., 2] = (n[..., 2] + 1) / 2
    n /= np.linalg.norm(n, axis=2, keepdims=True)
    light = np.array([0.6, 0.3, 0.74])
    light /= np.linalg.norm(light)
    half = light + np.array([0, 0, 1.0])
    half /= np.linalg.norm(half)
    diffuse = np.clip(n @ light, 0, 1)
    spec = np.clip(n @ half, 0, 1) ** 200
    return np.clip(0.15 + 0.55 * diffuse + 1.5 * spec, 0, 1)


def render_sea(chain_a, chain_b, width=1280, height=720):
    """Renders a perspective view of a sea plane using both detail normal chains at unrelated scales."""
    aspect = width / height
    sy, sx = np.mgrid[0:height, 0:width].astype(np.float64)
    pitch = np.radians(-9.0)
    tan_half = np.tan(np.radians(30))
    dx = (sx / width * 2 - 1) * tan_half * aspect
    dy = (1 - sy / height * 2) * tan_half
    dirs = np.stack([dx, dy * np.cos(pitch) + np.sin(pitch), -dy * np.sin(pitch) + np.cos(pitch)], 2)
    dirs /= np.linalg.norm(dirs, axis=2, keepdims=True)
    camera_height = 3.0
    hit = dirs[..., 1] < -1e-3
    t = np.where(hit, camera_height / -np.minimum(dirs[..., 1], -1e-3), 0)
    wx, wz = dirs[..., 0] * t, dirs[..., 2] * t
    slope = np.zeros((height, width, 2))
    for levels, metres, angle, weight in ((chain_a, 3.1, 0.4, 0.7), (chain_b, 11.7, 1.9, 1.0),
                                          (chain_a, 0.83, 2.7, 0.4)):
        c, s = np.cos(angle), np.sin(angle)
        u, v = (c * wx - s * wz) / metres, (s * wx + c * wz) / metres
        size = levels[0].shape[0]
        footprint = np.maximum(np.hypot(np.gradient(u, axis=1), np.gradient(v, axis=1)),
                               np.hypot(np.gradient(u, axis=0), np.gradient(v, axis=0))) * size
        level = np.clip(np.round(np.log2(np.maximum(footprint, 1))), 0, len(levels) - 1).astype(int)
        layer = np.zeros((height, width, 2))
        for i in np.unique(level):
            mask = level == i
            tex = levels[i] * 2 - 1
            tsize = tex.shape[0]
            for ch in range(2):
                layer[mask, ch] = fields.sample(tex[..., ch], u[mask] * tsize, v[mask] * tsize)
        z = np.sqrt(np.clip(1 - (layer ** 2).sum(2), 0.05, 1))
        local = layer / z[..., None]
        slope[..., 0] += weight * (c * local[..., 0] + s * local[..., 1])
        slope[..., 1] += weight * (-s * local[..., 0] + c * local[..., 1])
    slope *= 0.35
    normal = np.stack([-slope[..., 0], np.ones_like(t), -slope[..., 1]], 2)
    normal /= np.linalg.norm(normal, axis=2, keepdims=True)
    view = -dirs
    ndotv = np.clip((normal * view).sum(2), 1e-3, 1)
    reflected = dirs + 2 * ndotv[..., None] * normal
    fresnel = 0.02 + 0.98 * (1 - ndotv) ** 5
    up = np.clip(reflected[..., 1], 0, 1)[..., None]
    sky = np.array([0.75, 0.85, 0.95]) * (1 - up) + np.array([0.25, 0.45, 0.8]) * up
    sun = np.array([0.0, 0.18, 1.0])
    sun /= np.linalg.norm(sun)
    half = view + sun
    half /= np.linalg.norm(half, axis=2, keepdims=True)
    nh = np.clip((normal * half).sum(2), 0, 1)
    alpha = 0.06 ** 2
    ggx = alpha / (np.pi * (nh ** 2 * (alpha - 1) + 1) ** 2)
    body = np.array([0.02, 0.12, 0.2])
    colour = body * (1 - fresnel[..., None]) + sky * fresnel[..., None] + (ggx * fresnel * 0.6)[..., None]
    horizon = np.array([0.75, 0.85, 0.95]) * (1 - np.clip(dirs[..., 1:2], 0, 1)) + np.array([0.25, 0.45, 0.8]) * \
        np.clip(dirs[..., 1:2], 0, 1)
    colour = np.where(hit[..., None], colour, horizon)
    haze = (1 - np.exp(-t / 900.0))[..., None]
    colour = colour * (1 - haze) + np.array([0.75, 0.85, 0.95]) * haze
    return colour / (1 + colour)  * 1.6


def previews(pack, out):
    """Writes tiled, thresholded and lit preview PNGs from the encoded DDS files."""
    out.mkdir(parents=True, exist_ok=True)
    decoded = {name: dds.read_dds(pack / f"{name}.dds")[1] for name in SLOTS}
    for name, levels in decoded.items():
        top = levels[0]
        if top.ndim == 3:
            image = normal_rgb(top) if top.shape[2] == 2 else top[..., :3]
        else:
            image = top
        reps = (2, 2) if name not in ("foam_shore", "underwater_rays", "shore_wave_mask") else (1, 2)
        to_png(np.tile(image, reps + (1,) * (image.ndim - 2)), out / f"{name}_tiled.png")
        if top.ndim == 3 and top.shape[2] == 2:
            to_png(np.tile(lit(top), (2, 2)), out / f"{name}_lit.png")
    to_png(render_sea(decoded["normal_detail_a"], decoded["normal_detail_b"]), out / "sea_render.png")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pack", type=Path, default=HERE / "build" / "Base", help="Pack output folder.")
    parser.add_argument("--preview", type=Path, default=HERE / "build" / "preview", help="Preview output folder.")
    parser.add_argument("--only", nargs="*", default=list(SLOTS), help="Slots to rebuild.")
    args = parser.parse_args()
    args.pack.mkdir(parents=True, exist_ok=True)
    for name in args.only:
        build, fmt, _ = SLOTS[name]
        image = build()
        levels = slopes_level0(image) if fmt == dds.BC5_UNORM else dds.chain(image)
        dds.write_dds(args.pack / f"{name}.dds", levels, fmt)
        print(f"{name}.dds {image.shape[1]}x{image.shape[0]}")
    meta = {"id": "Base", "name": "Base", "version": version(), "author": AUTHOR,
            "source": "Built into Graphics Options", "licence": LICENCE}
    (args.pack / "pack.json").write_text(json.dumps(meta, indent=2) + "\n", encoding="ascii")
    lines = ["Base water textures", "", "All textures are generated procedurally by textures/Build-WaterTextures.py",
             "from fixed seeds. No third-party images are used.", ""]
    lines += [f"{name}.dds: {desc}. Generated. Licence: {LICENCE}." for name, (_, _, desc) in SLOTS.items()]
    (args.pack / "LICENSES.txt").write_text("\n".join(lines) + "\n", encoding="ascii")
    previews(args.pack, args.preview)


if __name__ == "__main__":
    main()
