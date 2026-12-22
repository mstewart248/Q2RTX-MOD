/*
skygen - builds the physical sky's precomputed scattering tables:

    env/transmittance_<name>.dds   256 x 64, rgb = transmittance to the top
    env/inscatter_<name>.dds       the 4D scattering table (a 3D texture)
    env/irradiance_<name>.dds      64 x 16, rgb = sky (indirect) irradiance

in exactly the layout vkpt/shader/precomputed_sky.glsl reads, from a planet
description (*.cfg next to this file). Both renderers use them: D3D12 loads
the same files (d3d12/world.c) and runs the same GLSL.

The method is Eric Bruneton's "Precomputed Atmospheric Scattering"
(Bruneton & Neyret 2008) as in his 2017 reference implementation
(https://github.com/ebruneton/precomputed_atmospheric_scattering,
BSD-3-Clause, Copyright (c) 2017 Eric Bruneton). NVIDIA's shipped Earth and
Stroggos tables were made with that code in its "precomputed luminance"
mode: 15 wavelengths from 360 to 830 nm in 5 batches of 3, each batch's
radiance turned into sRGB (CIE 1931 x XYZ_TO_SRGB x d-lambda) and summed.
`skygen earth.cfg` rebuilds Earth's that way, and compare.py checks it
against the shipped files.

TWO TABLE FORMATS (cfg "format", the shader's SkyParams.TableFormat):

0  NVIDIA's, for Earth and Stroggos. 256 x 128 x 32: rgb = single Rayleigh
   + all multiple scattering / RayleighPhase(nu), a = single Mie, RED only;
   the shader rebuilds Mie's green and blue from that one channel. nu is
   linear over 8 slices; the lowest sun the table holds comes from the
   shader's fixed 0.41582 constant.

1  Mars (or any dusty planet). Two halves side by side, each nu_size * 32
   wide: the left as format 0's rgb, the right = single Mie (dust) rgb,
   every channel its own, as dust is nothing like grey. The dust's phase
   function is a table, one per channel (the transmittance texture's
   alpha, rows 0..2, at theta = pi * (i / 255)^2), because Mars dust
   scatters blue into a far narrower and brighter forward peak than red -
   the blue glow around the Martian sun. nu slices follow
   u = 1 - sqrt(theta / pi), dense near the sun, and the lowest sun is the
   cfg's mu_s_min, so the long dusty twilight fits. The scattering
   integrals sample those peaks on purpose (multiple importance sampling
   around the sun and the view direction): Bruneton's 16 x 32 grid cannot
   see a peak a few degrees wide.

Units: km and 1/km, wavelengths in nm. The transmittance table, as in
Bruneton's, is at 680, 550 and 440 nm.

Build (x64 Native Tools prompt):  cl /O2 /openmp:llvm /fp:fast skygen.c
Run:                               skygen <planet.cfg> <out dir> [-tau 0.6]
                                   skygen -tohalf <in.dds> <out.dds>
"half 1" (or -half) writes the scattering table as half floats - half the
size, and the engine reads either.
*/

#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#ifdef _OPENMP
#include <omp.h>
#endif

#define PI 3.14159265358979323846
#define NCH 3
#define MAX_COMP 4

/* the engine's table sizes (precomputed_sky.glsl) */
#define T_W 256
#define T_H 64
#define S_R 32
#define S_MU 128
#define S_MUS 32
#define I_W 64
#define I_H 16
/* this program's own transmittance table, finer than the one it writes */
#define TI_W 1024
#define TI_H 256
/* phase lookups, at theta = pi * u^2 */
#define PHASE_LUT 4096
#define PHASE_OUT 256

static const double NOMINAL[3] = { 680, 550, 440 };

enum { PH_RAYLEIGH, PH_CORNETTE, PH_TABLE };
enum { DEN_EXP, DEN_TABLE, DEN_TENT };
enum { SLOT_NONE, SLOT_RAYLEIGH, SLOT_MIE };
enum { SP_RGB, SP_RAYLEIGH, SP_TABLE };

/* a quantity over wavelength */
typedef struct {
	int kind;
	double rgb[3];          /* SP_RGB: at 680, 550, 440 nm; linear between, flat outside */
	double k;               /* SP_RAYLEIGH: k / lambda_um^4 */
	int n;
	double *lam, *val;      /* SP_TABLE */
} spec_t;

typedef struct {
	char name[64];
	spec_t sca_s, abs_s;
	double scale;           /* -tau */
	double soot[2];         /* -soot: added absorption at 680 and 440 nm, at density 1, before scale, 1/km */
	double sca[NCH], abs_[NCH];     /* this batch's, 1/km at density 1 */
	int phase;
	double g;
	int pl_n;               /* PH_TABLE: one LUT per tabulated wavelength */
	double *pl_lam, **pl_lut;
	double *plut[NCH];      /* this batch's */
	int dens;
	double H;
	int dtab_n;
	double dtab_top, *dtab;
	double tent_c, tent_w;
	int slot;
} comp_t;

typedef struct {
	char name[64];
	int format;
	double R, Rt;
	spec_t solar_s, albedo_s;
	double solar[NCH], albedo[NCH];     /* this batch's */
	double sun_ar;
	int ncomp;
	comp_t comp[MAX_COMP];
	int orders;
	int wavelengths;        /* 3 = just 680/550/440 as rgb; more = spectral, to sRGB */
	int nu_size;
	double mu_s_min;
	int ss_samples, ms_samples;
	int j_nt, j_np;
	int e_nt, e_np;
	double tau_mie;
	int half;               /* the scattering table as R16G16B16A16_FLOAT, half the size */
	int trace;              /* -trace: each order's light on the ground, to see it converge */
	int trapezoid;          /* -trapezoid: Bruneton's rule along rays in format 1 too (to check
	                           step_weights against it at fine steps, -samples) */
} atmos_t;

static atmos_t A;
static int SW;      /* scattering table width, one half: nu_size * S_MUS */
static double Hh;   /* sqrt(Rt^2 - R^2) */

/* ------------------------------------------------------------------------- */

static double clampd(double x, double a, double b) { return x < a ? a : (x > b ? b : x); }
static double safe_sqrt(double x) { return x > 0 ? sqrt(x) : 0; }
static double clamp_cos(double x) { return clampd(x, -1, 1); }
static double clamp_r(double r) { return clampd(r, A.R, A.Rt); }
static double smoothstep(double a, double b, double x)
{
	double t = clampd((x - a) / (b - a), 0, 1);
	return t * t * (3 - 2 * t);
}

static double spec_eval(const spec_t *s, double lam)
{
	switch (s->kind) {
	case SP_RAYLEIGH: {
		double l = lam / 1000;
		return s->k / (l * l * l * l);
	}
	case SP_TABLE: {
		if (lam <= s->lam[0]) return s->val[0];
		if (lam >= s->lam[s->n - 1]) return s->val[s->n - 1];
		int i = 0;
		while (s->lam[i + 1] < lam) i++;
		double f = (lam - s->lam[i]) / (s->lam[i + 1] - s->lam[i]);
		return s->val[i] * (1 - f) + s->val[i + 1] * f;
	}
	default:
		if (lam >= 680) return s->rgb[0];
		if (lam >= 550) return s->rgb[1] + (s->rgb[0] - s->rgb[1]) * (lam - 550) / 130;
		if (lam >= 440) return s->rgb[2] + (s->rgb[1] - s->rgb[2]) * (lam - 440) / 110;
		return s->rgb[2];
	}
}

/* CIE 1931 2-degree colour matching functions, the multi-lobe fit of Wyman,
   Sloan and Shirley, "Simple Analytic Approximations to the CIE XYZ Color
   Matching Functions", JCGT 2013 */
static double lobe(double x, double mu, double s1, double s2)
{
	double t = (x - mu) / (x < mu ? s1 : s2);
	return exp(-0.5 * t * t);
}

static void cie_xyz(double lam, double xyz[3])
{
	xyz[0] = 1.056 * lobe(lam, 599.8, 37.9, 31.0) + 0.362 * lobe(lam, 442.0, 16.0, 26.7) - 0.065 * lobe(lam, 501.1, 20.4, 26.2);
	xyz[1] = 0.821 * lobe(lam, 568.8, 46.9, 40.5) + 0.286 * lobe(lam, 530.9, 16.3, 31.1);
	xyz[2] = 1.217 * lobe(lam, 437.0, 11.8, 36.0) + 0.681 * lobe(lam, 459.0, 26.0, 13.8);
}

static const double XYZ_TO_SRGB[9] = {
	+3.2406, -1.5372, -0.4986,
	-0.9689, +1.8758, +0.0415,
	+0.0557, -0.2040, +1.0570
};

/* ------------------------------------------------------------------------- */

static double dist_top(double r, double mu)
{
	double disc = r * r * (mu * mu - 1) + A.Rt * A.Rt;
	return fmax(0, -r * mu + safe_sqrt(disc));
}

