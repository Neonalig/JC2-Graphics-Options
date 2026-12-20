"""Tileable procedural fields: spectral noise, ocean spectra, cellular lace, refraction caustics."""

import numpy as np
from scipy import fft


def frequencies(shape):
    """Returns (fy, fx) in cycles per pixel for an (H, W) periodic grid."""
    return np.meshgrid(fft.fftfreq(shape[0]), fft.fftfreq(shape[1]), indexing="ij")


def spectral_noise(shape, rng, low, high, beta=1.0, stretch=1.0, angle=0.0):
    """Returns tileable Gaussian noise, zero mean and unit deviation.

    low, high: feature wavelengths in pixels bounding the band. beta: amplitude falls as f ** -beta.
    stretch: features are this many times longer along the direction at angle (radians from +u).
    """
    fy, fx = frequencies(shape)
    c, s = np.cos(angle), np.sin(angle)
    f = np.hypot((c * fx + s * fy) * stretch, -s * fx + c * fy)
    f[0, 0] = 1.0
    band = np.exp(-((f * low) ** 4) / 16.0) * (1.0 - np.exp(-((f * high) ** 4) / 16.0))
    amplitude = band * f ** -beta
    amplitude[0, 0] = 0.0
    spectrum = amplitude * (rng.standard_normal(shape) + 1j * rng.standard_normal(shape))
    field = fft.ifft2(spectrum).real
    return (field - field.mean()) / field.std()


def match(field, quantiles):
    """Remaps a field so its histogram follows the given evenly spaced quantiles, keeping its order.

    quantiles: values at evenly spaced fractions 0..1 of the sorted output, or a (fractions, values) pair.
    """
    if isinstance(quantiles, tuple) and len(quantiles) == 2 and np.ndim(quantiles[0]) == 1:
        fractions, values = quantiles
    else:
        fractions, values = np.linspace(0, 1, len(quantiles)), quantiles
    return np.interp(equalize(field), fractions, values)


def equalize(field):
    """Remaps a field to a uniform [0, 1] histogram, keeping its order."""
    ranks = np.argsort(np.argsort(field, axis=None))
    return (ranks / (ranks.size - 1)).reshape(field.shape)


def ocean_slopes(size, rng, cycles, peak, spread, chop=0.0, sharpness=2.0, angle=0.0):
    """Returns the (H, W, 2) slope field dh/du, dh/dv of a tileable wind-wave spectrum, unit RMS before chop.

    cycles: (lowest, highest) wave count across the tile; the spectrum is band-limited between them.
    peak: wave count of the spectral peak. spread: 0 isotropic to 1 fully cos^2 directional.
    angle: wind direction in radians from +u.
    chop: horizontal displacement scale; crests sharpen and troughs flatten as in a Lagrangian sea.
    sharpness: exponent of the high-frequency falloff of the amplitude past the peak.
    """
    fy, fx = frequencies((size, size))
    k = np.hypot(fx, fy) * size  # waves per tile
    k[0, 0] = 1.0
    theta = np.arctan2(fy, fx) - angle
    direction = (1.0 - spread) + spread * 2.0 * np.cos(theta) ** 2
    amplitude = (k / peak) ** -sharpness * np.exp(-(peak / k) ** 2)
    amplitude *= np.exp(-((k / cycles[1]) ** 4)) * (1.0 - np.exp(-((k / cycles[0]) ** 4)))
    amplitude *= np.sqrt(direction) / k
    amplitude[0, 0] = 0.0
    h = amplitude * (rng.standard_normal(k.shape) + 1j * rng.standard_normal(k.shape))
    wx, wy = 2j * np.pi * fx, 2j * np.pi * fy  # derivative per pixel

    def real(spectrum):
        return fft.ifft2(spectrum).real

    hx, hy = real(wx * h), real(wy * h)
    scale = 1.0 / np.sqrt((hx ** 2 + hy ** 2).mean())
    if chop <= 0.0:
        return np.stack([hx, hy], axis=2) * scale
    # Displacement D = -i k^ h, scaled so its steepest compression stays below a fold.
    kx, ky = fx / np.hypot(fx, fy).clip(1e-9), fy / np.hypot(fx, fy).clip(1e-9)
    dx, dy = real(-1j * kx * h), real(-1j * ky * h)
    dxx, dxy, dyy = real(-1j * kx * wx * h), real(-1j * kx * wy * h), real(-1j * ky * wy * h)
    # The Jacobian's smaller eigenvalue is 1 + lam * e, with e the smaller eigenvalue of the displacement gradient.
    e = 0.5 * (dxx + dyy) - np.sqrt(0.25 * (dxx - dyy) ** 2 + dxy ** 2)
    lam = chop / np.max(-e)
    dx, dy, dxx, dxy, dyy = (lam * a for a in (dx, dy, dxx, dxy, dyy))
    # Invert x = X + D(X) on the output grid by fixed-point iteration, then take the normal at X.
    gy, gx = np.mgrid[0:size, 0:size].astype(np.float64)
    X, Y = gx.copy(), gy.copy()
    for _ in range(8):
        X = gx - sample(dx, X, Y)
        Y = gy - sample(dy, X, Y)
    tx = np.stack([1 + sample(dxx, X, Y), sample(dxy, X, Y), sample(hx, X, Y)], axis=2)
    ty = np.stack([sample(dxy, X, Y), 1 + sample(dyy, X, Y), sample(hy, X, Y)], axis=2)
    n = np.cross(tx, ty)
    return -n[..., :2] / n[..., 2:3] * scale


