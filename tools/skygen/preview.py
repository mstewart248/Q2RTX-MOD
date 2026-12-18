"""
preview.py --out sheet.png --sky <kind>,<dir>,<name> [--sky ...] [--elev 60,20,5,0,-4]

Renders skies from skygen's (or the shipped) tables the way
vkpt/shader/precomputed_sky.glsl reads them - GetSkyRadiance plus the sun
disc, times the preset's sun colour, as physical_sky.comp does - into one
contact sheet: per sky and sun elevation, a 360 degree panorama (sun in the
middle, -10 to 90 degrees up) and a close-up around the sun.

kind = earth | stroggos | mars (the engine's parameters for it).
Exposure: --exposure auto (each picture on its own, like an eye) or a number
(one exposure for all, to compare brightness).
"""

import argparse
import math
import numpy as np
from PIL import Image, ImageDraw

SKY_R2L = 683.0 * 0.001
SUN_R2L = np.array([98242.786222, 69954.398112, 66475.012354]) * 1e-5
EARTH_SOLAR = np.array([1.474, 1.8504, 1.91198])

PRESETS = {
    'earth': dict(fmt=0, R=6360.0, Rt=6420.0, nu=8, solar=EARTH_SOLAR, g=0.8, sun_deg=1.0,
                  ray=np.array([0.00580233941, 0.0135577619, 0.0331000052]), mie=np.full(3, 0.0014985)),
    'stroggos': dict(fmt=0, R=6360.0, Rt=6420.0, nu=8, solar=np.array([2.474, 1.8504, 1.01198]), g=0.9, sun_deg=5.0,
                     ray=np.array([0.0270983186, 0.0414223559, 0.0647224262]), mie=np.full(3, 0.00342514296)),
    'mars': dict(fmt=1, R=3389.5, Rt=3469.5, nu=16, mus_min=-0.3, solar=EARTH_SOLAR * 0.4306, sun_deg=0.35),
}


def read_dds(path):
    b = open(path, 'rb').read()
    hdr = np.frombuffer(b[:128], np.uint32)
    h, w, d = int(hdr[3]), int(hdr[4]), max(int(hdr[6]), 1)
    dx10 = b[84:88] == b'DX10'
    off = 128 + (20 if dx10 else 0)
    t = np.float16 if dx10 and int(np.frombuffer(b[128:132], np.uint32)[0]) == 10 else np.float32
    size = w * h * d * 4 * np.dtype(t).itemsize
    return np.frombuffer(b[off:off + size], t).reshape(d, h, w, 4).astype(np.float64)


def tex2d(t, u, v):
    H, W = t.shape[:2]
    x = u * W - 0.5
    y = v * H - 0.5
    x0 = np.floor(x).astype(int)
    y0 = np.floor(y).astype(int)
    fx = (x - x0)[..., None]
    fy = (y - y0)[..., None]

    def at(yy, xx):
        return t[np.clip(yy, 0, H - 1), np.clip(xx, 0, W - 1)]
    return (at(y0, x0) * (1 - fx) + at(y0, x0 + 1) * fx) * (1 - fy) + (at(y0 + 1, x0) * (1 - fx) + at(y0 + 1, x0 + 1) * fx) * fy


def tex3d(t, u, v, w):
    D, H, W = t.shape[:3]
    z = w * D - 0.5
    z0 = np.floor(z).astype(int)
    fz = (z - z0)[..., None]
    a = tex2d_slice(t, np.clip(z0, 0, D - 1), u, v)
    b = tex2d_slice(t, np.clip(z0 + 1, 0, D - 1), u, v)
    return a * (1 - fz) + b * fz


def tex2d_slice(t, zi, u, v):
    H, W = t.shape[1:3]
    x = u * W - 0.5
    y = v * H - 0.5
    x0 = np.floor(x).astype(int)
    y0 = np.floor(y).astype(int)
    fx = (x - x0)[..., None]
    fy = (y - y0)[..., None]

    def at(yy, xx):
        return t[zi, np.clip(yy, 0, H - 1), np.clip(xx, 0, W - 1)]
    return (at(y0, x0) * (1 - fx) + at(y0, x0 + 1) * fx) * (1 - fy) + (at(y0 + 1, x0) * (1 - fx) + at(y0 + 1, x0 + 1) * fx) * fy


def ranged(v, n):
    return v * (n - 1) / n + 0.5 / n