static double dist_bottom(double r, double mu)
{
	double disc = r * r * (mu * mu - 1) + A.R * A.R;
	return fmax(0, -r * mu - safe_sqrt(disc));
}

static int ray_hits_ground(double r, double mu)
{
	return mu < 0 && r * r * (mu * mu - 1) + A.R * A.R >= 0;
}

/* -soot's absorption at a wavelength: linear from 440 to 680 nm, flat outside */
static double soot_at(const comp_t *c, double lam)
{
	double f = fmin(fmax((lam - 440) / 240, 0), 1);
	return c->soot[1] + (c->soot[0] - c->soot[1]) * f;
}

static double density(const comp_t *c, double h)
{
	switch (c->dens) {
	case DEN_EXP:
		return exp(-h / c->H);
	case DEN_TENT:
		return clampd(1 - fabs(h - c->tent_c) / c->tent_w, 0, 1);
	default: {
		if (h <= 0)
			return c->dtab[0];
		double x = h / c->dtab_top * (c->dtab_n - 1);
		if (x >= c->dtab_n - 1)
			return 0;
		int i = (int)x;
		double f = x - i;
		return c->dtab[i] * (1 - f) + c->dtab[i + 1] * f;
	}
	}
}

/* ------------------------------------------------------------------------- */
/* phase functions                                                            */

static double phase_rayleigh(double nu)
{
	return 3.0 / (16.0 * PI) * (1 + nu * nu);
}

static double phase_cornette(double g, double nu)
{
	double k = 3.0 / (8.0 * PI) * (1 - g * g) / (2 + g * g);
	return k * (1 + nu * nu) / pow(1 + g * g - 2 * g * nu, 1.5);
}

static double lut_at(const double *lut, double u)
{
	double x = clampd(u, 0, 1) * (PHASE_LUT - 1);
	int i = (int)x;
	if (i >= PHASE_LUT - 1)
		return lut[PHASE_LUT - 1];
	double f = x - i;
	return lut[i] * (1 - f) + lut[i + 1] * f;
}

static void phase(const comp_t *c, double nu, double out[NCH])
{
	switch (c->phase) {
	case PH_RAYLEIGH:
		out[0] = out[1] = out[2] = phase_rayleigh(nu);
		break;
	case PH_CORNETTE:
		out[0] = out[1] = out[2] = phase_cornette(c->g, nu);
		break;
	default: {
		double u = sqrt(acos(clamp_cos(nu)) / PI);
		for (int ch = 0; ch < NCH; ch++)
			out[ch] = lut_at(c->plut[ch], u);
	}
	}
}

static const comp_t *slot_comp(int slot)
{
	for (int i = 0; i < A.ncomp; i++)
		if (A.comp[i].slot == slot)
			return &A.comp[i];
	return NULL;
}

/* ------------------------------------------------------------------------- */
/* transmittance                                                              */

/* TI_H x TI_W x 3, this batch's optical depth to the top (not its
   transmittance: through thick dust a low ray's transmittance falls by many
   orders of magnitude from one texel to the next, so interpolated - and
   divided, for the light between two points - it let light through that the
   dust stops; a dust storm's sky came out 40 times too bright) */
static float *trans_int;

static void optical_depth(double r, double mu, double od[NCH])
{
	const int N = 500;
	double dist = dist_top(r, mu), dx = dist / N;
	double col[MAX_COMP] = { 0 };
	for (int i = 0; i <= N; i++) {
		double d = i * dx;
		double rr = sqrt(d * d + 2 * r * mu * d + r * r);
		double w = (i == 0 || i == N) ? 0.5 : 1.0;
		for (int c = 0; c < A.ncomp; c++)
			col[c] += density(&A.comp[c], rr - A.R) * w * dx;
	}
	for (int ch = 0; ch < NCH; ch++) {
		od[ch] = 0;
		for (int c = 0; c < A.ncomp; c++)
			od[ch] += (A.comp[c].sca[ch] + A.comp[c].abs_[ch]) * col[c];
	}
}

static void trans_rmu(double u, double v, double *r, double *mu)
{
	double rho = Hh * v;
	*r = sqrt(rho * rho + A.R * A.R);
	double d_min = A.Rt - *r, d_max = rho + Hh;
	double d = d_min + u * (d_max - d_min);
	*mu = d == 0 ? 1 : clamp_cos((Hh * Hh - rho * rho - d * d) / (2 * *r * d));
}

static void od_top(double r, double mu, double out[NCH])
{
	double rho = safe_sqrt(r * r - A.R * A.R);
	double d = dist_top(r, mu);
	double d_min = A.Rt - r, d_max = rho + Hh;
	double u = d_max > d_min ? (d - d_min) / (d_max - d_min) : 0;
	double v = rho / Hh;
	double x = clampd(u, 0, 1) * (TI_W - 1), y = clampd(v, 0, 1) * (TI_H - 1);
	int x0 = (int)x, y0 = (int)y;
	if (x0 > TI_W - 2) x0 = TI_W - 2;
	if (y0 > TI_H - 2) y0 = TI_H - 2;
	double fx = x - x0, fy = y - y0;
	const float *p = trans_int + ((size_t)y0 * TI_W + x0) * 3;
	for (int ch = 0; ch < NCH; ch++) {
		double a = p[ch] * (1 - fx) + p[3 + ch] * fx;
		double b = p[TI_W * 3 + ch] * (1 - fx) + p[TI_W * 3 + 3 + ch] * fx;
		out[ch] = a * (1 - fy) + b * fy;
	}
}

static void trans_top(double r, double mu, double out[NCH])
{
	od_top(r, mu, out);
	for (int ch = 0; ch < NCH; ch++)
		out[ch] = exp(-out[ch]);
}

/* along (r, mu) for a distance d; Bruneton's GetTransmittance, as the
   difference of the two optical depths rather than the ratio of the two
   transmittances */
static void transmittance(double r, double mu, double d, int ground, double out[NCH])
{
	double r_d = clamp_r(sqrt(d * d + 2 * r * mu * d + r * r));
	double mu_d = clamp_cos((r * mu + d) / r_d);
	double a[NCH], b[NCH];
	if (ground) {
		od_top(r_d, -mu_d, a);
		od_top(r, -mu, b);
	} else {
		od_top(r, mu, a);
		od_top(r_d, mu_d, b);
	}
	for (int ch = 0; ch < NCH; ch++)
		out[ch] = exp(-fmax(a[ch] - b[ch], 0));
}

static void transmittance_to_sun(double r, double mu_s, double out[NCH])
{
	double sin_h = A.R / r;
	double cos_h = -sqrt(fmax(1 - sin_h * sin_h, 0));
	double vis = smoothstep(-sin_h * A.sun_ar, sin_h * A.sun_ar, mu_s - cos_h);
	trans_top(r, mu_s, out);
	for (int ch = 0; ch < NCH; ch++)
		out[ch] *= vis;
}

/* ------------------------------------------------------------------------- */
/* the 4D table's parametrization (precomputed_sky.glsl GetScatteringUVWZ)    */

static double mus_A(void)
{
	double d_min = A.Rt - A.R, d_max = Hh;
	if (A.format == 0)
		return 0.41582 * A.R / (d_max - d_min);
	return (dist_top(A.R, A.mu_s_min) - d_min) / (d_max - d_min);
}

static double nu_to_u(double nu)
{
	if (A.format == 0)
		return (nu + 1) * 0.5;
	return 1 - sqrt(acos(clamp_cos(nu)) / PI);
}

static double u_to_nu(double u)
{
	if (A.format == 0)
		return 2 * u - 1;
	double t = 1 - u;
	return cos(PI * t * t);
}

typedef struct { double pnu, pmus, py, pz; } coord4_t;

static coord4_t coords4(double r, double mu, double mu_s, double nu, int ground)
{
	coord4_t c;
	double rho = safe_sqrt(r * r - A.R * A.R);
	c.pz = clampd(rho / Hh, 0, 1) * (S_R - 1);

	double r_mu = r * mu;
	double disc = r_mu * r_mu - r * r + A.R * A.R;
	if (ground) {
		double d = -r_mu - safe_sqrt(disc);
		double d_min = r - A.R, d_max = rho;
		double du = d_max == d_min ? 0 : (d - d_min) / (d_max - d_min);
		c.py = (S_MU / 2 - 1) * (1 - clampd(du, 0, 1));
	} else {
		double d = -r_mu + safe_sqrt(disc + Hh * Hh);
		double d_min = A.Rt - r, d_max = rho + Hh;
		double du = (d - d_min) / (d_max - d_min);
		c.py = S_MU / 2 + (S_MU / 2 - 1) * clampd(du, 0, 1);
	}

	double d = dist_top(A.R, mu_s);
	double d_min = A.Rt - A.R, d_max = Hh;
	double a = (d - d_min) / (d_max - d_min);
	double Ac = mus_A();
	c.pmus = clampd(fmax(1 - a / Ac, 0) / (1 + a), 0, 1) * (S_MUS - 1);

	c.pnu = clampd(nu_to_u(nu), 0, 1) * (A.nu_size - 1);
	return c;
}

