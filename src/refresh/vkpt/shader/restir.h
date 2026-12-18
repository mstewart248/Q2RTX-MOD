/*
Copyright (C) 2018 Christoph Schied
Copyright (C) 2018 Tobias Zirr
Copyright (C) 2019, NVIDIA CORPORATION. All rights reserved.
Copyright (C) 2022 Jorge Gustavo Martinez

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program; if not, write to the Free Software Foundation, Inc.,
51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
*/

// ========================================================================== //
// This rgen shader computes direct lighting for the first opaque surface. 
// The parameters of that surface are loaded from the G-buffer, stored there
// previously by the `primary_rays.rgen` and `reflect_refract.rgen` shaders.
//
// See `path_tracer.h` for an overview of the path tracer.
// ========================================================================== //

// MEASURED VERDICT (2026-10-03, base2, paused, scored in the darkest quarter of the
// frame against plain RIS, which is already an 8-candidate RIS with the light-stats
// visibility prior):
//  - per-frame noise: temporal-only ReSTIR DI is 1-5% quieter than plain RIS; with 2-4
//    spatial neighbours 7%; never more. Brightness within +-3%.
//  - but each pixel's sample is frozen for the history length, so the per-frame noise
//    does not change from frame to frame: an 8-px-blurred 8-frame mean deviates from
//    plain RIS by 7-9% rms in dark areas (plain against itself: 1.6%), and two such
//    captures a minute apart correlate at 0.92. Under DLSS-RR that is a stable
//    low-frequency mottling that no temporal denoiser can average away - the 'noise in
//    low light with ReSTIR on'. A shorter history (pt_restir_m_clamp 8) shrinks it
//    by a quarter; nothing temporal removes it. That needs a spatial pass that
//    actually averages neighbours without bias, which this one does not yet do.
//  - hence pt_restir defaults to 0. Harness: baseq2/restir_noise_v3.cfg and the
//    rn_score2.py scorer described in the restir-noise-investigation memory note.

#ifndef  _RESTIR_H_
#define  _RESTIR_H_

#include "path_tracer_rgen.h"

#define RESTIR_INVALID_ID       0xFFFF
#define RESTIR_ENV_ID           0xFFFE
// A reservoir that holds no sample but DID look: its M still counts in every merge.
// Storing such a reservoir as INVALID threw its M away, so the next sample that got
// through arrived with a clean slate and full weight instead of being diluted by the
// failures before it - a bias that grew with the history length (measured +0.6% at
// pt_restir_m_clamp 2, +11% at 32).
#define RESTIR_EMPTY_ID         0xFFFD

#define RESTIR_SPACIAL_DISTANCE 32
#define RESTIR_SPACIAL_SAMPLES  8

// A fresh reservoir must scale its chosen sample by roughly list_size/RESTIR_SAMPLING_M
// to stay unbiased, because that is how many candidates it did not look at. Measured
// cold-start W on mgu5m1 was ~32 with this at 4, implying list_size ~128 - and that
// up-weighting is exactly the bright flash seen on newly disoccluded geometry, which
// then relaxes as reuse accumulates real samples. Raising this lowers the flash
// proportionally and costs only target-function evaluations (projected area math), no
// extra rays.
#define RESTIR_SAMPLING_M       16
#define RESTIR_M_CLAMP          32
#define RESTIR_M_VC_CLAMP       16

struct Reservoir
{
	uint y;
	uint M;
	float w_sum;
	float W;
	float p_hat;
	vec2 y_pos;
	vec3 normal;
};

void
init_reservoir(inout Reservoir r)
{
	r.y = RESTIR_INVALID_ID;
	r.M = 0;
	r.w_sum = 0.0;
	r.W = 0.0;
	r.p_hat = 0.0;
	r.y_pos = vec2(0.0);
}

bool
update_reservoir(uint xi, float wi, vec2 xi_pos, float p_hat, inout float rng, inout Reservoir r)
{
	r.w_sum += wi;
	r.M++;
	float p_s = (wi / r.w_sum);
	if (rng < p_s)
	{
		r.y = xi;
		r.y_pos = xi_pos;
		r.p_hat = p_hat;
		rng /= p_s;
		return true;
	}
	else
	{
		rng = (rng - p_s) / (1.0f - p_s);
		return false;
	}
}

uvec4
pack_reservoir(Reservoir r)
{
	uvec4 vec;
	r.W = r.y == RESTIR_INVALID_ID ? 0.0 : r.W;
	// The second half holds the sample count M. It used to hold w_sum, which nothing
	// read back, while M was invented on load - see unpack_reservoir.
	vec.x = packHalf2x16(vec2(r.W, float(r.M)));
	vec.y = packHalf2x16(r.y_pos);
	return vec;
}