class Sky:
    def __init__(self, kind, d, name):
        self.p = p = PRESETS[kind]
        self.kind = kind
        self.T = read_dds(f'{d}/transmittance_{name}.dds')[0]
        self.S = read_dds(f'{d}/inscatter_{name}.dds')
        self.R, self.Rt = p['R'], p['Rt']
        self.H = math.sqrt(self.Rt ** 2 - self.R ** 2)
        self.nu = p['nu']
        self.sun_color = p['solar'] * SUN_R2L

    def dist_top(self, r, mu):
        D = r * r * (mu * mu - 1) + self.Rt ** 2
        return np.maximum(0, -r * mu + np.sqrt(np.maximum(0, D)))

    def transmittance(self, r, mu):
        dh = np.sqrt(np.maximum(0, r * r - self.R ** 2))
        dH = self.dist_top(r, mu)
        xt = self.Rt - r
        xh = dh + self.H
        U = (dH - xt) / (xh - xt)
        V = dh / self.H
        return tex2d(self.T, ranged(U, 256), ranged(V, 64))[..., :3]

    def uvwz(self, r, mu, mu_s, nu, ground):
        R, Rt, H = self.R, self.Rt, self.H
        rho = np.sqrt(np.maximum(0, r * r - R * R))
        u_r = ranged(rho / H, 32)
        disc = r * r * (mu * mu - 1) + R * R
        dg = -r * mu - np.sqrt(np.maximum(0, disc))
        dmin_g, dmax_g = r - R, rho
        dug = np.where(dmax_g == dmin_g, 0, (dg - dmin_g) / np.where(dmax_g == dmin_g, 1, dmax_g - dmin_g))
        ds = -r * mu + np.sqrt(np.maximum(0, disc + H * H))
        dmin_s, dmax_s = Rt - r, rho + H
        dus = (ds - dmin_s) / (dmax_s - dmin_s)
        u_mu = np.where(ground, 0.5 - 0.5 * ranged(dug, 64), 0.5 + 0.5 * ranged(dus, 64))
        d = self.dist_top(R, mu_s)
        dmin, dmax = Rt - R, H
        a = (d - dmin) / (dmax - dmin)
        if self.p['fmt'] == 0:
            A = 0.41582 * R / (dmax - dmin)
            u_nu = (nu + 1) / 2
        else:
            A = (self.dist_top(R, self.p['mus_min']) - dmin) / (dmax - dmin)
            u_nu = 1 - np.sqrt(np.arccos(np.clip(nu, -1, 1)) / math.pi)
        u_mus = ranged(np.maximum(1 - a / A, 0) / (1 + a), 32)
        return u_nu, u_mus, u_mu, u_r

    def radiance(self, r, view, sun):
        """view (N,3) unit vectors, camera at (0,0,r); sun (3,)"""
        mu = view[:, 2]
        mu_s = np.full_like(mu, sun[2])
        nu = view @ sun
        ground = (mu < 0) & (r * r * (mu * mu - 1) + self.R ** 2 >= 0)
        trans = np.where(ground[:, None], 0, self.transmittance(np.full_like(mu, r), mu))
        u_nu, u_mus, u_mu, u_r = self.uvwz(r, mu, mu_s, nu, ground)
        ux = u_nu * (self.nu - 1)
        off = np.floor(ux)
        f = (ux - off)[:, None]
        halves = 2 if self.p['fmt'] == 1 else 1
        n = self.nu * halves

        def look(base):
            if self.p['fmt'] == 0:
                a = tex3d(self.S, (base + off + u_mus) / n, u_mu, u_r)
                b = tex3d(self.S, (base + off + 1 + u_mus) / n, u_mu, u_r)
                return a * (1 - f) + b * f
            # format 1, as precomputed_sky.glsl Sample4D: Catmull-Rom across the
            # view-sun slices, mirrored at both ends (the sky is even in the
            # angle there), so no crease where the light turns at a slice
            t = f
            w = [-0.5 * t**3 + t**2 - 0.5 * t, 1.5 * t**3 - 2.5 * t**2 + 1,
                 -1.5 * t**3 + 2 * t**2 + 0.5 * t, 0.5 * t**3 - 0.5 * t**2]
            last = self.nu - 1
            acc = 0
            for k in range(4):
                i = np.abs(off + k - 1)
                i = last - np.abs(last - i)
                acc = acc + w[k] * tex3d(self.S, (base + i + u_mus) / n, u_mu, u_r)
            return np.maximum(acc, 0)
        L = look(0)
        pr = (3 / (16 * math.pi) * (1 + nu * nu))[:, None]
        if self.p['fmt'] == 0:
            ray, mie = self.p['ray'], self.p['mie']
            cr = np.where(L[:, :1] == 0, 1, L[:, :1])
            m = np.where(L[:, :1] == 0, 0, L[:, :3] * L[:, 3:4] / cr * (ray[0] / mie[0]) * (mie / ray))
            g = self.p['g']
            k = 3 / (8 * math.pi) * (1 - g * g) / (2 + g * g)
            pm = (k * (1 + nu * nu) / (1 + g * g - 2 * g * nu) ** 1.5)[:, None]
            res = L[:, :3] * pr + m * pm
        else:
            M = look(self.nu)
            u = np.sqrt(np.arccos(np.clip(nu, -1, 1)) / math.pi)
            pm = np.stack([tex2d(self.T, (u * 255 + 0.5) / 256, np.full_like(u, (c + 0.5) / 64))[:, 3] for c in range(3)], 1)
            res = L[:, :3] * pr + M[:, :3] * pm
        # / (StarIrradiance * SUN_R2L / SKY_R2L) * 0.5/pi, then * sun_color (= StarIrradiance * SUN_R2L)
        sky = res * SKY_R2L * 0.5 / math.pi
        return sky, trans