static void texel_params(int x, int y, int z, double *r, double *mu, double *mu_s, double *nu, int *ground)
{
	double rho = Hh * z / (S_R - 1);
	*r = sqrt(rho * rho + A.R * A.R);
	if (y < S_MU / 2) {
		double du = (double)(S_MU / 2 - 1 - y) / (S_MU / 2 - 1);
		double d_min = *r - A.R, d_max = rho;
		double d = d_min + du * (d_max - d_min);
		*mu = d == 0 ? -1 : clamp_cos(-(rho * rho + d * d) / (2 * *r * d));
		*ground = 1;
	} else {
		double du = (double)(y - S_MU / 2) / (S_MU / 2 - 1);
		double d_min = A.Rt - *r, d_max = rho + Hh;
		double d = d_min + du * (d_max - d_min);
		*mu = d == 0 ? 1 : clamp_cos((Hh * Hh - rho * rho - d * d) / (2 * *r * d));
		*ground = 0;
	}

	int nu_i = x / S_MUS, mus_i = x % S_MUS;
	double xm = (double)mus_i / (S_MUS - 1);
	double d_min = A.Rt - A.R, d_max = Hh;
	double Ac = mus_A();
	double a = (Ac - xm * Ac) / (1 + xm * Ac);
	double d = d_min + fmin(a, Ac) * (d_max - d_min);
	*mu_s = d == 0 ? 1 : clamp_cos((Hh * Hh - d * d) / (2 * A.R * d));

	*nu = u_to_nu((double)nu_i / (A.nu_size - 1));
	double s = sqrt(fmax((1 - *mu * *mu) * (1 - *mu_s * *mu_s), 0));
	*nu = clampd(*nu, *mu * *mu_s - s, *mu * *mu_s + s);
}

#define IDX4(x, y, z) ((((size_t)(z) * S_MU + (y)) * SW + (x)) * 3)
#define N4 ((size_t)SW * S_MU * S_R)

static void tri3(const float *tab, double x, double y, double z, double out[3])
{
	int x0 = (int)floor(x), y0 = (int)floor(y), z0 = (int)floor(z);
	double fx = x - x0, fy = y - y0, fz = z - z0;
	out[0] = out[1] = out[2] = 0;
	for (int k = 0; k < 2; k++) {
		double wz = k ? fz : 1 - fz;
		if (wz == 0) continue;
		int zz = z0 + k; if (zz > S_R - 1) zz = S_R - 1;
		for (int j = 0; j < 2; j++) {
			double wy = j ? fy : 1 - fy;
			if (wy == 0) continue;
			int yy = y0 + j; if (yy > S_MU - 1) yy = S_MU - 1;
			for (int i = 0; i < 2; i++) {
				double wx = i ? fx : 1 - fx;
				if (wx == 0) continue;
				int xx = x0 + i; if (xx > SW - 1) xx = SW - 1;
				const float *p = tab + IDX4(xx, yy, zz);
				double w = wx * wy * wz;
				out[0] += p[0] * w; out[1] += p[1] * w; out[2] += p[2] * w;
			}
		}
	}
}

static void sample4(const float *tab, coord4_t c, double out[3])
{
	int o = (int)floor(c.pnu);
	double f = c.pnu - o;
	if (o >= A.nu_size - 1) { o = A.nu_size - 1; f = 0; }
	tri3(tab, o * S_MUS + c.pmus, c.py, c.pz, out);
	if (f > 0) {
		double b[3];
		tri3(tab, (o + 1) * S_MUS + c.pmus, c.py, c.pz, b);
		for (int ch = 0; ch < 3; ch++)
			out[ch] = out[ch] * (1 - f) + b[ch] * f;
	}
}

/* ------------------------------------------------------------------------- */
/* irradiance table                                                           */

static void irr_lookup(const float *tab, double r, double mu_s, double out[3])
{
	double x = clampd(mu_s * 0.5 + 0.5, 0, 1) * (I_W - 1);
	double y = clampd((r - A.R) / (A.Rt - A.R), 0, 1) * (I_H - 1);
	int x0 = (int)x, y0 = (int)y;
	if (x0 > I_W - 2) x0 = I_W - 2;
	if (y0 > I_H - 2) y0 = I_H - 2;
	double fx = x - x0, fy = y - y0;
	for (int ch = 0; ch < 3; ch++) {
		const float *p = tab + ((size_t)y0 * I_W + x0) * 3 + ch;
		double a = p[0] * (1 - fx) + p[3] * fx;
		double b = p[I_W * 3] * (1 - fx) + p[I_W * 3 + 3] * fx;
		out[ch] = a * (1 - fy) + b * fy;
	}
}

static void irr_texel(int i, int j, double *r, double *mu_s)
{
	*r = A.R + (double)j / (I_H - 1) * (A.Rt - A.R);
	*mu_s = clamp_cos(2.0 * i / (I_W - 1) - 1);
}

/* ------------------------------------------------------------------------- */
/* sampling directions                                                        */

typedef struct {
	int peaked;         /* 0 = even grid in theta around the axis, 1 = theta = pi t^2 */
	double theta_max;   /* grid: pi (sphere) or pi / 2 (hemisphere) */
	double ax[3], b1[3], b2[3];
	int nt, np;
} strat_t;

static void basis(const double a[3], double b1[3], double b2[3])
{
	double t[3] = { 1, 0, 0 };
	if (fabs(a[0]) > 0.9) { t[0] = 0; t[1] = 1; }
	b1[0] = a[1] * t[2] - a[2] * t[1];
	b1[1] = a[2] * t[0] - a[0] * t[2];
	b1[2] = a[0] * t[1] - a[1] * t[0];
	double l = sqrt(b1[0] * b1[0] + b1[1] * b1[1] + b1[2] * b1[2]);
	b1[0] /= l; b1[1] /= l; b1[2] /= l;
	b2[0] = a[1] * b1[2] - a[2] * b1[1];
	b2[1] = a[2] * b1[0] - a[0] * b1[2];
	b2[2] = a[0] * b1[1] - a[1] * b1[0];
}

static void strat_init(strat_t *s, int peaked, double theta_max, const double ax[3], int nt, int np)
{
	s->peaked = peaked;
	s->theta_max = theta_max;
	memcpy(s->ax, ax, sizeof(s->ax));
	basis(ax, s->b1, s->b2);
	s->nt = nt;
	s->np = np;
}

/* N_k * p_k(w): strategy s's sample count times its density per steradian
   at w (the balance heuristic's denominator is the sum over strategies) */
static double strat_npdf(const strat_t *s, const double w[3])
{
	double c = clamp_cos(w[0] * s->ax[0] + w[1] * s->ax[1] + w[2] * s->ax[2]);
	double th = acos(c), sn = sin(th);
	if (sn < 1e-9)
		return 1e30;
	double n = (double)s->nt * s->np;
	if (!s->peaked)
		return th > s->theta_max ? 0 : n / (s->theta_max * 2 * PI * sn);
	double t = sqrt(th / PI);
	return t < 1e-9 ? 1e30 : n / (4 * PI * PI * t * sn);
}

static void strat_dir(const strat_t *s, int l, int m, double j1, double j2, double w[3])
{
	double t = (l + j1) / s->nt;
	double th = s->peaked ? PI * t * t : s->theta_max * t;
	double ph = 2 * PI * (m + j2) / s->np;
	double st = sin(th), ct = cos(th), cp = cos(ph), sp = sin(ph);
	for (int k = 0; k < 3; k++)
		w[k] = s->ax[k] * ct + (s->b1[k] * cp + s->b2[k] * sp) * st;
}

static uint32_t hash32(uint32_t x)
{
	x ^= x >> 16; x *= 0x7feb352d;
	x ^= x >> 15; x *= 0x846ca68b;
	x ^= x >> 16;
	return x;
}

static double rnd(uint32_t *s)
{
	*s = hash32(*s + 0x9e3779b9u);
	return (*s >> 8) * (1.0 / 16777216.0);
}

/* ------------------------------------------------------------------------- */
/* one batch of three wavelengths                                             */

static float *single_r, *single_m;      /* SW x S_MU x S_R x 3 */
static float *delta_j, *delta_ms;
static float *accum;                    /* single Rayleigh + sum of multiple / P_R */
static float *delta_irr, *irr_accum;    /* I_W x I_H x 3 */
static float *trans_out;                /* T_W x T_H x 3 */

/* radiance arriving at r from omega_i (z = mu) of scattering order `order`:
   1 = single scattering, phases applied; otherwise delta_ms */