void
unpack_reservoir(uvec4 packed, uint light_idx, out Reservoir r)
{
	r.y = light_idx;
	// The stored sample count, clamped: the clamp is the whole temporal history length -
	// at 32 the history outweighs a fresh frame 2:1 and lighting lags by that many frames.
	// pt_restir_m_clamp trades that lag against the noise a shorter history buys.
	// (M used to be invented here as the clamp itself for every reservoir, so one that
	// had just been created claimed a full history.)
	uint m_clamp = uint(max(1.0, global_ubo.pt_restir_m_clamp));
	if (global_ubo.pt_restir == 3) m_clamp = uint(RESTIR_M_VC_CLAMP);
	vec2 val = unpackHalf2x16(packed.x);
	float stored_m = (isnan(val.y) || isinf(val.y)) ? 0.0 : max(val.y, 0.0);
	r.M = light_idx == RESTIR_INVALID_ID ? 0 : min(uint(stored_m + 0.5), m_clamp);
	r.W = val.x;
	if (isnan(r.W) || isinf(r.W) || r.y == RESTIR_INVALID_ID || r.y == RESTIR_EMPTY_ID) r.W = 0.0;
	r.w_sum = 0.0;
	r.y_pos = unpackHalf2x16(packed.y);
	r.p_hat = 0.0;
}

// Functions

uint
get_light_current_idx(uint index)
{
	// A sun sample left over from before pt_restir_sun_reservoir was switched off: the sun
	// is lit outside the reservoir now, so reusing it would count it twice.
	if (index == RESTIR_ENV_ID && global_ubo.pt_restir_sun_reservoir == 0)
		return RESTIR_INVALID_ID;

	if (index < global_ubo.num_static_lights || index == RESTIR_INVALID_ID || index == RESTIR_ENV_ID || index == RESTIR_EMPTY_ID)
	{
		return index;
	}
	else
	{
		uint light_id_curr = instance_buffer.mlight_prev_to_current[index - global_ubo.num_static_lights];
		if (light_id_curr != ~0u) return light_id_curr + global_ubo.num_static_lights;
		else
		{
			return RESTIR_INVALID_ID;
		}
	}
}


// The target function p_hat of a light at a surface: its unshadowed projected
// irradiance. Deliberately free of anything that changes from frame to frame (the
// light statistics below are not part of it): a reused sample is weighed as
// p_hat_now(y) * W_then, and W_then carries 1 / p_hat_then(y), so any noise in the
// target function turns into a ratio of two noisy numbers and a bias (measured
// +4.4% in lit areas with the statistics folded in here).
float
get_unshadowed_path_contrib(
	uint light_idx,
	vec3 position,
	vec3 normal,
	vec3 view_direction,
	float phong_exp,
	float phong_scale,
	float phong_weight,
	vec2 rng)
{
	// the sun's: less under the sky's clouds, as process_selected_light_restir shades it
	if (light_idx == RESTIR_ENV_ID) return get_unshadowed_env_path_contrib(normal, view_direction, phong_exp, phong_scale, phong_weight, rng)
		* q3_cloud_shadow(position);
	LightPolygon light = get_light_polygon(light_idx);

	float m = 0.0f;
	switch (uint(light.type))
	{
	case DYNLIGHT_POLYGON:
		m = projected_tri_area(light.positions, position, normal, view_direction, phong_exp, phong_scale, phong_weight);
		break;
	case DYNLIGHT_SPHERE:
		m = projected_sphere_area(light.positions, position, normal, view_direction, phong_exp, phong_scale, phong_weight);
		break;
	case DYNLIGHT_SPOT:
		m = projected_spotlight_area(light.positions, light.spot_emission_profile, position, normal, view_direction, phong_exp, phong_scale, phong_weight);
		break;
	case DYNLIGHT_WINDOW:
		m = window_light_mass(light, position, normal);
		break;
	}

	float light_lum = luminance(light.color);

	// Apply light style scaling.
	light_lum *= light.light_style_scale;

	if (light_lum < 0 && global_ubo.environment_type == ENVIRONMENT_DYNAMIC)
	{
		// Set limits on sky luminance to avoid oversampling the sky in shadowed areas, or undersampling at dusk and dawn.
		// Note: the log -> linear conversion of the cvars happens on the CPU, in main.c
		m *= clamp(sun_color_ubo.sky_luminance, global_ubo.pt_min_log_sky_luminance, global_ubo.pt_max_log_sky_luminance);
	}
	else
		m *= abs(light_lum); // abs because sky lights have negative color

	return m;
}