def dirs_pano(w, h, el_lo, el_hi, az_c, az_span):
    az = az_c + (np.arange(w) + 0.5) / w * az_span - az_span / 2
    el = el_hi - (np.arange(h) + 0.5) / h * (el_hi - el_lo)
    AZ, EL = np.meshgrid(np.radians(az), np.radians(el))
    v = np.stack([np.cos(EL) * np.cos(AZ), np.cos(EL) * np.sin(AZ), np.sin(EL)], -1)
    return v.reshape(-1, 3)


def tonemap(x, exposure):
    x = x * exposure
    a, b, c, d, e = 2.51, 0.03, 2.43, 0.59, 0.14
    y = np.clip((x * (a * x + b)) / (x * (c * x + d) + e), 0, 1)
    return (np.where(y <= 0.0031308, 12.92 * y, 1.055 * np.power(y, 1 / 2.4) - 0.055) * 255 + 0.5).astype(np.uint8)


def lum(c):
    return c @ np.array([0.2126, 0.7152, 0.0722])


def render(sky, elev, pw, ph, cw, ch, exposure):
    r = sky.R + 0.1
    se = math.radians(elev)
    sun = np.array([math.cos(se), 0.0, math.sin(se)])
    # the engine draws the disc at least 1 degree across (physical_sky.c SUN
    # SIZE BELOW A DEGREE: Mars' 0.35 is its shadows' cone only)
    sun_rad = math.radians(max(1.0, sky.p['sun_deg'])) / 2
    solid = 2 * math.pi * (1 - math.cos(sun_rad))
    pics = []
    for (w, h, lo, hi, span) in ((pw, ph, -10, 90, 360), (cw, ch, elev - 12, elev + 12, 48)):
        v = dirs_pano(w, h, lo, hi, 0, span)
        L, _ = sky.radiance(r, v, sun)
        T = sky.transmittance(np.full(1, r), np.full(1, sun[2]))[0]
        # below the horizon the ground hides it (GetSkyRadiance: transmittance 0)
        if sun[2] < 0 and r * r * (sun[2] ** 2 - 1) + sky.R ** 2 >= 0:
            T = T * 0
        # the disc, at least a pixel wide so it shows
        pix = math.radians(span / w)
        cosd = v @ sun
        disc = cosd > math.cos(max(sun_rad, pix * 0.75))
        sun_ar = max(solid, pix * pix)
        L = L + disc[:, None] * T / sun_ar
        L = L * sky.sun_color
        pics.append(L.reshape(h, w, 3))
    # exposure from the panorama's sky (not the sun), above the horizon; the
    # close-up on its own (the glow round the sun is far brighter), keyed so
    # its brightest sky - not the disc - just stays below white
    pano = pics[0]
    up = (np.arange(ph) + 0.5) / ph < 0.9
    med = float(np.median(lum(pano[up].reshape(-1, 3))))
    if exposure == 'auto':
        ex = 0.18 / max(med, 1e-12)
        cl = lum(pics[1].reshape(-1, 3))
        ex_c = 2.0 / max(float(np.percentile(cl, 99)), 1e-12)
    else:
        ex = ex_c = float(exposure)
    return [tonemap(pics[0], ex), tonemap(pics[1], ex_c)], med


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--out', required=True)
    ap.add_argument('--sky', action='append', required=True)
    ap.add_argument('--elev', default='60,25,10,3,0,-3,-8')
    ap.add_argument('--exposure', default='auto')
    a = ap.parse_args()
    elevs = [float(e) for e in a.elev.split(',')]
    pw, ph, cw, ch = 720, 200, 384, 192
    pad, lab = 6, 16
    skies = []
    for s in a.sky:
        kind, d, name = s.split(',')
        skies.append((f'{kind} {name}', Sky(kind, d, name)))
    W = pw + cw + pad * 3
    Hrow = max(ph, ch) + lab + pad
    sheet = Image.new('RGB', (W * len(skies), Hrow * len(elevs) + pad), (24, 24, 24))
    dr = ImageDraw.Draw(sheet)
    for j, (title, sky) in enumerate(skies):
        for i, e in enumerate(elevs):
            (pano, close), med = render(sky, e, pw, ph, cw, ch, a.exposure)
            x0, y0 = j * W + pad, i * Hrow + pad
            dr.text((x0, y0), f'{title}  sun {e:+.0f} deg  sky median {med:.3g}', fill=(220, 220, 220))
            sheet.paste(Image.fromarray(pano), (x0, y0 + lab))
            sheet.paste(Image.fromarray(close), (x0 + pw + pad, y0 + lab))
            print(f'{title:24s} sun {e:+5.1f}  sky median luminance {med:.4g}')
    sheet.save(a.out)
    print('wrote', a.out)


if __name__ == '__main__':
    main()
