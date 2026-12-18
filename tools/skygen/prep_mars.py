"""
prep_mars.py <cosmoscout output dir>

Turns CosmoScout VR's Mars atmosphere data into skygen's data files
(data/mars_*.txt), in km and 1/km:

  https://github.com/cosmoscout/cosmoscout-vr
  plugins/csp-atmospheres/scattering-table-generator/output/mars_cosmoscout_*.csv

Those tables are CC0 (public domain). They are the "realistic" Martian
atmosphere of Schneegans, Meyran, Ginkel, Zachmann and Gerndt, "Physically
Based Real-Time Rendering of Atmospheres using Mie Theory", Computer
Graphics Forum 43(2), 2024: Mie theory for a bimodal mix of dust (0.04 and
1.4 micron effective radius) with 3% hematite inclusions, giving the
blue-forward / red-everywhere-else scattering of the Martian sky; and CO2
Rayleigh scattering. Their dust density is 0.75 e^(1 - e^(h/4 km)) +
0.25 e^(1 - e^(h/20 km)), sampled 1024 times from the ground to 80 km.

Only the dust and the molecules' scattering spectrum are taken. The
molecules' density is mars.cfg's own (an exponential with Mars' 11.1 km
scale height; the paper used Earth's 8 km).
"""

import csv
import os
import sys


def read_spectrum(path):
    with open(path, newline='') as f:
        rows = list(csv.reader(f))
    return [(float(r[0]) * 1e9, float(r[1]) * 1000.0) for r in rows[1:] if r]


def main():
    src = sys.argv[1]
    out = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'data')
    os.makedirs(out, exist_ok=True)
    base = os.path.join(src, 'mars_cosmoscout_')
    head = ('# From CosmoScout VR (CC0), plugins/csp-atmospheres/scattering-table-generator/\n'
            '# output/mars_cosmoscout_%s.csv, by tools/skygen/prep_mars.py.\n')

    for name, what, unit in (
            ('aerosols_realistic_scattering', 'mars_dust_scattering.txt', 'scattering'),
            ('aerosols_realistic_absorption', 'mars_dust_absorption.txt', 'absorption'),
            ('molecules_realistic_scattering', 'mars_co2_scattering.txt', 'scattering')):
        spec = read_spectrum(base + name + '.csv')
        with open(os.path.join(out, what), 'w', newline='\n') as f:
            f.write(head % name)
            f.write('# %s coefficient at density 1 (the ground), 1/km, by wavelength in nm\n' % unit)
            for lam, v in spec:
                f.write('%.2f %.9g\n' % (lam, v))

    with open(base + 'aerosols_realistic_phase.csv', newline='') as f:
        rows = [r for r in csv.reader(f) if r]
    with open(os.path.join(out, 'mars_dust_phase.txt'), 'w', newline='\n') as f:
        f.write(head % 'aerosols_realistic_phase')
        f.write('# phase function (1/sr) by scattering angle in degrees; one row per wavelength in nm\n')
        f.write('angles ' + ' '.join('%g' % float(a) for a in rows[0][1:]) + '\n')
        for r in rows[1:]:
            f.write('%.2f ' % (float(r[0]) * 1e9) + ' '.join('%.7g' % float(v) for v in r[1:]) + '\n')

    with open(base + 'aerosols_realistic_density.csv', newline='') as f:
        dens = [float(r[0]) for r in list(csv.reader(f))[1:] if r]
    with open(os.path.join(out, 'mars_dust_density.txt'), 'w', newline='\n') as f:
        f.write(head % 'aerosols_realistic_density')
        f.write('# dust density relative to the ground, %d samples from 0 to 80 km\n' % len(dens))
        for v in dens:
            f.write('%.7g\n' % v)
    print('wrote', out)


if __name__ == '__main__':
    main()