// The share of last frame's shadow rays towards this light, from this cluster and
// surface orientation, that got through - the pt_light_stats prior that sample_lights()
// in light_lists.h applies for plain RIS, floored at 0.1 the same way. 1 when there
// is no record. Used only to shape the fresh candidate draw (see
// get_direct_illumination_restir), never in the target function.
// `addr` is the drawn list entry's counts (light_stats_entry), ~0u for none.
float
restir_light_prior(uint addr)
{
	if (addr == ~0u)
		return 1.0;

	uint buffer_idx = (global_ubo.current_frame_idx + NUM_LIGHT_STATS_BUFFERS - 1) % NUM_LIGHT_STATS_BUFFERS;

	uint num_hits = light_stats_bufers[buffer_idx].stats[addr];
	uint num_misses = light_stats_bufers[buffer_idx].stats[addr + 1];
	uint num_total = num_hits + num_misses;

	return num_total > 0 ? max(float(num_hits) / float(num_total), 0.1) : 1.0;
}


void
process_selected_light_restir(
	uint light_idx,
	vec2 light_position,
	float weight,
	vec3 position,
	vec3 normal,
	vec3 geo_normal,
	int shadow_cull_mask,
	vec3 view_direction,
	vec3 base_reflectivity,
	float specular_factor,
	float roughness,
	int surface_medium,
	bool enable_caustics,
	float direct_specular_weight,
	float phong_exp,
	float phong_scale,
	float phong_weight,
	bool check_vis,
	uint cluster_idx,
	out vec3 diffuse,
	out vec3 specular,
	out float vis,
	out bool o_null_light)
{
	float polygonal_light_pdfw = 0;
	vec3 contrib_polygonal = vec3(0);
	vec3 L, pos_on_light_polygonal;
	bool polygonal_light_is_sky = false;
	bool is_sun = light_idx == RESTIR_ENV_ID;
	diffuse = vec3(0);
	specular = vec3(0);
	vis = 1.0;

	if (light_idx != RESTIR_ENV_ID)
	{
		LightPolygon light = get_light_polygon(light_idx);

		vec3 light_normal = vec3(0); // DYNLIGHT_WINDOW: its tint - see sample_lights

		switch (uint(light.type))
		{
		case DYNLIGHT_POLYGON:
			pos_on_light_polygonal = sample_projected_triangle(position, light.positions, light_position, light_normal, polygonal_light_pdfw);
			break;
		case DYNLIGHT_SPHERE:
			pos_on_light_polygonal = sample_projected_sphere(position, light.positions, light_position, light_normal, polygonal_light_pdfw);
			break;
		case DYNLIGHT_SPOT:
			pos_on_light_polygonal = sample_projected_spotlight(position, light.positions, light.spot_emission_profile, light_position, light_normal, polygonal_light_pdfw);
			break;
		case DYNLIGHT_WINDOW:
			pos_on_light_polygonal = sample_window_light(position, light, light_position, light_normal, polygonal_light_pdfw);
			break;
		}

		L = normalize(pos_on_light_polygonal - position);

		if (dot(L, geo_normal) <= 0)
			polygonal_light_pdfw = 0;

		if (polygonal_light_pdfw > 0) {
			float LdotNL = max(0, -dot(light_normal, L));
			float spotlight = sqrt(LdotNL);
			float inv_pdfw = 1.0 / polygonal_light_pdfw;

			if (uint(light.type) == DYNLIGHT_WINDOW)
			{
				contrib_polygonal = light.color * light_normal * light.light_style_scale;
			}
			else if (light.color.r >= 0)
			{
				// the texel under the point, as sample_lights (PER-TEXEL LIGHT); the
				// target function keeps the colour
				contrib_polygonal = light_texel_color(light_idx, light, pos_on_light_polygonal)
					* (inv_pdfw * spotlight * light.light_style_scale);
			}
			else
			{
				// less under the clouds, as sample_lights shades it (q3_sky.glsl)
				contrib_polygonal = env_map(L, true) * inv_pdfw * global_ubo.pt_env_scale * q3_cloud_sky_shadow(position);
				polygonal_light_is_sky = true;
			}
		}

	}
	else
	{
		vec2 disk = sample_disk(light_position);
		disk.xy *= global_ubo.sun_tan_half_angle;
		L = normalize(global_ubo.sun_direction + global_ubo.sun_tangent * disk.x + global_ubo.sun_bitangent * disk.y);
		polygonal_light_pdfw = global_ubo.sun_solid_angle;
		pos_on_light_polygonal = position + L * 10000;
		// sun_cone_gain: a sun smaller than its disc (Mars), physical_sky.c
		contrib_polygonal = env_map(L, false) * polygonal_light_pdfw * global_ubo.pt_env_scale * (1.0 + global_ubo.sun_cone_gain);
		// the sky's clouds passing between it and the sun, as get_sunlight
		contrib_polygonal *= q3_cloud_shadow(position);

		// Sun behind the geometric surface: none, as get_sunlight does (GNdotL <= 0) and
		// as the polygon-light branch above does. Only the bump-mapped shading normal was
		// tested here, so grazing sunlit surfaces took sun that plain RIS never gives them
		// - a flat excess over every sunlit surface, which spatial reuse then spread.
		if (dot(L, geo_normal) <= 0)
			contrib_polygonal = vec3(0);
	}

	// The clamp is relative to the cluster's light-list length. W = stride * sum(p_hat) /
	// p_hat(y), so with N similar lights an ordinary sample has W ~ N: a flat cap of 12
	// cut every sample in a cluster of more than 12 lights (to 12/N of its light) and made
	// ReSTIR darker than plain RIS - which has no clamp at all - wherever lights crowd
	// together, i.e. most of the rerelease maps (lists of ~128). Relative to N, the cap
	// only catches a sample pt_restir_max_w times less important than an average
	// candidate, the firefly case it was meant for; a one-light list keeps the old 12.
	float w_limit = global_ubo.pt_restir_max_w;
	if (cluster_idx != ~0u)
	{
		uint list_len = cluster_list_count(cluster_idx);
		w_limit *= float(max(list_len, 1u));
	}
	contrib_polygonal *= min(weight, w_limit);

	float spec_polygonal = phong(normal, L, view_direction, phong_exp) * phong_scale;

	float l_polygonal = luminance(abs(contrib_polygonal)) * mix(1, spec_polygonal, phong_weight);

	bool null_light = (l_polygonal == 0);
	o_null_light = null_light;

	Ray shadow_ray = get_shadow_ray(position - view_direction * 0.01, pos_on_light_polygonal, 0);

	if (light_idx != RESTIR_ENV_ID)
		shadow_cull_mask = light_shadow_mask(light_idx, shadow_cull_mask);
	if (check_vis) vis *= trace_shadow_ray(shadow_ray, null_light ? 0 : shadow_cull_mask);

	float photon_share = 0.0; // the part of this light's diffuse pt_caustics 2 carries (trace_caustic_ray)
#ifdef ENABLE_SHADOW_CAUSTICS
	// Only where the light is seen: contrib_polygonal reaches the result solely as
	// vis * contrib_polygonal (and under vis > 0), so the caustic ray of an occluded
	// or null light was traced for nothing.
	if (enable_caustics && vis > 0.0 && !null_light)
	{
		// the caustic from the light's centre (the sun's: its disc centre) - see caustic_light_anchor
		vec3 caustic_anchor = (light_idx == RESTIR_ENV_ID)
			? shadow_ray.origin + global_ubo.sun_direction * 10000.0
			: caustic_light_anchor(int(light_idx), pos_on_light_polygonal);
		contrib_polygonal *= trace_caustic_ray(shadow_ray, surface_medium, caustic_anchor,
			(light_idx == RESTIR_ENV_ID) ? -1 : int(light_idx), photon_share);
	}
#endif

	if (null_light)
	{
		vis = 0.0f;
		return;
	}

	vec3 radiance = vis * contrib_polygonal;

	if (direct_specular_weight > 0 && polygonal_light_is_sky && global_ubo.pt_specular_mis != 0)
	{
		// MIS with direct specular and indirect specular.
		// Only applied to sky lights, for two reasons:
		//  1) Non-sky lights are trimmed to match the light texture, and indirect rays don't see that;
		//  2) Non-sky lights are usually away from walls, so the direct sampling issue is not as pronounced.

		direct_specular_weight *= get_specular_sampled_lighting_weight(roughness,
			normal, -view_direction, L, polygonal_light_pdfw);
	}
	else if (direct_specular_weight > 0 && !is_sun && !polygonal_light_is_sky
		&& global_ubo.pt_light_mis != 0 && global_ubo.pt_specular_mis != 0
		&& int(light_idx) < global_ubo.num_static_lights
		&& uint(get_light_polygon(light_idx).type) == DYNLIGHT_POLYGON)
	{
		// pt_light_mis: ReSTIR DI only runs on the first surface. Same weight as
		// get_direct_illumination, so the bounce ray's share in indirect_lighting.rgen
		// completes it.
		direct_specular_weight *= get_polygon_light_mis_weight(roughness, normal, -view_direction, L,
			cluster_idx, get_light_polygon(light_idx).positions, length(pos_on_light_polygonal - position));
	}

	vec3 F = vec3(0);

	if (is_sun)
	{
		// The sun is shaded the way get_sunlight shades it for pt_restir 0, NOT like
		// a polygon light. direct_specular_weight is the hand-off of polygon-light
		// highlights to the indirect specular rays on smooth surfaces (roughness under
		// pt_direct_roughness_threshold), but those rays never pick up the sun, so
		// applying it here zeroed the sun's highlight on every glossy surface: tiled
		// and metal floors visibly lost their sheen whenever ReSTIR was switched on.
		// Same disk-widened lobe (sun_specular_times_NdotL, pt_sun_disk_lobe) and
		// pt_sun_specular switch as well.
		if (vis > 0 && global_ubo.pt_sun_specular > 0)
		{
			vec3 specular_brdf = sun_specular_times_NdotL(view_direction, normal, roughness,
				base_reflectivity, specular_factor, F);
			specular = radiance * specular_brdf;
		}
	}
	else if (vis > 0 && direct_specular_weight > 0)
	{
		vec3 specular_brdf = GGX_times_NdotL(view_direction, L,
			normal, roughness, base_reflectivity, 0.0, specular_factor, F);
		specular = radiance * specular_brdf * direct_specular_weight;
	}

	float NdotL = max(0, dot(normal, L));

	float diffuse_brdf = NdotL / M_PI;
	diffuse = radiance * diffuse_brdf * (vec3(1.0) - F) * (1.0 - photon_share);
}