static void incident(int order, double r, double mu, double mu_s, double nu, int ground, double out[3])
{
	coord4_t c = coords4(r, mu, mu_s, nu, ground);
	if (order == 1) {
		double sr[3], sm[3], pr[3] = { 0 }, pm[3] = { 0 };
		sample4(single_r, c, sr);
		sample4(single_m, c, sm);
		const comp_t *cr = slot_comp(SLOT_RAYLEIGH), *cm = slot_comp(SLOT_MIE);
		if (cr) phase(cr, nu, pr);
		if (cm) phase(cm, nu, pm);
		for (int ch = 0; ch < 3; ch++)
			out[ch] = sr[ch] * pr[ch] + sm[ch] * pm[ch];
	} else {
		sample4(delta_ms, c, out);
	}
}

static void compute_transmittance(void)
{
	int k;
#pragma omp parallel for schedule(dynamic, 16)
	for (k = 0; k < TI_H * TI_W; k++) {
		int j = k / TI_W, i = k % TI_W;
		double r, mu, od[NCH];
		trans_rmu((double)i / (TI_W - 1), (double)j / (TI_H - 1), &r, &mu);
		optical_depth(r, mu, od);
		for (int ch = 0; ch < NCH; ch++)
			trans_int[(size_t)k * 3 + ch] = (float)od[ch];
	}
}

static void compute_transmittance_out(void)
{
	int k;
#pragma omp parallel for schedule(dynamic, 16)
	for (k = 0; k < T_H * T_W; k++) {
		int j = k / T_W, i = k % T_W;
		double r, mu, od[NCH];
		trans_rmu((double)i / (T_W - 1), (double)j / (T_H - 1), &r, &mu);
		optical_depth(r, mu, od);
		for (int ch = 0; ch < NCH; ch++)
			trans_out[(size_t)k * 3 + ch] = (float)exp(-od[ch]);
	}
}

static void compute_direct_irradiance(void)
{
	for (int j = 0; j < I_H; j++)
		for (int i = 0; i < I_W; i++) {
			double r, mu_s, t[NCH];
			irr_texel(i, j, &r, &mu_s);
			double a = A.sun_ar;
			double f = mu_s < -a ? 0 : (mu_s > a ? mu_s : (mu_s + a) * (mu_s + a) / (4 * a));
			trans_top(r, mu_s, t);
			for (int ch = 0; ch < 3; ch++)
				delta_irr[((size_t)j * I_W + i) * 3 + ch] = (float)(A.solar[ch] * t[ch] * f);
		}
}

/* one step's share of an integral along a ray, of E(x) g(x) with E the
   transmittance (falling exponentially, from ea to eb) and g the rest
   (linear): wa * ga + wb * gb, times the step. Not the trapezoid rule: in
   thick dust a low ray loses nearly all its light within one step, and a
   straight line from ea to eb counted twice the light that gets through - the
   extra scattered again each order, so a dust storm's sky ran away (the
   brightest at the horizon). Format 0 keeps Bruneton's trapezoid, as
   NVIDIA's tables were made. */
static void step_weights(double ea, double eb, double *wa, double *wb)
{
	if (A.format == 0 || A.trapezoid || ea <= 0) {
		*wa = 0.5 * ea;
		*wb = 0.5 * eb;
		return;
	}
	double t = eb > 0 ? clampd(log(ea / eb), -700, 700) : 700;
	double i0, i1;      /* the integrals over s of e^-ts and s e^-ts, 0 to 1 */
	if (fabs(t) < 1e-3) {
		i0 = 1 - t / 2 + t * t / 6;
		i1 = 0.5 - t / 3 + t * t / 8;
	} else {
		double e = exp(-t);
		i0 = (1 - e) / t;
		i1 = (1 - (1 + t) * e) / (t * t);
	}
	*wa = ea * (i0 - i1);
	*wb = ea * i1;
}

static void compute_single(void)
{
	const int N = A.ss_samples;
	int k;
#pragma omp parallel for schedule(dynamic, 64)
	for (k = 0; k < (int)N4; k++) {
		int x = k % SW, y = (k / SW) % S_MU, z = k / (SW * S_MU);
		double r, mu, mu_s, nu;
		int ground;
		texel_params(x, y, z, &r, &mu, &mu_s, &nu, &ground);
		double dist = ground ? dist_bottom(r, mu) : dist_top(r, mu);
		double dx = dist / N;
		double sr[3] = { 0 }, sm[3] = { 0 };
		double pe[3], pgr[3], pgm[3];   /* the previous sample's */
		for (int i = 0; i <= N; i++) {
			double d = i * dx;
			double r_d = clamp_r(sqrt(d * d + 2 * r * mu * d + r * r));
			double mu_s_d = clamp_cos((r * mu_s + d * nu) / r_d);
			double t1[3], t2[3], e[3], gr[3] = { 0 }, gm[3] = { 0 };
			transmittance(r, mu, d, ground, t1);
			transmittance_to_sun(r_d, mu_s_d, t2);
			for (int c = 0; c < A.ncomp; c++) {
				const comp_t *cp = &A.comp[c];
				if (cp->slot == SLOT_NONE) continue;
				double rho = density(cp, r_d - A.R);
				for (int ch = 0; ch < 3; ch++) {
					double v = rho * cp->sca[ch] * A.solar[ch];
					if (cp->slot == SLOT_RAYLEIGH) gr[ch] += v; else gm[ch] += v;
				}
			}
			for (int ch = 0; ch < 3; ch++) {
				e[ch] = t1[ch] * t2[ch];
				if (i > 0) {
					double wa, wb;
					step_weights(pe[ch], e[ch], &wa, &wb);
					sr[ch] += (wa * pgr[ch] + wb * gr[ch]) * dx;
					sm[ch] += (wa * pgm[ch] + wb * gm[ch]) * dx;
				}
				pe[ch] = e[ch];
				pgr[ch] = gr[ch];
				pgm[ch] = gm[ch];
			}
		}
		float *pr = single_r + IDX4(x, y, z), *pm = single_m + IDX4(x, y, z);
		for (int ch = 0; ch < 3; ch++) {
			pr[ch] = (float)sr[ch];
			pm[ch] = (float)sm[ch];
		}
	}
}

/* one texel's scattering density (Bruneton's ComputeScatteringDensity) */
typedef struct {
	int order;
	double r, mu_s;
	double omega[3], omega_s[3];
	double dens[MAX_COMP];
} density_ctx_t;

static void density_sample(const density_ctx_t *dc, const double w[3], double weight, double out[3])
{
	int g = ray_hits_ground(dc->r, w[2]);
	double nu1 = clamp_cos(w[0] * dc->omega_s[0] + w[1] * dc->omega_s[1] + w[2] * dc->omega_s[2]);
	double L[3];
	incident(dc->order - 1, dc->r, w[2], dc->mu_s, nu1, g, L);
	if (g) {
		double dg = dist_bottom(dc->r, w[2]), tg[3], e[3];
		transmittance(dc->r, w[2], dg, 1, tg);
		double n[3] = { w[0] * dg, w[1] * dg, dc->r + w[2] * dg };
		double nl = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
		double cs = (n[0] * dc->omega_s[0] + n[1] * dc->omega_s[1] + n[2] * dc->omega_s[2]) / nl;
		irr_lookup(delta_irr, A.R, cs, e);
		for (int ch = 0; ch < 3; ch++)
			L[ch] += tg[ch] * A.albedo[ch] / PI * e[ch];
	}
	double nu2 = clamp_cos(w[0] * dc->omega[0] + w[1] * dc->omega[1] + w[2] * dc->omega[2]);
	for (int c = 0; c < A.ncomp; c++) {
		const comp_t *cp = &A.comp[c];
		if (cp->slot == SLOT_NONE) continue;
		double p[3];
		phase(cp, nu2, p);
		for (int ch = 0; ch < 3; ch++)
			out[ch] += L[ch] * cp->sca[ch] * dc->dens[c] * p[ch] * weight;
	}
}