def sample(field, x, y):
    """Bilinearly samples a periodic (H, W) field at pixel coordinates."""
    h, w = field.shape
    x0, y0 = np.floor(x).astype(np.int64), np.floor(y).astype(np.int64)
    fx, fy = x - x0, y - y0
    x0, y0 = x0 % w, y0 % h
    x1, y1 = (x0 + 1) % w, (y0 + 1) % h
    top = field[y0, x0] * (1 - fx) + field[y0, x1] * fx
    bottom = field[y1, x0] * (1 - fx) + field[y1, x1] * fx
    return top * (1 - fy) + bottom * fy


def cellular_edges(shape, rng, cells, warp=None):
    """Returns F2 - F1 of a periodic Worley pattern in cell units (0 on cell borders).

    cells: (rows, columns) of jittered feature points across the tile. warp: optional (H, W, 2) offset in cells.
    """
    rows, cols = int(cells[0]), int(cells[1])
    jitter = rng.random((rows, cols, 2))
    gy, gx = np.mgrid[0:shape[0], 0:shape[1]].astype(np.float64)
    px, py = gx * cols / shape[1], gy * rows / shape[0]
    if warp is not None:
        px, py = px + warp[..., 0], py + warp[..., 1]
    cx, cy = np.floor(px), np.floor(py)
    f1 = np.full(shape, np.inf)
    f2 = np.full(shape, np.inf)
    for oy in (-1, 0, 1):
        for ox in (-1, 0, 1):
            nx, ny = cx + ox, cy + oy
            j = jitter[ny.astype(np.int64) % rows, nx.astype(np.int64) % cols]
            d = np.hypot(nx + j[..., 0] - px, ny + j[..., 1] - py)
            f2 = np.where(d < f1, f1, np.minimum(f2, d))
            f1 = np.minimum(f1, d)
    return f2 - f1


def refraction_caustics(size, rng, cycles, peak, depth, supersample=4, blur=0.6):
    """Returns tileable caustic irradiance (mean 1) under a wavy surface.

    Rays fall straight down through a periodic height field, bend by Snell's law in the small-slope limit and
    land on a plane depth pixels below, where they are counted with wrap-around and blurred by a Gaussian of blur
    pixels.
    """
    fine = size * supersample
    slopes = ocean_slopes(fine, rng, cycles, peak, spread=0.0)
    gy, gx = np.mgrid[0:fine, 0:fine].astype(np.float32)
    bend = depth * supersample * (1.0 - 1.0 / 1.333)
    x = (gx - bend * slopes[..., 0]) / supersample
    y = (gy - bend * slopes[..., 1]) / supersample
    del slopes, gx, gy
    # Bilinear splat.
    x0, y0 = np.floor(x), np.floor(y)
    fx, fy = (x - x0).ravel(), (y - y0).ravel()
    x0, y0 = x0.astype(np.int64).ravel(), y0.astype(np.int64).ravel()
    counts = np.zeros(size * size)
    for ox, oy, weight in ((0, 0, (1 - fx) * (1 - fy)), (1, 0, fx * (1 - fy)), (0, 1, (1 - fx) * fy), (1, 1, fx * fy)):
        index = ((y0 + oy) % size) * size + (x0 + ox) % size
        counts += np.bincount(index, weight, size * size)
    counts = counts.reshape(size, size)
    fy, fx = frequencies(counts.shape)
    counts = fft.ifft2(fft.fft2(counts) * np.exp(-2 * (np.pi * blur) ** 2 * (fx ** 2 + fy ** 2))).real
    return counts / counts.mean()