/* Whether the point a reservoir chose on its light can see the shading point - the
   same point and shadow ray process_selected_light_restir traces. */
bool
restir_sample_visible(uint light_idx, vec2 light_position, vec3 position, vec3 view_direction, int shadow_cull_mask)
{
	vec3 pos_on_light;

	if (light_idx == RESTIR_ENV_ID)
	{
		vec2 disk = sample_disk(light_position) * global_ubo.sun_tan_half_angle;
		vec3 L = normalize(global_ubo.sun_direction + global_ubo.sun_tangent * disk.x + global_ubo.sun_bitangent * disk.y);
		pos_on_light = position + L * 10000;
	}
	else
	{
		LightPolygon light = get_light_polygon(light_idx);
		vec3 light_normal;
		float pdfw = 0;

		switch (uint(light.type))
		{
		case DYNLIGHT_POLYGON:
			pos_on_light = sample_projected_triangle(position, light.positions, light_position, light_normal, pdfw);
			break;
		case DYNLIGHT_SPHERE:
			pos_on_light = sample_projected_sphere(position, light.positions, light_position, light_normal, pdfw);
			break;
		case DYNLIGHT_SPOT:
			pos_on_light = sample_projected_spotlight(position, light.positions, light.spot_emission_profile, light_position, light_normal, pdfw);
			break;
		case DYNLIGHT_WINDOW:
			pos_on_light = sample_window_light(position, light, light_position, light_normal, pdfw);
			break;
		}

		if (!(pdfw > 0))
			return false;
	}

	Ray shadow_ray = get_shadow_ray(position - view_direction * 0.01, pos_on_light, 0);
	if (light_idx != RESTIR_ENV_ID)
		shadow_cull_mask = light_shadow_mask(light_idx, shadow_cull_mask);
	return trace_shadow_ray(shadow_ray, shadow_cull_mask) > 0;
}