static void density_texel(int order, int x, int y, int z, double out[3])
{
	double r, mu, mu_s, nu;
	int ground;
	texel_params(x, y, z, &r, &mu, &mu_s, &nu, &ground);

	density_ctx_t dc;
	dc.order = order;
	dc.r = r;
	dc.mu_s = mu_s;
	dc.omega[0] = sqrt(fmax(1 - mu * mu, 0));
	dc.omega[1] = 0;
	dc.omega[2] = mu;
	double sx = dc.omega[0] == 0 ? 0 : (nu - mu * mu_s) / dc.omega[0];
	dc.omega_s[0] = sx;
	dc.omega_s[1] = sqrt(fmax(1 - sx * sx - mu_s * mu_s, 0));
	dc.omega_s[2] = mu_s;
	for (int c = 0; c < A.ncomp; c++)
		dc.dens[c] = density(&A.comp[c], r - A.R);

	out[0] = out[1] = out[2] = 0;

	if (A.format == 0) {
		/* Bruneton's own grid, as NVIDIA's tables were made */
		const int SC = 16;
		double dphi = PI / SC, dtheta = PI / SC;
		for (int l = 0; l < SC; l++) {
			double th = (l + 0.5) * dtheta, ct = cos(th), st = sin(th);
			for (int m = 0; m < 2 * SC; m++) {
				double ph = (m + 0.5) * dphi;
				double w[3] = { cos(ph) * st, sin(ph) * st, ct };
				density_sample(&dc, w, dtheta * dphi * st, out);
			}
		}
		return;
	}

	/* multiple importance sampling: the zenith grid for the broad sky, and
	   two peaked strategies for the sun's forward peak (in the incoming
	   light) and the view direction's (in the phase toward the viewer) */
	static const double zen[3] = { 0, 0, 1 };
	strat_t s[3];
	strat_init(&s[0], 0, PI, zen, A.j_nt, A.j_np);
	strat_init(&s[1], 1, PI, dc.omega_s, A.j_nt, A.j_np);
	strat_init(&s[2], 1, PI, dc.omega, A.j_nt, A.j_np);
	uint32_t seed = hash32((uint32_t)(((z * S_MU + y) * SW + x) * 7 + order));
	for (int k = 0; k < 3; k++)
		for (int l = 0; l < s[k].nt; l++)
			for (int m = 0; m < s[k].np; m++) {
				double w[3];
				strat_dir(&s[k], l, m, rnd(&seed), rnd(&seed), w);
				double np = strat_npdf(&s[0], w) + strat_npdf(&s[1], w) + strat_npdf(&s[2], w);
				if (np <= 0 || np >= 1e29) continue;
				density_sample(&dc, w, 1.0 / np, out);
			}
}

static void compute_density(int order)
{
	int k;
#pragma omp parallel for schedule(dynamic, 64)
	for (k = 0; k < (int)N4; k++) {
		int x = k % SW, y = (k / SW) % S_MU, z = k / (SW * S_MU);
		double v[3];
		density_texel(order, x, y, z, v);
		float *p = delta_j + IDX4(x, y, z);
		for (int ch = 0; ch < 3; ch++)
			p[ch] = (float)v[ch];
	}
}

/* indirect irradiance of scattering order `order` */
static void compute_indirect_irradiance(int order)
{
	static float tmp[I_W * I_H * 3];
	int k;
#pragma omp parallel for schedule(dynamic, 4)
	for (k = 0; k < I_H * I_W; k++) {
		int j = k / I_W, i = k % I_W;
		double r, mu_s;
		irr_texel(i, j, &r, &mu_s);
		double omega_s[3] = { sqrt(fmax(1 - mu_s * mu_s, 0)), 0, mu_s };
		double e[3] = { 0 };
		if (A.format == 0) {
			const int SC = 32;
			double dphi = PI / SC, dtheta = PI / SC;
			for (int l = 0; l < SC / 2; l++) {
				double th = (l + 0.5) * dtheta, ct = cos(th), st = sin(th);
				for (int m = 0; m < 2 * SC; m++) {
					double ph = (m + 0.5) * dphi;
					double w[3] = { cos(ph) * st, sin(ph) * st, ct };
					double nu = clamp_cos(w[0] * omega_s[0] + w[2] * omega_s[2]);
					double L[3];
					incident(order, r, w[2], mu_s, nu, 0, L);
					for (int ch = 0; ch < 3; ch++)
						e[ch] += L[ch] * w[2] * dtheta * dphi * st;
				}
			}
		} else {
			static const double zen[3] = { 0, 0, 1 };
			strat_t s[2];
			strat_init(&s[0], 0, PI / 2, zen, A.e_nt, A.e_np);
			strat_init(&s[1], 1, PI, omega_s, A.e_nt, A.e_np);
			uint32_t seed = hash32((uint32_t)(k * 13 + order));
			for (int q = 0; q < 2; q++)
				for (int l = 0; l < s[q].nt; l++)
					for (int m = 0; m < s[q].np; m++) {
						double w[3];
						strat_dir(&s[q], l, m, rnd(&seed), rnd(&seed), w);
						if (w[2] <= 0) continue;
						double np = strat_npdf(&s[0], w) + strat_npdf(&s[1], w);
						if (np <= 0 || np >= 1e29) continue;
						double nu = clamp_cos(w[0] * omega_s[0] + w[1] * omega_s[1] + w[2] * omega_s[2]);
						double L[3];
						incident(order, r, w[2], mu_s, nu, 0, L);
						for (int ch = 0; ch < 3; ch++)
							e[ch] += L[ch] * w[2] / np;
					}
		}
		for (int ch = 0; ch < 3; ch++)
			tmp[(size_t)k * 3 + ch] = (float)e[ch];
	}
	memcpy(delta_irr, tmp, sizeof(tmp));
	for (int q = 0; q < I_W * I_H * 3; q++)
		irr_accum[q] += tmp[q];
}

static void compute_multiple(void)
{
	const int N = A.ms_samples;
	int k;
#pragma omp parallel for schedule(dynamic, 64)
	for (k = 0; k < (int)N4; k++) {
		int x = k % SW, y = (k / SW) % S_MU, z = k / (SW * S_MU);
		double r, mu, mu_s, nu;
		int ground;
		texel_params(x, y, z, &r, &mu, &mu_s, &nu, &ground);
		double dist = ground ? dist_bottom(r, mu) : dist_top(r, mu);
		double dx = dist / N;
		double s[3] = { 0 };
		double pt[3], pj[3];    /* the previous sample's */
		for (int i = 0; i <= N; i++) {
			double d = i * dx;
			double r_i = clamp_r(sqrt(d * d + 2 * r * mu * d + r * r));
			double mu_i = clamp_cos((r * mu + d) / r_i);
			double mu_s_i = clamp_cos((r * mu_s + d * nu) / r_i);
			double jv[3], t[3];
			sample4(delta_j, coords4(r_i, mu_i, mu_s_i, nu, ground), jv);
			transmittance(r, mu, d, ground, t);
			for (int ch = 0; ch < 3; ch++) {
				if (i > 0) {
					double wa, wb;
					step_weights(pt[ch], t[ch], &wa, &wb);
					s[ch] += (wa * pj[ch] + wb * jv[ch]) * dx;
				}
				pt[ch] = t[ch];
				pj[ch] = jv[ch];
			}
		}
		float *pd = delta_ms + IDX4(x, y, z), *pa = accum + IDX4(x, y, z);
		double pr = phase_rayleigh(nu);
		for (int ch = 0; ch < 3; ch++) {
			pd[ch] = (float)s[ch];
			pa[ch] += (float)(s[ch] / pr);
		}
	}
}

/* set every wavelength-dependent value for this batch's three wavelengths */
static void set_batch(const double lam[3])
{
	for (int ch = 0; ch < 3; ch++) {
		A.solar[ch] = spec_eval(&A.solar_s, lam[ch]);
		A.albedo[ch] = spec_eval(&A.albedo_s, lam[ch]);
	}
	for (int c = 0; c < A.ncomp; c++) {
		comp_t *cp = &A.comp[c];
		for (int ch = 0; ch < 3; ch++) {
			cp->sca[ch] = spec_eval(&cp->sca_s, lam[ch]) * cp->scale;
			cp->abs_[ch] = (spec_eval(&cp->abs_s, lam[ch]) + soot_at(cp, lam[ch])) * cp->scale;
		}
		if (cp->phase == PH_TABLE)
			for (int ch = 0; ch < 3; ch++) {
				int i = 0;
				while (i < cp->pl_n - 2 && cp->pl_lam[i + 1] < lam[ch]) i++;
				double f = cp->pl_n == 1 ? 0 : clampd((lam[ch] - cp->pl_lam[i]) / (cp->pl_lam[i + 1] - cp->pl_lam[i]), 0, 1);
				const double *a = cp->pl_lut[i], *b = cp->pl_lut[cp->pl_n == 1 ? 0 : i + 1];
				for (int q = 0; q < PHASE_LUT; q++)
					cp->plut[ch][q] = a[q] * (1 - f) + b[q] * f;
			}
	}
}

static void run_batch(void)
{
	memset(irr_accum, 0, sizeof(float) * I_W * I_H * 3);
	compute_transmittance();
	compute_direct_irradiance();
	compute_single();
	memcpy(accum, single_r, N4 * 3 * sizeof(float));
	for (int order = 2; order <= A.orders; order++) {
		compute_density(order);
		compute_indirect_irradiance(order - 1);
		compute_multiple();
		if (A.trace) {
			/* order - 1's irradiance on the ground, sun 60 degrees up, as a
			   share of the sunlight at the top: each order should be a
			   smaller share than the last, and the sum below 1 */
			double e[3];
			irr_lookup(delta_irr, A.R, 0.8660254, e);
			printf("  order %2d ground light / top:", order - 1);
			for (int ch = 0; ch < 3; ch++)
				printf(" %.4f", e[ch] / (A.solar[ch] * 0.8660254));
			printf("\n");
			fflush(stdout);
		}
	}
}

