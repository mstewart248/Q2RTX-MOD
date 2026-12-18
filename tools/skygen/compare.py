"""compare.py <ours dir> <reference dir> <name> [reference name]

Compares skygen's tables with another set (NVIDIA's shipped Earth tables,
extracted from baseq2/q2rtx_media.pkz env/). Prints, per table and channel,
the ratio reference / ours over the texels that carry light: a constant
ratio means the same physics in a different unit (earth.cfg's out_scale),
and its spread is how far apart the two really are."""

import struct
import sys

import numpy as np


def read_dds(path):
    b = open(path, 'rb').read()
    hdr = struct.unpack('<31I', b[4:128])
    h, w, depth = hdr[2], hdr[3], max(hdr[5], 1)
    off = 148 if hdr[20] == 0x30315844 else 128
    a = np.frombuffer(b[off:], dtype=np.float32)[: w * h * depth * 4]
    return a.reshape(depth, h, w, 4)


def stats(label, ours, ref, floor):
    for ch in range(ours.shape[-1]):
        o = ours[..., ch].ravel().astype(np.float64)
        r = ref[..., ch].ravel().astype(np.float64)
        m = (o > floor) & (r > floor)
        if not m.any():
            print(f'  {label} ch{ch}: no texels above {floor}')
            continue
        q = r[m] / o[m]
        p = np.percentile(q, [1, 10, 50, 90, 99])
        print(f'  {label} ch{ch}: ratio median {p[2]:.4f}  p1 {p[0]:.4f} p10 {p[1]:.4f} '
              f'p90 {p[3]:.4f} p99 {p[4]:.4f}   ({m.sum()} texels)')


def main():
    ours_dir, ref_dir, name = sys.argv[1:4]
    ref_name = sys.argv[4] if len(sys.argv) > 4 else name
    t_o = read_dds(f'{ours_dir}/transmittance_{name}.dds')[0]
    t_r = read_dds(f'{ref_dir}/transmittance_{ref_name}.dds')[0]
    print('transmittance')
    stats('T', t_o[..., :3], t_r[..., :3], 1e-3)

    s_o = read_dds(f'{ours_dir}/inscatter_{name}.dds')
    s_r = read_dds(f'{ref_dir}/inscatter_{ref_name}.dds')
    print('scattering', s_o.shape, s_r.shape)
    floor = 1e-3 * max(s_r[..., :3].max(), 1e-9)
    stats('S', s_o, s_r, floor)
    # by region: ground / sky half, low / high texels in r
    half = s_o.shape[1] // 2
    stats('S ground', s_o[:, :half, :, :3], s_r[:, :half, :, :3], floor)
    stats('S sky   ', s_o[:, half:, :, :3], s_r[:, half:, :, :3], floor)
    stats('S r<8   ', s_o[:8, ..., :3], s_r[:8, ..., :3], floor)

    e_o = read_dds(f'{ours_dir}/irradiance_{name}.dds')[0]
    e_r = read_dds(f'{ref_dir}/irradiance_{ref_name}.dds')[0]
    print('irradiance')
    stats('E', e_o[..., :3], e_r[..., :3], 1e-3 * max(e_r[..., :3].max(), 1e-9))


if __name__ == '__main__':
    main()