void
get_direct_illumination_restir(
	vec3 position,
	vec3 normal,
	uint cluster_idx,
	vec3 view_direction,
	float phong_exp,
	float phong_scale,
	float phong_weight,
	int bounce,
	int shadow_cull_mask,
	bool initial_visibility,
	Reservoir prev_r,
	out Reservoir reservoir,
	out float dbg_w_fresh,
	out float dbg_W_fresh)
{
	dbg_w_fresh = 0.0;
	dbg_W_fresh = 0.0;

	init_reservoir(reservoir);

	if (cluster_idx == ~0u)
		return;

	vec3 contrib_polygonal = vec3(0);

	float rng, p_hat;

	// places in the cluster's list, its kept part and this frame's as one
	// (vertex_buffer.h cluster_list)
	const ClusterList cl = cluster_list(cluster_idx);
	uint list_start = 0;
	uint list_end = cl.count;

	// the static entries' counts, for the prior (light_lists.h's THE LIGHT
	// STATISTICS, ONE SLOT PER LIST ENTRY; the sun's place past the list has none)
	const uint list_base = 0;
	const uint stats_side = get_primary_direction(normal);
	uint stats_first, stats_count;
	const bool stats = global_ubo.pt_light_stats != 0 && light_stats_cluster(cluster_idx, stats_first, stats_count);

	rng = get_rng(RNG_NEE_LIGHT_SELECTION(bounce));


	// The sun is a candidate only with pt_restir_sun_reservoir 1; by default
	// direct_lighting_restir lights it separately, as plain RIS does - see that cvar for
	// the seams it caused along cluster lines.
	uint add_sun = (global_ubo.pt_restir_sun_reservoir != 0) && (global_ubo.sun_visible != 0) && ((cluster_idx == ~0u) || (light_buffer.sky_visibility[cluster_idx >> 5] & (1 << (cluster_idx & 31))) != 0) ? 1 : 0;

	uint sun_idx = add_sun > 0 ? list_end : -1;
	list_end += add_sun;
	float list_size = float(list_end - list_start);
	// At least one partition: an empty list (common once the sun stopped padding every
	// sky-visible cluster's list to one) gave partitions = 0, hence fpart = -1 and
	// stride 0, so the loop read the PREVIOUS cluster's last light sixteen times at zero
	// weight - 0/0 in update_reservoir, and a NaN rng that then refused the history too.
	float partitions = max(1.0, ceil(list_size / float(RESTIR_SAMPLING_M)));
	float inv_pdf = list_size;
	float rng_part = rng * partitions;
	float fpart = min(floor(rng_part), partitions - 1);

	list_start += int(fpart);
	int stride = int(partitions);
	rng = rng_part - floor(rng_part);

	// The candidates are one light from each of `partitions` consecutive strata (every
	// stride-th entry from a random phase), so each one stands for its stratum and
	// its RIS weight is p_hat * partitions - not p_hat * list_size / num_drawn, which
	// is the same thing only when the list length divides evenly. For a list of 17 the
	// two phases draw 9 and 8 candidates and list_size / num_drawn alternates between
	// 1.89 and 2.125 around the correct 2. W divides by M = num_drawn, so fold it in.
	uint num_drawn_expected = min(uint(RESTIR_SAMPLING_M), uint(ceil((list_size - fpart) / float(stride))));
	inv_pdf = float(stride) * float(max(num_drawn_expected, 1u));

	uint current_idx, current_light_idx;

	vec2 rng2 = vec2(
		get_rng(RNG_NEE_TRI_X(bounce)),
		get_rng(RNG_NEE_TRI_Y(bounce)));

	float samples = 1.;

	// Candidates actually DRAWN, which is not always RESTIR_SAMPLING_M: the loop
	// stops early once it walks off the end of a short light list. It has to be
	// counted here rather than taken from update_reservoir's own r.M, because that
	// one only counts candidates whose p_hat was > 0, and a drawn-but-zero
	// candidate is still a drawn candidate as far as the estimator is concerned.
	uint num_drawn = 0;

	// Two-stage RIS. The fresh draw resamples with the target p_hat * prior, where
	// the prior is the per-cluster share of shadow rays towards each light that got
	// through last frame (pt_light_stats, as plain RIS uses). Without it most fresh
	// candidates in a room lit through a doorway are lights behind the wall; each one
	// that wins the merge shades black and costs the history its weight. The
	// reservoir is then re-expressed for the pure target p_hat before it meets the
	// history: W' = w_sum / (p_hat'(y) M) is an unbiased contribution weight for y,
	// and p_hat(y) W' M is its weight as a candidate under p_hat. The prior is thus
	// consumed within the frame and never appears in a ratio across frames.
	float sel_p_hat_pure = 0.0;

	// PINNED LIGHTS (light_lists.h light_pins): candidates every frame, so the
	// stratum passes over them (a drawn one still counts as drawn)
	const uvec4 pins = light_pins(cluster_idx);

#pragma unroll
	for (uint i = 0, n_idx = list_start; i < RESTIR_SAMPLING_M; i++, n_idx += stride)
	{
		if (n_idx >= list_end)
			break;

		++num_drawn;

		current_light_idx = n_idx != sun_idx ? cluster_list_light(cl, n_idx) : RESTIR_ENV_ID;

		if (current_light_idx == ~0u || light_is_pinned(pins, current_light_idx)) continue;

		p_hat = get_unshadowed_path_contrib(current_light_idx, position, normal, view_direction, phong_exp, phong_scale, phong_weight, rng2);
		uint stats_addr = stats && current_light_idx < global_ubo.num_static_lights
			? light_stats_entry(stats_first, stats_count, n_idx - list_base, stats_side) : ~0u;
		float p_prop = p_hat * restir_light_prior(stats_addr);
		if (p_prop > 0 && update_reservoir(current_light_idx, p_prop * inv_pdf, rng2, p_prop, rng, reservoir))
			sel_p_hat_pure = p_hat;
	}

	// The pins themselves. A stratum candidate's weight is p x stride x M (inv_pdf),
	// standing for its stratum; a pin stands for itself, p x M. W below divides by
	// M = num_drawn, the same count num_drawn_expected is. Model lights have no
	// shadow statistics, so the prior is 1. Written out, not looped: a vector
	// indexed in a loop goes to local memory on NVIDIA.
	if (pins.x != ~0u)
	{
		const float pin_inv_pdf = float(max(num_drawn_expected, 1u));
		p_hat = get_unshadowed_path_contrib(pins.x, position, normal, view_direction, phong_exp, phong_scale, phong_weight, rng2);
		if (p_hat > 0 && update_reservoir(pins.x, p_hat * pin_inv_pdf, rng2, p_hat, rng, reservoir))
			sel_p_hat_pure = p_hat;
		if (pins.y != ~0u)
		{
			p_hat = get_unshadowed_path_contrib(pins.y, position, normal, view_direction, phong_exp, phong_scale, phong_weight, rng2);
			if (p_hat > 0 && update_reservoir(pins.y, p_hat * pin_inv_pdf, rng2, p_hat, rng, reservoir))
				sel_p_hat_pure = p_hat;
		}
		if (pins.z != ~0u)
		{
			p_hat = get_unshadowed_path_contrib(pins.z, position, normal, view_direction, phong_exp, phong_scale, phong_weight, rng2);
			if (p_hat > 0 && update_reservoir(pins.z, p_hat * pin_inv_pdf, rng2, p_hat, rng, reservoir))
				sel_p_hat_pure = p_hat;
		}
		if (pins.w != ~0u)
		{
			p_hat = get_unshadowed_path_contrib(pins.w, position, normal, view_direction, phong_exp, phong_scale, phong_weight, rng2);
			if (p_hat > 0 && update_reservoir(pins.w, p_hat * pin_inv_pdf, rng2, p_hat, rng, reservoir))
				sel_p_hat_pure = p_hat;
		}
	}

	if (reservoir.p_hat > 0.0 && sel_p_hat_pure > 0.0)
	{
		float m_fresh = float(max(num_drawn, 1u));
		float W_prop = reservoir.w_sum / (reservoir.p_hat * m_fresh);
		reservoir.p_hat = sel_p_hat_pure;
		reservoir.w_sum = sel_p_hat_pure * W_prop * m_fresh;
	}

	// RIS is unbiased only when W divides by the number of candidates DRAWN. This
	// used to be a flat RESTIR_SAMPLING_M, which is correct only while the light
	// list is at least that long.
	//
	// On a sparse list it silently threw the light away. Worked through for an
	// outdoor cluster on a rerelease map, where the list is effectively just the
	// sun, so list_size == 1:
	//
	//     partitions = ceil(1/16) = 1, stride = 1  -> the loop draws ONE candidate
	//     w_sum      = p_hat * inv_pdf, inv_pdf = list_size = 1  -> w_sum = p_hat
	//     W          = p_hat / (p_hat * 16)        =  0.0625
	//
	// i.e. the sun kept 6.25% of its energy, and the shortfall is list_size/16 for
	// any list shorter than 16. That is why mgu1m1 rendered flat and shadowless
	// with ReSTIR on and correct with it off, while base1 - whose clusters carry
	// its sky area lights plus interior lights, so list_size >= 16 - looked fine
	// either way. It is also why pt_restir_max_w had no effect: W was five orders
	// of magnitude BELOW the clamp, not above it.
	reservoir.M = max(num_drawn, 1u);

	// Diagnostics for pt_restir 24 / 25: the fresh-candidate reservoir before any reuse.
	// Gated on the debug range so this costs nothing during play - pt_restir is a uniform,
	// so the branch is wavefront-uniform and the two values stay dead.
	if (global_ubo.pt_restir >= 10)
	{
		dbg_w_fresh = reservoir.w_sum;
		dbg_W_fresh = reservoir.p_hat > 0.0
			? reservoir.w_sum / (reservoir.p_hat * float(reservoir.M))
			: 0.0;
	}

	// Initial visibility (RTXDI's enableInitialVisibility). The fresh sample has to be
	// shadow-tested BEFORE it meets the history, not only after. Otherwise a shadowed
	// candidate enters the merge at full weight, rarely wins against a long visible
	// history, and its share of the weight is credited to that history's light: a pixel
	// that sees light A while B is behind a wall ends up lit as if both reached it.
	// Measured +21.6% on base2 against plain RIS with 32 frames of history, +0.2% with
	// one. A shadowed fresh sample now brings zero weight but keeps its M - "this many
	// candidates were tried and found nothing".
	if (initial_visibility && reservoir.y != RESTIR_INVALID_ID && reservoir.w_sum > 0
		&& !restir_sample_visible(reservoir.y, reservoir.y_pos, position, view_direction, shadow_cull_mask))
	{
		reservoir.y = RESTIR_INVALID_ID;
		reservoir.w_sum = 0.0;
		reservoir.p_hat = 0.0;
	}

	//Combine with temporal
	//
	// A history whose sample was shadowed (stored W == 0) still COUNTS: its M says
	// "this many samples were tried here and found nothing", and dropping it keeps only
	// the lucky, unshadowed histories. That was a measured +20% on q2dm1's sunlight
	// against plain RIS - partly occluded light came out as if unoccluded.
	if (prev_r.y != RESTIR_INVALID_ID && prev_r.M > 0)
	{
		if (prev_r.y != RESTIR_EMPTY_ID && prev_r.W > 0.0 && prev_r.p_hat > 0)
		{
			update_reservoir(prev_r.y, prev_r.p_hat * prev_r.W * prev_r.M, prev_r.y_pos, prev_r.p_hat, rng, reservoir);
			reservoir.M += prev_r.M - 1;
		}
		else
			reservoir.M += prev_r.M;
	}

	reservoir.W = reservoir.w_sum / (reservoir.p_hat * reservoir.M);
	if (isnan(reservoir.W) || isinf(reservoir.W)) reservoir.W = 0.0;
}