/* ------------------------------------------------------------------------- */
/* output                                                                     */

static float *out_left, *out_right, *out_irr;   /* sRGB sums over batches */
static double out_phase[3][PHASE_OUT], out_phase_w[3];

static void accumulate(const double M[3][3])
{
	for (size_t t = 0; t < N4; t++) {
		const float *a = accum + t * 3, *m = single_m + t * 3;
		float *l = out_left + t * 3, *r = out_right + t * 3;
		for (int c = 0; c < 3; c++) {
			l[c] += (float)(M[c][0] * a[0] + M[c][1] * a[1] + M[c][2] * a[2]);
			r[c] += (float)(M[c][0] * m[0] + M[c][1] * m[1] + M[c][2] * m[2]);
		}
	}
	for (int t = 0; t < I_W * I_H; t++)
		for (int c = 0; c < 3; c++)
			out_irr[t * 3 + c] += (float)(M[c][0] * irr_accum[t * 3] + M[c][1] * irr_accum[t * 3 + 1] + M[c][2] * irr_accum[t * 3 + 2]);

	/* the dust's phase as the shader will see it per sRGB channel: each
	   wavelength's, weighted by what that wavelength adds to the channel's
	   single scattering (sun x scattering coefficient x colour matching) */
	const comp_t *cm = slot_comp(SLOT_MIE);
	if (!cm) return;
	for (int c = 0; c < 3; c++)
		for (int k = 0; k < 3; k++) {
			double w = M[c][k] * A.solar[k] * cm->sca[k];
			out_phase_w[c] += w;
			for (int i = 0; i < PHASE_OUT; i++) {
				double u = (double)i / (PHASE_OUT - 1);
				double p[3];
				phase(cm, cos(PI * u * u), p);
				out_phase[c][i] += w * p[k];
			}
		}
}

/* float to half, rounding to nearest even; too large for a half is the
   largest one, not infinity */
static uint16_t to_half(float f)
{
	uint32_t x;
	memcpy(&x, &f, 4);
	uint32_t sign = (x >> 16) & 0x8000, ax = x & 0x7fffffff;
	if (ax >= 0x477fe000)           /* 65520 and up, and NaN */
		return (uint16_t)(sign | 0x7bff);
	if (ax < 0x38800000) {          /* under 2^-14: a subnormal half, in steps of 2^-24 */
		float a;
		memcpy(&a, &ax, 4);
		return (uint16_t)(sign | (uint32_t)nearbyintf(a * 16777216.0f));
	}
	ax -= 0x38000000;               /* exponent bias 127 -> 15 */
	ax += 0x0fff + ((ax >> 13) & 1);
	return (uint16_t)(sign | (ax >> 13));
}

static void write_dds(const char *path, int w, int h, int d, const float *rgba, int half)
{
	FILE *f = fopen(path, "wb");
	if (!f) {
		fprintf(stderr, "can't write %s\n", path);
		exit(1);
	}
	/* as the shipped tables: DX10, R32G32B32A32_FLOAT (or R16G16B16A16_FLOAT),
	   depth in dwDepth */
	uint32_t hdr[32] = { 0 };
	hdr[0] = 0x20534444;            /* "DDS " */
	hdr[1] = 124;
	hdr[2] = 0x1007;
	hdr[3] = h;
	hdr[4] = w;
	hdr[6] = d;
	hdr[7] = 1;
	hdr[19] = 32;                   /* ddspf.size */
	hdr[20] = 4;                    /* DDPF_FOURCC */
	hdr[21] = 0x30315844;           /* "DX10" */
	uint32_t dx10[5] = { half ? 10 : 2, 3, 0, 1, 0 };
	fwrite(hdr, 4, 32, f);
	fwrite(dx10, 4, 5, f);
	if (half) {
		size_t n = (size_t)w * h * d * 4;
		uint16_t *hv = malloc(n * 2);
		for (size_t i = 0; i < n; i++)
			hv[i] = to_half(rgba[i]);
		fwrite(hv, 2, n, f);
		free(hv);
	} else {
		fwrite(rgba, sizeof(float) * 4, (size_t)w * h * d, f);
	}
	fclose(f);
	printf("wrote %s (%dx%dx%d%s)\n", path, w, h, d, half ? ", half floats" : "");
}

static void write_tables(const char *dir)
{
	char path[1024];

	/* transmittance; format 1 keeps the dust phase in alpha, rows 0..2 */
	float *t = calloc((size_t)T_W * T_H * 4, sizeof(float));
	for (int j = 0; j < T_H; j++)
		for (int i = 0; i < T_W; i++) {
			float *p = t + ((size_t)j * T_W + i) * 4;
			for (int ch = 0; ch < 3; ch++)
				p[ch] = trans_out[((size_t)j * T_W + i) * 3 + ch];
			if (A.format == 1 && j < 3 && out_phase_w[j] != 0)
				p[3] = (float)(out_phase[j][i] / out_phase_w[j]);
		}
	sprintf(path, "%s/transmittance_%s.dds", dir, A.name);
	write_dds(path, T_W, T_H, 1, t, 0);
	free(t);

	int ow = A.format == 1 ? SW * 2 : SW;
	float *s = calloc((size_t)ow * S_MU * S_R * 4, sizeof(float));
	for (int z = 0; z < S_R; z++)
		for (int y = 0; y < S_MU; y++)
			for (int x = 0; x < SW; x++) {
				const float *pa = out_left + IDX4(x, y, z), *pm = out_right + IDX4(x, y, z);
				float *p = s + (((size_t)z * S_MU + y) * ow + x) * 4;
				for (int ch = 0; ch < 3; ch++)
					p[ch] = pa[ch];
				if (A.format == 0) {
					p[3] = pm[0];
				} else {
					float *q = s + (((size_t)z * S_MU + y) * ow + SW + x) * 4;
					for (int ch = 0; ch < 3; ch++)
						q[ch] = pm[ch];
				}
			}
	sprintf(path, "%s/inscatter_%s.dds", dir, A.name);
	write_dds(path, ow, S_MU, S_R, s, A.half);
	free(s);

	float *e = calloc((size_t)I_W * I_H * 4, sizeof(float));
	for (int k = 0; k < I_W * I_H; k++)
		for (int ch = 0; ch < 3; ch++)
			e[k * 4 + ch] = out_irr[k * 3 + ch];
	sprintf(path, "%s/irradiance_%s.dds", dir, A.name);
	write_dds(path, I_W, I_H, 1, e, 0);
	free(e);
}

/* ------------------------------------------------------------------------- */
/* planet description                                                         */

static char cfg_dir[1024];

static FILE *open_rel(const char *name)
{
	char path[2048];
	sprintf(path, "%s/%s", cfg_dir, name);
	FILE *f = fopen(path, "r");
	if (!f) {
		fprintf(stderr, "can't open %s\n", path);
		exit(1);
	}
	return f;
}

/* "lambda_nm value" lines, times scale */
static void load_spectrum(spec_t *s, const char *name, double scale)
{
	FILE *f = open_rel(name);
	int cap = 64;
	s->kind = SP_TABLE;
	s->lam = malloc(sizeof(double) * cap);
	s->val = malloc(sizeof(double) * cap);
	s->n = 0;
	char line[256];
	while (fgets(line, sizeof(line), f)) {
		double l, v;
		if (line[0] == '#' || sscanf(line, "%lf %lf", &l, &v) != 2) continue;
		if (s->n == cap) {
			cap *= 2;
			s->lam = realloc(s->lam, sizeof(double) * cap);
			s->val = realloc(s->val, sizeof(double) * cap);
		}
		s->lam[s->n] = l;
		s->val[s->n] = v * scale;
		s->n++;
	}
	fclose(f);
}

/* "<r g b>" (at 680/550/440 nm), "rayleigh <k>" or "spectrum <file> [scale]" */
static int parse_spec(spec_t *s, const char *rest)
{
	char kind[64], fn[512];
	memset(s, 0, sizeof(*s));
	if (sscanf(rest, "%63s", kind) != 1) return 0;
	if (!strcmp(kind, "rayleigh")) {
		s->kind = SP_RAYLEIGH;
		return sscanf(rest, "%*s %lf", &s->k) == 1;
	}
	if (!strcmp(kind, "spectrum")) {
		double scale = 1;
		if (sscanf(rest, "%*s %511s %lf", fn, &scale) < 1) return 0;
		load_spectrum(s, fn, scale);
		return 1;
	}
	s->kind = SP_RGB;
	return sscanf(rest, "%lf %lf %lf", &s->rgb[0], &s->rgb[1], &s->rgb[2]) == 3;
}

