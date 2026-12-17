"""Regenerate EnhancedWater's embedded textures with Python, NumPy and SciPy.
The client only uploads the baked bytes; no Python or loose assets at runtime.
"""
from pathlib import Path

import numpy as np
from scipy import ndimage, fft

OUT = Path(__file__).resolve().parents[1] / 'Plugins/Graphics/EnhancedWater'
SIZE, FRAMES, RAYS = 256, 64, 1024


def caustics(surface):
    # One repeat spans 16 world units. Restrict the spectrum to small ripples:
    # the long visible swells have very little focusing power in shallow water.
    # surface: the same ripples' slopes are appended to it, one frame each, as the animated sea texture (Ripples.rg8):
    # the surface the player sees is the very one whose light dances on the bed.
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
        surface.append((dx, dz))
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
    # Shore foam seen from above is a sheet, not separate bubbles: the breaker leaves a continuous white raft that the
    # backwash tears into lace, holes of many sizes opening, growing and joining until only threads and islands are
    # left, with foam piled brighter along each hole's edge. The holes follow a domain-warped noise at two scales, so
    # they are rounded and irregular rather than cells or speckle. r: the order in which each texel's foam goes,
    # equalised so a threshold maps straight to cover (the shader keeps foam where r > 1 - life); g: brightness
    # variation inside the sheet. Same principle as Yingst, Alford and Parberry 2011 (thresholding the foam's
    # saturation with a fixed clumpy mask), with a mask shaped like torn foam.
    rng = np.random.default_rng(94)
    size = 512

    def noise(scale):
        field = ndimage.gaussian_filter(rng.standard_normal((size, size)), scale, mode='wrap')
        return (field - field.mean()) / field.std()

    y, x = np.indices((size, size)).astype(float)
    warp_y, warp_x = noise(18) * 9, noise(18) * 9

    def warped(scale):
        return ndimage.map_coordinates(noise(scale), [y + warp_y, x + warp_x], order=1, mode='grid-wrap')

    field = 0.62 * warped(11) + 0.38 * warped(5)
    order = np.argsort(np.argsort(field.ravel())).reshape(size, size) / (field.size - 1)
    shade = np.clip(0.5 + 0.22 * noise(1.6) + 0.12 * noise(4), 0, 1)
    # Independent low-frequency fields for gusts and uneven wave arrival. Keep the lace channels unchanged.
    flow = [np.clip(0.5 + 0.17 * noise(33) + 0.06 * noise(11), 0, 1) for _ in range(2)]
    return np.rint(np.stack([order, shade, *flow], axis=-1) * 255).astype('u1')


def ripples(surface):
    # The sea's animated texture, like the game's own 32-frame water but a physical one: the caustic ripples' slopes,
    # 1024 rays down to 128 texels, unit rms per axis, 64 frames that loop in time and tile in space.
    dx, dz = (np.stack(c) for c in zip(*surface))
    step = dx.shape[1] // 128
    shrink = lambda v: v.reshape(v.shape[0], 128, step, 128, step).mean(axis=(2, 4))
    dx, dz = shrink(dx), shrink(dz)
    rms = np.sqrt(np.mean(dx*dx + dz*dz) / 2)
    encode = lambda v: np.rint((np.clip(v / rms, -4, 4) / 8 + 0.5) * 255).clip(0, 255)
    return np.stack([encode(dx), encode(dz)], axis=-1).astype('u1')


if __name__ == '__main__':
    foam().tofile(OUT / 'Wash.rgba')
    surface = []
    np.stack(list(caustics(surface))).tofile(OUT / 'Sunlight.rg8')
    ripples(surface).tofile(OUT / 'Ripples.rg8')