// ========================================================================== //
// Pairwise MIS for spatial reuse.
//
// The legacy combine streams a neighbour with weight  p_hat * W * M  and then
// does  M += neighbour.M - 1,  normalising at the end with  W = w_sum / (p_hat * M).
// Those M terms are a stand-in for MIS weights, and they are only correct when every
// neighbour's sample could have been drawn at this pixel with the same probability.
// At a shadow or geometry boundary that is false: neighbours whose sample contributes
// nothing here still inflate M, so W is divided by a count the numerator never got
// weight from, and the estimate loses energy. That is the sun visibly fading in as
// reuse accumulates.
//
// Pairwise MIS replaces the counts with a balance heuristic evaluated between each
// neighbour's domain and this pixel's domain, so a neighbour that could not have
// produced the sample contributes ~0 weight instead of diluting the average. The
// weights sum to one by construction, so the final estimate normalises as
// W = w_sum / p_hat with no division by M at all.
//
// Reference: Bitterli et al. 2020, and RTXDI's RTXDI_StreamNeighborWithPairwiseMIS /
// RTXDI_StreamCanonicalWithPairwiseStep.
// ========================================================================== //

// The shading parameters get_unshadowed_path_contrib needs, for one pixel.
struct RestirSurface
{
	vec3  position;
	vec3  normal;
	vec3  view_direction;
	float phong_exp;
	float phong_scale;
	float phong_weight;
};