static double *phase_lut_from(const double *th, const double *v, int n, const char *what)
{
	double *lut = malloc(sizeof(double) * PHASE_LUT);
	for (int i = 0; i < PHASE_LUT; i++) {
		double u = (double)i / (PHASE_LUT - 1);
		double deg = 180.0 * u * u;
		int k = 0;
		while (k < n - 2 && th[k + 1] < deg) k++;
		double f = clampd((deg - th[k]) / (th[k + 1] - th[k]), 0, 1);
		/* log-linear: the forward peak falls off exponentially */
		lut[i] = exp(log(fmax(v[k], 1e-30)) * (1 - f) + log(fmax(v[k + 1], 1e-30)) * f);
	}
	double sum = 0;
	for (int i = 0; i < PHASE_LUT - 1; i++) {
		double u0 = (double)i / (PHASE_LUT - 1), u1 = (double)(i + 1) / (PHASE_LUT - 1);
		double t0 = PI * u0 * u0, t1 = PI * u1 * u1;
		sum += 0.5 * (lut[i] * sin(t0) + lut[i + 1] * sin(t1)) * (t1 - t0);
	}
	sum *= 2 * PI;
	for (int i = 0; i < PHASE_LUT; i++)
		lut[i] /= sum;
	if (what)
		printf("  phase %s: table integral %.4f, P(0) = %.3f\n", what, sum, lut[0]);
	return lut;
}

/* spectral phase table: first line "angles <deg> <deg> ...", then
   "<lambda_nm> <p> <p> ..." rows */
static void load_phase_spectral(comp_t *c, const char *name)
{
	FILE *f = open_rel(name);
	static char line[1 << 16];
	double th[2048];
	int nth = 0;
	c->pl_n = 0;
	c->pl_lam = malloc(sizeof(double) * 256);
	c->pl_lut = malloc(sizeof(double *) * 256);
	while (fgets(line, sizeof(line), f)) {
		if (line[0] == '#') continue;
		char *p = line, *end;
		if (!strncmp(line, "angles", 6)) {
			p += 6;
			for (;;) {
				double v = strtod(p, &end);
				if (end == p) break;
				th[nth++] = v;
				p = end;
			}
			continue;
		}
		double lam = strtod(p, &end);
		if (end == p) continue;
		p = end;
		double v[2048];
		int n = 0;
		for (;;) {
			double x = strtod(p, &end);
			if (end == p) break;
			v[n++] = x;
			p = end;
		}
		if (n != nth) {
			fprintf(stderr, "%s: %d values for %d angles\n", name, n, nth);
			exit(1);
		}
		char what[96];
		sprintf(what, "%s %.0f nm", c->name, lam);
		c->pl_lam[c->pl_n] = lam;
		c->pl_lut[c->pl_n] = phase_lut_from(th, v, nth, what);
		c->pl_n++;
	}
	fclose(f);
	for (int ch = 0; ch < 3; ch++)
		c->plut[ch] = malloc(sizeof(double) * PHASE_LUT);
}

static void load_density_table(comp_t *c, const char *name, double top)
{
	FILE *f = open_rel(name);
	int cap = 4096;
	c->dtab = malloc(sizeof(double) * cap);
	c->dtab_n = 0;
	char line[256];
	while (fgets(line, sizeof(line), f)) {
		double v;
		if (line[0] == '#' || sscanf(line, "%lf", &v) != 1) continue;
		if (c->dtab_n == cap) c->dtab = realloc(c->dtab, sizeof(double) * (cap *= 2));
		c->dtab[c->dtab_n++] = v;
	}
	fclose(f);
	c->dtab_top = top;
}

static void load_cfg(const char *path)
{
	FILE *f = fopen(path, "r");
	if (!f) {
		fprintf(stderr, "can't open %s\n", path);
		exit(1);
	}
	strcpy(cfg_dir, path);
	char *sl = strrchr(cfg_dir, '/'), *bs = strrchr(cfg_dir, '\\');
	if (bs > sl) sl = bs;
	if (sl) *sl = 0; else strcpy(cfg_dir, ".");

	memset(&A, 0, sizeof(A));
	strcpy(A.name, "planet");
	A.orders = 4;
	A.wavelengths = 3;
	A.nu_size = 8;
	A.mu_s_min = -0.2;
	A.ss_samples = 50;
	A.ms_samples = 50;
	A.j_nt = 16; A.j_np = 32;
	A.e_nt = 16; A.e_np = 32;
	A.albedo_s.kind = SP_RGB;
	A.albedo_s.rgb[0] = A.albedo_s.rgb[1] = A.albedo_s.rgb[2] = 0.1;

	comp_t *c = NULL;
	char line[1024];
	while (fgets(line, sizeof(line), f)) {
		char k[64] = "", s1[512] = "";
		char *hash = strchr(line, '#');
		if (hash) *hash = 0;
		if (sscanf(line, "%63s", k) < 1) continue;
		const char *rest = strstr(line, k) + strlen(k);
		if (!strcmp(k, "component")) {
			c = &A.comp[A.ncomp++];
			sscanf(rest, "%63s", c->name);
			c->slot = SLOT_NONE;
			c->dens = DEN_EXP;
			c->H = 8;
			c->scale = 1;
		} else if (!strcmp(k, "end")) {
			c = NULL;
		} else if (c) {
			if (!strcmp(k, "slot")) {
				sscanf(rest, "%511s", s1);
				c->slot = !strcmp(s1, "rayleigh") ? SLOT_RAYLEIGH : !strcmp(s1, "mie") ? SLOT_MIE : SLOT_NONE;
			} else if (!strcmp(k, "scattering")) {
				if (!parse_spec(&c->sca_s, rest)) goto bad;
			} else if (!strcmp(k, "absorption")) {
				if (!parse_spec(&c->abs_s, rest)) goto bad;
			} else if (!strcmp(k, "phase")) {
				sscanf(rest, "%511s", s1);
				if (!strcmp(s1, "rayleigh")) c->phase = PH_RAYLEIGH;
				else if (!strcmp(s1, "cornette")) { c->phase = PH_CORNETTE; sscanf(rest, "%*s %lf", &c->g); }
				else if (!strcmp(s1, "table")) {
					char fn[512];
					sscanf(rest, "%*s %511s", fn);
					c->phase = PH_TABLE;
					load_phase_spectral(c, fn);
				} else goto bad;
			} else if (!strcmp(k, "density")) {
				sscanf(rest, "%511s", s1);
				if (!strcmp(s1, "exp")) { c->dens = DEN_EXP; sscanf(rest, "%*s %lf", &c->H); }
				else if (!strcmp(s1, "tent")) { c->dens = DEN_TENT; sscanf(rest, "%*s %lf %lf", &c->tent_c, &c->tent_w); }
				else if (!strcmp(s1, "table")) {
					char fn[512];
					double top = 0;
					sscanf(rest, "%*s %511s %lf", fn, &top);
					c->dens = DEN_TABLE;
					load_density_table(c, fn, top);
				} else goto bad;
			} else goto bad;
		} else if (!strcmp(k, "name")) sscanf(rest, "%63s", A.name);
		else if (!strcmp(k, "format")) sscanf(rest, "%d", &A.format);
		else if (!strcmp(k, "bottom_radius")) sscanf(rest, "%lf", &A.R);
		else if (!strcmp(k, "top_radius")) sscanf(rest, "%lf", &A.Rt);
		else if (!strcmp(k, "solar")) { if (!parse_spec(&A.solar_s, rest)) goto bad; }
		else if (!strcmp(k, "ground_albedo")) { if (!parse_spec(&A.albedo_s, rest)) goto bad; }
		else if (!strcmp(k, "sun_angular_radius")) sscanf(rest, "%lf", &A.sun_ar);
		else if (!strcmp(k, "orders")) sscanf(rest, "%d", &A.orders);
		else if (!strcmp(k, "wavelengths")) sscanf(rest, "%d", &A.wavelengths);
		else if (!strcmp(k, "nu_size")) sscanf(rest, "%d", &A.nu_size);
		else if (!strcmp(k, "mu_s_min")) sscanf(rest, "%lf", &A.mu_s_min);
		else if (!strcmp(k, "ss_samples")) sscanf(rest, "%d", &A.ss_samples);
		else if (!strcmp(k, "ms_samples")) sscanf(rest, "%d", &A.ms_samples);
		else if (!strcmp(k, "density_grid")) sscanf(rest, "%d %d", &A.j_nt, &A.j_np);
		else if (!strcmp(k, "irradiance_grid")) sscanf(rest, "%d %d", &A.e_nt, &A.e_np);
		else if (!strcmp(k, "half")) sscanf(rest, "%d", &A.half);
		else goto bad;
		continue;
bad:
		fprintf(stderr, "%s: can't read: %s\n", path, line);
		exit(1);
	}
	fclose(f);
	if (A.format == 0)
		A.nu_size = 8;
}

