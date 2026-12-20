"""Compare the built Base pack with a folder of reference water texture PNGs.

Writes side-by-side PNGs (reference left, Base right, each shown as one tile and as 2x2) to build/compare and prints
per-slot statistics: value histogram, spectral peak, orientation coherence and normal tilt.
"""

import argparse
from pathlib import Path

import numpy as np
from PIL import Image

import dds

HERE = Path(__file__).resolve().parent

# Slot: (reference PNG, channel or "normal" or "luma" or "rgba").
REFERENCES = {
    "normal_detail_a": ("water_bump.png", "normal"),
    "normal_detail_b": ("water_bump.png", "normal"),
    "foam": ("foam_merge.png", 1),
    "foam_shore": ("wave_dif.png", "luma"),
    "caustics": ("water_bump.png", 3),
    "noise": ("noise_perlin_dif.png", 0),
    "rain_ripples": ("ripple_alpha_mpm.png", 0),
    "foam_body": ("foam_merge.png", 0),
    "shore_wave_mask": ("wave_mask.png", "luma"),
    "foam_detail": ("wave_foam_dif.png", "luma"),
    "underwater_rays": ("water_godrays_dif.png", "luma"),
}
# Base channel compared where the layouts differ: Base rain A is the drop falloff, JC3 keeps it in R.
BASE_CHANNEL = {"rain_ripples": 3}


def load_reference(folder, file, channel):
    """Returns the reference as float: (H, W) for a channel or luma, (H, W, 2) XY for normals, RGBA as is."""
    image = np.asarray(Image.open(folder / file).convert("RGBA")).astype(np.float64) / 255.0
    if channel == "normal":
        return image[..., :2]
    if channel == "luma":
        return image[..., :3].mean(2)
    if channel == "rgba":
        return image
    return image[..., channel]


def scalar(image):
    """Returns the single channel a statistic runs on: tilt slope X for normals, R for RGBA, else the image."""
    if image.ndim == 3 and image.shape[2] == 2:
        n = image * 2 - 1
        z = np.sqrt(np.clip(1 - (n ** 2).sum(2), 1e-4, 1))
        return n[..., 0] / z
    return image[..., 0] if image.ndim == 3 else image


def spectral_peak(channel):
    """Returns the radially averaged spectrum's peak in cycles across the tile's shorter side, and its median."""
    h, w = channel.shape
    power = np.abs(np.fft.fft2(channel - channel.mean())) ** 2
    fy, fx = np.meshgrid(np.fft.fftfreq(h) * h, np.fft.fftfreq(w) * w, indexing="ij")
    radius = np.round(np.hypot(fx * min(h, w) / w, fy * min(h, w) / h)).astype(int)
    profile = np.bincount(radius.ravel(), power.ravel()) / np.maximum(np.bincount(radius.ravel()), 1)
    profile[0] = 0
    weighted = profile * np.arange(len(profile))  # energy per log frequency
    cumulative = np.cumsum(weighted) / weighted.sum()
    return int(np.argmax(weighted)), int(np.searchsorted(cumulative, 0.5))


def orientation(image):
    """Returns (coherence 0..1, dominant gradient angle in degrees) from the global structure tensor.

    Normal maps use their slopes as the gradient.
    """
    if image.ndim == 3 and image.shape[2] == 2:
        n = image * 2 - 1
        z = np.sqrt(np.clip(1 - (n ** 2).sum(2), 1e-4, 1))
        gx, gy = n[..., 0] / z, n[..., 1] / z
    else:
        gy, gx = np.gradient(scalar(image))
    jxx, jyy, jxy = (gx * gx).mean(), (gy * gy).mean(), (gx * gy).mean()
    coherence = np.hypot(jxx - jyy, 2 * jxy) / max(jxx + jyy, 1e-12)
    return coherence, np.degrees(0.5 * np.arctan2(2 * jxy, jxx - jyy))


def stats(image):
    """Returns a one-line summary of an image."""
    channel = scalar(image)
    peak, median = spectral_peak(channel)
    coherence, angle = orientation(image)
    line = f"{image.shape[1]}x{image.shape[0]} "
    if image.ndim == 3 and image.shape[2] == 2:
        n = image * 2 - 1
        tilt = np.sqrt((n ** 2).sum(2))
        skew = [((c - c.mean()) ** 3).mean() / c.std() ** 3 for c in (n[..., 0], n[..., 1])]
        line += f"tilt rms {np.sqrt((tilt ** 2).mean()):.3f} p95 {np.percentile(tilt, 95):.3f} "
        line += f"x/y skew {skew[0]:+.2f}/{skew[1]:+.2f} "
    else:
        p = np.percentile(channel, [5, 50, 95, 99])
        line += f"mean {channel.mean():.3f} std {channel.std():.3f} p5/50/95/99 " + "/".join(f"{v:.2f}" for v in p) + " "
    return line + f"peak {peak} median {median} cycles, coherence {coherence:.2f} at {angle:+.0f} deg"


def display(image):
    """Returns RGB in [0, 1] for viewing."""
    if image.ndim == 2:
        return np.repeat(image[..., None], 3, 2)
    if image.shape[2] == 2:
        n = image * 2 - 1
        z = np.sqrt(np.clip(1 - (n ** 2).sum(2), 0, 1))
        return np.concatenate([image, (z * 0.5 + 0.5)[..., None]], 2)
    return image[..., :3]


def panel(image, height):
    """Returns the image as one tile and as 2x2, each scaled to the given height."""
    rgb = display(image)
    tiles = []
    for reps in (1, 2):
        tiled = np.tile(rgb, (reps, reps, 1))
        width = round(height * tiled.shape[1] / tiled.shape[0])
        pil = Image.fromarray(np.round(np.clip(tiled, 0, 1) * 255).astype(np.uint8))
        tiles.append(np.asarray(pil.resize((width, height), Image.LANCZOS)))
    return np.concatenate([tiles[0], np.full((height, 8, 3), 255, np.uint8), tiles[1]], 1)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--reference", type=Path, required=True, help="Folder of reference PNGs.")
    parser.add_argument("--pack", type=Path, default=HERE / "build" / "Base")
    parser.add_argument("--out", type=Path, default=HERE / "build" / "compare")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    report = []
    for slot, (file, channel) in REFERENCES.items():
        path = args.pack / f"{slot}.dds"
        if not path.is_file() or not (args.reference / file).is_file():
            continue
        reference = load_reference(args.reference, file, channel)
        ours = dds.read_dds(path)[1][0]
        if slot in BASE_CHANNEL:
            ours = ours[..., BASE_CHANNEL[slot]]
        report += [slot, f"  reference {file}: {stats(reference)}", f"  base: {stats(ours)}"]
        height = 384
        row = np.concatenate([panel(reference, height), np.full((height, 24, 3), 0, np.uint8), panel(ours, height)], 1)
        Image.fromarray(row).save(args.out / f"{slot}.png")
        side = min(512, *reference.shape[:2], *ours.shape[:2])
        crops = [np.round(display(image[:side, :side]) * 255).astype(np.uint8) for image in (reference, ours)]
        Image.fromarray(np.concatenate([crops[0], np.zeros((side, 16, 3), np.uint8), crops[1]], 1)).save(
            args.out / f"{slot}_crop.png")
    text = "\n".join(report) + "\n"
    (args.out / "stats.txt").write_text(text, encoding="ascii")
    print(text, end="")


if __name__ == "__main__":
    main()