// Rebuild a neighbour's shading parameters from the previous frame's G-buffer.
//
// NOTE on position: the neighbour's own world position is not available. The
// G-buffer has no history copy of PT_SHADING_POSITION, and reconstructing it from
// PT_VIEW_DEPTH_B needs an inverse of V_prev the UBO does not carry plus the field
// packing inverse, both of which are easy to get subtly wrong. This uses the centre
// pixel's position instead, keeping the neighbour's own normal and BRDF.
//
// That is an approximation of the MIS weight, not of the estimator. MIS weights only
// have to sum to one across strategies for the result to stay unbiased - the balance
// heuristic is merely the lowest-variance choice among the valid ones. So this costs
// a little variance at grazing geometry and nothing in correctness. The neighbour is
// already required to be within 10% depth and ~25 degrees of normal, so over a few
// pixels the position error is small next to the distance to the light anyway.
//
// Upgrade path if it ever matters: add invV_prev to the UBO, unproject
// PT_VIEW_DEPTH_B through projection_screen_to_view(.., true), and pass the real
// position here. Nothing else in this file changes.
RestirSurface
load_neighbour_surface(ivec2 pos, vec3 centre_position, vec3 view_direction)
{
	RestirSurface s;
	s.position       = centre_position;
	s.view_direction = view_direction;
	s.normal         = decode_normal(texelFetch(TEX_PT_NORMAL_B, pos, 0).x);

	vec2 metal_rough = texelFetch(TEX_PT_METALLIC_B, pos, 0).xy;
	vec4 base_color  = texelFetch(TEX_PT_BASE_COLOR_B, pos, 0);

	float alpha    = square(metal_rough.y);
	s.phong_exp    = RoughnessSquareToSpecPower(alpha);
	s.phong_scale  = min(100, 1 / (M_PI * square(alpha)));

	vec3 albedo, base_reflectivity;
	get_reflectivity(base_color.rgb, metal_rough.x, albedo, base_reflectivity);
	s.phong_weight = clamp(base_color.a * luminance(base_reflectivity)
		/ (luminance(base_reflectivity) + luminance(albedo)), 0, 0.9);

	return s;
}

float
eval_target_at(uint light_idx, vec2 light_pos, RestirSurface s)
{
	if (light_idx == RESTIR_INVALID_ID || light_idx == RESTIR_EMPTY_ID) return 0.0;
	return get_unshadowed_path_contrib(light_idx, s.position, s.normal, s.view_direction,
		s.phong_exp, s.phong_scale, s.phong_weight, light_pos);
}

// Balance heuristic between two domains, each weighted by how many samples it stands for.
// Returns the share of the weight that belongs to the "this" domain.
float
pairwise_mis_weight(float w_this, float w_other, float m_this, float m_other)
{
	float denom = m_this * w_this + m_other * w_other;
	return denom > 0.0 ? (m_this * w_this) / denom : 0.0;
}

#endif  /*_RESTIR_H_*/