/* vertical optical depth (extinction) of a component at a wavelength */
static double vertical_tau(const comp_t *c, double lam)
{
	double col = 0, top = A.Rt - A.R;
	const int N = 20000;
	for (int i = 0; i <= N; i++)
		col += density(c, top * i / N) * ((i == 0 || i == N) ? 0.5 : 1) * top / N;
	return (spec_eval(&c->sca_s, lam) + spec_eval(&c->abs_s, lam) + soot_at(c, lam)) * c->scale * col;
}

int main(int argc, char **argv)
{
	if (argc == 4 && !strcmp(argv[1], "-tohalf")) {
		/* an existing R32G32B32A32_FLOAT table (this program's) to half floats */
		FILE *f = fopen(argv[2], "rb");
		uint32_t hdr[32], dx10[5];
		if (!f || fread(hdr, 4, 32, f) != 32 || fread(dx10, 4, 5, f) != 5 || hdr[21] != 0x30315844 || dx10[0] != 2) {
			fprintf(stderr, "%s: not an R32G32B32A32_FLOAT DX10 DDS file\n", argv[2]);
			return 1;
		}
		int w = hdr[4], h = hdr[3], d = hdr[6] ? hdr[6] : 1;
		size_t n = (size_t)w * h * d * 4;
		float *v = malloc(n * sizeof(float));
		if (!v || fread(v, sizeof(float), n, f) != n) {
			fprintf(stderr, "%s: short file\n", argv[2]);
			return 1;
		}
		fclose(f);
		write_dds(argv[3], w, h, d, v, 1);
		return 0;
	}
	if (argc < 3) {
		fprintf(stderr, "usage: skygen <planet.cfg> <out dir> [-tau t550] [-soot red blue] [-name n] [-orders n] [-wavelengths n] [-half] [-trace] [-trapezoid] [-samples single multiple]\n"
			"       skygen -tohalf <in.dds> <out.dds>\n");
		return 1;
	}
	load_cfg(argv[1]);
	double soot[2] = { 0, 0 };  // -soot red blue: absorption added to the dust, x its scattering at 550 nm
	for (int i = 3; i < argc; i++) {
		if (!strcmp(argv[i], "-tau") && i + 1 < argc) A.tau_mie = atof(argv[++i]);
		else if (!strcmp(argv[i], "-soot") && i + 2 < argc) {
			soot[0] = atof(argv[++i]);
			soot[1] = atof(argv[++i]);
		}
		else if (!strcmp(argv[i], "-name") && i + 1 < argc) strcpy(A.name, argv[++i]);
		else if (!strcmp(argv[i], "-orders") && i + 1 < argc) A.orders = atoi(argv[++i]);
		else if (!strcmp(argv[i], "-wavelengths") && i + 1 < argc) A.wavelengths = atoi(argv[++i]);
		else if (!strcmp(argv[i], "-half")) A.half = 1;
		else if (!strcmp(argv[i], "-trace")) A.trace = 1;
		else if (!strcmp(argv[i], "-trapezoid")) A.trapezoid = 1;
		else if (!strcmp(argv[i], "-samples") && i + 2 < argc) {
			A.ss_samples = atoi(argv[++i]);
			A.ms_samples = atoi(argv[++i]);
		}
	}

	Hh = sqrt(A.Rt * A.Rt - A.R * A.R);
	SW = A.nu_size * S_MUS;

	for (int i = 0; i < A.ncomp; i++) {
		comp_t *c = &A.comp[i];
		if (c->slot == SLOT_MIE)
			for (int k = 0; k < 2; k++)
				c->soot[k] = soot[k] * spec_eval(&c->sca_s, 550);
		if (A.tau_mie > 0 && c->slot == SLOT_MIE)
			c->scale = A.tau_mie / vertical_tau(c, 550);
		double s680 = spec_eval(&c->sca_s, 680), s440 = spec_eval(&c->sca_s, 440);
		double e680 = s680 + spec_eval(&c->abs_s, 680) + soot_at(c, 680), e440 = s440 + spec_eval(&c->abs_s, 440) + soot_at(c, 440);
		printf("%-10s tau(680,550,440) = %.4f %.4f %.4f  ssa(680,440) %.3f %.3f\n", c->name,
			vertical_tau(c, 680), vertical_tau(c, 550), vertical_tau(c, 440),
			e680 > 0 ? s680 / e680 : 0, e440 > 0 ? s440 / e440 : 0);
	}
	printf("%s: format %d, R %.1f, top %.1f, nu %d, mu_s_min %.4f (A %.4f), %d orders, %d wavelengths\n",
		A.name, A.format, A.R, A.Rt, A.nu_size, A.mu_s_min, mus_A(), A.orders, A.wavelengths);

	trans_int = calloc((size_t)TI_W * TI_H * 3, sizeof(float));
	trans_out = calloc((size_t)T_W * T_H * 3, sizeof(float));
	single_r = calloc(N4 * 3, sizeof(float));
	single_m = calloc(N4 * 3, sizeof(float));
	delta_j = calloc(N4 * 3, sizeof(float));
	delta_ms = calloc(N4 * 3, sizeof(float));
	accum = calloc(N4 * 3, sizeof(float));
	out_left = calloc(N4 * 3, sizeof(float));
	out_right = calloc(N4 * 3, sizeof(float));
	delta_irr = calloc(I_W * I_H * 3, sizeof(float));
	irr_accum = calloc(I_W * I_H * 3, sizeof(float));
	out_irr = calloc(I_W * I_H * 3, sizeof(float));
	if (!trans_int || !single_r || !single_m || !delta_j || !delta_ms || !accum || !out_left || !out_right) {
		fprintf(stderr, "out of memory\n");
		return 1;
	}

	double t0 = 0;
#ifdef _OPENMP
	t0 = omp_get_wtime();
#endif
	if (A.wavelengths <= 3) {
		/* a quick look: 680, 550 and 440 nm alone, each scaled as if its
		   value held over the whole spectrum (the sRGB channel's integral of
		   a flat spectrum), so the result lands near the spectral one's */
		double M[3][3] = { { 0 } };
		for (double lam = 360; lam < 830; lam += 1) {
			double xyz[3];
			cie_xyz(lam + 0.5, xyz);
			for (int c = 0; c < 3; c++)
				M[c][c] += XYZ_TO_SRGB[c * 3] * xyz[0] + XYZ_TO_SRGB[c * 3 + 1] * xyz[1] + XYZ_TO_SRGB[c * 3 + 2] * xyz[2];
		}
		set_batch(NOMINAL);
		run_batch();
		accumulate(M);
	} else {
		/* Bruneton's precomputed luminance: batches of three wavelengths
		   spread evenly over 360..830 nm, each one's radiance turned into
		   sRGB by the CIE functions x d-lambda (no 683 lm/W: the shader's
		   SKY_SPECTRAL_RADIANCE_TO_LUMINANCE puts it back) */
		int iters = (A.wavelengths + 2) / 3;
		double dl = (830.0 - 360.0) / (3 * iters);
		for (int b = 0; b < iters; b++) {
			double lam[3], M[3][3];
			for (int k = 0; k < 3; k++) {
				lam[k] = 360.0 + (3 * b + k + 0.5) * dl;
				double xyz[3];
				cie_xyz(lam[k], xyz);
				for (int c = 0; c < 3; c++)
					M[c][k] = (XYZ_TO_SRGB[c * 3] * xyz[0] + XYZ_TO_SRGB[c * 3 + 1] * xyz[1] + XYZ_TO_SRGB[c * 3 + 2] * xyz[2]) * dl;
			}
			set_batch(lam);
			run_batch();
			accumulate(M);
#ifdef _OPENMP
			printf("batch %d/%d (%.0f %.0f %.0f nm) %.1f s\n", b + 1, iters, lam[0], lam[1], lam[2], omp_get_wtime() - t0);
#endif
		}
	}
	/* the transmittance the shader reads is at 680, 550 and 440 nm */
	set_batch(NOMINAL);
	compute_transmittance();
	compute_transmittance_out();

	if (A.format == 1)
		for (int c = 0; c < 3; c++) {
			double mn = 1e30;
			for (int i = 0; i < PHASE_OUT; i++)
				mn = fmin(mn, out_phase[c][i] / out_phase_w[c]);
			printf("dust phase, sRGB channel %d: P(0) = %.3f, P(90) = %.4f, P(180) = %.4f, min %.5f\n", c,
				out_phase[c][0] / out_phase_w[c], out_phase[c][(int)(PHASE_OUT * 0.7071)] / out_phase_w[c],
				out_phase[c][PHASE_OUT - 1] / out_phase_w[c], mn);
		}

	write_tables(argv[2]);
#ifdef _OPENMP
	printf("done in %.1f s\n", omp_get_wtime() - t0);
#endif
	return 0;
}
