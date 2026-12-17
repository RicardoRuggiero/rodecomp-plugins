"""Regenerate EnhancedWater's embedded textures with Python, NumPy and SciPy.
The client only uploads the baked bytes; no Python or loose assets at runtime.
"""
from pathlib import Path

import numpy as np
from scipy import ndimage, fft

OUT = Path(__file__).resolve().parents[1] / 'Plugins/Graphics/EnhancedWater'
SIZE, FRAMES, RAYS = 256, 64, 1024


def caustics():
    # One repeat spans 16 world units. Restrict the spectrum to small ripples:
    # the long visible swells have very little focusing power in shallow water.
    rng = np.random.default_rng(128)
    z, x = np.indices((RAYS, RAYS), dtype=np.float32)
    kz = fft.fftfreq(RAYS, 1/RAYS)[:, None]
    kx = fft.rfftfreq(RAYS, 1/RAYS)[None, :]
    radius = np.hypot(kx, kz)
    band = (radius >= 3) & (radius <= 12) & (kx > 0)
    iz, ix = np.nonzero(band)
    k = radius[band]
    # Integer spatial modes and whole cycles per four seconds make all three axes wrap.
    omega = np.rint(1.7 * np.sqrt(k)) * rng.choice([-1, 1], size=k.size)
    phase = rng.uniform(0, 2*np.pi, k.size)
    amplitude = np.exp(-0.5*((k-6)/2.4)**2) / k**2
    amplitude *= 0.145 * RAYS**2 / np.sqrt(2*np.sum((amplitude*k)**2))
    spectrum = np.zeros(band.shape, dtype=np.complex64)
    eta = 1/1.333
    for frame in range(FRAMES):
        wave = amplitude * np.exp(1j*(phase + omega * (2*np.pi*frame/FRAMES)))
        spectrum[iz, ix] = wave * (16/(2*np.pi))
        height = fft.irfft2(spectrum)
        spectrum[iz, ix] = 1j * ix * wave
        dx = fft.irfft2(spectrum)
        spectrum[iz, ix] = 1j * kz[iz, 0] * wave
        dz = fft.irfft2(spectrum)
        # Snell refraction for overhead sunlight, normal (-dx,1,-dz)/length.
        # Intersect the transmitted vector with the plane 6 units below mean water.
        cos_i = 1/np.sqrt(1 + dx*dx + dz*dz)
        bend = (np.sqrt(1 - eta*eta*(1 - cos_i*cos_i)) - eta*cos_i) * cos_i
        travel = (6 + height) * bend / (eta + bend) * (SIZE/16)
        u = x * (SIZE/RAYS) + travel*dx
        v = z * (SIZE/RAYS) + travel*dz
        col, row = np.floor(u).astype(np.int32), np.floor(v).astype(np.int32)
        u -= col
        v -= row
        # Equal-energy rays: bilinear splats sum overlapping folds without singularities.
        light = np.zeros(SIZE*SIZE)
        for j, wy in enumerate((1-v, v)):
            for i, wx in enumerate((1-u, u)):
                pixel = ((row+j) % SIZE)*SIZE + (col+i) % SIZE
                light += np.bincount(pixel.ravel(), (wx*wy).ravel(), minlength=light.size)
        light = ndimage.gaussian_filter(light.reshape(SIZE, SIZE), 0.85, mode='wrap')
        # Limit the intense folds, then restore mean irradiance to one (64 per channel).
        light = np.minimum(light / light.mean(), 3.7)
        soft = ndimage.gaussian_filter(light, 2.8, mode='wrap')
        yield np.rint(np.stack([light, soft], axis=-1) * (64/light.mean())).clip(0, 255).astype('u1')


def foam():
    rng = np.random.default_rng(94)
    size = 512

    def noise(scale):
        field = ndimage.gaussian_filter(rng.standard_normal((size, size)), scale, mode='wrap')
        return (field - field.mean()) / field.std()

    # Deform and pack bubbles at several sizes. The interior drains first; adjoining
    # bubbles leave irregular membranes rather than isolated white rings or speckles.
    holes = np.zeros((size, size))
    for count, radius in [(100, 24), (480, 10), (1600, 4)]:
        y, x = np.mgrid[-radius:radius+1, -radius:radius+1]
        for _ in range(count):
            cy, cx = rng.integers(size, size=2)
            ry, rx = radius * rng.uniform(.44, 1, 2)
            disk = np.maximum(0, 1 - (x/rx)**2 - (y/ry)**2)
            loc = (cy+y) % size, (cx+x) % size
            holes[loc] = np.maximum(holes[loc], disk)
    y, x = np.indices(holes.shape)
    holes = ndimage.map_coordinates(holes, [y+2*noise(6), x+2*noise(6)], order=1, mode='grid-wrap')
    clumps = noise(21)
    body = .56 + .18*clumps + .12*noise(6) - .35*holes
    lifetime = .58 + .17*noise(13) - .43*holes
    bend = .5 + .18*noise(42) + .05*noise(12)
    bubbles = .95 - .87*holes + .08*noise(3)
    return np.rint(np.stack([body, lifetime, bend, bubbles], axis=-1)*255).clip(0, 255).astype('u1')


if __name__ == '__main__':
    foam().tofile(OUT / 'Wash.rgba')
    np.stack(list(caustics())).tofile(OUT / 'Sunlight.rg8')
