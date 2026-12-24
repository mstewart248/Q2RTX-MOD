/*
Copyright (C) 2018 Christoph Schied
Copyright (C) 2019, NVIDIA CORPORATION. All rights reserved.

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

#ifndef  _GLOBAL_UBO_H_
#define  _GLOBAL_UBO_H_

#include "constants.h"
#include "shader_structs.h"

#define GLOBAL_UBO_BINDING_IDX               0
#define GLOBAL_INSTANCE_BUFFER_BINDING_IDX   1


#define UBO_CVAR_DO(name, default_value) GLOBAL_UBO_VAR_LIST_DO(float, name)

// The variables listed in UBO_CVAR_LIST are registered as console variables and copied directly into the UBO.
// See main.c for the implementation of that.

// Variables that have "_lf", "_hf" or "_spec" suffix apply to the low-frequency, high-frequency or specular lighting channels, respectively.

#define UBO_CVAR_LIST \
	UBO_CVAR_DO(flt_antilag_hf, 1) /* A-SVGF anti-lag filter strength, [0..inf) */ \
	UBO_CVAR_DO(flt_antilag_lf, 0.2) \
	UBO_CVAR_DO(flt_antilag_spec, 2) \
	UBO_CVAR_DO(flt_antilag_spec_motion, 0.004) /* scaler for motion vector scaled specular anti-blur adjustment */ \
	UBO_CVAR_DO(flt_atrous_depth, 0.5) /* wavelet fitler sensitivity to depth, [0..inf) */ \
	UBO_CVAR_DO(flt_atrous_deflicker_lf, 2) /* max brightness difference between adjacent pixels in the LF channel, (0..inf) */ \
	UBO_CVAR_DO(flt_atrous_hf, 4) /* number of a-trous wavelet filter iterations on the LF channel, [0..4] */ \
	UBO_CVAR_DO(flt_atrous_lf, 4) \
	UBO_CVAR_DO(flt_atrous_spec, 3) \
	UBO_CVAR_DO(flt_atrous_lum_hf, 16) /* wavelet filter sensitivity to luminance, [0..inf) */ \
	UBO_CVAR_DO(flt_atrous_normal_hf, 64) /* wavelet filter sensitivity to normals, [0..inf) */ \
	UBO_CVAR_DO(flt_atrous_normal_lf, 8) \
	UBO_CVAR_DO(flt_atrous_normal_spec, 1) \
	UBO_CVAR_DO(flt_enable, 1) /* switch for the entire SVGF reconstruction, 0 or 1 */ \
	UBO_CVAR_DO(flt_fixed_albedo, 0) /* if nonzero, replaces surface albedo with that value after filtering */ \
	UBO_CVAR_DO(flt_grad_weapon, 0.25) /* gradient scale for the first person weapon, [0..1] */ \
	UBO_CVAR_DO(flt_min_alpha_color_hf, 0.02) /* minimum weight for the new frame data, color channel, (0..1] */ \
	UBO_CVAR_DO(flt_min_alpha_color_lf, 0.01) \
	UBO_CVAR_DO(flt_min_alpha_color_spec, 0.01) \
	UBO_CVAR_DO(flt_min_alpha_moments_hf, 0.01) /* minimum weight for the new frame data, moments channel, (0..1] */  \
	UBO_CVAR_DO(flt_scale_hf, 1) /* overall per-channel output scale, [0..inf) */ \
	UBO_CVAR_DO(flt_scale_lf, 1) \
	UBO_CVAR_DO(flt_scale_overlay, 1.0) /* scale for transparent and emissive objects visible with primary rays */ \
	UBO_CVAR_DO(flt_scale_spec, 1) \
	UBO_CVAR_DO(flt_show_gradients, 0) /* switch for showing the gradient values as overlay image, 0 or 1 */ \
	UBO_CVAR_DO(flt_taa, 2) /* temporal anti-aliasing mode: 0 = off, 1 = regular TAA, 2 = temporal upscale */ \
	UBO_CVAR_DO(flt_taa_anti_sparkle, 0.25) /* strength of the anti-sparkle filter of TAA, [0..1] */ \
	UBO_CVAR_DO(flt_taa_variance, 1.0) /* temporal AA variance window scale, 0 means disable NCC, [0..inf) */ \
	UBO_CVAR_DO(flt_taa_history_weight, 0.95) /* temporal AA weight of the history sample, [0..1) */ \
	UBO_CVAR_DO(flt_temporal_hf, 1) /* temporal filter strength, [0..1] */ \
	UBO_CVAR_DO(flt_temporal_lf, 1) \
	UBO_CVAR_DO(flt_temporal_spec, 1) \
	UBO_CVAR_DO(pt_aperture, 2.0) /* aperture size for the Depth of Field effect, in world units */ \
	UBO_CVAR_DO(pt_aperture_angle, 0) /* rotation of the polygonal aperture, [0..1] */ \
	UBO_CVAR_DO(pt_aperture_type, 0) /* number of aperture polygon edges, circular if less than 3 */ \
	UBO_CVAR_DO(pt_beam_softness, 1.0) /* beam softness */ \
	UBO_CVAR_DO(pt_bump_scale, 1.0) /* scale for normal maps [0..1] */ \
	UBO_CVAR_DO(pt_cameras, 1) /* switch for security cameras, 0 or 1 */ \
	UBO_CVAR_DO(pt_direct_polygon_lights, 1) /* switch for direct lighting from local polygon lights, 0 or 1 */ \
	UBO_CVAR_DO(pt_direct_roughness_threshold, 0.18) /* roughness value where the path tracer switches direct light specular sampling from NDF based to light based, [0..1] */ \
	UBO_CVAR_DO(pt_direct_dyn_lights, 1) /* switch for direct lighting from local sphere lights, 0 or 1 */ \
	UBO_CVAR_DO(pt_direct_sun_light, 1) /* switch for direct lighting from the sun, 0 or 1 */ \
	UBO_CVAR_DO(pt_explosion_brightness, 4.0) /* brightness factor for explosions */ \
	UBO_CVAR_DO(pt_fake_roughness_threshold, 0.20) /* roughness value where the path tracer starts switching indirect light specular sampling from NDF based to SH based, [0..1] */ \
	UBO_CVAR_DO(pt_focus, 200) /* focal distance for the Depth of Field effect, in world units */ \
	UBO_CVAR_DO(pt_fog_brightness, 0.01) /* global multiplier for the color of fog volumes */ \
	UBO_CVAR_DO(pt_indirect_polygon_lights, 1) /* switch for bounce lighting from local polygon lights, 0 or 1 */ \
	UBO_CVAR_DO(pt_indirect_dyn_lights, 1) /* switch for bounce lighting from local sphere lights, 0 or 1 */ \
	UBO_CVAR_DO(pt_light_stats, 1) /* switch for statistical light PDF correction, 0 or 1 */ \
	UBO_CVAR_DO(pt_max_log_sky_luminance, -3) /* maximum sky luminance, log2 scale, used for polygon light selection, (-inf..inf) */ \
	UBO_CVAR_DO(pt_min_log_sky_luminance, -10) /* minimum sky luminance, log2 scale, used for polygon light selection, (-inf..inf) */ \
	UBO_CVAR_DO(pt_metallic_override, -1) /* overrides metallic parameter of all materials if non-negative, [0..1] */ \
	UBO_CVAR_DO(pt_ndf_trim, 1) /* trim factor for GGX NDF sampling (0..1]. Below 1 it drops the lobe's tail without reweighting, so reflections lose energy. Was 0.9 (upstream A-SVGF stabilization); 1 since 2026-10-24, as photo mode already used. */ \
	UBO_CVAR_DO(pt_num_bounce_rays, 1) /* number of bounce rays, valid values are 0 (disabled), 0.5 (half-res diffuse), 1 (full-res diffuse + specular), 2 to 8 (that many bounces; every bounce after the first follows the material it hits - pt_bounce_brdf - is light sampled with pt_bounce_nee, and from the third on Russian-rouletted with pt_bounce_rr) */ \
	UBO_CVAR_DO(pt_particle_softness, 0.7) /* particle softness */ \
	UBO_CVAR_DO(pt_particle_brightness, 100) /* particle brightness */ \
	UBO_CVAR_DO(pt_reflect_refract, 2) /* number of reflection or refraction bounces: 0, 1 or 2 */ \
	UBO_CVAR_DO(pt_restir, 0) /* ReSTIR DI for the first surface, 0 or 1. Off: measured 2026-10-03 to cut per-frame noise by only 1-7% over plain RIS while freezing each pixel sample for its history length, which DLSS-RR renders as stable mottling in dark areas - see the verdict at the top of restir.h */ \
	UBO_CVAR_DO(pt_restir_spatial, 0) /* ReSTIR spatial samples; 0 = temporal-only, the right setting under DLSS-RR */ \
	UBO_CVAR_DO(pt_restir_max_w, 12.0) /* ReSTIR weight clamp, as a multiple of the cluster's light-list length (a typical W): a flat 12 darkened every cluster of more than 12 lights */ \
	UBO_CVAR_DO(pt_restir_permutation, 1) /* ReSTIR permutation sampling, 0 or 1 */ \
	UBO_CVAR_DO(pt_restir_pairwise, 0) /* ReSTIR spatial reuse weighting: 0 legacy count-weighted sum, 1 pairwise MIS */ \
	UBO_CVAR_DO(pt_restir_boiling, 0) /* ReSTIR boiling filter threshold as a multiple of the local mean, 0 disables */ \
	UBO_CVAR_DO(pt_restir_m_clamp, 8) /* ReSTIR temporal history length: how many samples a reused reservoir claims to carry. 32 was hard-coded; lower trades noise for less lag and streaking. Default 32 -> 8 (Matt, 2026-11-18, q3dm17's brightness-1000 placed lamps: the floor boiled with pt_restir 1; pt_restir 0 calmed it but lost shadow detail; 8 "fixed it and didn't kill the shadows"). A pixel holds its sample a quarter as long, so DLSS-RR no longer renders the held samples as mottling. Not archived, so the default is what sticks */ \
	UBO_CVAR_DO(pt_restir_debug, 0) /* ReSTIR debug view, same numbering the pt_restir 10..26 views used, 0 disables */ \
	UBO_CVAR_DO(pt_glass_secondary_stochastic, 0) /* secondary glass Fresnel (thick glass, pt_thick_glass 2): 0 most-probable path, 1 importance sampled, 2 clamped like reference mode, 3 most-probable path with the back-face reflection it drops folded into the front reflection. 1 is noisy under DLSS-RR and cannot be denoised: each pixel shows one of two different scenes (the world behind the pane, or the room reflected off its back face) and RR's depth/normal/albedo/motion guides flip with it. 3 keeps 0's stable path and adds the ghost's light, Fb/(1+Fb) of what enters, to the reflection field - a thick pane reflects ~2x a thin one - losing only the few-unit offset of the double image. Denoised modes only; photo mode still traces the ghost */ \
	UBO_CVAR_DO(pt_roughness_override, -1) /* overrides roughness of all materials if non-negative, [0..1] */ \
	UBO_CVAR_DO(pt_specular_anti_flicker, 0) /* fade factor for rough reflections of surfaces far away, [0..inf): divides traced indirect specular by hit distance * roughness * this / 100. Upstream default 2, an A-SVGF hack that only touched surfaces below roughness 0.3 (fake SH specular replaced the rest). With DLSS-RR every surface traces real specular (pt_dlss_indirect_spec), so it dimmed all rough bounce light in big rooms - 0 since 2026-10-24, as photo mode already used. */ \
	UBO_CVAR_DO(pt_specular_mis, 1) /* enables the use of MIS between specular direct lighting and BRDF specular rays */ \
	UBO_CVAR_DO(pt_show_sky, 0) /* switch for showing the sky polygons, 0 or 1 */ \
	UBO_CVAR_DO(pt_sun_bounce_range, 2000) /* range limiter for indirect lighting from the sun, helps reduce noise, (0..inf) */ \
	UBO_CVAR_DO(pt_sun_specular, 1.0) /* scale for the direct specular reflection of the sun */ \
	UBO_CVAR_DO(pt_texture_lod_bias, 0) /* LOD bias for textures, (-inf..inf) */ \
	UBO_CVAR_DO(pt_toksvig, 1) /* intensity of Toksvig roughness correction, [0..inf) */ \
	UBO_CVAR_DO(pt_thick_glass, 0) /* switch for thick glass refraction: 0 (disabled), 1 (reference mode only), 2 (real-time mode) */ \
	UBO_CVAR_DO(pt_dlss, 0) \
	UBO_CVAR_DO(pt_dlssdn, 0) \
	UBO_CVAR_DO(pt_dlss_spec_hitdist, 1) /* feed DLSS-RR a real specular hit distance on opaque surfaces (RR guide 3.4.9); 0 restores the old constant 0 */ \
	UBO_CVAR_DO(pt_dlss_mirror_guides, 1) /* chrome models (the viewer weapon) hand DLSS-RR the mirror's own normal/albedo/roughness instead of the reflected surface's; 0 restores the old behaviour */ \
	UBO_CVAR_DO(pt_dlss_linear_z, 1) /* DLSS depth is view-space Z (matches the motion vectors, RR guide 3.4.7); 0 restores radial distance */ \
	UBO_CVAR_DO(pt_dlss_sky_mv_jitter, 1) /* anchor sky/reflected-sky motion vectors at the jittered sample position like geometry; 0 restores the pixel-centre anchor */ \
	UBO_CVAR_DO(pt_dlss_sky_reflect_mv, 1) /* sky seen in a first-bounce REFLECTION: build its motion vector from the direction the sky APPEARS to come from in a flat mirror, projected through this frame's and last frame's camera. 0 = the old vector, which projected the reflected ray's own direction against the pixel position - half a screen of motion with a still camera, which DLSS-RR followed into streaks "stretched to a point" across water reflecting the sky (mgu5m1). */ \
	UBO_CVAR_DO(pt_scroll_mv, 1) /* scrolling textures (SURF_FLOWING, the rerelease N64 scroll flags) on opaque faces get a motion vector that follows the TEXTURE across the static face, so DLSS/TAA/A-SVGF reproject the texel the pixel shows rather than a geometry point the picture has slid off. Without it the vector is zero and every frame looks like a new texture under a still pixel: history is rejected and the surface reads as noise (the q64 conveyor belts). Lighting fixed to the face (a shadow edge across the belt) is then dragged along with the texture slightly; 0 restores geometry-only vectors */ \
	UBO_CVAR_DO(pt_dlss_mv_bounce_guard, 1) /* only build the "apparent position" reflection/refraction motion vector while the path is still first-order, and reject a projection that blows up; 0 restores the old unguarded behaviour that put Inf into PT_MOTION at pt_reflect_refract > 1 */ \
	UBO_CVAR_DO(pt_dlss_guide_field, 0) /* split-field glass/water: which layer the DLSS guides describe. Default 0 since 2026-10-03 (was 3; it is archived now, so a changed value survives a relaunch). 0 refraction (base surface), 1 whichever layer is brighter (what the classic checkerboard interleave does - a per-pixel compare of two NOISY luminances, so the guides flip pixel to pixel and frame to frame and RR answers by blurring), 2 reflection, 3 reflection on GLASS only - water and slime keep the refraction, 4 Fresnel-weighted: geometry follows whichever layer the split's F says dominates (smooth, noise-free, one coherent region edge per pane) while the diffuse and specular albedo RR demodulates by are MIXED by F so the round-trip matches a pixel that really holds F*reflection + (1-F)*refraction, 5 mirror guides on the SPLITTING surface - the primary guides describe the pane itself and the reflection rides entirely in the specular channels, which is the split DLSS-RR documents for a mirror and the only mode that hands RR the REFLECTOR roughness (every other mode hands it the roughness of whatever the ray landed on, and that is what sizes RR specular filter and blurs the reflection). Suits water and glossy floors; a clear window is better served by 0, so prefer dlss_guide_field in the material over one global answer */ \
	UBO_CVAR_DO(pt_dlss_guide_motion, 0) /* which field supplies the PRIMARY motion vector and depth on a split pixel, independently of pt_dlss_guide_field. 0 follow the guide field (old behaviour). 1 refraction - the see-through base surface, which is what most of a window pixel actually is; stops the reflected character's mirrored motion being stamped on the background seen through the glass, which is what makes scenery behind a window bob with the player under guide field 2/3. 2 reflection. The reflection keeps its own vector either way, through pInMotionVectorsReflections. */ \
	UBO_CVAR_DO(pt_dlss_guide_mirror_roughness, 0.0) /* pt_dlss_guide_field 5 only: the roughness handed to DLSS-RR for the splitting surface. The reflection traced for glass and water is a PERFECT mirror - reflect(), no GGX lobe, no roughness sampling anywhere in that path - so the honest answer is 0, and 0 is what tells RR to keep the reflection sharp. It must not be the material roughness: get_material defaults that to 1 when a material has no roughness map, which every BSP-surface-flag glass pane lacks, and 1 asks RR for its widest specular filter. Raise slightly for normal-mapped (bumpy) glass if the reflection reads too hard, [0..1] */ \
	UBO_CVAR_DO(pt_dlss_guide_fresnel, 0.5) /* pt_dlss_guide_field 4 only: the Fresnel weight at or above which the GEOMETRIC guides (depth, normal, motion, roughness) follow the reflection rather than the refraction. 0.5 is the physical crossover - the reflection is more than half the pixel. Lower hands the reflection the geometry over more of the pane, which keeps it sharper at the cost of describing the view through the glass less well; the albedo mix is unaffected either way, [0..1] */ \
	UBO_CVAR_DO(pt_dlss_blood_guides, 1) /* translucent blood splats (pt_blood_splat_alpha < 1) under split fields: 1 = the DLSS-RR guides follow the splat's own ALPHA - geometry (depth, normal, motion, roughness) from the blood where alpha >= 0.5 and from the floor under it below that, diffuse/specular albedo mixed by alpha, the blood's own roughness. 0 = pt_dlss_guide_field decides, which at 0 hands RR the floor for every translucent splat pixel, so a 0.99-alpha splat was filtered as a rough floor and its wet highlight smeared into it at grazing angles */ \
	UBO_CVAR_DO(pt_water_density, 0.5) /* scale for light extinction in water and other media, [0..inf) */ \
	UBO_CVAR_DO(tm_debug, 0) /* switch to show the histogram (1) or tonemapping curve (2) */ \
	UBO_CVAR_DO(tm_dyn_range_stops, 7.0) /* Effective display dynamic range in linear stops = log2((max+refl)/(darkest+refl)) (eqn. 6), (-inf..0) */ \
	UBO_CVAR_DO(tm_enable, 1) /* switch for tone mapping, 0 or 1 */ \
	UBO_CVAR_DO(tm_exposure_bias, -1.0) /* exposure bias, log-2 scale */ \
	UBO_CVAR_DO(tm_exposure_speed_down, 1) /* speed of exponential eye adaptation when scene gets darker, 0 means instant */ \
	UBO_CVAR_DO(tm_exposure_speed_up, 2) /* speed of exponential eye adaptation when scene gets brighter, 0 means instant */ \
	UBO_CVAR_DO(tm_blend_scale_border, 1) /* scale factor for full screen blend intensity, at screen border */ \
	UBO_CVAR_DO(tm_blend_scale_center, 0) /* scale factor for full screen blend intensity, at screen center */ \
	UBO_CVAR_DO(tm_blend_scale_fade_exp, 4) /* exponent used to interpolate between "border" and "center" factors */ \
	UBO_CVAR_DO(tm_blend_distance_factor, 1.2) /* scale for the distance from the screen center when computing full screen blend intensity */ \
	UBO_CVAR_DO(tm_blend_max_alpha, 0.2) /* maximum opacity for full screen blend effects */ \
	UBO_CVAR_DO(tm_high_percentile, 90) /* high percentile for computing histogram average, (0..100] */ \
	UBO_CVAR_DO(tm_knee_start, 0.6) /* where to switch from a linear to a rational function ramp in the post-tonemapping process, (0..1)  */ \
	UBO_CVAR_DO(tm_low_percentile, 70) /* low percentile for computing histogram average, [0..100) */ \
	UBO_CVAR_DO(tm_max_luminance, 1.0) /* auto-exposure maximum luminance, (0..inf) */ \
	UBO_CVAR_DO(tm_min_luminance, 0.0002) /* auto-exposure minimum luminance, (0..inf) */ \
	UBO_CVAR_DO(tm_noise_blend, 0.5) /* Amount to blend noise values between autoexposed and flat image [0..1] */ \
	UBO_CVAR_DO(tm_noise_stops, -12) /* Absolute noise level in photographic stops, (-inf..inf) */ \
	UBO_CVAR_DO(tm_reinhard, 0.5) /* blend factor between adaptive curve tonemapper (0) and Reinhard curve (1) */ \
	UBO_CVAR_DO(tm_slope_blur_sigma, 12.0) /* sigma for Gaussian blur of tone curve slopes, (0..inf) */ \
	UBO_CVAR_DO(tm_white_point, 10.0) /* how bright colors can be before they become white, (0..inf) */ \
	UBO_CVAR_DO(tm_hdr_peak_nits, 0) /* HDR: the screen's peak brightness, nits; 0 = what the screen reports (vid_hdr_display_peak, 1000 if it reports none - the CPU resolves it before the UBO). tm_hdr_mode 1: only highlights reach it. tm_hdr_mode 0: SDR white is mapped here (the whole picture scales with it) */ \
	UBO_CVAR_DO(tm_hdr_saturation_scale, 100) /* HDR mode saturation adjustment, percentage [0..200], with 0% -> desaturated, 100% -> normal, 200% -> oversaturated */ \
	UBO_CVAR_DO(ui_hdr_nits, 300) /* HDR mode UI (stretch pic) brightness in nits */ \
	/* Appended LAST on purpose: a new cvar inserted mid-list shifts every cvar after it in */ \
	/* the shaders' view, and if the exe and .spv ever go out of sync (a failed link) that */ \
	/* silently corrupts the tm_* tone-mapping values. Appending keeps that blast radius 0. */ \
	UBO_CVAR_DO(pt_rr_white_noise, 0) /* hashed white noise instead of the tiled blue-noise texture, per DLSS-RR guide 3.5; 0 keeps the blue noise */ \
	UBO_CVAR_DO(pt_fog_light_scale, 1.5) /* (1.5 = Matt's, 2026-11-20) brightness of local lights scattered in map fog (cl_fog 2) */ \
	UBO_CVAR_DO(pt_fog_scale_skybox, 0.01) /* (default = Matt's, 2026-11-20; was 1.0 - must match mapfog.c) FOG KNOB "sky light": brightness of the SKY's own ambient light scattered in the fog - a map's skybox, or the physical sky when pt_fog_sky_sun_only is 0 (accurate). The sun's shafts are pt_fog_scale_sun */ \
	UBO_CVAR_DO(pt_fog_light_knee, 2.0) /* soft roll-off on the SUMMED local-light total; SATURATES AT THIS VALUE, so it crushes the bright-core-to-dim-wash contrast that makes a light read as a glowing cloud. 0 disables it, and 0 is the right starting point for tuning localised glow. NOT a distance falloff - that is pt_fog_light_falloff */ \
	UBO_CVAR_DO(pt_fog_light_falloff, 4.0) /* distance exponent for a light's fog glow. 2 = plain inverse square; 4 is Matt's calibration - it pulls the glow in tight around each fixture instead of washing the whole room. Only ever steepens BEYOND pt_fog_light_pivot, so the near field keeps its correct brightness at any setting */ \
	UBO_CVAR_DO(pt_fog_light_pivot, 128.0) /* world radius inside which a light keeps plain inverse-square brightness; pt_fog_light_falloff only steepens the decay BEYOND this, so the near field can never brighten however high the exponent goes */ \
	UBO_CVAR_DO(pt_fog_light_radius, 0.0) /* hard cutoff in world units past which a light adds no fog glow at all, windowed so it eases to zero rather than clipping a visible edge; 0 = no cutoff */ \
	UBO_CVAR_DO(pt_fog_light_samples, 8) /* how many of a cluster's lights each march step samples. The direct trade of frame time against fog noise, and it matters MORE the steeper pt_fog_light_falloff is, because a steep falloff concentrates the energy in the few nearest lights and a strided subset either catches one or does not */ \
	UBO_CVAR_DO(pt_fog_light_shadow, 1) /* trace an occlusion ray per sampled light, so map fog is no longer lit THROUGH walls, floors and roofs. This is what makes a glow pool around a fixture instead of appearing above the roof it is under. Affordable with pt_fog_froxel 1 (one ray per cell); very expensive in the per-pixel march */ \
	UBO_CVAR_DO(pt_fog_sky_soften, 0.0) /* world units of overhead clearance over which sky lighting of the fog fades in. 0 = the original HARD BINARY up-ray, which paints full-strength blocky slabs of fog in open air above rooftops and is what the froxel jitter flickers across. Try 256-1024 */ \
	UBO_CVAR_DO(pt_sky_brightness, 1.0) /* brightness of the SKY AS SEEN; does NOT change how much light it casts */ \
	UBO_CVAR_DO(pt_fog_density_max, 64.0) /* ceiling on map-fog density in getDensity; was a hard-coded 4.0, which no map reaches at cl_fog_scale 1 */ \
	UBO_CVAR_DO(pt_fog_q3_density, 2000.0) /* Quake III fog brushes: medium density per unit of their real extinction (3 / fogparms distance) - how bright a lit fog brush glows; NOT EYE-CHECKED */ \
	UBO_CVAR_DO(pt_fog_eccentricity, -1.0) /* map-fog scattering directionality, 0 = even in all directions .. 0.95 = tight shafts; -1 follows gr_eccentricity */ \
	UBO_CVAR_DO(pt_fog_ambient, 0.0) /* fraction of the sun's radiance that lights map fog IN SHADOW, isotropically; 0 = the hard shadow-map cliff this always had */ \
	UBO_CVAR_DO(pt_fog_extinction, 0.0) /* real extinction per unit density for map fog, so a long ray SATURATES instead of accumulating without bound; 0 = the legacy flat 0.0001 */ \
	UBO_CVAR_DO(pt_fog_opacity, 1.0) /* how much of the accumulated transmittance dims what is BEHIND the fog; only has any effect when pt_fog_extinction > 0 */ 	UBO_CVAR_DO(pt_fog_froxel, 1.0) /* 1 = evaluate map fog in the froxel grid (cheap, temporally reused); 0 = the old per-pixel march in god_rays.comp */ 	UBO_CVAR_DO(pt_fog_froxel_history, 0.99) /* how much of the PREVIOUS frame's froxel volume to keep; this is what removes the noise. 0 disables temporal reuse */ \
	/* What REFLECTION and REFRACTION pixels get for map fog. A negative PT_VIEW_DEPTH_A is reflect_refract's marker for such a pixel, and its magnitude is the UNFOLDED camera->mirror->object path length (PRIMARY_RAY_T_MAX for a reflected sky), so handing that straight to the view-aligned grid asks for a full-length column measured along the CAMERA ray - which is why reflections of a green sky came out orange on mgu5m1. 0 = grid, but stopped at the reflecting surface (smooth; no fog within the reflected image, which the grid cannot see at any price). 1 = the march's two-pass result (complete, but the march is the per-pixel estimator with no temporal history, so the fog inside reflections is NOISY). 2 = the old full-length column, kept only to reproduce the orange bug. See god_rays_filter.comp. */ \
	UBO_CVAR_DO(pt_fog_froxel_reflect, 0.0) \
	UBO_CVAR_DO(pt_fog_accum_march, 1.0) /* PHOTO MODE FOG. While accumulation rendering is active (temporal_blend_factor > 0), 1 skips the froxel grid and god_rays_filter's bilateral upsample and runs the per-pixel march at FULL resolution with white-noise sampling, so the map fog converges with the image instead of arriving pre-filtered. 0 keeps the gameplay path in photo mode. See fog_accum_march() below. */ \
	/* Frame rate at which pt_fog_froxel_history means exactly what it says. That weight is applied ONCE PER FRAME, so on its own its time constant is measured in frames - 0.95 averages over ~20 of them, a third of a second at 60fps and a full second at 20 - and the fog therefore converges at whatever rate the machine runs at. The scatter pass rescales it to w^(dt*this) so the TIME constant is what stays fixed. 0 disables the correction and restores the raw per-frame weight. */ \
	UBO_CVAR_DO(pt_fog_froxel_history_hz, 60.0) \
	/* SPATIAL RESERVOIR REUSE (ReSTIR) for the froxel grid, cl_fog 3 only. 1 = a cell may borrow which LIGHT its neighbours' candidate draws picked, then still traces its own visibility ray on the winner. It costs NO extra rays - the reservoir and spatial passes trace nothing - and unlike pt_fog_froxel_filter it does not blur, so it cuts noise without softening the sky shafts. Defaults OFF; the grid renders exactly as before at 0. */ \
	UBO_CVAR_DO(pt_fog_restir, 1.0) \
	/* How many neighbouring reservoirs each cell pulls in, 0..8. 0 makes the spatial pass a pass-through and is equivalent to pt_fog_restir 0 except for the memory. Cost is linear in this; quality saturates quickly because the taps are correlated through their shared light list. */ \
	UBO_CVAR_DO(pt_fog_restir_taps, 3.0) \
	/* Radius of the reuse neighbourhood in CELLS across the screen. Too large and the taps stop being about the same region of the map, which costs variance rather than saving it - the estimator stays unbiased either way. */ \
	UBO_CVAR_DO(pt_fog_restir_radius, 3.0) \
	/* Radius of the reuse neighbourhood along DEPTH, in slices, 0..8. Kept separate from the screen radius because the axes are not comparable: slices are exponentially spaced, so one z step is a fixed 6.3% of the distance and out in the distance is a far bigger world-space stride than several cells of x or y. */ \
	UBO_CVAR_DO(pt_fog_restir_radius_z, 1.0) \
	/* FOG KNOB: brightness of the SUN scattered in the fog under the physical sky. Replaces gr_intensity while fog is on. Was 2.0, gr_intensity's default, so the classic campaign's shafts were unchanged by turning fog on; 0.2 is Matt's (2026-11-20) and must match mapfog.c. See fog_sun_scale(). */ \
	UBO_CVAR_DO(pt_fog_scale_sun, 0.2) \
	/* cl_fog 3 only. Ceiling on one light sample's luminance, which is what stops a froxel cell that landed very close to a small emitter from blowing out into a solid bright block. Biased on purpose; RTX Remix calls this froxelFireflyFilteringLuminanceThreshold. LOWER THIS FIRST if the fog looks blotchy. 0 disables it. */ \
	UBO_CVAR_DO(pt_fog_firefly, 20.0) \
	/* 3x3 blur across each froxel SLICE, applied in the integrate pass. Every cell is one light sample with one BINARY visibility ray, and that all-or-nothing term is the one thing RIS cannot importance-sample away - this is what smooths it. Blurring within a slice is sound because every cell of a given z sits at the same view depth. RTX Remix does the same thing in a pass of its own. 0 = off. */ \
	/* RADIUS of the spatial blur over the froxel scatter volume, applied in the
	   integrate pass. 0 = off, 1 = 3x3x3 (27 taps, the default and identical to
	   the 1-2-1 binomial this used to be), 2 = 5x5x5 (125), 3 = 7x7x7 (343),
	   clamped there.

	   THE ONE NOISE KNOB THAT COSTS NO RAYS. Each cell is a single light sample
	   with TWO BINARY visibility rays, and binary is precisely what RIS cannot
	   importance-sample away - so pt_fog_light_samples cannot reach this noise
	   and more neighbours can. A tap is an imageLoad, not a trace.

	   It trades DETAIL for smoothness - the shafts and the pooled glow under a
	   fixture soften as it goes up - so it is a taste knob, not a free win. */ \
	UBO_CVAR_DO(pt_fog_froxel_filter, 1.0) \
	/* Froxel debug views, cl_fog 3 with pt_fog_froxel 1. 1 = this frame raw in-scatter with no temporal blend and no spatial filter (the true noise). 2 = what the temporal reuse did - GREEN blended, RED reprojected into last frame but found nothing usable, BLUE not visible last frame. At a STATIONARY camera this should be solid green; flicker means the reuse is dropping out. 3 = the depth slice as a ramp. 4 = the SKY term alone, scaled exactly as the real path scales it - if this is black where sky is visible overhead the term is genuinely absent, if it is not black the sky IS in the volume and the problem is brightness or compositing. 10/11 = THE ROUND-TRIP SELF TEST: both throw the fog away and push a known 1.0/0.25 checkerboard through the volume instead, so they measure the PLUMBING rather than the medium - 10 shows the value fetched back a frame later as greyscale (must be a crisp checkerboard at a stationary camera), 11 is the verdict on |fetched - expected|/expected as GREEN under 1% / YELLOW under 10% / RED under 50% / MAGENTA worse or nothing returned. Read 11 first: GREEN means the history path is faithful and the fault is magnitude or precision, not plumbing. The test values sit in fp16's NORMAL range on purpose, which is what separates those two. 0 = off. */ \
	UBO_CVAR_DO(pt_fog_froxel_debug, 0.0) \
	/* ISOLATE ONE HALF OF THE FOG'S LIGHTING, fully composited. 0 = both,
	   1 = the SKY term only, 2 = the local lights only.

	   This is not a debug view and that is the point. Every pt_fog_froxel_debug
	   view stops the integrate pass, so what reaches the screen is the ONE cell
	   at that pixel's own surface depth - which for a wall 500 units away is the
	   cell AT the wall, in rock or in shadow, not the forty cells of open lit air
	   in front of it that actually make the fog. The composited fog is the SUM
	   along the ray, so every one of those views shows the least informative cell
	   in the column, and that is why they all read black over most of the screen.

	   This runs the WHOLE pipeline - density, history, spatial filter,
	   integration, the god_rays_filter lookup - with one of the two lighting
	   terms zeroed at source. So it composites at real scale, needs no exposure
	   argument, and it is the only way to watch the sky's own fog appear and
	   disappear as the camera moves.

	   It applies in fog_medium.glsl, so it is honoured by BOTH in-scatter
	   functions: cl_fog 2 and cl_fog 3, march and grid alike. That makes
	   `pt_fog_isolate 1` plus `pt_fog_froxel 0` vs `1` a direct A/B of the two
	   integrators on nothing but the sky term - the comparison the sky-fog bug
	   needs and the one no debug view could give. */ \
	UBO_CVAR_DO(pt_fog_isolate, 0.0) \
	/* Snap the froxel history lookup to the nearest texel CENTRE instead of
	   letting the trilinear sampler interpolate. 0 = interpolate (the old
	   behaviour), 1 = snap.

	   WHY THIS EXISTS. The history is already looked up at the CELL CENTRE
	   rather than at the jittered sample point, because a filtered fetch at a
	   jittered coordinate composed with the blend every frame is a DIFFUSION -
	   result = 0.05*raw + 0.95*blur(result) - which spreads a glow outwards and
	   decays its peak, and raising the history weight makes it worse. That is
	   the bug that made a bright light's volumetric dissolve over a second.

	   But the cell centre only round-trips EXACTLY while the camera is still.
	   The moment it moves, world_to_prev_froxel_uvw returns a coordinate that is
	   a fraction of a texel off centre, the trilinear fetch blends eight texels
	   again, and the diffusion is back - for exactly as long as the player keeps
	   moving. It hurts the SKY term far more than the light term because the sky
	   term has a HARD binary boundary with empty cells on the other side (rock,
	   or above the fog band), so most of what the blur pulls in is zero, while a
	   local light's glow is a smooth blob whose neighbours all carry signal.

	   Snapping makes the reprojection a permutation rather than a filter: no
	   mass spreads and none leaks into empty cells. It costs some temporal
	   aliasing while turning, which is the trade to judge. */ \
	UBO_CVAR_DO(pt_fog_froxel_history_snap, 0.0) \
	UBO_CVAR_DO(pt_fog_sky_sun_only, 0) /* (default 0 = accurate, Matt's, 2026-11-20; was 1 - must match mapfog.c) FOG MENU "physical sky fog". 1 = fast: under the PHYSICAL sky the per-pixel march carries the shadow-mapped sun on its own and no sky ray is traced. 0 = accurate: the froxel grid also adds the sky's ambient light, occluded by a TRACED ray per cell, which clips the fog crisply under overhangs - at the cost of that ray. The SUN is in the march in both modes (fog_sun_in_march), so neither leaks sun fog indoors. No effect under a map skybox. Appended at the END of the cvar list on purpose; see the alignment note at the top of this file */ \
	UBO_CVAR_DO(pt_physical_sky_brightness, 1.0) /* how bright the PHYSICAL sky LOOKS, independent of the light it casts. The map-skybox equivalent is pt_sky_brightness, and the two are deliberately separate cvars: a value tuned to stop a map's skybox blowing out (Matt runs 0.005 for mgu5m1) has no business dimming a procedural atmosphere. 1 = show it at exactly the brightness it casts, which is the physically honest default */ \
	/* Appearance of the cl_blood_spheres droplets. Blood is a glossy DIELECTRIC, so metallic stays 0 and the wet look comes from a low roughness against a high specular factor - NOT from the chrome path, which would make it a mirror ball and cost a second traced ray at half resolution. */ \
	UBO_CVAR_DO(pt_blood_roughness, 0.06) /* surface roughness of a blood droplet. Below ~0.02 the highlight becomes a point the denoiser cannot hold on to; above ~0.2 the droplet stops reading as wet */ \
	UBO_CVAR_DO(pt_blood_specular, 1.6) /* specular factor of a blood droplet, above 1 on purpose - a droplet is small and its highlight is the whole effect */ \
	UBO_CVAR_DO(pt_blood_normal_strength, 0.9) /* (Matt's, 2026-11-20; was 0.35) how hard the animated ripple perturbs the sphere's normal. 0 = a perfectly smooth ball */ \
	UBO_CVAR_DO(pt_blood_normal_scale, 1.4) /* ripple features per droplet, in normal-map tiles across the sphere's direction cube. Small numbers = a few big wobbles, large = a fine seethe */ \
	UBO_CVAR_DO(pt_blood_normal_speed, 1.0) /* how fast the ripple animates */ 	UBO_CVAR_DO(pt_fog_step, 8.0) /* multiplies the fog march's step length. 1 = the original step; 8 is Matt's tuned default. THE COST KNOB - see getStep in fog_medium.glsl, and read it before touching cl_fog_scale */ \
	/* How dark a LANDED splat is drawn, and how much darker its feather edge. Airborne droplets are untouched: a bead in flight is a lit red sphere and reads correctly bright, while blood lying on a floor is a thin absorbing film over a surface and almost never reads as saturated red. The thickness the ramp runs on comes from the puddle's own shading normal against the surface plane it is lying on - see the tangent-slot note in blood.c's write_blood_geometry */ \
	UBO_CVAR_DO(pt_blood_splat_dark, 0.55) /* colour multiplier over the body of a landed splat. 1 = the old behaviour, a splat exactly as bright as the droplet that made it */ \
	UBO_CVAR_DO(pt_blood_thin_dark, 0.12) /* colour multiplier at the feather edge, where the film is thinnest. Well below pt_blood_splat_dark on purpose: a hard bright rim is most of what makes a puddle read as a decal */ \
	UBO_CVAR_DO(pt_blood_skin_dark, 0.45) /* cl_blood_skin: colour multiplier of blood soaked into a monster's or an item's skin (blood_skin.c), over the droplet's colour - as pt_blood_splat_dark is for a pool */ \
	UBO_CVAR_DO(pt_blood_skin_roughness, 0.06) /* cl_blood_skin: roughness where the skin is wet with blood. 0.06 is Matt's (11-20; 0.1 before, and 0.3 read as matte, the monster's own roughness). A droplet is 0.06 too */ \
	UBO_CVAR_DO(pt_blood_skin_specular, 1.2) /* (Matt's, 2026-11-20; was 1.0) cl_blood_skin: specular factor where the skin is wet with blood */ \
	UBO_CVAR_DO(pt_blood_thin_power, 2.0) /* how far the dark edge reaches inward. The dome's normals are steepened by cl_blood_flatten, so the raw thickness saturates quickly and a power above 1 is what gives the edge a visible width. Higher = a wider dark band */ \
	UBO_CVAR_DO(pt_blood_splat_alpha, 0.95) /* opacity of a LANDED splat. DEFAULT 0.95 - just off solid, so the floor reads through the blood a little. 1 = fully solid, the behaviour before this existed. Below 1 the surface under the splat is traced through it, so the floor's own texture and lighting show through the blood. Airborne droplets are always solid - a bead in flight is a body of liquid, and making it translucent would mean tracing through every droplet of a spray. Read by blood.c as well as by the shader: it is written into each landed primitive's alpha, and it also drops blood out of the SHADOW ray mask, without which a splat shadows the very floor you are looking through it at */ \
	UBO_CVAR_DO(pt_blood_edge_alpha, 0.2) /* opacity multiplier at the feather edge of a translucent LANDED splat, ramping to 1 over its body with the same thickness pt_blood_thin_power shapes. A film is clearest where it is thinnest; without this the edge read MORE opaque than the pool, most of all seen through water. Only acts while pt_blood_splat_alpha is below 1 */ \
	UBO_CVAR_DO(pt_blood_edge_spec, 0.0) /* specular multiplier at the feather edge of a LANDED splat, ramping to 1 over its body on the same thickness pt_blood_thin_power shapes; the shading normal is tipped back to the floor's over the same band. The rim's dome normal lies in the floor plane, so at roughness 0.06 / specular 1.6 it was a grazing-Fresnel mirror catching every lamp in the room as a speckled lamp-coloured outline. 1 = the old rim */ \
	UBO_CVAR_DO(pt_fog_const_src, 0.0) /* TEMPORARY BISECTION: 1 replaces the fog's LIGHTING with a constant in froxel_scatter.comp, keeping albedo and density. Asks whether the fade survives a source term that cannot vary - if it does, the fault is downstream of the scatter computation. APPENDED AT THE END on purpose: a cvar inserted mid-list shifts every cvar after it in the shaders' view whenever the .spv and the exe disagree. See the alignment note at the top of this file. */ \
	UBO_CVAR_DO(pt_fog_printf, 0.0) /* 1 = emit debugPrintfEXT from one froxel cell. Needs vk_validation 1 AND vk_shader_printf 1; output arrives through vk_debug_callback at INFO severity and lands in console.log. Separate from pt_fog_const_src because any non-zero value of THAT switches the lighting to a constant. APPENDED AT THE END - see the alignment note at the top. */ \
	UBO_CVAR_DO(pt_fog_history_clamp, 0.0) /* HISTORY VALIDATION - the floor under the temporal blend, and the one thing RTX Remix's volumetrics has that this does not. The blend h <- (1-w)*raw + w*h has exactly one fixed point, h == raw, ONLY if the history round trip is lossless. It is not: with a survival fraction k per trip the volume settles at h = (1-w)*raw / (1 - w*k), which at w = 0.95 and the measured k of ~0.9 is 35% of the true value - and the deficit is amplified by 1/(1-w), so a 10% leak becomes a 65% loss. Nothing in the current shader can detect that state, let alone leave it: every frame reads a value that is already too dark and blends 95% of it forward. Remix does not rely on the fixed point. It carries a per-froxel accumulation AGE (an R8_UNORM volume beside the radiance, see rtx_global_volumetrics.cpp), weights by that age rather than by a constant, caps it at maxAccumulationFrames, and resets it wherever reprojection fails - so a froxel whose history has drifted is thrown away rather than averaged forward forever. This is the cheap half of that idea, and it is a MEASUREMENT before it is a fix: a one-sided floor saying the history may not sit more than this factor below the value this frame computed. Set it to 8 and the volume physically cannot hold less than an eighth of the raw estimate. THE FOG STOPS FADING -> the fade IS the history sitting below raw, and the age-and-reset machinery is the real fix. IT STILL FADES -> `raw` itself is dying and the temporal path is innocent, which retires the whole blend as a suspect in one run. ONE-SIDED, and that matters: max(), never a symmetric clamp. A cell whose light sample legitimately missed this frame has raw == 0, the floor is then 0, and the averaging that removes the noise is untouched. A symmetric clamp would pin that cell to zero and turn the grid back into the per-frame static the blend exists to remove. Applied INSIDE the accept guard, after the empty/non-finite test, so an unwritten history is still refused outright rather than lifted to raw/ratio and then blended - which would darken a newly visible cell, the exact failure that guard was written for. 0 disables it and restores the unbounded blend. APPENDED AT THE END - see the alignment note at the top. */ \
	UBO_CVAR_DO(pt_fog_history_hold, 0.0) /* HOLD, DO NOT DECAY, A CELL THAT WAS NOT MEASURED THIS FRAME. The bug this tests for is a one-line structural mistake in froxel_scatter.comp that every piece of algebra in BASELINE.md stepped straight past. `result` is initialised to vec4(0) at the top of the z-loop and written ONLY inside `if (cell_has_density)`. The temporal blend runs OUTSIDE that gate. So on any frame the gate is shut for a cell, the blend evaluates mix(vec4(0), history, 0.95) = 0.95 * history - not an average, a GEOMETRIC DECAY. 0.95^n is 0.6% after 100 frames, half a second at 216 fps, and the cell then sits at zero: a fade with a clean onset that sticks, and that recovers only when something weights the raw term back up (a camera rotation failing the reprojection test, a frame hitch pulling w down through the _hz correction). The fixed-point argument that h == raw is the only equilibrium does not apply, because on those frames raw is not a measurement - nothing was measured, and the shader nonetheless asserts "there is no fog in this cell" at 5% per frame on the strength of a branch it did not take. It is also why pt_fog_history_clamp read the same at every value from 0 to 8: its floor is raw/ratio, the gate being shut makes raw 0, so the floor is 0 and the max() is a no-op. That test was blind to exactly the mechanism it most needed to see. Remix cannot fail this way: it accumulates by a per-froxel AGE rather than a constant weight, so a froxel with no new sample simply contributes no new sample and its stored radiance is left alone. Nothing there multiplies a froxel history by a constant below 1 in the absence of a measurement. 1 sets w to 1.0 for gate-shut cells only, so result = history exactly and the cell holds; the instant the gate reopens w returns to normal and the cell converges as usual, so nothing is permanently frozen. THE COST, stated plainly: a cell whose density genuinely dropped to zero - the camera moved and it is now inside rock - keeps its last value instead of clearing, so stale fog can linger where it should drain. That is why this is a cvar and not the default; the real fix is the age channel, which can tell "no measurement yet" from "no fog here" and expire a held cell. 0 = the old behaviour. APPENDED AT THE END - see the alignment note at the top. */ \
	/* The underwater screen warp - see water_warp.glsl. APPENDED AT THE END, like everything below pt_fog_const_src: a cvar inserted mid-list shifts every cvar after it in the shaders view of the UBO, so a stale .spv reads the wrong ones. */ \
	UBO_CVAR_DO(pt_water_warp, 1) /* master switch for the underwater warp, 0 or 1 */ \
	UBO_CVAR_DO(pt_water_warp_amp, 0.010) /* ripple amplitude as a fraction of SCREEN HEIGHT, so it is square on any aspect ratio. Quakes software warp is AMP2 = 3 pixels on a 320x200 screen, i.e. 0.015; this is a little gentler. [0..inf) */ \
	UBO_CVAR_DO(pt_water_warp_freq, 1.6) /* how many full ripples fit across the screen. D_WarpScreen walks a 128-entry sine table down 200 rows, which is this. [0..inf) */ \
	UBO_CVAR_DO(pt_water_warp_speed, 0.2) /* ripple travel in cycles per second. The original advances SPEED = 20 table entries per second through those 128, i.e. 0.156 - a slow lazy roll, not a shimmer. */ \
	UBO_CVAR_DO(pt_water_warp_fade, 6.0) /* how fast the warp eases in and out as you break the surface, in 1/seconds. Snapping it on would move every pixel sample position in one frame and discard the whole screen history; 0 snaps anyway. */ \
	UBO_CVAR_DO(pt_water_warp_zoom, 0) /* amplitude of the slow breathing zoom - the FOV-wobble half of the original effect - as a fraction of the screen. Off by default. */ \
	UBO_CVAR_DO(pt_water_warp_zoom_speed, 0.2) /* breathing zoom rate, in Hz */ \
	UBO_CVAR_DO(pt_fog_const_density, 0.25) /* The constant density pt_fog_const_src 17 uses. A cvar rather than a literal so the MAGNITUDE can be swept without a rebuild, which matters because stage 17 is a saturation control and is worthless unless its brightness matches the real fog. Procedure: run an arm through fogtmp/auto, read the FIRST shot mean luma out of the score, and compare against a healthy control frame (0.130 on xswamp). A fully collapsed frame sits at 0.070 with no fog at all, so the fog contributes (luma - 0.070). The first attempt hard-coded 0.25 from exactly that arithmetic and landed at 0.263 instead of 0.130 - the model was 2x out, because density drives the extinction the integrate pass accumulates as well as the in-scatter. Sweep it, do not predict it. APPENDED AT THE END - see the alignment note at the top. */ \
 \
	UBO_CVAR_DO(pt_fog_hoist_sky, 0.0) /* HOIST TEST for the control-flow fault. 1 = ALSO call fog_sky_inscatter from main's z-loop, OUTSIDE the density gate and outside the fog_lights / fog_mode nest, with its result discarded. This exists to settle whether the same function runs when it is called unconditionally and fails when it is called inside that nest. Debug view 39 reads the two separately: green is "the hoisted call ran", blue is "the nested call ran". Green at 100% with blue at ~5% is proof that the branch structure is the fault rather than anything in the fog, and reduces the repro to four lines. Costs a second sky evaluation per cell while on, so it is a diagnostic and not a setting. APPENDED AT THE END - see the alignment note at the top. */ \
	/* SCREEN BLENDING WHILE SUBMERGED. tm_blend_enable switches the full-screen blend on and off globally, and tm_blend_scale_center/border ramp it from the middle of the screen out to the edges. All of it applies to EVERY blend the game sends - the damage flash, a powerup and the liquid tint alike - and there is no way to treat the liquid tint differently, which is what these two add. The tint is on CONTINUOUSLY while you swim, so the border ramp stops reading as a flash at the edge of vision and becomes a permanent dark ring. NOTE that the game sums the liquid tint and any damage flash into ONE blend colour before the renderer ever sees it, so a hit taken underwater is treated as underwater. APPENDED AT THE END - see the alignment note at the top. */ \
	UBO_CVAR_DO(tm_blend_water_enable, 1) /* tm_blend_enable, but scoped to when the eye is in water, slime or lava. 0 drops the full-screen blend while submerged and leaves it alone everywhere else. */ \
	UBO_CVAR_DO(tm_blend_water_vignette, 0) /* how much of the centre-to-border ramp survives while submerged, when the blend is on. 0 = flat, the tint fills the screen evenly; 1 = the same vignette everything else gets, which is what this renderer did before the cvar existed. */ \
	UBO_CVAR_DO(pt_fog_underwater, 0.0) /* WHAT THE MAP'S FOG DOES WHILE THE EYE IS IN WATER, SLIME OR LAVA. DEFAULT 0 - the map's fog medium is switched off and the CLASSIC SUN-ONLY GOD RAYS take over, which is what the base game shows underwater. 1 keeps the map's fog down there, which is the behaviour from before this cvar existed. THE FOG AND THE SHAFTS ARE NOT THE SAME THING, and that is the whole point of this control. Water is ALREADY a participating medium here, with its own per-channel extinction (get_extinction_factors in water.glsl, applied to the primary ray in primary_rays.rgen), so a froxel grid that ALSO fills the submerged frustum with the map's height fog is a SECOND medium stacked on the same path: attenuated twice, and the in-scatter added back was computed for air - the map's fog colour, and cluster lights on the other side of the surface. The SUN term is not part of that complaint. A shaft of sunlight in water is real, the base game draws one, and killing the medium outright took it away along with the haze - which is why this is a mode and not an off switch. HOW 0 WORKS: prepare_ubo clears fog_enable while submerged, so a map WITH a fog definition behaves down there exactly like a map WITHOUT one. That single flag already means all four of the right things and is a path every classic map takes every frame: getDensity returns the bare flat world_box medium that god_rays_intensity is calibrated against and getFogColor returns white (fog_medium.glsl); god_rays.comp drops its local cluster lights (fog_lights) and its fog extinction (fog_medium), leaving the shadow-map sun term alone; and god_rays_filter.comp stops letting the froxel grid replace that march and forces transmittance to 1, so the shafts composite purely ADDITIVELY over a picture the water has already attenuated. No shader needed a line for this. It is a SWITCH, not a ramp - there is no cross-fade between the grid's fog and the march's shafts because they are two different estimators and the filter takes one or the other. Crossing a water surface is already a discontinuity (the liquid tint arrives in one frame from the server) and the base game pops here too. */ \
	UBO_CVAR_DO(pt_glass_secondary_flat, 1) /* THIN GLASS SEEN IN A REFLECTION OR THROUGH ANOTHER PANE - how the second pane picks between reflecting and letting the view through (reflect_refract.rgen). Only the FIRST pane splits the two fields; every later pane follows one path, weighted by F or 1-F. 0 = old rule: refract when F < 0.1, with F from the NORMAL-MAPPED normal. At that threshold the pixel jumps between 0.9 x the view through and 0.1 x a different reflected image, and because the normal map is resampled under the sub-pixel jitter every frame, pixels near it flip frame to frame - the sparkle in reflections of glass (pipes behind a pane seen in another pane) that A-SVGF blurs away and DLSS-RR cannot. 1 = decide on the FLAT geometric normal, so the choice is stable under jitter and draws one clean edge across the pane, and at F = 0.5, where F and 1-F are equal, so the brightness is continuous across that edge. The weights still use the normal-mapped F. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_pom, 1) /* parallax occlusion mapping for materials with a height map (texture_height / <name>_height.tga), ported from RTX Remix. 0 = off, 1 = quadtree (Remix's default rtx.displacement.mode, QuadtreePOM: an exact per-texel trace over max-filtered height mips), 2 = raymarch (Remix RaymarchPOM). Applied at primary and reflection/refraction hits. */ \
	UBO_CVAR_DO(pt_pom_scale, 1) /* global multiplier on every material's displace_in and displace_out, [0..inf) */ \
	UBO_CVAR_DO(pt_pom_max_steps, 64) /* Remix rtx.displacement.maxIterations: the iteration cap for pt_pom 1, and the layer count at grazing angles for pt_pom 2 (a head-on view uses a quarter). */ \
	UBO_CVAR_DO(pt_pom_fade_start, 40) /* raised relief (displace_out) starts fading at this view angle, in degrees from the surface normal - see parallax_occlusion(). Sunken relief (displace_in) never fades. */ \
	UBO_CVAR_DO(pt_pom_fade_end, 75) /* ...and is gone (flat, painted) by this angle. Set it <= pt_pom_fade_start to turn the fade off. */ \
	UBO_CVAR_DO(pt_bounce_material, 1) /* MATERIAL AT THE INDIRECT BOUNCE HIT (indirect_lighting.rgen). 0 = the original 2019 shortcut: base colour at a fixed mip 2, the interpolated vertex normal, and a pure white-diffuse surface (roughness 1, no specular), so metals and glossy surfaces bounce light like grey paint. 1 = the full material via get_material (normal map, roughness, metallic, specular factor, emissive; no POM), the texture mip chosen by a ray cone instead of fixed, and direct sun / polygon light at the hit evaluated with the real GGX lobe as well as diffuse. Where the path goes on from the hit is pt_bounce_brdf's (its own diffuse or specular lobe; 0 = diffuse only). Live toggle - A/B it in the console. */ \
	UBO_CVAR_DO(pt_bounce_cone_diffuse, 0.05) /* pt_bounce_material 1: ray-cone spread, in radians, added after a DIFFUSE bounce. The footprint at the hit is camera_distance * pixel_angle + (pixel_angle + this) * hit_distance, and the mip follows from the triangle's texel density. Larger = blurrier, smoother bounce colour; 0 = only the pixel footprint. A specular bounce uses 2 * roughness^2 instead. Ignored in accumulation (photo) mode, which keeps only the pixel footprint so the reference stays sharp. Never applied to the emissive map: a glow is read at the pixel footprint's mip, live too (path_tracer_rgen.h get_material_emissive_lod) - its small mips smeared a gun's flash glow over the gun's body. */ \
	UBO_CVAR_DO(pt_bounce_lod_bias, 0) /* pt_bounce_material 1: added to the ray-cone mip at the bounce hit, in mip levels. Negative = sharper. */ \
	UBO_CVAR_DO(pt_sharc, 0) /* SPATIAL HASH RADIANCE CACHE (shader/sharc.h). Multi-bounce indirect light: the last bounce hit adds albedo * a world-space cache of the light arriving there, and the cache is trained by sparse paths that themselves end in the cache, so the bounce count grows by one per frame. 0 = off, 1 = on (the cache also supplies the direct light that the second bounce never sampled), 2 = on, indirect only, 3 = debug view: the screen shows only what the cache holds at each visible surface (black = no entry). Never used in accumulation (photo) mode. */ \
	UBO_CVAR_DO(pt_sharc_stride, 4) /* one training path per stride x stride block of pixels per frame, [1..16] */ \
	UBO_CVAR_DO(pt_sharc_bounces, 4) /* bounces per training path before it ends in the cache, [1..4] */ \
	UBO_CVAR_DO(pt_sharc_frames, 16) /* history length of a cache entry in frames: how fast the bounce light follows a change, against how noisy it is */ \
	UBO_CVAR_DO(pt_sharc_stale, 120) /* frames without a training sample before an entry is freed */ \
	UBO_CVAR_DO(pt_sharc_voxel_px, 32) /* cache voxel size, in screen pixels at the voxel's distance; rounded to a power of two times pt_sharc_voxel_min */ \
	UBO_CVAR_DO(pt_sharc_voxel_min, 2) /* smallest cache voxel, in world units */ \
	UBO_CVAR_DO(pt_sharc_min_samples, 4) /* an entry is not used until this many samples are behind it */ \
	UBO_CVAR_DO(pt_sharc_clamp, 64) /* firefly clamp on a training sample, in multiples of the adapted luminance; 0 = none */ \
	UBO_CVAR_DO(pt_sharc_scale, 1) /* multiplier on what the cache adds; 1 = physically correct. Quake's dark albedos leave the third bounce onwards at ~0.1% of the picture, so anything well above 1 is an artistic boost */ \
	UBO_CVAR_DO(pt_sharc_jitter, 1) /* the path tracer's cache lookup is jittered along the surface by up to this many voxels, so voxel edges become noise the denoiser removes instead of visible blocks; 0 = off */ \
	UBO_CVAR_DO(pt_sharc_min_dist, 1) /* a bounce hit closer than this many voxels does not trust the cache (fades to 0 at contact): corners and crevices are where a voxel averages lit and shadowed surfaces and leaks light; 0 = always trust */ \
	UBO_CVAR_DO(pt_restir_gi, 0) /* ReSTIR GI (shader/restir_gi.h): the first diffuse bounce becomes a sample that is reused across frames and between neighbouring pixels - a bounce that found the lit wall keeps lighting the pixel and its neighbours instead of being thrown away. 0 = off, 1 = on, 2 = debug view of the history length, 3 = of the sample age. Never used in accumulation (photo) mode. */ \
	UBO_CVAR_DO(pt_restir_gi_m_clamp, 30) /* ReSTIR GI history length, in samples (a fresh candidate counts pt_restir_gi_candidate_m). Higher = less noise, slower response to lights changing, and a lucky sample stays longer - which DLSS-RR keeps as a blotch. 30 with candidate_m 3 = RTX Remix's DLSS-RR preset (a candidate is ~1/11 of the estimate); the old 16 with candidate_m 1 was ~1/17 */ \
	UBO_CVAR_DO(pt_restir_gi_boiling, 0) /* ReSTIR GI boiling filter (RTXDI_GIBoilingFilter): a reservoir whose lit estimate is more than this many times the mean of its subgroup's lit pixels is emptied, history and all, as in RTXDI (it used to keep its M, which only darkened). The mean includes the pixel itself, so a value at or above the subgroup size (32) never fires, and anything low enough to fire also cuts real hot spots beside lamps: at 8 it cost 1% of dark-area brightness and under DLSS-RR left a stable dark pattern; 20 cost 3% in the offline model. Keep 0 under RR. 0 disables */ \
	UBO_CVAR_DO(pt_restir_gi_max_age, 0) /* ReSTIR GI: frames a reused sample may live (RTXDI maxReservoirAge, randomised to 0.5-1x per pixel and frame). An older history is skipped whole, as in RTXDI. Bounds how stale the indirect light can be when lights change, but long-lived samples are the bright ones, so it is a dark bias; RTXDI's DLSS-RR profile turns it off. 0 = unlimited */ \
	UBO_CVAR_DO(pt_restir_gi_vis, 0) /* ReSTIR GI final visibility (RTXDI enableFinalVisibility): shadow-test the reused sample from this frame's surface before lighting with it, one shadow ray per pixel. 0 skips it, and a sample behind a door that just closed keeps lighting the pixel for the history length */ \
	UBO_CVAR_DO(pt_restir_gi_keep_empty, 1) /* ReSTIR GI: reuse reservoirs that hold no light (W = 0) for their history length, as RTXDI does (a reservoir is valid when M != 0). 0 throws them away, so a pixel forgets how many black bounces it has seen and the next lit one enters at full strength: 1.2-2.6x too bright where light is rare (offline model), which hid part of the darkening. It was turned off on 2026-10-04 because a build with it on was noisy and ghosty, but that build also kept the M of rejected histories (now skipped whole), the worst combination in the model, and had no spatial reuse */ \
	UBO_CVAR_DO(pt_restir_gi_edge_fallback, 1) /* ReSTIR GI: when the random and the permuted previous pixels are both another surface, reuse the plain reprojected one instead of starting over. Without it a pixel within a few pixels of an edge often had no history, and on a frame whose own bounce went specular nothing to be lit from: a dark outline along edges and glossy surfaces (-9% at edges in the offline model, -1% with it) */ \
	UBO_CVAR_DO(pt_restir_initial_vis, 0) /* ReSTIR DI: shadow-test the fresh light sample before it is merged with the history (RTXDI's initial visibility). Off by default: once empty reservoirs keep their M (RESTIR_EMPTY_ID), temporal reuse matched plain RIS without it (-1.8% / +0.1% on base2 / q2dm1) and came out +2% / +7% with it. Kept for A/B */ \
	UBO_CVAR_DO(pt_restir_spatial_vis, 1) /* ReSTIR DI spatial reuse: shadow-test the chosen sample from each neighbour's surface when deciding which neighbours count (RTXDI's ray-traced bias correction). Up to pt_restir_spatial extra shadow rays per pixel. 0 = geometry-only test: cheaper, but a lit pixel beside a shadow edge comes out darker */ \
	UBO_CVAR_DO(pt_fog_froxel_sky_history, 0.6) /* FOG MENU "split froxel histories" (off 0 / on 0.6; also switches pt_fog_froxel_dyn_split), archived. On by default; turn it off in the menu to save its GPU cost. 0 = off: the sky term (and the grid sun on skybox maps) shares pt_fog_froxel_history with the local lights, ~1.7 s at 0.99, so a MOVING occluder - a spinning fan - averages into an even haze and casts no sky shadow. > 0 = that part of each froxel cell is blended on its own history with this weight instead (0.6 ~ 2.5 frames at 60 Hz), while the stochastic local-light sampling keeps the long one. The sky term is one deterministic up-ray per cell, so it needs little averaging. Costs a second history volume pair (~28 MB) and one extra read and write per cell */ \
	UBO_CVAR_DO(pt_fog_froxel_dyn_split, 1) /* On by default, so the fog menu's "split froxel histories" (pt_fog_froxel_sky_history) switches it with the sky part; set 0 to keep the dynamic lights on the long history. 1 = the model lights (dlights: weapon fire, muzzle flashes, rockets, the flashlight, rerelease dynamic_light; also md2 emissives and the beams monsters and weapons fire - but NOT brush-entity emissive surfaces or a map's lasers (target_laser, pt_fog_froxel_map_beams), which stay with the static lights, see fog_light_static_count) leave the froxel grid's one shared light pick and get their own - a second candidate loop over only them and one extra visibility ray per cell - and that part goes on the SHORT history with the sky (pt_fog_froxel_sky_history), so a flash stops lingering for ~1.7 s. Needs pt_fog_froxel_sky_history > 0 and cl_fog 3; otherwise nothing changes. The static lights keep pt_fog_froxel_history */ \
	UBO_CVAR_DO(pt_fog_sun_substeps, 16) /* shadow-map lookups per god-ray march step for the SUN, spread evenly across the step and averaged. A step is 40-160 units at pt_fog_step 8, so one lookup per step aliased a shaft through a grate or vent (lit every few units) into big per-pixel noise the upsample turned into blobs. Only the cheap shadow-map fetch repeats - density, lights and phase stay once per step. 1 = the old single lookup; 16 is the cap and the default (Matt, 2026-10-05) */ \
	UBO_CVAR_DO(pt_water_fog_above, 0.25) /* WATER HAZE SEEN FROM ABOVE THE SURFACE. Scales the in-scatter god_rays.comp marches along a REFRACTED leg inside water, slime or lava (pass 1, medium != NONE) - the shafts and glow lighting up the volume under the surface - which at the old fixed pt_water_density * 30 reads as a thick milky layer sitting on top of the water and hides the floor. 1 = that old strength; 0 = none, the water then only absorbs. Does NOT touch the view while submerged (pass 0, where the eye is in the medium). APPENDED AT THE END - see the alignment note at the top. */ \
	UBO_CVAR_DO(pt_bounce_failed_spec_zero, 1) /* FIRST BOUNCE (indirect_lighting.rgen): a specular lobe pick whose GGX sample is unusable (below the horizon) contributes NOTHING. 0 = old behaviour: it fell through to the diffuse branch and was weighted 1 / (1 - specular_pdf), i.e. 2x, which over-weighted indirect diffuse by 10% (roughness 0.7) to 44% (roughness 1.0, every surface without a normal map) where the surface faces the camera. The failed pick still traces the mirror direction, so the DLSS-RR hit-distance guides are filled as before. Turning this on DARKENS indirect light on rough surfaces, photo mode included - that brightness was the bug. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_bounce_geo_hemisphere, 1) /* FIRST BOUNCE: a bounce direction below the GEOMETRIC surface contributes nothing. With flt_enable 0 (DLSS-RR) the diffuse lobe is sampled around the bump-mapped normal, and 3% / 7% / 15% of rays at 20 / 30 / 45 degrees of normal-map tilt went INTO the surface, hit it about 0.1 units away and counted the pixel's own direct light as bounce light (speckle), handing RR a near-zero diffuse hit distance. Light sampling already ignores lights below the surface; this makes the bounce agree. The ray is mirrored above the surface only so the hit-distance guides stay valid. Also rejects specular samples below the surface. 0 = old behaviour. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_bounce_lobe_select, 1) /* FIRST BOUNCE lobe choice. 0 = old fixed 50/50 diffuse/specular split for every non-metal, which makes indirect diffuse a per-pixel coin flip (nothing, or 2x) and spends half the rays on a specular lobe worth about 4% of a rough dielectric's reflectance. 1 = pick the specular lobe with probability = its directional albedo (EnvBRDFApprox2, times the specular factor) against the diffuse albedo, clamped to [0.1, 0.9], keeping at least 0.5 below roughness 0.25 and blending that floor out by 0.5 so glossy reflections keep their samples; all-diffuse when the shading normal faces away. Unbiased either way - only the noise changes. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_light_spherical_tri, 1) /* POLYGON LIGHT SAMPLING in sample_lights (plain RIS: the primary surface with pt_restir 0, and every bounce NEE). 1 = upstream Q2RTX's exact spherical-triangle sampling (Arvo 1995, Frank Richter 2023: pdf = 1 / solid angle, selection mass = exact solid angle), which ff3ec4ef (2023-10-03, Implements restir) replaced. 0 = that planar projected-triangle approximation, whose per-sample weight varies about 5x across a light that covers an octant of the hemisphere and whose selection mass undercounts large, close lights by up to half - more noise on the walls around light fixtures. ReSTIR DI and the fog keep the planar sampling either way. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_bounce_dlight_cap, 0.25) /* BOUNCE NEE ONLY: cap on how large a dynamic sphere or spot light (muzzle flashes, rockets, placed lights, dynamic_light) may appear from a bounce hit, in the measure the sampler uses: 2 * (1 - cos(half angle)), i.e. solid angle / pi. Upstream Q2RTX capped it at 0.02 so a wall right next to such a light could not turn into indirect fireflies; this fork lost the cap when dlights moved into the cluster light lists. Dlights are 10-unit spheres here, so 0.25 only bites within about 20 units of a light (upstream's 0.02 reaches about 70 and dims placed lights' bounce light). Biased by design, so never applied in photo mode. 0 = no cap, the old behaviour. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_dlss_bt_guide, 1) /* DLSS-RR colour-before-transparency guide (pInColorBeforeTransparency, RR guide 3.4.11). The sky, sky seen in reflections and every emissive surface reach the frame through the transparency OVERLAY (IMG_PT_TRANSPARENT), so the old guide was black on all of them and RR read them as transparency layers. 1 = primary_rays and reflect_refract also accumulate those opaque overlay terms into IMG_PT_BEFORE_TRANSPARENT and compositing adds them back, so only particles, sprites, beams, explosions and fog volumes make the guide differ from the colour. 0 = old guide. 2 = do not hand RR the guide at all (it is optional). APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_dlss_exact_color, 1) /* With no TAA running (DLSS, or native without TAA) and photo mode off, asvgf_taau.comp hands TAA_OUTPUT - the colour DLSS-RR denoises - the flat colour EXACTLY. 0 = old path: PQ encode, fp16 in shared memory, PQ decode, clamped at 10000. That round trip left every pixel slightly different from the colour-before-transparency guide, the precision mismatch RR guide 3.4.11 says makes RR treat a pixel as transparent. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_restir_gi_spatial, 2) /* (2026-11-13: default 4 -> 2. Matt at 1892x1027, sparse 0.5, D3D12: GI off 100 fps, spatial 0 93, 2 88, 4 82 - and 2 looks the same as 4. The cost per neighbour is its scattered memory reads, not its shadow ray: spatial_vis 0 bought only 2-3 fps.) ReSTIR GI SPATIAL REUSE: how many random neighbours' reservoirs a second pass of restir_gi.rgen merges into each pixel's before lighting it (RTXDI GI spatial resampling, 1/Z normalised; up to 8). Temporal reuse alone only averages a pixel's own history, so where few bounces find light the pixel holds a coarse 0-1-2-lit-samples pattern that changes slowly and that DLSS-RR keeps as detail; neighbours drawn afresh every frame turn that into frame-to-frame variation around a smooth mean. Shading only - the history stays temporal. 0 = temporal only, the old behaviour. Only with pt_restir_gi on. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_restir_gi_spatial_radius, 32) /* ReSTIR GI spatial reuse: radius, in render pixels, of the disc neighbours are drawn from (RTXDI's default; RTX Remix uses 85-200). Larger = each reused sample lands farther from where it came from, so it reads to DLSS-RR as scattered noise rather than a clump (the RR guide asks that neighbouring pixels not share samples), but more leaking across small features - keep pt_restir_gi_spatial_vis on. Was 16. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_restir_gi_spatial_vis, 2) /* ReSTIR GI spatial reuse visibility. 1 = one shadow ray from the pixel to the sample it ends up with, so a neighbour across a corner or a thin wall cannot hand over light this surface cannot see. 2 (default) = also test the sample from every neighbour when counting Z (RTXDI ray-traced bias correction; up to pt_restir_gi_spatial more shadow rays per pixel): without it pixels beside an occluder count neighbours that could never have found the sample and come out darker (-1% overall, -4% beside occluders in the offline model). 0 = no rays. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_restir_gi_clamp, 0) /* ReSTIR GI firefly clamp on a fresh candidate's radiance, in multiples of the adapted luminance. OFF by default (was 64): the adapted luminance is measured on the albedo-modulated screen while the candidate is light leaving a bounce hit, so it bit ~14x earlier than its number (more with pt_bounce_albedo_power below 1), cut the hot spots beside lamps that make most of the bounce light (8-19% darker in the offline model; Matt: clamp 0 = right brightness), and fed back through the auto-exposure. RTX Remix sets its ReSTIR GI threshold 30x looser to avoid darkening. 0 = no clamp. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_restir_gi_geo_similarity, 1) /* ReSTIR GI: decide that a previous-frame or neighbouring pixel is "the same surface" on the GEOMETRIC normal (and depth) rather than the bump-mapped one. On a strongly normal-mapped surface the bump normal differs texel to texel, so the old 25-degree test kept failing: history was lost whenever permutation sampling picked a texel a few pixels over and the spatial pass found few neighbours, leaving those surfaces noisier and, on frames whose bounce went specular, darker. Lighting still uses the pixel's own bump-mapped normal. 0 = old test. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_bounce_nee, 1) /* LIGHT SAMPLING AT EVERY BOUNCE (indirect_lighting.rgen). The first bounce hit was always light sampled; every later one got only the sun and whatever non-light emissive surface it happened to hit, so indoors pt_num_bounce_rays 2 added almost nothing - the lamps lighting a room were never sampled from its walls. 1 = sample the lights (polygon and dynamic, one shadow ray) at every bounce hit, so each bounce really carries lamp light; lights a later bounce ray hits are then not counted again as emissive. 0 = old behaviour. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_bounce_rr, 1) /* RUSSIAN ROULETTE for bounce rays from the third bounce on: a path continues with probability equal to its remaining throughput (min 5%) and is reweighted by 1/p, so the estimate stays unbiased while paths that have lost most of their light - Quake albedos leave ~3% after three bounces - stop early. What makes pt_num_bounce_rays 4 or 8 affordable. Never applied to the first two bounces. 0 = trace every path to pt_num_bounce_rays. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_bounce_albedo_power, 1.0) /* BOUNCE LIGHT STRENGTH: the albedo a surface uses when it RE-EMITS light into the next bounce is raised to this power (capped at 0.9). The rerelease base textures average a linear albedo of 0.04 (median 0.02, measured 2026-10-06), so physically each bounce keeps 2-4% of its light and extra bounces are invisible; remastered PBR textures sit around 0.2-0.6. Below 1 lifts dark surfaces far more than bright ones - 0.5 maps 0.02 to 0.14, 0.1 to 0.32, 0.5 to 0.71 - and changes only the light bouncing off a surface, never how it looks on screen. Applies to every bounce hit, so it also brightens the first bounce. 1 = physical. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_fog_sky_exposure, 2) /* SKY LIGHT IN THE FOG FROM HOW MUCH SKY A POINT SEES (2026-10-09). 0 = the old test: one ray straight up, yes or no, so a point under a small hole in a roof got the whole open-sky term - a column far brighter than the fog outdoors, with hard walls that the froxel depth slices turn into bull's-eye rings. 1 = god_rays.c bakes, once per map from the static level only, the fraction of the upper hemisphere each point sees sky through (pt_fog_sky_exposure_rays directions per voxel, voxels sized so the map fits SKY_EXPOSURE_DIM_*), and the fog reads it with a trilinear blend that skips voxels on the far side of a wall: under a hole the glow is dim, spreads out in a cone and fades toward the floor, with soft edges. Needs the froxel grid (pt_fog_froxel 1) to bake; until the bake is done (about a second after map load) the old test is used. 2 (the default since 2026-10-12) = 1 under the physical sky, 0 under the map's own skybox: on the rerelease maps with heavy skybox fog the bake cut the fog off under every overhang. vkpt_god_rays_prepare_ubo resolves it, so the shaders only ever see 0 or 1. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_fog_sky_exposure_curve, 2) /* Curve on the baked sky exposure e (0..1): the fog uses 1 - (1 - e)^this. 1 = physical: fog in a canyon that sees 40% of the sky is 40% as bright as on open ground, and under a hole that sees 6% of it, 6%. Higher lifts partly open areas toward full while small openings stay small, because the curve is near-linear at the bottom: 2 gives the canyon 64%, the hole 12%, a room lit by a window seeing 1% of the sky 2%. (A power curve was rejected: e^0.5 turns that 1% into 10% and hazes every room with a window.) A shape knob, not a brightness one - brightness stays pt_fog_scale_skybox. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_fog_sky_exposure_dynamic, 1) /* With pt_fog_sky_exposure 1: one ray straight up per fog sample that only counts MOVING geometry (brush models such as doors and fans, monsters, items), since none of those are in the bake. Keeps the spinning fan's sky shadow. 0 = skip that ray: cheapest, no moving shadows in the sky fog. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_fog_sky_exposure_rays, 256) /* Directions traced per voxel by the sky-exposure bake (upper hemisphere, stratified, two rays each). Changing it rebakes. Fewer = faster bake, blotchier glow under small openings. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_restir_gi_bias_correction, 1) /* ReSTIR GI temporal bookkeeping. 1 = RTXDI's: the merge is normalised by its basic bias correction (each source counts as far as its own surface could have produced the chosen sample, pi / piSum) and a history whose reconnection Jacobian or age fails is skipped whole. 0 = the old rules: 1/M normalisation, and a failed history kept its M with none of its light - darker in corners, on normal-mapped walls and in motion. For A/B. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_restir_gi_temporal_radius, 0) /* ReSTIR GI: when above 0 the temporal pass takes its history from a random pixel up to radius/2 away (render pixels at 540 lines, scaled with the render height; up to 6 tries in shrinking windows, then the permuted and the plain reprojected pixel), as RTX Remix's DLSS-RR compatibility mode does with 80. OFF by default since 2026-10-10: at 80 Matt saw bounce-lit areas turn to 'disco lights' - a lucky sample hopped up to ~50 px a frame, carried its light to surfaces that could not see it, and a random source is not one-to-one, so samples were copied and lost at random. 0 = permutation sampling (one-to-one, which the RR guide also recommends). APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_restir_gi_candidate_m, 3) /* ReSTIR GI: how many samples a fresh candidate counts as against the history (RTX Remix's DLSS-RR mode: 3, 'to suppress coherency'). An unbiased confidence weight: higher = the reservoir forgets faster, less blotchy under RR, a little more noise per frame. 1 = the old behaviour. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_restir_gi_jacobian_clamp, 3) /* ReSTIR GI: a reused sample's reconnection Jacobian, once inside the accepted [0.1, 10], is clamped to [1/this, this] as RTXDI's sample app and RTX Remix do, so a sample reused beside a contact cannot come out up to 10x brighter than it was found. 0 = no clamp. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_restir_gi_fresh_mix, 0) /* ReSTIR GI: share of the diffuse indirect light taken from this frame's own bounce, exactly as the plain path tracer adds it, with the reservoir supplying the rest (RTXDI's final MIS against the initial sample uses 1/8 on rough surfaces). Unbiased at any value. Adds fresh independent noise on top of the reused light, which pushes DLSS-RR to filter rather than keep it. 0 = reservoir only, 1 = ReSTIR GI shading off. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_restir_gi_hitdist, 0) /* ReSTIR GI: 1 = DLSS-RR's diffuse hit distance becomes the distance to the reused sample wherever ReSTIR GI lit the pixel (the old behaviour). 0 = every pixel keeps this frame's own first-bounce distance, as RTX Remix and RTXDI give their denoisers; the RR guide does not document this input. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_restir_gi_secondary_roughness, 0.5) /* ReSTIR GI: the direct light at a first-bounce hit that becomes a GI candidate is shaded with at least this roughness. The candidate's light includes the hit's specular reflection of lamps toward the pixel that found it, and reuse moves it to other pixels as if it were diffuse, so a sharp glint becomes a bright sample spread to the neighbours. RTXDI's ReSTIR GI notes advise clamping the secondary roughness for this. 0 = off. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_restir_gi_shade_all, 1) /* ReSTIR GI spatial pass: 1 = light the pixel with EVERY reservoir gathered (its own and pt_restir_gi_spatial neighbours'), each weighted by the generalised balance heuristic and tested with its own shadow ray; 0 = RTXDI's resampling down to one sample with a final visibility ray. The spatial result is output only, so the one-sample pick only threw information away: the pixel took the colour of the one lamp its sample saw and that sample's visibility, all or nothing - coloured patches jumping about where light only bounces. Same ray count as pt_restir_gi_spatial_vis 2; the weights test geometry, not visibility from each neighbour, so a little darker right beside occluders. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_restir_gi_decorrelate, 0) /* ReSTIR GI: share of pixels, picked afresh every frame from the pixel and frame alone, that show this frame's own bounce exactly as the plain path tracer would instead of the reused light (RTXDI's 'Decorrelation for DLSS Ray Reconstruction'; RTXDI uses 0.4 for stale samples). Unbiased. RR expects noise that is independent from frame to frame and can take reused light's correlated pattern for real lighting; independent samples at random pixels make it read as noise and filter it, at the price of more raw noise. 0 = off. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_dlss_sky_refract_mv, 1) /* sky seen THROUGH a pane (refraction, see-through walls, water from below) while the path is still unfolded: the motion vector is where the refracted direction projects last frame minus where it projects THIS frame, the same two-projection the geometry behind the glass gets. 0 = the old vector, last frame's projection minus this pixel's jittered position - only right when the pane does not bend the ray. Normal-mapped thick glass (pt_thick_glass 2, wndow1_2 on mgu5m1) bends it a few degrees, a different amount at every texel, so a still camera got 10-50 px of random motion per pixel over every sky-backed pane and DLSS-RR reprojected history from scattered places: the reflection on that glass looked like raw 1-spp output while the same pane over geometry stayed clean. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_fog_through_glass, 1) /* FOG BEYOND A PANE. 1 = (a) god_rays_filter.comp: a pixel whose path was only REFRACTED (glass, see-through walls; no reflection anywhere on it, CHECKERBOARD_FLAG_MIRRORED clear, not inside water/slime/lava) takes the froxel column from the eye to the pane PLUS the column from the pane out to the refracted hit (or the sky), the second part weighted by that layer's own throughput exactly as the march's pass 1 weights it. pt_fog_froxel_reflect 0 used to stop every negative-depth pixel at the pane, so no grid fog (sky light, local lights) was ever seen through glass in gameplay - only photo mode, which marches the leg. (b) god_rays.comp: a leg that leaves a pane flagged MEDIUM_GLASS is marched as AIR. The rerelease windows are single two-sided planes, so under pt_thick_glass 2 the ray never re-exits and stays "in glass" to the sky, and the water rules (eccentricity 0.5, pt_water_density*30*pt_water_fog_above in-scatter, no extinction) made photo mode's fog through those panes brighter than the same fog seen through an opening. 0 = both old behaviours. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_restir_sun_reservoir, 0) /* ReSTIR DI (pt_restir > 0) AND THE SUN. 0 = the sun is lit the way plain RIS lights it - get_sunlight, its own shadow ray - and the reservoir holds only the cluster's polygon and dynamic lights. 1 = old behaviour: the sun is one more reservoir candidate, but only in clusters flagged sky-visible (in the PVS of a cluster with sky in it). Every triangle takes its cluster from its centre, so neighbouring triangles of one floor can land on either side of that flag. In the flagged ones a shadowed sun - its unshadowed target far above any lamp's, and no light-stats prior to discount it - won most draws, which left the lamps a rare, heavily weighted (and pt_restir_max_w-clamped) sample and lit those triangles differently from the ones beside them: the triangle-shaped lighting seams with ReSTIR on under the physical sky (match1 with the stroggos sky). A map skybox has no sun, so it never showed there. 0 costs one shadow ray per pixel wherever the sun can reach - the ray plain RIS always pays. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_fog_split_once, 1) /* FOG IN FRONT OF WATER AND GLASS, COUNTED ONCE. Under pt_fullres_fields 1/2 (DLSS) a pixel whose path splits on water or glass carries two layers - field 0 the reflection, field 1 the refraction - and checkerboard_interleave.comp SUMS them. Both layers start at the eye, so each was given the whole fog column from the eye to the surface and the sum showed that column twice: water and windows sat under a veil about twice as bright as the floor beside them at the same distance, which reads as the water glowing (Matt, 2026-10-17). 1 = each layer of a split pixel keeps half of that shared column, as reflect_refract.rgen already does for the particle/sky overlay; whatever a layer adds BEYOND the surface keeps its own Fresnel weight. Applied in god_rays.comp (the march's pass-0 column, so photo mode too) and god_rays_filter.comp (the froxel grid's column to the surface). The classic checkerboard (pt_fullres_fields 0) never summed the layers and is untouched. 0 = the old double count. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_shadow_terminator, 1) /* SMOOTH MODELS LOOK SMOOTH. 1 = the primary hit on a model (not the BSP world) is stored for the lighting passes lifted onto the smooth surface its vertex normals describe (Hanika, "Hacking the Shadow Terminator", Ray Tracing Gems II ch. 4; terminator_offset_position in path_tracer_rgen.h), so its shadow rays stop starting inside the low-poly mesh. With the origin on the flat triangle, the smooth normal still faces a grazing light after the triangle has turned away from it, the shadow ray hits the back of the model's own triangles, and the lit/shadow edge steps along the polygon edges - the rerelease soldier's helmet looked faceted with perfectly smooth md5 normals (Matt, 2026-10-26). Zero on flat triangles. 0 = origin on the flat triangle. 1 = the lift only as far as a short ray from the hit reaches (half, then none, if the model is in the way) - Quake 1's rocket launcher hood was lit through its own ceiling (2026-11-21, primary_rays.rgen). 2 = the lift unchecked, as before. Live, no restart. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_fog_sky_refine, 3) /* SKY FOG WITHOUT RINGS (froxel grid, map skybox). The skybox sky term is one ray straight up - sky or not - and the grid took it once at each cell's centre. The grid's slices are spheres around the eye, so where a view ray crossed the edge of a sky column (under a roof opening, past an overhang) the fog grew a whole slice at a time, drawn as ovals and arcs that slide as you move (Matt, mgu3m1, 2026-10-28). Above 0 = each cell probes both ends of its depth and, where they disagree, bisects this many times (max 6) for the crossing, and takes the lit share of its depth: 2 probes per cell instead of 1, plus up to this many at a column edge. Only where the sky term is that binary ray: pt_fog_sky_exposure baked volume and pt_fog_sky_soften are already continuous and keep the single probe. 0 = the old centre probe. Live, no restart. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_dlss_field1_skip, 1) /* FIELD 1 SKIPS WHAT THE COMBINE NEVER READS. Under pt_fullres_fields 1/2 (DLSS split fields) primary_rays.rgen runs twice per pixel - field 1 traces the same camera ray as field 0 - and checkerboard_interleave.comp's combine_fullres_fields reads field 1 back only where the pixel SPLITS (water, glass, chrome, screens, cameras, translucent models). Everywhere else field 1's effects overlay and NVIDIA Flow march were thrown away, and with smoke on screen that march is most of the shader: pt_flow_stats counted twice the pixels marching (Matt: rockets took fps from ~67 to ~48, all of it in primary rays, 2026-11-03). 1 = on field 1, trace the effects and march Flow only where the primary hit is a reflect/refract kind or alpha below 1 - the only places a split can start. Same picture; base1 with two rockets of smoke: primary rays 4.5-4.9 ms -> 2.8-3.1 ms at 1892x1032. 0 = both fields trace everything (the old behaviour, for A/B). Checkerboard fields are different pixels and are always traced. Live, no restart. APPENDED AT THE END. */ \
	UBO_CVAR_DO(tm_hdr_clip, 1) /* HDR OUTPUT STAYS IN RANGE. The HDR tone mapper scales colour to tm_hdr_peak_nits but never clamped it: it holds LUMINANCE to the peak, so a saturated channel ran far past it (Flow fire, red at luminance 1 is 2.3-3.7x, about 2000-3400 nits at 900), and DLSS-RR and the Lanczos final blit ring BELOW zero beside those edges. A display shows neither, but Windows composes the square under the mouse cursor (hidden or not) differently from the rest of the screen, and on such values that showed as a lighter square over explosions - at the screen centre in play, where the hidden cursor is held, and following the mouse once it is free (Matt, 2026-11-05; gone with vid_hdr 0). 1 = every channel is clipped to [0, tm_hdr_peak_nits] in tone_mapping_apply.comp, again after the final blit's filter (final_blit_output) and in DLSS 5's HDR resolve: a per-channel clip, what a clipping display does to those channels anyway. 0 = the old unclamped output, for A/B. SDR is untouched (already clamped). Live, no restart. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_blood_spec_aa, 0) /* SPECULAR ANTI-ALIASING FOR BLOOD. DEFAULT OFF (Matt, 2026-11-06: helped the noise only a little and flattened the wet highlight; the bigger cause was RR getting the FLOOR's guides under translucent splats - see REFLECTED_ALBEDO_BLOOD_BIAS in constants.h). A droplet's ripple normal (get_blood_normal) is the water normal map indexed by the droplet's own GEOMETRIC normal, so across one splat it sweeps ~2.8 tiles of a 256-texel map: ~9 texels per render pixel for a 4-unit splat 50 units away at 4K Performance, all fetched at mip 0. At roughness 0.06 every ripple is its own mirror, so the highlight was a field of sub-pixel glints that each DLSS jitter offset picked differently - noise RR cannot accumulate (Matt, 2026-11-06, both renderers). 1 = the ripple is fetched at the mip its screen footprint needs, and the roughness is widened by what that filtering and the droplet's own curvature hide inside the pixel (geometric specular AA, Kaplanyan/Tokuyoshi): alpha^2 += curvature term + ripple variance lost to the mip, capped at 0.18. Close splats keep the sharp wet highlight; distant ones turn glossy, which is how a rippled surface too small to resolve really looks, and once the widened roughness passes pt_direct_roughness_threshold their highlights come from light sampling instead of the 1-spp specular bounce. Values above 1 widen more. 0 = the old mip-0 fetch and unwidened roughness, for A/B. Live, no restart. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_dlss_animated_responsive, 1.0) /* PICTURES THAT CHANGE WHERE NOTHING MOVES, UNDER DLSS-RR. An animated texture (a texinfo animation chain: mguhub's blinking SECURITY OFF signs, e1u1/+0cgrate7_1 <-> +1cgrate7_1 at 2 Hz; scrolling console text; brush-entity frame swaps) changes its picture with a zero motion vector, so RR kept accumulating the old frame - the far, small signs stayed lit while the near one had gone dark (Matt, 2026-11-14). This is the strength of RR2's responsivity mask (DLSS_RESPONSIVITY, "DLSSD.ResponsivityMask", 0..1, positive = trust the current frame) on every pixel whose PRIMARY surface has an animated material; and on security-camera screens at the moment a screen cuts to its next camera (every 2 s, first 150 ms) - or on the whole camera picture while pt_dlss_camera_mv is below 2, where no motion vector describes what moves in it. Written by primary_rays.rgen, finished in checkerboard_interleave.comp. Cost: the lighting ON those surfaces keeps less history (emissive signs barely show it); lower it (0.3-0.6) if that shows. 0 = the mask is not handed to RR. Replaces pt_dlss_glass_responsive / pt_dlss_water_responsive (removed 11-14: on glass and water the mask was the wrong tool). Archived. Both renderers. */ \
	UBO_CVAR_DO(pt_d3_decal_multiply, 1) /* DOOM 3'S MULTIPLY DECALS (stains, dirt, an eye's iris: blend gl_dst_color, gl_zero). 1 = the camera ray goes through them and multiplies the albedo of the surface it reaches (primary_rays.rgen skip_multiply_decals), so the floor stays RR's primary surface. 0 = drawn as see-through surfaces over it (q3stages.c vkpt_q3_build_overlay_program), where the floor under them came out dark and blotchy with a hard square edge (Matt, mars_city1, 2026-11-28). Live. */ \
	UBO_CVAR_DO(pt_d3_no_shadow, 1) /* DOOM 3'S DECALS AND GLOWS CAST NO SHADOW (their materials' "noshadows"). A kind-TRANSPARENT surface stopped the light of every shadow ray that crossed it (trace_caustic_ray: 1 - alpha, and a Doom 3 decal's alpha is 1), so the floor 0.2 units under a stain was in its shadow from every light: a dark square with hard edges, whatever the camera ray did (Matt, mars_city1, 2026-11-28: the patches in front of the door, the square by the crates). 1 = the light goes on through a noshadows material (word 13 bit 18, MATERIAL_W13_NO_SHADOW). 0 = the old shadow. Live. */ \
	UBO_CVAR_DO(pt_d3_decal_surface, 1) /* A DOOM 3 DECAL'S OWN SURFACE (Matt, 2026-12-01: "modify some of these decals to make the blood more shiny ... like it was a different texture"). The camera ray goes through a multiply decal (pt_d3_decal_multiply) and took only its colour, so nothing set on its material showed. 1 = a decal whose .mat entry or console states a surface of its own (a roughness, metallic or normal map, roughness_override, specular_factor, metalness_factor or bump_scale - material.c MAT_DecalHasSurface) gives the floor under it its roughness, metallic, specular and normal, mixed over the floor's by how much the decal darkens there (1 - its least channel: a blood splat ~0.9, its white margin 0), the nearest decal over the rest (primary_rays.rgen skip_multiply_decals). Decals with no surface stated draw as before. 0 = colour only, as before. Live. 'mat decal <command>' edits the decal over the crosshair; 'mat decal author' paints it */ \
	UBO_CVAR_DO(pt_q3_program_eval, 1) /* QUAKE III / DOOM 3 SHADER PROGRAMS RUN (q3_stages.glsl q3_program_offset). 0 = every program is skipped while its code stays in the pipelines (pt_q3_shaders still decides that): surfaces show their still picture. An A/B for what the programs' WORK costs apart from the registers their code holds (2026-12-03): code in + 0 vs pt_q3_shaders 0 is the register cost alone. */ \
	UBO_CVAR_DO(pt_dlss_camera_mv, 2) /* SECURITY-CAMERA SCREENS UNDER DLSS-RR (Matt asked for the content motion vectors, 2026-11-14). A camera screen is a split pixel: field 0 is the camera picture, field 1 the screen's black-mirror reflection (~5% of the pixel). Under pt_dlss_guide_field 0 the combine pass took the GUIDES AND MOTION from field 1, so RR reprojected the camera picture with the motion of the reflection in the glass - the doubled, offset afterimage on base3's monitors, even up close. 0 = that old behaviour, for A/B. 1 = camera screens take their guides, depth and motion from the camera field (the screen surface's own motion and depth), and the reflection rides RR's specular channels (reflection motion, specular hit distance, reflected albedo) from field 1. 2 = 1 plus PORTAL motion vectors: a point the camera sees is followed from its previous-frame position through the camera back onto the screen, so a monster walking in the camera view moves across the screen in RR's eyes; collapses to the screen's own motion when nothing in the view moves. Live. Both renderers. */ \
	UBO_CVAR_DO(pt_glass_flush, 2) /* GLASS FLUSH WITH A WALL. A glass brush ENTITY (func_explosive, func_wall) is never CSG'd against the world, so the faces it presses against its frame survive, lying exactly on the frame's own faces, back to back - q64/outpost's wndow1_2 pane is set into palsup1_5 that way on four sides. Under pt_thick_glass 2 a ray leaving the glass through such a face started 1 mm past the shared plane, inside the solid frame, which has no faces looking at it: it left the map and the miss painted the sky through the glass (Matt, 2026-11-07; the same thing water flush with a wall did, see the liquid retrace in reflect_refract.rgen). 1 = a ray refracting OUT of glass first probes a few hundredths of a unit from just inside the exit face against opaque geometry only, and if a non-see-through surface is there it stops on it. Costs one very short ray per glass exit. 2 (default, 2026-11-11) = the same probe at EVERY hit from inside the glass, along the ray as it arrived: a pane edge pressed against its frame takes total internal reflection, never the exit, so 1 never ran there, and the edge and the frame face z-fought - a band of black/white speckle along every func_wall window in mgu3m3. On a wall hit the bounce is undone and the ray stops on the frame. One very short ray per inside hit. 0 = the old behaviour, for A/B. Live, no restart. Both renderers. APPENDED AT THE END. */ \
	/* HDR OUTPUT (vid_hdr), tone_mapping_hdr.glsl explains the design; all live, all archived (hdr_display.c). */ \
	UBO_CVAR_DO(tm_hdr_mode, 1) /* HDR TONE MAPPER. 1 = SDR-matched: below tm_hdr_knee the picture is the SDR one at tm_hdr_paper_white, highlights above it carry on and roll off into tm_hdr_peak_nits (BT.2390), so the peak setting moves only highlights. 0 = the 2021 mapping, for A/B: the SDR result times tm_hdr_peak_nits / 80, which makes "peak" an overall brightness. */ \
	UBO_CVAR_DO(tm_hdr_paper_white, 203) /* GAME BRIGHTNESS in HDR, nits: where SDR white lands, so how bright ordinary scenery is. 203 = BT.2408's HDR reference white. tm_hdr_mode 1 only. */ \
	UBO_CVAR_DO(tm_hdr_knee, 0.5) /* HIGHLIGHTS START here, as a share of SDR white: below it HDR shows exactly the SDR picture (at tm_hdr_paper_white), above it the curve keeps going instead of squeezing into white. tm_hdr_mode 1 only. */ \
	UBO_CVAR_DO(tm_hdr_highlight_contrast, 0.5) /* HIGHLIGHT CONTRAST past the knee, 0..1: 0 = the SDR curve's own contrast at the knee carried on, 1 = the scene's real contrast (a light twice as bright shows twice as bright) until the roll-off. tm_hdr_mode 1 only. */ \
	UBO_CVAR_DO(tm_hdr_sdr_gamma, 2.2) /* SDR SHADOW MATCH: the range below SDR white shown as an SDR monitor shows it - sRGB encoded, decoded with this power - in the world (tm_hdr_mode 1) and the UI. Linear scRGB otherwise shows near-black brighter than SDR ever did. 0 = off; 2.4 for BT.1886. */ \
	UBO_CVAR_DO(tm_hdr_calibrate, 0) /* HDR TEST PATTERN while a menu is open: 1 = peak (raise tm_hdr_peak_nits until the centre squares vanish), 2 = 24 one-stop grey steps through the real mapping. Zeroed when the menus close; never archived. */ \
	UBO_CVAR_DO(pt_bounce_cull, 0) /* STOP TRACING PATHS THAT CAN NO LONGER ADD LIGHT (Matt, 2026-11-11: "put the whole thing behind one cvar"). 1 = all three: (a) a path whose throughput is exactly zero - a black texel, a failed specular sample - ends instead of tracing another bounce and its light samples for nothing (exact); (b) Russian roulette (continue with probability p, reweighted by 1/p - unbiased) from the SECOND bounce on instead of the third, with p the larger of pt_bounce_rr's rule (remaining throughput, min 5%) and what the path is worth to ITS OWN PIXEL (bounce_cull_keep_probability in indirect_lighting.rgen): where the rest of the path is most of the pixel's light - a tunnel lit only by bounce light, a reflection of such a surface - it is nearly always kept; where direct light dominates it is cut as hard as the throughput rule cuts. Not on a diffuse first bounce that feeds a ReSTIR GI candidate, whose light is a resampling target; (c) PATH LISTS (constants.h): every bounce after the first runs only over the pixels whose path is still going, packed together, so an ended path actually frees the GPU - ray query, one GPU, pt_tile_compaction 1, not with pt_ser on D3D12. 3 = 1 with the throughput rule alone (the first version, 11-11): fastest, but on Quake albedos it skipped 83-95% of second bounces everywhere, and DLSS-RR lost about half the light of base1's armor tunnel and the armor's reflection (Matt, 11-12). 2 = (a) and (c) only: the picture is the same as 0, only faster. 0 = every bounce over the whole screen, as before. Turning it on or off remakes the tile buffer once (the GPU waits idle). APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_sparse, 0) /* SPARSE RENDERING, after RTX Remix's (Matt, 2026-11-12: "lets try to build it ... put it behind a cvar"): each frame lights only a blue-noise fraction of the pixels - direct light, ReSTIR DI and every indirect bounce - weights them by 1 / that fraction, and leaves DLSS Ray Reconstruction to fill the rest in from its history and the guides, which stay dense. 0 = off, every pixel lit. 1 = Remix's automatic rate: 0.357 at 2227x1238 (4K, DLSS Auto), times (that many pixels / the render resolution's)^0.69, so about 0.29 at 2560x1440, 0.17 at 4K DLAA and 0.44 at 1080p DLAA; off where that comes out above 0.75. Between 0 and 1 = that fraction itself, at least 1/16 (Remix: below ~0.2 it undersamples for little more speed). Only under DLSS-RR with A-SVGF bypassed, not in photo mode; WITH ReSTIR GI too, unlike Remix (2026-11-13: a skipped pixel carries its GI reservoir forward and lights nothing, RESTIR_GI_CAND_SPARSE); the shaders read the rate main.c settles on, 0 when any of that rules it out. The pixels it skips keep their ReSTIR DI reservoir by reprojection (direct_lighting.rgen). Fastest with the tile buffer (ray query, one GPU, pt_tile_compaction 1): it then needs the path lists' two regions, so turning it on or off remakes the buffer once. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_light_mis, 1) /* LAMP HIGHLIGHTS ON GLOSSY SURFACES (Matt, 2026-11-13: copper pipes and floors in mguhub boil, and photo mode was still grainy on them after 4,500 frames). A lamp's highlight on the first surface has two ways in: light sampling (sample_lights / ReSTIR picks a lamp from the cluster's list and a point on it) and the specular bounce ray that happens to hit the lamp. Before this, a polygon lamp used only light sampling above pt_direct_roughness_threshold and only the bounce ray below it (MIS existed for the SKY alone). With a long light list a semi-glossy surface's lamp is in the 8 lights a pixel looks at about 8/N of the time, so its highlight was a lottery (Matt: pt_direct_roughness_threshold 1 calmed it). 1 = the two are weighted against each other by the balance heuristic for BSP-world lamps (light index < num_static_lights, not sky) on the FIRST surface: get_polygon_light_mis_weight, called with the same inputs by get_direct_illumination, process_selected_light_restir and indirect_lighting.rgen, so the weights sum to 1 and it stays unbiased - photo mode included. Model lamps, beams and dynamic lights keep the old split. 0 = the old split. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_light_mis_area, 256) /* pt_light_mis: the lamp size, in square units, the MIS weight assumes for the light-sampling side. The bounce ray that hits a lamp cannot tell which trimmed light polygon light sampling would have used, so both sides price light sampling as 1 / partitions (the share of the list a pixel looks at) times the solid-angle density of a lamp this big at that distance and angle. Only the noise changes with it, never the brightness. Bigger = trust light sampling less (more highlight from the bounce ray). 256 = a 16x16 panel. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_bounce_min_roughness, 0.5) /* GLOSSY SURFACES SEEN BY A BOUNCE (Matt, 2026-11-13: a shiny blood vat on mgu1m1 throws speckled light up onto the pipe and wall above it, still speckled after 1,000 photo-mode frames, and it boils in real time). A diffuse bounce that lands on a near-mirror surface gets that surface's lamp or sun highlight only when the light sample happens to fall inside its tiny lobe - rare, and then enormous: a caustic, which neither DLSS-RR nor accumulation can average. Path regularisation (Kaplanyan & Dachsbacher 2013; Blender Cycles' Filter Glossy): the surface a bounce lands on is lit with at least this roughness, which spreads the same light into a soft glow. A specular bounce off the first surface keeps the hit as sharp as that first surface's own roughness allows, so glossy reflections of glossy things stay sharp. Applies in photo mode too, so it stays comparable with real time; 0 = off (exact caustics, slow to converge). The first surface itself is never changed. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_sun_disk_lobe, 1) /* SUN HIGHLIGHT ON GLOSSY SURFACES KEEPS ITS ENERGY (Matt, 2026-11-13: the blood vats on mgu1m1 threw light up "as if hitting a mirror", uncoloured and far too strong). get_sunlight and ReSTIR's sun shade the highlight once, toward the sun's centre, so the lobe must be widened to cover the sun's disk. 0 = the upstream way: NoH pushed up by 0.5 tan^2(half angle), which holds GGX at its PEAK across the whole disk without renormalising - about (sun radius / alpha)^2 times too much light on surfaces glossier than the disk: ~12x at roughness 0.05, ~470x at the 0.02 floor, ~1.8x at 0.1, nothing measurable above ~0.2. 1 = the disk folded into the lobe instead: alpha^2 + (tan(half angle) / 2)^2, the disk's radius in half-vector space, so D stays normalised and a mirror reflects F of the sun's light, no more. Rough surfaces are unchanged either way. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_fog_estimate_closest, 0) /* FOG SPARKLE ALONG BEAMS (Matt, 2026-11-14: little flashes of red noise all around mguhub-style laser beams, with sparse rendering and bounce cull off). cl_fog 3's RIS prices each candidate light polygon from its CENTROID (volume_light_estimate). A beam light is six triangles as long as the beam and a few units wide, so a froxel cell right beside a beam measures it from a centroid a third of the beam away, nearly edge-on: priced ~25x under what it gives, it is rarely picked and then lands one enormous sample - a flash that the short froxel history (pt_fog_froxel_dyn_split) cannot hide. 1 = price a polygon from its CLOSEST point to the cell instead, solid angle capped at 2 pi. Unbiased either way - only which light gets the visibility ray changes - but the firefly clamp (pt_fog_firefly) bites less when the pick is right, so the glow right next to big light panels can come out a little brighter. 0 = centroid, the old way. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_dlss_particle_layer, 2) /* PARTICLES GHOST AND SMEAR UNDER DLSS-RR, worst at a distance (Matt, 2026-11-14). They were traced into the same noisy colour RR denoises, and RR, keeping a long history to denoise, got the motion of the WALL BEHIND each particle - so it blended a particle's old positions into a streak. 1 = hand the effects in front of the first surface (particles, sprites, beams, explosions and the old fog volumes - everything trace_effects_ray returns, emissive and noise-free) to RR as its TRANSPARENCY OVERLAY (RR guide 3.4.10, DLSS_PARTICLE_LAYER in global_textures.h): not denoised, only upscaled, laid over its output - so the denoised scene never holds a particle. Flow smoke stays in the colour (it is noisy) and hides the layer where it is in front. 2 = 1 plus the layer's OWN motion vectors (DLSS_PARTICLE_MOTION): the most opaque effect hit in the pixel moves with its particle (particle_t.motion, from the client's analytic paths) or stays put with the world. 0 = the old way, effects in the colour. Only with Ray Reconstruction on a live frame with full-resolution fields - main.c forces it to 0 otherwise (A-SVGF, photo mode, checkerboard), and while the frame is smaller than the images it renders into (DRS below its top, pt_photo_mode_reserve 1 below 100%: RR stretched the layer over the whole output, a shrunk second copy of every particle, issue #28). APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_fog_q3_ambient, 1.0) /* QUAKE III FOG BRUSHES THAT HIDE WHAT IS BEHIND THEM (Matt, 2026-11-17, q3dm4: "it needs to be much more thick"). Quake III draws its fog in the fogparms colour whatever the light. Here a fog brush's own glow, laid over the (1 - transmittance) it takes away (god_rays_filter.comp), on top of the light the medium scatters: its colour at this many times the exposure's adapted luminance (prev_adapted_luminance), with the colour's brightness taken out and only its hue kept. 1 is NEUTRAL - fog at the exposure's own level leaves the auto-exposure where it was however much of the screen it fills; above 1 the fog brightens AND, with fog filling most of the view, pulls the exposure down with it. 0 = only the scattered light, which leaves an unlit fog brush black. NOT EYE-CHECKED. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_dlss_guide_mirror_snap, 0) /* NEAR-MIRROR GLOSS COMES BACK BLURRED FROM DLSS-RR (Matt, 2026-11-17: an ordinary surface at roughness 0 reflects perfectly, at 0.005 the reflection is "real blurry" in game but clear in photo mode). The path tracer's reflection at 0.005 is the one at 0 to within a GGX alpha of 2.5e-5 (brdf.glsl squares it), so the only thing that differs is the roughness GUIDE handed to RR, which sizes RR's specular filter: 0 reads as a mirror, anything above as a glossy lobe to filter. A guide roughness below this value is handed to RR as 0. 0.02 = MAX_MIRROR_ROUGHNESS, where chrome already becomes a mirror; up to ~0.05 is still sub-pixel at room distances. Only the guide changes, never the shading. 0 = off. A/B knob, live, not archived. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_bounce_brdf, 1) /* EVERY BOUNCE FOLLOWS THE MATERIAL IT HITS (Matt, 2026-11-17, q3dm0: a chrome mirror facing the roughness-0 q3abanner - the sign seen in the mirror showed no reflection of its own, "I just want everything physically accurate"). The camera's own mirror chain is reflect_refract.rgen's (pt_reflect_refract), which is why chrome in chrome always worked; every other reflection is a bounce ray, and every bounce after the first used to go on DIFFUSE whatever it hit, so a mirror, chrome pipe or glossy floor inside a reflection showed only its lamp highlights - no reflection of its own. 1 = the pass that hits a surface picks the next ray from that surface's material exactly as the first bounce does for the primary surface: the specular lobe (GGX visible normals, F * G1 / p) with bounce_specular_probability, else the diffuse lobe (albedo * (1 - F) / (1 - p)); its lamp highlight is shared between light sampling at the hit and that ray by pt_direct_roughness_threshold, as on the primary surface, so nothing is counted twice. Reflections nest as deep as pt_num_bounce_rays allows (2 = a mirror in a reflection; each further level needs one more). pt_bounce_min_roughness still regularises a sharp lobe reached through a rougher one. Unbiased, photo mode included. 0 = the old diffuse-only later bounces, for A/B and timing. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_fog_accum_sun_substeps, 1) /* PHOTO MODE'S FOG MARCH, SUN LOOKUPS PER STEP (Matt, 2026-11-17: volumetrics 55 ms in photo mode on q3dm0). pt_fog_sun_substeps (16) averages the sun's shadow over each step so one frame's march does not alias a shaft through a grate into blobs under god_rays_filter's upsample. Photo mode has no upsample, marches every pixel at full resolution, and its step jitter is fresh white noise every frame (god_rays.comp rand), so one lookup per step converges to the same sun visibility over the accumulated frames at a sixteenth of the shadow-map fetches. Each frame is noisier in the shafts; the converged image is the same. 16 = gameplay's count, for A/B and timing. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_caustic_anchor, 0) /* OFF BY DEFAULT SINCE 2026-11-24: worked out from the light's centre, a kmlamp's 3-4 unit bulb lamp bends as a point would, so each bulb face threw a sharp image up to 8x bright far across floors and walls (q3dm17's big floor quad, q3dm0's wall band - Matt: "weird shadows"; with 0, "caustic 1 looks fine everywhere"). 1 = the 11-18 behaviour below. CAUSTICS THAT HOLD STILL (Matt, 2026-11-17, q3dm0 kmlamp: "super noisy signal from the caustic glass", sparse white blobs on the floor that RR smeared and photo mode never cleared; `light edit radius 0.5` steadied them). A caustic glass (GLASSCAUSTIC, caustic_ripple) bends a lamp's light by the faces its shadow ray crosses, and that ray goes to a fresh random point on the lamp every frame: a 3-unit lamp in a 12-unit bulb whose faces turn ~33 degrees each crossed a different face each frame, so one floor spot read 0 then 8 then 0. 1 = work the bend out along a second ray to the light's CENTRE (sphere/spot centre, triangle centroid, sun disc centre - caustic_light_anchor in path_tracer_rgen.h), traced only where the first one crossed caustic glass: the same caustic every frame, as sharp as a point lamp's; the shadow keeps the random point, so it stays soft. PLAY ONLY: photo mode is the reference and keeps the per-sample bend, which averages to the softer caustic a lamp of that size really throws (Matt: no hacks in photo mode). 0 = the old per-sample bend in play too, for A/B. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_caustic_ball, 1) /* A GLASS BALL'S SHADOW FROM A LIGHT OUTSIDE IT (Matt, 2026-11-18, q3dm17: the sun through a health orb threw a dark ring round a dim disc the size of the ball onto the wall; a real glass ball throws a dark shadow with a small bright spot in it). glass_caustic bends a light once, where it LEAVES the glass - right for a lamp inside (an orb's cross, a kmlamp bulb's lamp) - but light from outside a ball is bent going in AND coming out, which focuses ~4x harder (half a radius past the ball, not two radii). 1 = where the caustic glass's hit triangle fits a sphere (the orbs, which models.c rounds) and both the light and the lit point are outside it, the two-bend ball lens worked out exactly (glass_ball_caustic in path_tracer_rgen.h; checked against brute-force tracing within 2%). A lamp inside the glass, and any shape that is not a ball, keep the one bend. Photo mode too: it is the real light. 0 = one bend for every light, for A/B. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_caustics_photons, 262144) /* PHOTON-TRACED CAUSTICS, PHOTONS PER FRAME (pt_caustics 2 - see shader/caustics.h; Matt, 2026-11-18: the real caustic simulation instead of the shadow ray's brightness factor). Shared between every (light, caustic glass) pair in range, more to the bright and the near (caustics.c), at least 16 each. More = less grain in the caustics and in all the light of a lamp inside a bulb. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_caustics_cell_px, 2) /* pt_caustics 2: the caustic grid's cell size, in screen pixels at the cell's distance (powers of two up from pt_caustics_cell_min). Smaller = sharper caustic lines and more grain; larger = smoother and blurrier. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_caustics_cell_min, 0.5) /* pt_caustics 2: the smallest caustic grid cell, world units. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_caustics_frames, 12) /* pt_caustics 2: frames each caustic cell averages over (a running mean up to this many, then exponential). More = calmer, but a moving lamp or orb drags its caustic. Photo mode averages without a limit. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_caustics_smooth, 1) /* pt_caustics 2: 1 = the grid lookup blends the four nearest cells and the two nearest cell sizes, with nothing random in it, so a spot on the floor reads the same light every frame however the camera moves (Matt, 2026-11-18: "still really noisy when the player moves" - the lookup used to jitter its point and dither its cell size afresh every frame, grain DLSS-RR only averages away while the view holds still). 0 = the one cell the point is in, at one size: blocky, for checking. Live. APPENDED AT THE END. (Was pt_caustics_jitter.) */ \
	UBO_CVAR_DO(pt_caustics_light_range, 1024) /* pt_caustics 2: a light farther than this (world units) from a caustic glass is not photon traced through it; its light through that glass keeps the pt_caustics 1 factor. CPU only (caustics.c). Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_caustics_range, 3072) /* pt_caustics 2: caustic glass farther than this (world units) from the camera gets no photons; its lights keep the pt_caustics 1 factor through it. CPU only (caustics.c). Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_caustics_min_photons, 32) /* pt_caustics 2: photons a caustic cell must have gathered (over its pt_caustics_frames) before it is used instead of the cell twice as wide around it. The grid keeps every photon in cells 1x to 128x the finest size (caustics.h), so the light is read as sharp as the photons allow: fine where they are dense (a focused caustic, near the lamp), wide and smooth where they are thin (Matt, 2026-11-18: white dots all over the floor far from the lamp, about one photon in 250 cells there). Lower = sharper and grainier; higher = smoother and blurrier. Photo mode keeps averaging, so it sharpens as it goes. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_bounce_transparent, 1) /* GLOSSY REFLECTIONS SHOW SEE-THROUGH GLOW (indirect_lighting.rgen bounce_transparent_glow). A specular bounce ray also looks, up to the surface it hit, at the AS_FLAG_TRANSPARENT instances and adds the nearest kind-TRANSPARENT surface's glow (its Quake III program composite or emissive map). Without it a Quake III additive effect such as q3tourney4's console rings showed only in mirrors (CHROME under roughness 0.02), never on a REGULAR or rough surface. Light is only added: what is behind is not dimmed. 0 = old behaviour. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_caustics_debug, 0) /* pt_caustics 2: 1 = the first surface's diffuse light is the caustic grid's alone (no lamps, no sun), so the photon light can be seen by itself. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_portal_light, 1) /* LIGHT THROUGH PORTALS (indirect_lighting.rgen). A bounce ray that meets a Quake 1 teleporter's gate or a Quake III portal goes on from its far side, as the eye's ray does (reflect_refract.rgen), so the room a portal opens on lights this side of it - up to two portals in a row. And direct light through a Quake 1 teleporter's gate (direct_lighting.rgen, add_portal_light): the lights behind one gate a pixel, picked by how big it looks, are sampled from the point across it, with a shadow ray each side - a lamp a bounce ray meets through that gate then counts only what light sampling did not take. A lamp through a Quake III portal, or through two portals, is bounce light only and counts in full. Needs pt_cameras. 0 = old behaviour: the portal is a plain wall to light. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_dlss_portal_responsive, 1.0) /* PORTALS UNDER DLSS-RR (primary_rays.rgen). What a Quake 1 teleporter's gate or a Quake III portal shows moves with its own parallax, and a gate's wavers besides, while its motion vector is the flat surface's: RR kept the old picture and smeared it (Matt, 11-21: the sky through a gate). This is the responsive mask (0..1) on the pixels where the eye looks through a portal, telling RR to trust the current frame there. 0 = old behaviour. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_stained_mass, 1) /* STAINED GLASS: HOW OFTEN ITS WINDOW LIGHT IS PICKED (stained_glass.h window_light_mass_volume; light_lists.h, restir.h, fog_medium.glsl). Matt, 11-22: a darker, slow-to-converge band round a window's image on the floor - "the border of light converging fast and slow". The pick weighed the window as clear glass wherever the line to its light crossed the window's rectangle, but window01_2 lets through ~4% on average (black lead, a dark border): round the bright image the window won almost every pick and then gave almost nothing, starving every other light there. 1 = weighed by what the glass lets through round the crossing (the base texture's mip at the size of the light's footprint, times the glass mask), and by how much of that footprint lies on the glass - the footprint now bounded exactly (it was ~12% short at a 27-degree sun, so the image's outermost edge was never sampled). 0 = the old weight, for A/B. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_bounce_emissive_lod, 1) /* GLOW AT THE INDIRECT BOUNCE HIT: ITS MIP (indirect_lighting.rgen, path_tracer_rgen.h get_material_emissive_lod). 1 = the 11-23 fix for the Quake lamp / rerelease gun glow bleed: an emissive map at the bounce hit is read at the pixel footprint's mip (no lobe spread, no 1/cos at a grazing hit), and pt_bounce_transparent's glow the same way. 0 = as before 11-23: the emissive map at the bounce's own mip, like its colour, and the transparent glow's cone widened by the lobe (2 roughness^2) with 1/cos. For A/B against the q3dm0 regression (Matt 11-24: blobs and flicker by glass01 and kmlamp, the TV's red line reflecting too strongly). Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_dlss_reflect_flow, 16) /* THE REFLECTION MOTION VECTOR = HOW FAR EACH REFLECTED PIXEL MOVED BETWEEN FRAMES (reflect_flow.comp). Matt, 11-25, Q1 well under a torch, two consecutive frames: the torch's reflection jumps and changes shape as the ripples move - that movement of the reflected pixels is the reflect motion vector. reflect_refract.rgen stores the world point each pixel's reflection shows (where it writes the reflected albedo); reflect_flow.comp finds the pixel of LAST frame's reflection that showed that point where it was then (an animated torch flame's point has moved; rgen's new_pos_prev, PT_REFLECT_FLOW_TARGET), to a fraction of a pixel, and the vector is from here to there - per pixel, nothing averaged, so the torch's pixels carry the torch reflection's movement. Searched in rings outward from where the flat-mirror vector says the point was, the first ring with a match winning (a rippled reflection repeats the same bricks, and the nearest-in-3D over the whole window picked copies: Matt's #19, everything leaning one way). Where last frame showed no such point within reach (it just came into view, the sky) the flat-mirror vector stays. Value = the search radius in pixels (16 covers the 10-20 px jumps in Matt's frames; cost grows with its square). 0 = no search: the flat-mirror vector, as before 11-24. The 11-24 wave-normal vectors, the 11-25 Gauss-Newton visbuf match and the 11-25 5x5 brightness block match are all gone. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_dlss_guide_albedo_share, 3) /* DEFAULT 3 (Matt, 12-17 evening: "Lets default pt_dlss_guide_albedo_share to 3"; it was 4 from 17:15 that day). 4 = 3 WITH THE HISTORY READ WIDER WHERE IT IS SHORT (checkerboard_interleave.comp layer_light_gather). Matt, 12-17, on 3: "it actually looks better. I can still see it in motion. The monorail ride through the outside areas kind of really show it off but I can see a clear improvement. It's filtering a lot of the noise with out blurring the reflection" - and: "a perfectly acceptable fix. If you think you can get it better I am good with trying". What 3 does with scenery that has just come into view is hand it back to the one-frame share until a pixel holds 8 lit frames, and on the ride the scenery behind the glass is new all the time. Replayed with the layer seen through streaming past at 24 px a frame (pt_sparse 0.5, real RR): the share's error in scenery 1-4 frames old is +-0.159 with 2, +-0.121 with 3 (0.112 of it the lattice), +-0.035 with 4 (lattice 0.012); 4-8 frames old 0.158 / 0.082 / 0.029; from 16 frames 3 and 4 are the same +-0.025. The slow part (what would show as blotches) is lower with 4 than with 2 or 3 at every age, and RR keeps the same share of the true fine detail. 4 reads 3x3 where the history holds 8 frames, as 3 does, and brings in the 5x5 then the 7x7 ring as it holds fewer - one layer at a time, so a still reflection over streaming scenery keeps its 3x3 - and leaves the brightest pixel under 3 frames old out of a widened gather. 3 = as first built 12-17 (the one-frame share under 8 frames), kept for A/B. */ /* 3 = THE SHARE FROM EACH LAYER'S OWN HISTORY, glass and water (Matt, 12-17, Doom 3 monorail window: a lattice of dots one render pixel apart on glass reflections, stronger with pt_sparse, settling when the camera stops; the 11-25 dense box and the 11-27 block share both made it "much larger squares"). The share of 1/2 is taken from ONE frame: 25 taps at every second pixel, so the four interleaved pixel grids each read their own 25 pixels, and with pt_sparse 0.5 the two layers are lit on different frames, so each grid also counts a different number of lit taps for each layer. Replayed offline with the game's blue noise and sparse test (two layers of equal light): the share comes out +-0.13 from pixel to pixel on a noise-free picture, +-0.16 with one-sample light noise, nearly all of it inside 2x2 pixels - the lattice, which RR keeps because it is in its albedo guide; sparse off, +-0.07. A dense kernel on the same one frame keeps that error and spreads it (the 11-27 blocks: slow part x1.5). 3 measures less noise instead: compositing.comp keeps, per field pixel, the mean square root of that LAYER's light over the frames the pixel was lit (unlit pt_sparse frames carry it, so nothing counts lit taps any more), follows it along the layer's own motion vector - the reflection's history moves with the reflection, the room's with the room - and mixes in its four neighbours' history each frame (PT_LAYER_LIGHT_A/B); the combine reads 3x3 of it. Same replay: +-0.010 (0.004 inside 2x2, 0.005 slow), and a step in the reflection's light is as wide as before (6 px against 7). Where a pixel has under 8 frames of history (just come into view) the old one-frame share fills in. Full-resolution fields only (pt_dlss_field_res 1); half-resolution fields keep 2. pt_dlss_guide_share_frames = how many frames. 2 = the one-frame share on glass and water (as 11-25 to 12-17), for A/B. */ /* 11-25: 1 fixed the water, 2 "fixed the glass reflections". */ /* THE ALBEDO GUIDE ON WATER FOLLOWS THE LIGHT (checkerboard_interleave.comp combine_fullres_fields). Matt, 11-25: reflections in the Q1 well are crisp under the legacy denoiser and soft under DLSS-RR, and no reflection motion vector changed that. Measured 11-25 with the real nvngx_dlssd.dll on a synthetic rippling reflection with exactly known motion: RR keeps the reflected texture only as far as its ALBEDO GUIDE shows that texture. Under guide field 0 the guide is the floor under the water, so the bricks in the reflection are lighting detail to RR and get denoised away - sharpness 0.59 of the truth with exact reflection motion vectors, 0.39 with none. With the albedo guide mixed toward the reflected surface by the reflection's share of the pixel's LIGHT (not by Fresnel: a dark floor under F 0.15 water is still 85 percent reflection - the Fresnel mix of guide field 4 measured 0.62), 0.86 with the vectors and 0.77 without, and the paused picture goes 0.70 to 0.95. Depth, normal, roughness and both motion vectors stay exactly as guide field 0 has them. The share is measured over a 9x9 neighbourhood of both layers, so it carries no per-pixel noise. 0 = off (the plain guide field 0 albedo), 1 = water, slime and lava, 2 = glass too, 3 = both from the layers' history, 4 = that read wider where it is short (above). View the guide with pt_dlss_debug 2. */ \
	UBO_CVAR_DO(pt_dlss_reflect_mv_surface, 0) /* THE REFLECTION MOTION CHANNEL ON PIXELS WITH NO REFLECTION (checkerboard_interleave.comp combine_fullres_fields). Matt, 11-25: the reflect motion vector channel showed the motion of everything - animated torches, any surface while the camera moves - not just reflections. 0 = only what reflect_refract.rgen wrote: the reflection's motion on split pixels (water, glass), chrome's mirrored motion; 0 where nothing was reflected. 1 = the 08-20 behaviour: a pixel with no split hands RR its own surface's motion in that channel. A/B: if glossy highlights on ordinary surfaces smear while the camera moves with 0, that is this. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_fog_field1_skip, 1) /* PHOTO MODE'S FOG MARCH SKIPS WHAT THE COMBINE THROWS AWAY (Matt, 2026-11-27: volumetrics 149 ms of a 175 ms photo-mode frame on mpterra). Under split fields the march's dispatch covers BOTH field halves, and pass 0 marched the second half too - but checkerboard_interleave.comp's combine_fullres_fields reads field 1 only where the pixel SPLITS (water, glass, chrome, screens, cameras, translucent models), so on every other pixel that march was thrown away: about half the pass. 1 = in photo mode, pass 0 skips a field-1 pixel when neither field's primary hit is a reflect/refract kind and primary_rays.rgen split neither (its checkerboard flags). Same picture. 0 = march both halves everywhere, for A/B. Real time is unchanged either way (its march is half-res and god_rays_filter's upsample reads neighbours). Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_fog_accum_sparse, 1) /* MAT AUTHOR'S SPARSE RATE REACHES THE FOG MARCH (Matt, 2026-11-27: "I have the material author sparse set to .25 and it's running at the exact same speed as photo mode"). mat_author_sparse only thinned the lighting passes (sparse_pixel_active), and photo mode's per-pixel fog march - most of the frame on a big map - ran in full every frame. 1 = while the UBO's pt_sparse rate is on in photo mode (only mat author sets it there), each frame a blue-noise pick of whole 16x16 workgroups, that fraction of them, marches the light and weights its in-scatter by 1/rate; the rest march transmittance only (density, no rays, no shadow lookups). Unbiased, so the accumulation converges to the same picture. Whole workgroups, not pixels: a wave with any pixel still marching costs as long as that pixel. 0 = every pixel marches every frame. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_water_fog_below, 1) /* WATER HAZE SEEN WHILE THE EYE IS IN THE WATER - pt_water_fog_above's twin. Scales the sun in-scatter god_rays.comp marches through water, slime or lava on pass 0 (the eye submerged). 1 = as always. main.c multiplies it, and pt_water_fog_above, by pt_q3_water_fog on a QUAKE III map only (default 0 = no fog in Quake III water from either side); Quake II and Quake 1 maps never see a different value. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_d3_eye_project, 1) /* DOOM 3 EYES LOOK AND KEEP THEIR SIZE (Matt, 2026-11-28: "The iris and pupil stretch and squish as they eyes open and close"). 1 = instance_geometry.comp lays a Doom 3 eye's iris on each frame from the posed eye, as Doom 3's R_EyeballDeform did: square to the line from its turning point to what it looks at, an image unit to a unit of length (times centerScale). An eyeball's corners follow the lids (Swann's: 2 of 7 on the head, 3 on the upper lid, 2 on the lower), so an iris laid on once, in the bind pose (models.c), squashed with every blink and never followed the eye-aim joint. 0 = that bind-pose iris. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_glass_coat, 0.5) /* A PANE'S PRINT AND SMUDGES (Matt, 2026-11-28: "These areas are still missing glass" - the security booth, a weapons locker, the curved windows of mars_city1 - and his stock shot of the booth). Doom 3 drew a pane as a reflection cube map added through a mask image (glass1, glass2, mc_medglass: maskcolor makealpha(image), then a gl_dst_alpha cube reflect): streaks, the UAC logo, and a reflection strong enough to see. The path tracer's clean glass reflects ~5% face on and in a dark room showed nothing at all. A GLASS material's METALLIC MAP is that mask (vkpt material.c: a Doom 3 pane's maskcolor image; a .mat may give any glass one): the face of the pane toward the air reflects F + (1 - F) x mask x this, the rest refracting - 0.5: glass2's mask averages 57%, its edges near white, and at 1 its edges would be near mirrors (not yet seen). 0 = clean glass as before. Only glass with a dedicated metallic map. Both glass paths (pt_thick_glass). Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_sun_needs_sky, 0) /* THE SUN ONLY THROUGH THE SKY. The sun's shadow ray counts the sun as seen when it hits NOTHING; on a map with holes to the outside that is sunlight through a crack. 1 = the ray must reach a SKY FACE from its front (as the fog march's FOG_SKY_REQUIRE_HIT, fog_medium.glsl), the opaque test only up to it - on Doom 3 maps (main.c sets 0 elsewhere); 2 = every map. Written 2026-11-28 for Matt's thin orange floor seams, which it turned out NOT to be: measured 2026-11-29, no change at mars_city1's booth, and mc_underground's seams (the security booth, #109) have no sun at all - they were the camera ray going on past a stain decal's edge, behind the wall it meets (primary_rays.rgen skip_multiply_decals). Off: one extra ray per sun sample for nothing seen yet. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_decal_filter, 1) /* A DARKENING DECAL MULTIPLIES (gl_zero, gl_one_minus_src_color: Doom 3's blood splats from shots, textures/decals/dsplat*, and Quake III's bullet marks - SPRITE_INFO_DARKEN). 1 = the effects ray gathers 1 - each one's colour (as the game's display saw it) and the camera ray's surface takes that on its albedo (primary_rays.rgen, with skip_multiply_decals' tint): a splat black outside and cyan inside leaves the floor red, lit as the floor is. 0 = black over the surface by its brightness, as before - blood came out black (Matt, 2026-11-29, mc_underground). Mirrors and glass do not see them at 1. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_heat_haze, 3) /* HEAT HAZE (Matt, 2026-11-29: "Doom3 has an effect that shows something is hot if the air around is kind of wavy", "I was thinking bending the primary rays"). The eye's ray through one of Doom 3's heatHaze quads (textures/sfx/vp1, vp1particle, the hangar hose's vp1particle2; transparency.c vkpt_haze_fill_ubo) is bent where it crosses it, by the quad's scrolling normal map times its mask times its magnitude, as far as Doom 3 shifted the picture there (primary_rays.rgen bend_through_haze). This times that bend; 0 = none (the haze unseen, as before). Default 3: Doom 3 read its sideways push from vp1.tga's alpha, which it does not have - a constant 1 - where its red and green, which this reads, average only 0.22 off the middle (measured, 64x64); at 1 the hangar pipes' haze (magnitude 1, mask mean 0.34) bent about 1-2 pixels, unseen (Matt, 2026-11-29: "I can't see the heat haze at all"). 3 is stock's push on average, wavy. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_d3_glow, 1) /* DOOM 3'S ADDED PARTICLES, SUMMED AS DOOM 3 SUMMED THEM (Matt, 2026-11-30, mc_underground's pipe fire: "It looks like it's almost bright smoke and not fire", after emissive_factor 500). Doom 3 added fire puffs to its screen in the display's values, clipped at 1: four dim orange pfiresmall puffs over one another saturate red, so the core is solid orange-yellow and the fringes stay dim. Added as light they never clip: dim at 1, a bright cauliflower at 500. Now their sum is kept in display values (RayPayloadEffects.d3_glow, path_tracer_transparency.glsl), clipped at 1 and turned into light once - the scene luminance the exposure shows as that (tone_mapping_apply.comp's Reinhard, tm_exposure_bias) - times this. Each picture's own brightness: its material's emissive_factor. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_fog_d3_sky_tint, 4) /* DOOM 3'S HAZE IS MARS-RED ONLY OUT UNDER THE SKY (Matt, 2026-11-30: "inside the level the fog should be a neutral white that mostly takes the color of the light", then "the fog in that pit below the ship should be red too. Just not inside"). On a Doom 3 map under pt_fog_sky_color 1 the medium is white, and each point's colour goes from that white to the sky's hue (fog_sky_r/g/b, its brightest channel 1) by how much of the sky it sees: the baked sky-exposure volume's e, as 1 - (1 - e)^this (fog_medium.glsl getFogColorMap). 4 = a pit that sees 30% of the sky is 76% Mars-red, a room by a window seeing 1% stays white; 1 = as much red as sky seen; 0 = white everywhere. The bake runs for it on Doom 3 maps (god_rays.c, which also zeroes this anywhere else); the sky's in-scatter keeps its own pt_fog_sky_exposure. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_fog_froxel_no_leak, 1) /* FOG LIGHT THROUGH WALLS (Matt, 2026-12-01, Doom 3: a bright blue light in the next room glows in the fog at the foot of this room's wall, "there has always been this problem in this engine since it was just quake2"). A froxel cell's lighting point is jittered anywhere inside the cell, and a cell where a wall crosses it has part of its depth BEHIND the wall: a point that lands there sees the next room's lights, its shadow ray is honestly clear, and that light reaches the wall through the trilinear read at the wall's depth and the 3x3x3 pt_fog_froxel_filter (which pulls in the slice wholly behind the wall). The sky term already had this rule (froxel_scatter.comp FROXEL_SKY_PROBE_CLAMP); the lights, the sun and the dynamic lights did not. 1 = a lighting point the camera cannot see past PT_PRIMARY_DIST moves SIDEWAYS in its cell, at the same depth, to a point that is open (a grate bar or a pipe never pulls the far side's cell to the near side); if no point of the cell is open at that depth but the wall crosses the cell, a camera ray (opaque geometry only, so glass and water stay see-through) finds the wall and the point moves into the open part in front of it. A cell WHOLLY behind keeps its true point - it is what a doorway next to it shows, and the history the cell starts from when it comes into view - and froxel_integrate's blur leaves such cells out of any cell a pixel sees. A moved cell draws its own light candidates (the ReSTIR reservoir was chosen for the old point). Costs up to 5 texel fetches per cell, one ray for a cell a wall crosses, the candidate loop for moved cells, and 45 fetches per column in the integrate pass. 0 = the old leak. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_d3_burn_glow, 1) /* THE BURN AWAY'S FIRE (Matt, 2026-12-01: "the bodies are supposed to have disintegration effect and not just disapear"; vkpt main.c d3_burn_instance). Where a dead Doom 3 monster's skin is burning away, the band between the hole and the skin - its burn picture's alpha between the fire's level and the cut's - is that picture's colour as light (Doom 3 drew it unlit, gl_one gl_zero: the imp's imp_dis is a deep orange-red, 0.5 0.12 0), times this: 1 = a Doom 3 glow's texel at emissive_factor 1. 0 = black edges. pt_d3_burn 0 (main.c) = no burn at all, the body whole until the game takes it away. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_weapon_see_through_gun, 1) /* THE GUN BEHIND A GLOW ON THE GUN (Matt, 2026-12-02, Doom 3's plasma gun: "Plasma gun still has a hole on the side"; first seen 11-29 as "a weird hole in the side next to the blue lights"). Its vent wears plasmagun_ventglow, translucent with one blend-add stage: a see-through added glow, kind TRANSPARENT at alpha 0 (vkpt material.c q3_additive), so the eye's ray goes on past it in reflect_refract.rgen. That ray left AS_FLAG_VIEWER_WEAPON out whenever the surface it left was a see-through part of the gun (stock: a gun drawn see-through as a whole shows the world, not its own inside), so it skipped the rest of the gun and the glow's outline showed the Mars sky behind it, the plasma flames in front. 1 = the ray past a see-through surface of the gun in hand still sees the gun: the vent's recess shows through its glow, as Doom 3 added the glow over it; the same for every Doom 3 and Quake III gun's added glows and see-through parts. 0 = the old hole, for A/B. Live, no restart. Both renderers. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_d3_melt_height, 0.65) /* THE BLOODY MELT (Matt, 2026-12-02: "enemies should have a gibbing effect where instead of their bodies burning up they kind of bloodly melt away"; client doom3.c d3_melt, vkpt main.c d3_burn_instance). A dead Doom 3 monster melting goes from the top down: what is cut away is its burn picture's alpha mixed this much toward 1 - its height over the floor it lies on (0 bottom, 1 top), so the top goes first and the rest sinks into the pool, ragged where the picture is. 0 = the picture's pattern alone, as the burn; 1 = a flat level coming down. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_d3_melt_wet, 0.3) /* THE BLOODY MELT's wet front: how far ahead of the melting edge (in the mixed level of pt_d3_melt_height) the skin is wet with blood, fading out - the edge itself wet blood, in place of the burn's fire. Blood's look is the bodies' blood's: pt_blood_skin_roughness, pt_blood_skin_specular. 0 = only the edge. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_d3_wound_reach, 2.0) /* A Doom 3 wound on a body (and a melted monster's blood pool) multiplies only the surface right behind it: no further than this many units past it along the ray. Lifted 0.3 off the skin, the wounds round a body's edge hung past it, and a ray that missed the body put them on the wall behind - a see-through shell round the model (Matt, 2026-12-02). 0 = on whatever the ray hits, as before. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_d3_wound_strength, 0.6) /* How dark a Doom 3 wound (hurt02) makes the skin: each wound's multiply raised to this power. Doom 3 multiplied the screen's display values; here the albedo's linear ones, and under the tone curve's toe the stacked wounds on a shot face went black (Matt, 2026-12-02: "a little bit too intense ... I don't think it gets this dark"). 1 = the picture as it is (before 12-02), 0 = no wounds. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_reflect_folded_body, 1) /* YOUR BODY, NOT YOUR GUN, ON A FOLDED PATH (reflect_refract.rgen; Matt, 2026-12-03, Doom 3 mc_underground's glass: "the reflection of the player weapons is wrong on most weapons" - floating view-model hands in the pane). A refracted ray hid your body and saw the gun in hand, which is right for a ray leaving your own eye through glass or water (the gun's tip poking through a pane). But a path an earlier bounce already reflected (CHECKERBOARD_FLAG_MIRRORED) is a mirror's view coming back at you: with pt_thick_glass 2 the light reflected off a pane's far face inside the glass and refracted out of its near face toward the camera, and that last leg drew the view gun - hands and all, hanging in the air - where the reflection off the near face drew your body. 1 = such a leg sees your body (cl_player_model 2) and never the view gun, as the near face's reflection does; 0 = as before. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_debug_player_rays, 0) /* WHICH RAY SHOWS YOUR OWN BODY OR GUN IN GLASS - a probe, no fix (Matt, 2026-12-03 evening: the floating gun was "not fixed at all" after pt_reflect_folded_body; mc_underground's security window: a pistol with a hand at the bottom of the glass while his hands were empty, a rocket launcher hanging in the pane). reflect_refract.rgen takes one thing out of its rays and nothing else: 1 = your body and its world gun (cl_player_model 2's viewer models) out of the rays that go ON through glass from your eye (a path nothing has reflected yet); 2 = the same out of the rays a reflection sent back at you (a mirror's view); 3 = the gun in hand (the view model) out of every reflected or refracted ray. The value at which the floating gun goes names what it is and how it got there. 0 = off. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_light_texel, 1) /* PER-TEXEL LIGHT (Matt, 2026-12-03: "Can we implement the per pixel emissives?"; light_lists.h light_texel_color). A light triangle cut from an emissive texture shone ONE colour over its whole area - its glow box's or its triangle's mean texel - so a panel's bright strips and dark frame, or a skin's few glowing spots on a big triangle, lit the room as one flat card. 1 = the shadow ray's point on the light shines the texel of the emissive map under it, scaled as the mean was (same power per light, now where the texture glows; the mean still decides how often a light is picked, as RTX Remix's NEE cache keeps the pick and reads the texel). Plain sampling and ReSTIR DI both; the fog keeps the mean. Not for the sky, lava, a Quake III program, stained glass or a Doom 3 screen. 0 = the one colour, as before. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_light_texel_blur, 0) /* How blurred a map pt_light_texel reads: 0 = the texel itself (mip 0, sharpest, noisiest where a triangle mixes bright and dark texels); 1 = a mip as coarse as the light triangle is wide on the texture (close to the old one colour); between = the share of the triangle one read spans, as RTX Remix's emissiveTextureSampleFootprintScale. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_caustic_thin, 3) /* DOUBLE-SIDED CAUSTIC GLASS. 3 (default, Matt 2026-12-06: "all that glass in doom3 that I mark should have caustics. even if it's double side it's thick glass") = THICK, as the camera sees it under pt_thick_glass 2: the light bends INTO the glass at the first face it crosses and out at the next, counted, not by which way a face looks - one bend toward the normal through a pane or a tube wall (no total internal reflection, so no hard stripes), in and out through a closed shape; the photons carry it (glass_is_thick_sheet in path_tracer_rgen.h). 1 and 2 = the thin pane below, 0 = the lamp-inside-a-lump bend. History: THIN CAUSTIC GLASS (Matt, 2026-12-05, mars_city2's specimen cases, textures/sfx/fridgeglass1 with caustic 1: "it looks buggy when I do"). Caustic glass was bent as the face of a SOLID lump - one bend glass to air, nothing out past ~41 degrees, and pt_caustics 2's photons left inside glass that never ended - so a thin curved pane threw hard stripes. 1 = a DOUBLE-SIDED caustic glass (Doom 3's twoSided panes) is a thin pane: the shadow ray's light goes straight through less the two faces' reflection (2R/(1+R)), and the photons carry only what the pane throws back - its real caustic (glass_thin in path_tracer_rgen.h). Single-sided caustic glass (Quake III's bulbs and orbs) keeps the solid's bends. 0 = the solid's bends for every caustic glass, as before. 2026-12-06: 1 = the shadow ray's part ONLY, no photons for a pane; 2 = the thrown-back photons too (what 1 was). They are 8% of the light and unfocused round a lamp inside a tube, so the grid had too few to draw them in anything but its widest cells - enpro's plasma tube lit the whole room flat with them, through walls (Matt: "light is leaking"). Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_fog_masked, 1) /* FOG LIGHT THROUGH CUT-OUTS (Matt, 2026-12-05, Doom 3 admin: an orange light placed under a floor grate, volumetric scale 50, lit the panels above through the holes but no fog came up through them, also in photo mode). The grate is one flat quad, textures/base_floor/sflgratetrans1 with alphaTest 0.5: masked geometry. The surface shadow rays test its alpha (trace_shadow_ray -> pt_logic_masked), the fog's light ray (fog_medium.glsl fog_shade_chosen, and the per-light ray of the old pt_fog_light_shadow path) was forced opaque and took every hole for metal. 1 = the fog's light ray runs the same cut-out test (masked_test.h): through a hole it goes on, on a bar it stops. Costs a texture read per masked surface the ray crosses; rays that cross none cost the same as before. 0 = cut-outs solid to the fog's light, as before. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_caustics_columns, 1) /* pt_caustics 2: HOW THE CAUSTIC GRID MEASURES A SURFACE'S AREA (shader/caustics.h; Matt, 2026-12-06, enpro's plasma tube, caustic glass with a light in it, photo mode: "Are you sure caustics are working correctly" - squares in diagonal rows over the tube and the pipes). A cell is a cube, and its light is photon flux over the area of surface inside it. 0 = that area guessed as a plane's MEAN area in a cube (s^2 / (|nx|+|ny|+|nz|)): right on floors and walls, but a sloped or curved surface cuts each cube by a different amount, so every cube read its own wrong brightness - a fixed pattern of squares that photo mode never averages away, 1.2-1.5x too bright on average and +-40% cube to cube (offline model, uniform light on 30/50-degree planes and 12-40 unit cylinders). 1 = COLUMNS: a photon goes in for every axis its surface faces (|n| > 0.35 on it), weighted by that axis's share of its normal, and a lookup adds up the two cells along its main axis where its plane crosses each column - the sum is exactly the light on a plane at any slope, with no switch where a curve's main axis changes (same model: within 2-4% everywhere). Costs up to 3 deposits for a photon on a slope (1 on a floor or wall) and 2 cell reads instead of 1 in the lookup. The setting is part of each cell's key, so switching it starts a fresh grid - a clean A/B in photo mode too. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_caustics_shadow, 1) /* pt_caustics 2: SHADOWS IN THE CAUSTIC GRID (shader/caustics.h, caustic_lookup; Matt, 2026-12-06, enpro: "there still is light leak" - pale rectangles on a cabinet the lamp cannot see, the floor round the tube flat and bright). A lookup reads the finest cell that has gathered enough photons, and one with too few - or none - used to mean "ask the wider cell round it". But a wider cell that is FULL of photons says its quarters should each have plenty: a quarter with next to none is in shadow, and reading the wide cell there painted the lit part's light over it, a cell wide (32-128 units in Doom 3's cluttered rooms; Quake III's open floors never showed it). 1 = where the wider cell has 2-4x the photons a finer one is made at, the finer cell is read whatever it holds, and one that was never made is dark. 0 = as before. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_caustics_cell_max, 16) /* pt_caustics 2: THE WIDEST CAUSTIC CELL, world units, AND HOW FAR THE PHOTONS CARRY (shader/caustics.h caustic_top_level, caustics.c emitter_reach; Matt, 2026-12-06, enpro in play: "I am also seeing the leaking again" - the plasma tube's light in hard-edged squares on walls and in a room it cannot see). The grid read thin light in cells up to 256 units wide, and a cell is a cube: what lands on the lit side of a wall is read on its dark side. Now no cell wider than this is made or read, and each (light, glass) pair's photons count only out to the REACH where they are dense enough for such cells (from its photons a frame, pt_caustics_frames and pt_caustics_min_photons - a few hundred units for a lamp with a good share of the photons); they fade out over the reach's outer half while the shadow rays, which cannot leak, fade in with the same weight and carry the light past it (the pt_caustics 1 factor, as for any pair the photons do not take). Smaller = less leak, shorter reach; 256 = every cell size and no reach, as before. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_caustics_photo_refine, 1) /* pt_caustics 2 IN PHOTO MODE: THE CELLS PLAY DRAWS (shader/caustics.h caustic_count_frames; Matt, 2026-12-06, enpro in photo mode: "See the glitchy pattern of light all over this metal" - small dark blocks all over the lit metal). Photo mode's mean never stops, and each cell's photon COUNT never stopped either, so every cell in view split again and again down to a pixel: millions of cells wanted of the 1M the table holds. It filled, and a cell that could not be made read as a shadow (pt_caustics_shadow) - which ones, the hash chose. 1 = the count that sizes the cells stops at pt_caustics_frames in photo mode as in play: the same cells, their light averaged without limit. 0 = the count never stops, as before. Either way a cell that could not be made no longer reads as shadow (caustic_cell_open). Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_d3_eye_keep, 0.06) /* A DOOM 3 PUPIL STAYS IN THE EYE'S OPENING (instance_geometry.comp d3_eye; Matt, 2026-12-07: "They are either all white, cross-eyed or rolling into the back of the players head"). Measured in game: your own head's scowl closes the lids to t 0.39..0.51 of the iris image and the posed gaze puts the pupil at 0.50, on the lid's edge. The iris image slides on the eyeball until its middle is at least this far (iris-image units; the iris is 0.15 round, the pupil 0.03) inside each edge of the opening, or at the opening's middle where that is narrower. 0 = Doom 3's gaze as it is. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_fog_dyn_exact, 4) /* MOVING LIGHTS SHADED EXACTLY in the froxel fog (fog_medium.glsl fog_light_exact_count; Matt, 2026-12-11, the commoutside lift's headlamp: "The fog on this light on the lift is super noisy ... Can we do something about this so these kind of moving light sources don't look so bad?"). A light-editor light riding something or on a model's joint is on the long fog history only while it stands still; moving, it was one more candidate in the short history's random pick among every effect puff and spark, and speckled. Now up to this many such lights a froxel cell are each shaded with a visibility ray of their own - nearly noiseless on the short history, with no lag behind what carries them. Costs one ray per cell per such light where it reaches. 0 = all of them in the pick, as before. Needs pt_fog_froxel_dyn_split. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_entity_alpha, 1) /* AN ENTITY'S ALPHA IS SEEN THROUGH (constants.h IS_REFLECT_REFRACT_KIND, reflect_refract.rgen primary_is_transparent; Matt, 2026-12-11, mg3/map7's alpha 0.2 stone windows: "should be glass ... it doesn't look like glass", against KEX drawing them nearly clear). The translucency split (primary_rays.rgen, reflect_refract.rgen) sends one field through the surface as kind TRANSP_MODEL, and since ff3ec4ef neither the reflect/refract early-out nor IS_REFLECT_REFRACT_KIND (the tile lists) named that kind: the field shaded the surface again, both fields landed on the same colour, and ANY alpha under 1 drew opaque. Every KEX map alpha brush (mg3's windows and light shafts, the rerelease's red_field and final_laser doors), cl_gunalpha, EF_PLASMA/EF_BFG and the sphere shells. 1 = that field goes straight through (no distortion, unlike a TRANS33/66 wall's 1.005 nudge) - and a GLASS surface ignores the entity's alpha: all glass, tinted by its texture times base_factor (Matt: "glass that has the texture color"). 0 = the old opaque look, for A/B. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_fog_window_march, 1) /* STAINED GLASS SHAFTS IN THE GOD RAYS MARCH (fog_window_in_march below; fog_medium.glsl THE WINDOWS IN THE MARCH; Matt, 2026-12-11: "that effect looks like it could be so cool but it's so noisy. I wonder can we just use god rays so they look more stable?" and "It looks amazing in photo mode"). A stained glass window light's fog was one random pick per froxel cell: a point on the light, the glass read almost unblurred, so each cell landed on lead or bright glass at random - noise the long history could not average away. Photo mode never had it: its fog is the per-pixel march. 1 = in gameplay the grid leaves the window lights out and the march carries them, like the sun - every few units along each pixel's ray the beams it crosses are shaded with no randomness (the point on the light the beam comes from, the glass's colour there read at the light's blur, one visibility ray per beam per stretch). 0 = in the grid, the old way, for A/B. Photo mode is the same either way. Needs cl_fog 3; not with pt_fog_froxel_reflect 1. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_fog_window_step, 16) /* pt_fog_window_march: world units of the ray each window evaluation covers, its visibility ray included - the cost (one ray per beam per stretch, only where the ray is inside a beam) against how sharp a pillar's shadow in a shaft is along the ray. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_fog_window_substeps, 4) /* pt_fog_window_march: points per stretch the beam's colour and edges are read at (no rays - those are one per stretch), so a beam's edge and the glass's colours do not flicker as the march's start moves each frame. 1..8. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_fog_window_blur, 2) /* pt_fog_window_march: the least the glass's picture is blurred where a shaft is read, in world units (a radius on the glass) - next to the glass, where the light's own size blurs it hardly at all, the lead lines would otherwise shimmer from pixel to pixel. Further out the light's size blurs it more anyway. 0 = only the light's size. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_stained_smooth, 1) /* A WINDOW'S LIGHT DOES NOT BOIL (stained_glass.h sample_window_light; Matt, 2026-12-11, the window light on mg3/map7's stairs: "it's kind of boiling"). Each light sample read the glass where its own line to a random point on the light crossed it, blurred to half the light's footprint, so on fine lead (the restyled window01_x) samples landed on bright glass or black lead by chance. 1 = every sample at a point reads the same glass: round the line to the light's centre, averaged over the light's whole footprint - what the samples converge to; only the shadow ray and the window's edge stay random. Surfaces, bounces and the grid's fog alike; not in photo mode (exact). 0 = per sample, as before, for A/B. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_stained_holes, 1) /* A BROKEN STAINED GLASS WINDOW LETS NO LIGHT THROUGH ITS HOLES (stained_glass.h window_coverage; bsp_mesh.c stained_window_coverage; Matt, 2026-12-12, mg3/map4's broken window02_1: "the projection on floor is projecting the whole window"). A window light is the rectangle round its faces and its shadow ray stops short of the glass, so a knocked-out pane - or the stone round an arched or slanted one - passed the light as if it were glass. 1 = where the faces do not fill the rectangle, the light comes through the faces only (a picture of them made as the map loads; its pick weighed by it too). 0 = the whole rectangle, as before, for A/B. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_fog_dyn_smooth, 12) /* FLASHES AND PROJECTILES ARE NEVER MISSED in the froxel fog (fog_medium.glsl fog_dynamic_smooth; main.c partition_bmodel_lights; Matt, 2026-12-13: "would be awesome if we could come up with smooth that looks better for those fast moving lights, like for muzzle flashes and projectiles"). A gun's flash, a rocket, a bolt, an explosion's light, the flashlight are each ONE light on the fog's short history, but a cell had to DRAW it - pt_fog_light_samples random entries out of every moving light the camera's cluster lists (the glowing triangles of the gun in the hand, of monsters, beams, Flow's puffs) - so most cells missed it most frames and the few that drew it got it many times too bright: sparkle. Now the client's own dynamic lights are packed after the fixtures, the ones worth most to this view first, and every cell reads the first this many of them (at most 32) EVERY frame, as sure candidates of the one pick at their true weight - a light that is nearly all of the light at a cell wins it nearly every frame at a weight near 1. Where one of the first pt_fog_dyn_exact (at most 4) of them shares a cell with other moving light (10..90% of it), the pick would flip between them from frame to frame, so there it gets a ray of its own instead. Same one ray a cell as before, one more per light only where lights share a cell. 0 = the random pick as before (and with pt_fog_dyn_exact 0 too, the fog as it was before 2026-12-11). Needs pt_fog_froxel_dyn_split. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_fog_light_texel, 1) /* THE FOG GLOWS WHERE THE TEXTURE GLOWS (fog_medium.glsl fog_shade_chosen; Matt, 2026-12-13: "the volume fog is not conforming to the light shape"). With pt_light_texel the surfaces are lit by the emissive texel under each shadow ray's point, but the fog still lit from the light triangle's MEAN colour over its whole area - so a small glowing patch on a big triangle put its fog glow round the triangle, not the patch. 1 = the fog reads the same texel at its sample point (needs pt_light_texel 1). 0 = the mean, as before. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_dlss_guide_share_frames, 16) /* pt_dlss_guide_albedo_share 3: HOW MANY LIT FRAMES EACH LAYER'S LIGHT IS AVERAGED OVER (compositing.comp layer_light_accumulate). More = a steadier share, and a slower one: after a light switches on or off the albedo guide takes about this many lit frames to follow (twice as many frames at pt_sparse 0.5), during which RR is told a little too much or too little of the reflection is texture. 16: the offline replay's +-0.010 at pt_sparse 0.5, half way to a new light level in about 7 lit frames. 1 = no history, 63 = the most the image holds. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_fog_sky_exposure_arch, 1) /* THE SKY BAKE SEES DOOM 3'S MOVING ARCHITECTURE (Matt, 2026-12-17, mars_city1's hangar: "It looks like the fog and dust is leaking inside"; pt_fog_sky_exposure 0 "gets rid of the fog"). The hangar's roof is a cinematic model (marscity_hangar, models/md5/cinematics/marscity/marscityhangar.md5mesh: doors shut except while the shuttle lands), not the static level, so the bake (pt_fog_sky_exposure 1, static world only) saw the sky through the shut doors and lit the haze below them wherever pt_fog_sky_exposure_dynamic's one ray straight up met the level instead. 1 = the bake also counts a Doom 3 model the client marks (entity_t.d3_sky_bake: an md5 under models/md5/cinematics/) as solid, and bakes again once such a model has stood still for a moment after moving (god_rays.c THE ARCHITECTURE SETTLES) - the fog reads the old bake while the new one runs. 0 = the static level only, as before. Changing it rebakes. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_fog_sky_exposure_sight, 1) /* THE FOG'S SKY LOOKUP LOOKS BEFORE IT BLENDS (Matt, 2026-12-17, mars_city1's hangar, doors shut: "But it shouldn't leak"). fog_sky_exposure_read blends the 8 baked voxels round a point and drops one when a wall stands between it and the point, judged by that voxel's own clearance along each axis from its centre. That test is a plus sign, not a line: from a voxel centre above and outside the hangar's rock rim, +x runs clear over the roof and -z runs clear down outside the wall, so a point inside, under the rim, took that voxel's 95% sky through the rim's corner. The hangar is a curved rock model, not the axis-aligned BSP walls the test was made for, and mars_city1's tall sky box makes its voxels 368 units. Offline (the real map, doors shut, the GPU bake and lookup redone in Python): 172 points inside the hangar that see no sky lit 5-100%. Only where the straight-up ray meets the static world (under a roof; under open sky nothing is traced). 1 = a short ray against the static world from the point to each LIT neighbour's centre; one that is blocked is on the other side of something and is dropped, and the point keeps the rest or, with none, the straight-up ray. 2 = one ray to the lit neighbours' exposure-weighted centre, all dropped if it is blocked: cheaper (1 ray a tested point against 3.3), but under the rim of an OPEN roof that centre sits above the rim (offline, doors open: 12 points 30-50% darker than what they see, against 1 with 1). Offline, doors shut: leaks 176 -> 1-2 with either. As first built 12-17 21:45 = 2. 0 = the per-axis test alone, as before. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_fog_max_steps, 64) /* PHOTO MODE'S FOG MARCH TAKES AT MOST THIS MANY STEPS A RAY (god_rays.comp; Matt, 2026-12-17, out on Doom 3's mars_city1: volumetrics 322 ms, 514 ms looking at the sky, against 19.5 ms on Quake II - "This has to be a bug"). The step is a fixed length (no map fog: 5 x pt_fog_step 8 = 40 units) walked all the way to what the ray hits, and mars_city1's sky box is 10-25 thousand units out - hundreds of steps a sky pixel, each with its light picks, light ray and sky lookups. The cost was ray LENGTH (11-27 mpterra 149 ms and 12-14 enpro 65-150 ms were the same thing). A ray longer than this many of its own steps (64 x 40 = 2560 units) takes longer steps instead; shorter rays are untouched. Every sum in the march is per unit of length, so only how finely a long ray is sampled changes, and the per-frame jitter fills in between the samples as photo mode accumulates. Lower = faster, coarser far shafts; 0 = no cap, as before. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_fog_sky_stop, 1) /* PHOTO MODE'S FOG MARCH STOPS AT THE SKY (Matt, 2026-12-17, mars_city1 outside, volumetrics 514 ms looking at the sky: "I am staring a small area that should hit terrain geometry or the skybox before it goes that far"). A pixel that sees the sky handed god_rays.comp PRIMARY_RAY_T_MAX (10000 units) as its length, not the distance to the sky face it hit, so the march ran on through the sky box into the void behind it - 250 steps of 40 units on every sky pixel. Quake II maps hid it: the march is also clipped to a box 1.5x the map, a few thousand units there; mars_city1's is ~30000, so every sky ray ran the whole 10000. 1 = the sky pixel's march ends at the sky face (primary_rays.rgen, and reflect_refract.rgen for sky in glass or water); a ray that hits no sky face at all keeps 10000. 0 = as before - the haze in front of the sky then also holds what the march gathered behind the sky box, so A/B the look on a fogged map. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_d3_decal_through, 1) /* DOOM 3'S DECALS SEEN THROUGH GLASS AND IN MIRRORS (Matt, 2026-12-18, mc_underground's airlock through the booth glass: "surfaces with decals might not be being drawn correctly when looking through glass"). Only the camera ray walked through the multiply decals (primary_rays.rgen skip_multiply_decals): a ray through glass or off a mirror (reflect_refract.rgen) stopped ON the first stain and drew it as the floor - a flat grey patch of the stain's own picture with no floor under it - and never applied the darkening marks among the effects (bullet holes, scorches, wounds: pt_decal_filter). 1 = that ray walks through them as the camera ray does (D3_DECAL_WALK deep, the same edge rule), multiplies their colour and the effects' darkening marks into the albedo of the surface it reaches, and adds the glow decals' light; a decal's own surface (pt_d3_decal_surface) is not carried. Needs pt_d3_decal_multiply. 0 = as before. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_light_factor_rays, 1) /* A LAMP'S light_factor REACHES ITS HIGHLIGHT WHICHEVER RAY FINDS IT (Matt, 2026-12-23, Doom 3 delta1: floor strip lamps at light_factor 0.01-0.05 still threw a bright glow on the glossy floor, which boiled wherever the floor's normal map was detailed - "I can turn the light_factor to 0 and it still casts light"; pt_light_mis 0 made it go away). light_factor scales the light a surface CASTS and was only ever in its light polygons (vertex_buffer.c copy_light), so only light sampling knew it. A reflection ray that finds the lamp itself returned the glow the lamp is DRAWN with - right for a mirror image, but pt_light_mis hands that ray most of a rough surface's highlight too (nearly all of it under a long light list), so the highlight came back at full strength, 20-100 times the lamp's light_factor, one ray a pixel: steady where neighbouring pixels reflect alike, boiling where a normal map turns each its own way. 1 = the part of the highlight the ray shares with light sampling (above pt_direct_roughness_threshold) is light cast, and takes the material's light_factor (material table word 13, MATERIAL_W13_LIGHT_FACTOR_SHIFT; vertex_buffer.h material_light_factor); the sharp reflection below the threshold stays the lamp as drawn. Both sides of the pt_light_mis split then carry the same light, so the highlight no longer depends on how long the cluster's list is. Nothing changes for a material at light_factor 1, with pt_light_mis 0, or for a lamp on a model. 0 = as before. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_pom_overlay, 1) /* SCREENS, GLOWS AND DECALS LIE IN THE RELIEF THEY ARE ON (primary_rays.rgen pom_overlay_trace; Matt, 2026-12-23, mars_city1's mcitydoor2 with a height map: "See how the screen and light float off the texture"). A Doom 3 GUI screen, see-through glow or decal is a flat face of its own a fraction of a unit over the wall; parallax slides the wall's picture into its height map and left them hanging at the front. 1 = where a height-mapped surface is under the camera ray, they are looked up where the relief is seen, so they move with it, edges and all. The camera's own view only, not mirrors or through glass. Doom 3 maps only (main.c writes 0 on the rest). 0 = flat, as before. Live. APPENDED AT THE END. */ \
	UBO_CVAR_DO(pt_pom_detail, 1) /* HOW FAR BELOW THE PIXEL'S OWN SIZE pt_pom 1 TRACES THE HEIGHT MAP, in mip levels (path_tracer_rgen.h pom_trace_quadtree; Matt, 2026-12-23, the mars_city1 sflgrate2 floor: "crazy noise and shimmering when viewed at a weird angle", "moire"). The height mips hold MAXIMUM heights, so a level near the pixel's size closes a grate's slots into blocks that beat against the pixel grid, with a hard line where the level changes. 16 = always the full-size map (measured offline: error against an exact trace 10-27% -> under 1%, 2-5 -> 25-40 steps a pixel, pt_pom_max_steps still the cap). 0 = Remix's choice, as before. 1 since later that day: Matt measured 3-4 fps for 16, and with the last step kept inside its box 1 is as steady from frame to frame as 16 (offline, the reception cutscene's cameras: 4-7 steps for 18-24, 3-11% off the exact trace). Live. APPENDED AT THE END. */

/* FIELD LAYOUT of the path-tracer screen images (pt_fullres_fields / pt_field_offset).
 *
 * Q2RTX traces two "fields" that are packed side by side into the screen images,
 * field 1 starting at x == pt_field_offset.
 *
 * pt_fullres_fields == 0 (classic checkerboard): each field is width/2 wide and holds
 *   one checkerboard half of the screen. Reflection and refraction are split between
 *   the two fields, so a glass pixel gets either one or the other, and the two are
 *   interleaved and cross-blurred afterwards.
 *
 * pt_fullres_fields == 1 (full-resolution split): each field is a full width x height
  *   layer of the whole screen. Field 0 is the reflection layer, field 1 the refraction
 *   layer, and they are summed back together after lighting. Nothing is checkerboarded
 *   and every pixel gets both paths. This is what DLSS wants - checkerboard rendering
 *   is explicitly listed as a practice to avoid in the DLSS-RR integration guide (3.5).
   *   Field 1 is only lit where the two paths actually diverge, so the extra cost is
   *   proportional to how much glass and water is on screen, not to the frame.
   *
   * pt_fullres_fields == 2 (half-resolution split): as above, but the two layers are
   *   traced on alternating rows and the combine pass fills the untraced rows from
   *   their neighbour. Same ray count as the classic checkerboard without the
   *   interleave. Selected by pt_dlss_field_res 2.
 *
 * Note: comments inside the list below must stay on one line and precede the trailing
 * backslash, otherwise they terminate the macro. */
#define GLOBAL_UBO_VAR_LIST \
	GLOBAL_UBO_VAR_LIST_DO(int,             current_frame_idx) \
	GLOBAL_UBO_VAR_LIST_DO(int,             width) \
	GLOBAL_UBO_VAR_LIST_DO(int,             height)\
	GLOBAL_UBO_VAR_LIST_DO(int,             current_gpu_slice_width) \
	\
	GLOBAL_UBO_VAR_LIST_DO(int,             medium) \
	GLOBAL_UBO_VAR_LIST_DO(float,           time) \
	GLOBAL_UBO_VAR_LIST_DO(int,             first_person_model) \
	GLOBAL_UBO_VAR_LIST_DO(int,             environment_type) \
	\
	GLOBAL_UBO_VAR_LIST_DO(vec3,            sun_direction) \
	GLOBAL_UBO_VAR_LIST_DO(float,           bloom_intensity) \
	GLOBAL_UBO_VAR_LIST_DO(vec3,            sun_tangent) \
	GLOBAL_UBO_VAR_LIST_DO(float,           sun_tan_half_angle) \
	GLOBAL_UBO_VAR_LIST_DO(vec3,            sun_bitangent) \
	GLOBAL_UBO_VAR_LIST_DO(float,           sun_bounce_scale) \
	GLOBAL_UBO_VAR_LIST_DO(vec3,            sun_color) \
	GLOBAL_UBO_VAR_LIST_DO(float,           sun_cos_half_angle) \
	GLOBAL_UBO_VAR_LIST_DO(vec3,            sun_direction_envmap) \
	GLOBAL_UBO_VAR_LIST_DO(int,             sun_visible) \
	\
	GLOBAL_UBO_VAR_LIST_DO(float,           sky_transmittance) \
	GLOBAL_UBO_VAR_LIST_DO(float,           sky_phase_g) \
	GLOBAL_UBO_VAR_LIST_DO(float,           sky_amb_phase_g) \
	GLOBAL_UBO_VAR_LIST_DO(float,           sun_solid_angle) \
	\
	GLOBAL_UBO_VAR_LIST_DO(vec3,            physical_sky_ground_radiance) \
	GLOBAL_UBO_VAR_LIST_DO(int,             physical_sky_flags) \
	\
	GLOBAL_UBO_VAR_LIST_DO(float,           sky_scattering) \
	GLOBAL_UBO_VAR_LIST_DO(float,           temporal_blend_factor) \
	GLOBAL_UBO_VAR_LIST_DO(int,             planet_albedo_map) \
	GLOBAL_UBO_VAR_LIST_DO(int,             planet_normal_map) \
	\
	GLOBAL_UBO_VAR_LIST_DO(int,             sky_first_row) /* physical_sky.comp's first row (vkpt_sky_work_t) */ \
	GLOBAL_UBO_VAR_LIST_DO(int ,            num_static_lights) \
	GLOBAL_UBO_VAR_LIST_DO(uint,            num_static_primitives) \
	GLOBAL_UBO_VAR_LIST_DO(int,             cluster_debug_index) \
	\
	GLOBAL_UBO_VAR_LIST_DO(int,             water_normal_texture) \
	GLOBAL_UBO_VAR_LIST_DO(float,           pt_env_scale) \
	GLOBAL_UBO_VAR_LIST_DO(float,           cylindrical_hfov) \
	GLOBAL_UBO_VAR_LIST_DO(float,           cylindrical_hfov_prev) \
	\
	GLOBAL_UBO_VAR_LIST_DO(int,             pt_swap_checkerboard) \
	GLOBAL_UBO_VAR_LIST_DO(float,           shadow_map_depth_scale) \
	GLOBAL_UBO_VAR_LIST_DO(float,           god_rays_intensity) \
	GLOBAL_UBO_VAR_LIST_DO(float,           god_rays_eccentricity) \
	\
	/* rerelease per-map fog from worldspawn - see src/client/mapfog.c. */ \
	/* KEEP IN GROUPS OF EXACTLY FOUR SCALARS - see the note at the top. */ \
	GLOBAL_UBO_VAR_LIST_DO(int,             fog_enable) \
	GLOBAL_UBO_VAR_LIST_DO(float,           fog_density) \
	GLOBAL_UBO_VAR_LIST_DO(float,           fog_hf_density) \
	GLOBAL_UBO_VAR_LIST_DO(float,           fog_hf_falloff) \
	\
	GLOBAL_UBO_VAR_LIST_DO(float,           fog_hf_start_z) /* world Z, TOP of the band    */ \
	GLOBAL_UBO_VAR_LIST_DO(float,           fog_hf_end_z)   /* world Z, BOTTOM of the band */ \
	GLOBAL_UBO_VAR_LIST_DO(float,           fog_color_r) \
	GLOBAL_UBO_VAR_LIST_DO(float,           fog_color_g) \
	\
	GLOBAL_UBO_VAR_LIST_DO(float,           fog_color_b) \
	GLOBAL_UBO_VAR_LIST_DO(float,           fog_hf_start_r) \
	GLOBAL_UBO_VAR_LIST_DO(float,           fog_hf_start_g) \
	GLOBAL_UBO_VAR_LIST_DO(float,           fog_hf_start_b) \
	\
	GLOBAL_UBO_VAR_LIST_DO(float,           fog_hf_end_r) \
	GLOBAL_UBO_VAR_LIST_DO(float,           fog_hf_end_g) \
	GLOBAL_UBO_VAR_LIST_DO(float,           fog_hf_end_b) \
	/* model lights sit contiguously after the static ones in light_buffer, */ \
	/* so the fog march reads [num_static_lights, +fog_num_model_lights).   */ \
	GLOBAL_UBO_VAR_LIST_DO(int,             fog_num_model_lights) \
	\
	GLOBAL_UBO_VAR_LIST_DO(float,           fog_hf_color_start_z) /* world Z where the colour is all fog_hf_start_* */ \
	GLOBAL_UBO_VAR_LIST_DO(float,           fog_hf_color_end_z)   /* and where it is all fog_hf_end_* - see mapfog.c */ \
	GLOBAL_UBO_VAR_LIST_DO(int,             fog_color_layers) /* cl_fog_rerelease: getFogColor blends both fogs' colours */ \
	GLOBAL_UBO_VAR_LIST_DO(float,           fog_hf_color_pad1) \
	\
	GLOBAL_UBO_VAR_LIST_DO(int,             fog_mode) /* 0 off, 1 sun-only, 2 local lights */ \
	GLOBAL_UBO_VAR_LIST_DO(int,             fog_camera_cluster) /* -1 if outside the world */ \
	GLOBAL_UBO_VAR_LIST_DO(float,           fog_sky_fade) /* 0..1 sky exposure, eased; see main.c */ \
	GLOBAL_UBO_VAR_LIST_DO(int,             fog_sky_trace) /* 1 = trace real sky visibility */ \
	\
	/* The MAP's skybox radiance. sun_color_ubo.sky_color is written only by  */ \
	/* physical_sky.comp, so it is ZERO on every map using its own skybox -   */ \
	/* which is all of them here. This comes from avg_envmap_color instead.   */ \
	GLOBAL_UBO_VAR_LIST_DO(float,           fog_sky_r) \
	GLOBAL_UBO_VAR_LIST_DO(float,           fog_sky_g) \
	GLOBAL_UBO_VAR_LIST_DO(float,           fog_sky_b) \
	/* Seconds of the frame just rendered, for the froxel grid's temporal blend. */ \
	/* pt_fog_froxel_history is a PER-FRAME weight, so without this its time    */ \
	/* constant is measured in frames and the fog converges at whatever rate    */ \
	/* the machine happens to be running at - see froxel_scatter.comp.          */ \
	GLOBAL_UBO_VAR_LIST_DO(float,           fog_frame_time) \
	\
	/* cl_volumetric_fog_density / cl_fog_scale - how much denser the LOCAL   */ \
	/* LIGHT half of the fog is than the sky/sun half. The densities above    */ \
	/* already carry cl_fog_scale and drive the sun term in every mode; this  */ \
	/* multiplies the local term only, so cl_fog 3 gets its own density while */ \
	/* the sky fog stays on cl_fog_scale. 1 = the two match.                  */ \
	/* Padded to a full four scalars - see the alignment note at the top.     */ \
	GLOBAL_UBO_VAR_LIST_DO(float,           fog_vol_density_ratio) \
	/* pt_fog_froxel_dyn_split: how many of the model lights are brush-entity */ \
	/* emissive surfaces, placed lights and map lasers (the fixtures).        */ \
	/* main.c moves them to the front of the model lights,                    */ \
	/* so fog_light_static_count keeps them on the long froxel history.       */ \
	GLOBAL_UBO_VAR_LIST_DO(int,             fog_num_bmodel_lights) \
	/* 1 = god_rays_filter.comp runs this frame (main.c god_rays_enabled; D3D12 */ \
	/* world.c's `fog`). It applies the Quake III fog brushes to the eye's leg */ \
	/* and bounce 0's; reflect_refract.rgen's later bounces add their own legs */ \
	/* only then, or a bent path would get the far legs' fog without the near. */ \
	GLOBAL_UBO_VAR_LIST_DO(int,             fog_filter_active) \
	/* frames since the camera last CUT (main.c vkpt_prepare_frame, 0 on the  */ \
	/* cut frame; huge when pt_fog_froxel_cut is 0). The froxel history     */ \
	/* blend keeps at most n/(n+1) of the history, a running mean from the  */ \
	/* cut on, rather than the old view's fog at 0.99. Was fog_pad2.         */ \
	GLOBAL_UBO_VAR_LIST_DO(float,           fog_history_frames) \
	\
	GLOBAL_UBO_VAR_LIST_DO(int,             pt_fullres_fields) /* see FIELD LAYOUT note above */ \
	GLOBAL_UBO_VAR_LIST_DO(int,             pt_field_offset) /* x offset / width of one field */ \
	GLOBAL_UBO_VAR_LIST_DO(int,             pt_prev_field_offset) /* previous frame's value */ \
	GLOBAL_UBO_VAR_LIST_DO(int,             pt_denoiser_present) /* A-SVGF *or* DLSS-RR is denoising */ \
	\
	GLOBAL_UBO_VAR_LIST_DO(int,             num_cameras) \
	GLOBAL_UBO_VAR_LIST_DO(int,             screen_image_width) \
	GLOBAL_UBO_VAR_LIST_DO(int,             screen_image_height) \
	GLOBAL_UBO_VAR_LIST_DO(int,             prev_gpu_slice_width) \
	\
	GLOBAL_UBO_VAR_LIST_DO(int,             prev_width) \
	GLOBAL_UBO_VAR_LIST_DO(int,             prev_height)\
	GLOBAL_UBO_VAR_LIST_DO(float,           inv_width) \
	GLOBAL_UBO_VAR_LIST_DO(float,           inv_height) \
	\
	GLOBAL_UBO_VAR_LIST_DO(int,             unscaled_width) \
	GLOBAL_UBO_VAR_LIST_DO(int,             unscaled_height) \
	GLOBAL_UBO_VAR_LIST_DO(int,             taa_image_width) \
	GLOBAL_UBO_VAR_LIST_DO(int,             taa_image_height) \
	\
	GLOBAL_UBO_VAR_LIST_DO(int,             taa_output_width) \
	GLOBAL_UBO_VAR_LIST_DO(int,             taa_output_height) \
	GLOBAL_UBO_VAR_LIST_DO(int,             prev_taa_output_width) \
	GLOBAL_UBO_VAR_LIST_DO(int,             prev_taa_output_height) \
	\
	GLOBAL_UBO_VAR_LIST_DO(vec2,            sub_pixel_jitter) \
	GLOBAL_UBO_VAR_LIST_DO(float,           prev_adapted_luminance) \
	GLOBAL_UBO_VAR_LIST_DO(float,           tonemap_hdr_clamp_strength) \
	GLOBAL_UBO_VAR_LIST_DO(vec4,            fs_blend_color) \
	\
	GLOBAL_UBO_VAR_LIST_DO(vec4,            world_center) \
	GLOBAL_UBO_VAR_LIST_DO(vec4,            world_size) \
	GLOBAL_UBO_VAR_LIST_DO(vec4,            world_half_size_inv) \
	\
	GLOBAL_UBO_VAR_LIST_DO(vec4,            cam_pos) \
	GLOBAL_UBO_VAR_LIST_DO(mat4,            V) \
	GLOBAL_UBO_VAR_LIST_DO(mat4,            invV) \
	GLOBAL_UBO_VAR_LIST_DO(mat4,            V_prev) \
	GLOBAL_UBO_VAR_LIST_DO(mat4,            P) \
	GLOBAL_UBO_VAR_LIST_DO(mat4,            invP) \
	GLOBAL_UBO_VAR_LIST_DO(mat4,            P_prev) \
	GLOBAL_UBO_VAR_LIST_DO(mat4,            invP_prev) \
	GLOBAL_UBO_VAR_LIST_DO(mat4,            environment_rotation_matrix) \
	GLOBAL_UBO_VAR_LIST_DO(mat4,            shadow_map_VP) \
	GLOBAL_UBO_VAR_LIST_DO(mat4,            security_camera_data[MAX_CAMERAS]) \
	GLOBAL_UBO_VAR_LIST_DO(ShaderFogVolume, fog_volumes[MAX_FOG_VOLUMES]) \
	\
	/* Underwater warp strength, 0..1, eased by R_RenderFrame_RTX. This, not   */ \
	/* `medium`, is what the shaders test: the fade has to be a continuous     */ \
	/* quantity, or breaking the surface would move every sample position on   */ \
	/* screen within a single frame. The _prev copy, with time_prev, is what   */ \
	/* lets primary_rays.rgen build a correct motion vector ACROSS the fade     */ \
	/* rather than only once it has settled.                                   */ \
	GLOBAL_UBO_VAR_LIST_DO(float,           water_warp) \
	GLOBAL_UBO_VAR_LIST_DO(float,           water_warp_prev) \
	GLOBAL_UBO_VAR_LIST_DO(float,           time_prev) \
	GLOBAL_UBO_VAR_LIST_DO(int,             weapon_left_handed) \
	\
	/* CAMERA PROJECTION - see PROJECTION_* in constants.h and projection.glsl.  */ \
	/* projection_fov_scale is the half-extent, in that projection's own plane   */ \
	/* coordinates, that the screen edge maps to; prepare_ubo computes it on the */ \
	/* CPU because it is one transcendental per frame rather than one per pixel. */ \
	/* The _prev copy is what lets a reprojection run through LAST frame's warp, */ \
	/* so a FOV change does not smear the whole picture for a frame.             */ \
	/* Two vec2 fill exactly one 16-byte std140 slot, and pt_projection then     */ \
	/* gets a padded group of its own - see the alignment note at the top.       */ \
	/* PLACED LAST, immediately before the cvar list, so nothing above moves.    */ \
	GLOBAL_UBO_VAR_LIST_DO(vec2,            projection_fov_scale) \
	GLOBAL_UBO_VAR_LIST_DO(vec2,            projection_fov_scale_prev) \
	\
	GLOBAL_UBO_VAR_LIST_DO(int,             pt_projection) \
	GLOBAL_UBO_VAR_LIST_DO(int,             projection_pad0) \
	/* LAST FRAME'S sub_pixel_jitter (main.c prepare_ubo), in the two pads this */ \
	/* slot had, so nothing moves. pt_dlss_reflect_flow (reflect_flow.comp)     */ \
	/* turns where it finds a patch in last frame's picture into a vector.     */ \
	GLOBAL_UBO_VAR_LIST_DO(float,           sub_pixel_jitter_prev_x) \
	GLOBAL_UBO_VAR_LIST_DO(float,           sub_pixel_jitter_prev_y) \
	\
	/* SKY EXPOSURE VOLUME (pt_fog_sky_exposure), baked per map by god_rays.c. */ \
	/* World position of voxel (0,0,0)'s corner, the voxel edge length, the    */ \
	/* part of the SKY_EXPOSURE_DIM_* allocation this map uses, and whether    */ \
	/* the bake has finished and may be read. Two full std140 slots.           */ \
	GLOBAL_UBO_VAR_LIST_DO(vec3,            sky_exposure_origin) \
	GLOBAL_UBO_VAR_LIST_DO(float,           sky_exposure_voxel) \
	GLOBAL_UBO_VAR_LIST_DO(int,             sky_exposure_dim_x) \
	GLOBAL_UBO_VAR_LIST_DO(int,             sky_exposure_dim_y) \
	GLOBAL_UBO_VAR_LIST_DO(int,             sky_exposure_dim_z) \
	GLOBAL_UBO_VAR_LIST_DO(int,             sky_exposure_ready) \
	\
	/* QUAKE III SKY (q3stages.c vkpt_q3_sky_upload). The cloud layers of a     */ \
	/* Quake III sky shader, drawn over the far box (TEX_ENVMAP) by env_map -   */ \
	/* see q3_sky.glsl; q3_sky_num_layers 0 = none, the cube map is the sky.    */ \
	/* map_sun_active: the sun is the map's own (q3map_sun under its skybox),   */ \
	/* not the physical sky's, so its light is sun_color here rather than what  */ \
	/* the sky pass sums into sun_color_ubo - see SUN_COLOR_RESOLVED.           */ \
	GLOBAL_UBO_VAR_LIST_DO(vec4,            q3_sky_layers[Q3_SKY_MAX_LAYERS * Q3_SKY_LAYER_VEC4S]) \
	GLOBAL_UBO_VAR_LIST_DO(int,             q3_sky_num_layers) \
	GLOBAL_UBO_VAR_LIST_DO(float,           q3_sky_cloud_height) \
	GLOBAL_UBO_VAR_LIST_DO(int,             map_sun_active) \
	GLOBAL_UBO_VAR_LIST_DO(int,             q3_quad_active) \
	/* A Quake 1 sky's LIGHT colour (pt_q1_sky_light_r/g/b, vkpt main.c):      */ \
	/* env_map, the sky as light, is multiplied by it; env_map_seen, the sky   */ \
	/* as drawn, is not. 1 1 1 for every other sky; w unused.                  */ \
	GLOBAL_UBO_VAR_LIST_DO(vec4,            q1_sky_light_tint) \
	/* A Quake 1 sky's FOG, as its rerelease draws it (QuakeSpasm r_skyfog):   */ \
	/* rgb = the map fog's colour as authored (display 0..1), a = how far the  */ \
	/* sky as DRAWN goes to it - worldspawn "_skyfog" x pt_q1_skyfog; 0 = none. */ \
	/* q3_sky_clouds mixes it in before the sky is made linear; env_map, the   */ \
	/* sky as light, never takes it. Right after a vec4, so nothing moves off  */ \
	/* its std140 alignment.                                                   */ \
	GLOBAL_UBO_VAR_LIST_DO(vec4,            q1_sky_fog) \
	\
	/* QUAKE III QUAD DAMAGE (q3stages.c vkpt_q3_quad_upload): powerups/quad's  */ \
	/* stage laid out as a sky cloud layer - the tcMod transform a b c d; e f,  */ \
	/* image index; colour x pt_q3_quad_emissive - for the models marked        */ \
	/* TEXTURE_FLAG_Q3_QUAD. q3_quad_active 0 = not loaded (not a Quake III map). */ \
	GLOBAL_UBO_VAR_LIST_DO(vec4,            q3_quad_layer[Q3_SKY_LAYER_VEC4S]) \
	\
	/* QUAKE III CLOUD SHADOWS (q3stages.c q3_cloud_shadow_upload,             */ \
	/* pt_q3_cloud_shadow; q3_sky.glsl q3_cloud_thickness): the sky's cloud     */ \
	/* layers (q3_sky_layers) laid flat over the world. k: how much of the sun  */ \
	/* the thickest cloud takes, the mip level they are read at; p: dome s/t    */ \
	/* per world unit (0 = off), the warmth of no cloud and of the thickest     */ \
	/* (its 10th and 95th percentiles), how much of the sky's light the         */ \
	/* thickest takes.                                                          */ \
	GLOBAL_UBO_VAR_LIST_DO(vec4,            q3_cloud_shadow_k) \
	GLOBAL_UBO_VAR_LIST_DO(vec4,            q3_cloud_shadow_p) \
	\
	/* 'MAT AUTHOR' (mat_author.c MAT_AuthorFillUBO): painting a map in photo    */ \
	/* mode. author_cursor: the brush cursor in render pixels, -1 = off the view;*/ \
	/* primary_rays.rgen reads back what is under it, tagged author_seq. The    */ \
	/* map: author_image (r_images index, 0 = not made yet, then any surface of */ \
	/* author_material counts), in slot author_slot (0 roughness, 1 metallic,   */ \
	/* 2 normals, 3 emissive, 4 height, 5 stained glass mask), author_map_w x  */ \
	/* author_map_h texels.                                                     */ \
	/* The brush, round:                                                        */ \
	/* centre x2 in texels (an even size sits on a texel corner), size in       */ \
	/* texels across; author_brush_valid 0 = not on the map.                    */ \
	/* author_lock_image: the F/P lock as a texture the map's size (r_images  */ \
	/* index, red 1 = a texel inside it), 0 = no lock: nothing outside paints. */ \
	/* author_line 1 = a line from the centre on by (author_line_dx2, _dy2),   */ \
	/* doubled texels, the brush swept along it; 2 (11-21) = a rectangle about */ \
	/* the centre, (author_line_dx2, _dy2) its half sides and author_rect_r2   */ \
	/* its corners' radius, doubled texels. author_stage >= 0: painting       */ \
	/* that Quake III stage's own map, read through its tcMods - st = (a s +  */ \
	/* b t, c s + d t) + offset from author_stage_tc (a b c d) and            */ \
	/* author_stage_tc_offset; author_stage_clamp: clampMap, no tiling.       */ \
	GLOBAL_UBO_VAR_LIST_DO(int,             author_active) \
	GLOBAL_UBO_VAR_LIST_DO(int,             author_seq) \
	GLOBAL_UBO_VAR_LIST_DO(int,             author_cursor_x) \
	GLOBAL_UBO_VAR_LIST_DO(int,             author_cursor_y) \
	GLOBAL_UBO_VAR_LIST_DO(int,             author_image) \
	GLOBAL_UBO_VAR_LIST_DO(int,             author_material) \
	GLOBAL_UBO_VAR_LIST_DO(int,             author_slot) \
	GLOBAL_UBO_VAR_LIST_DO(int,             author_brush_valid) \
	GLOBAL_UBO_VAR_LIST_DO(int,             author_map_w) \
	GLOBAL_UBO_VAR_LIST_DO(int,             author_map_h) \
	GLOBAL_UBO_VAR_LIST_DO(int,             author_center2_x) \
	GLOBAL_UBO_VAR_LIST_DO(int,             author_center2_y) \
	GLOBAL_UBO_VAR_LIST_DO(int,             author_brush_size) \
	GLOBAL_UBO_VAR_LIST_DO(int,             author_rect_r2) \
	GLOBAL_UBO_VAR_LIST_DO(int,             author_lock_image) \
	GLOBAL_UBO_VAR_LIST_DO(int,             author_pad1) \
	GLOBAL_UBO_VAR_LIST_DO(int,             author_pad2) \
	GLOBAL_UBO_VAR_LIST_DO(int,             author_line) \
	GLOBAL_UBO_VAR_LIST_DO(int,             author_line_dx2) \
	GLOBAL_UBO_VAR_LIST_DO(int,             author_line_dy2) \
	GLOBAL_UBO_VAR_LIST_DO(vec4,            author_stage_tc) \
	GLOBAL_UBO_VAR_LIST_DO(vec2,            author_stage_tc_offset) \
	GLOBAL_UBO_VAR_LIST_DO(int,             author_stage) \
	GLOBAL_UBO_VAR_LIST_DO(int,             author_stage_clamp) \
	\
	/* FROXEL GRID SIZE (pt_fog_froxel_grid, pt_fog_froxel_slices): the cells the */ \
	/* volumes were made with - god_rays.c's vkpt_froxel_grid, written by        */ \
	/* vkpt_god_rays_prepare_ubo - read by froxel_shared.h's FROXEL_GRID_X/Y/Z.  */ \
	/* One full std140 slot, placed before the cvar list like the groups above.  */ \
	GLOBAL_UBO_VAR_LIST_DO(int,             froxel_grid_x) \
	GLOBAL_UBO_VAR_LIST_DO(int,             froxel_grid_y) \
	GLOBAL_UBO_VAR_LIST_DO(int,             froxel_grid_z) \
	GLOBAL_UBO_VAR_LIST_DO(int,             froxel_grid_pad) \
	\
	/* THE ARCADE MACHINE'S TUBE (client d3_arcade_crt; material.c          */ \
	/* vkpt_d3_gui_crt_ubo, crt_screen.glsl): the cabinet screen's picture  */ \
	/* texture, as a material's emissive_texture names it, and its tube -   */ \
	/* 0 none, 1 a TV (240 lines), 2 a VGA monitor (480). One std140 slot.  */ \
	GLOBAL_UBO_VAR_LIST_DO(int,             crt_screen_texture) \
	GLOBAL_UBO_VAR_LIST_DO(int,             crt_screen_mode) \
	/* was crt_screen_pad1: MOVING LIGHTS SHADED EXACTLY (fog_medium.glsl   */ \
	/* fog_light_exact_count) - how many model lights main.c packed right   */ \
	/* after the fixtures as moving editor lights (dlight_t.fog_exact).     */ \
	GLOBAL_UBO_VAR_LIST_DO(int,             fog_num_exact_lights) \
	/* was crt_screen_pad2: FLASHES AND PROJECTILES ARE NEVER MISSED       */ \
	/* (pt_fog_dyn_smooth) - how many of the LAST model lights are Flow's  */ \
	/* (an explosion's, a fireball's), which the froxel fog reads every    */ \
	/* frame too. They stay last (main.c vkpt_flow_set_env).               */ \
	GLOBAL_UBO_VAR_LIST_DO(int,             fog_num_flow_lights) \
	\
	/* HEAT HAZE (Doom 3's heatHaze programs; transparency.c vkpt_haze_fill_ubo, */ \
	/* primary_rays.rgen bend_through_haze): how many quads, then each one as   */ \
	/* HAZE_QUAD_VEC4S vec4s - its (0, 0) corner and plane, its normal and      */ \
	/* strength, its two in-plane duals and scroll, its (s, t) at (0, 0) and    */ \
	/* along the duals, its normal map and mask. Full std140 slots.             */ \
	/* The two ints after haze_count were pads: PINNED LIGHTS (pt_light_pin,  */ \
	/* vertex_buffer.c LIGHT PINS) - each cluster's light_pin_slots pinned   */ \
	/* lights sit at light_list_lights[light_pin_base + cluster * slots].    */ \
	/* The last was a pad too: RAY COUNT (path_tracer_rgen.h count_ray) - 1  */ \
	/* while photo mode's stats panel is up (main.c draw_accumulation_stats). */ \
	GLOBAL_UBO_VAR_LIST_DO(int,             haze_count) \
	GLOBAL_UBO_VAR_LIST_DO(int,             light_pin_base) \
	GLOBAL_UBO_VAR_LIST_DO(int,             light_pin_slots) \
	GLOBAL_UBO_VAR_LIST_DO(int,             count_rays) \
	GLOBAL_UBO_VAR_LIST_DO(vec4,            haze_quads[MAX_HAZE_QUADS * HAZE_QUAD_VEC4S]) \
	\
	/* STAINED GLASS SHAFTS IN THE GOD RAYS MARCH (pt_fog_window_march; main.c  */ \
	/* fog_window_list): how many window lights the march shades this frame,   */ \
	/* then their light_polys indices four to a vec4 (floats - exact this far). */ \
	/* The froxel grid leaves exactly these out (fog_window_marched). 0 while   */ \
	/* fog_window_in_march() is off. Full std140 slots.                         */ \
	/* The first two pads after the count are now THE EYE (main.c d3_eye_adapt, */ \
	/* tone_mapping_curve.comp): 1 - how much it adapts, so 0 (a zeroed UBO, and */ \
	/* every map but Doom 3's) is the usual eye; and how many seconds a flash   */ \
	/* must last before the steady eye follows it up (d3_eye_hold).             */ \
	/* The last pad is now A SUN SMALLER THAN ITS DISC (physical_sky.c SUN SIZE  */ \
	/* BELOW A DEGREE): the sunlight sampled in its cone is times 1 + this, so 0 */ \
	/* (a zeroed UBO, every sky but Mars') leaves it as it was.                  */ \
	GLOBAL_UBO_VAR_LIST_DO(int,             fog_num_windows) \
	GLOBAL_UBO_VAR_LIST_DO(float,           eye_adapt_lift) \
	GLOBAL_UBO_VAR_LIST_DO(float,           eye_adapt_hold) \
	GLOBAL_UBO_VAR_LIST_DO(float,           sun_cone_gain) \
	GLOBAL_UBO_VAR_LIST_DO(vec4,            fog_window_lights[MAX_FOG_WINDOWS / 4]) \
	\
	UBO_CVAR_LIST // WARNING: Do not put any other members into global_ubo after this: the CVAR list is not vec4-aligned

BEGIN_SHADER_STRUCT( ModelInstance )
{
	mat4 transform;
	mat4 transform_prev;

	uint material;
	int cluster;
	uint source_buffer_idx;
	uint prim_count;

	uint prim_offset_curr_pose_curr_frame;
	uint prim_offset_prev_pose_curr_frame;
	uint prim_offset_curr_pose_prev_frame;
	uint prim_offset_prev_pose_prev_frame;
	
	float pose_lerp_curr_frame;
	float pose_lerp_prev_frame;
	int iqm_matrix_offset_curr_frame;
	int iqm_matrix_offset_prev_frame;

	int frame;
	float alpha;
	uint render_buffer_idx;
	uint render_prim_offset;

	// cl_blood_skin (blood_skin.c): this mesh's blood mask, slot + 1 (0 = none),
	// and the blood's linear colour
	uint blood_skin;
	float blood_r;
	float blood_g;
	float blood_b;

	// TEXTURE_FLAG_* added to each of this mesh's triangles' own (instance_geometry.comp,
	// load_and_transform_triangle): TEXTURE_FLAG_Q3_QUAD
	uint texture_flags;
	uint instance_pad0;
	uint instance_pad1;
	uint instance_pad2;

	// THE BLOODY MELT (vkpt main.c d3_burn_instance, instance_pad0 bit 30): the
	// floor the melting body lies on, and its height above it
	float melt_z0;
	float melt_height;
	// A DOOM 3 CROSS-FADE (vkpt main.c d3_fade_instance): the second look this
	// mesh's material is fading to, as its material index + 1 (0 = none), and
	// that look's share now, 0-1
	uint fade_material;
	float fade_amount;
	// HOLES IN A SKIN SUIT (vkpt main.c d3_holes_instance): this mesh's holes,
	// d3_hole_count of them from d3_hole_first in InstanceBuffer.d3_holes;
	// 0 = none (masked_test.h pt_logic_masked cuts through them)
	uint d3_hole_first;
	uint d3_hole_count;
	uint d3_hole_pad0;
	uint d3_hole_pad1;
}
END_SHADER_STRUCT( ModelInstance )

BEGIN_SHADER_STRUCT( ShaderFogVolume )
{
	vec3 mins;
	uint is_active;
	vec3 maxs;
	float pad2;
	vec3 color;
	float pad3;
	vec4 density;
}
END_SHADER_STRUCT( ShaderFogVolume )

BEGIN_SHADER_STRUCT( InstanceBuffer )
{
	uint            animated_model_indices   [MAX_MODEL_INSTANCES];
	uint            model_current_to_prev    [MAX_MODEL_INSTANCES];
	uint            model_prev_to_current    [MAX_MODEL_INSTANCES];
	ModelInstance   model_instances          [MAX_MODEL_INSTANCES];
	uint            mlight_prev_to_current   [MAX_MODEL_LIGHTS];
	uint            tlas_instance_prim_offsets[MAX_TLAS_INSTANCES];
	int             tlas_instance_model_indices[MAX_TLAS_INSTANCES];
	// HOLES IN A SKIN SUIT: the frame's, D3_HOLE_FLOATS each (constants.h).
	// Floats, not vec4s, so the C and GLSL layouts agree after the int array.
	// In the part uploaded whole every frame (from mlight_prev_to_current on)
	float           d3_holes                 [MAX_D3_HOLES * D3_HOLE_FLOATS];
}
END_SHADER_STRUCT( InstanceBuffer )


#ifndef VKPT_SHADER

typedef struct QVKUniformBuffer_s {
#define GLOBAL_UBO_VAR_LIST_DO(type, name) type name;
	GLOBAL_UBO_VAR_LIST
#undef  GLOBAL_UBO_VAR_LIST_DO
} QVKUniformBuffer_t;

#else

struct GlobalUniformBuffer {
#define GLOBAL_UBO_VAR_LIST_DO(type, name) type name;
	GLOBAL_UBO_VAR_LIST
#undef  GLOBAL_UBO_VAR_LIST_DO
};

layout(set = GLOBAL_UBO_DESC_SET_IDX, binding = GLOBAL_UBO_BINDING_IDX, std140) uniform UBO {
	GlobalUniformBuffer global_ubo;
};

layout(set = GLOBAL_UBO_DESC_SET_IDX, binding = GLOBAL_INSTANCE_BUFFER_BINDING_IDX) readonly buffer InstanceSSBO {
	InstanceBuffer instance_buffer;
};

/*
=================
spec_q3

QUAKE III CODE, COMPILED IN OR OUT (Matt, 2026-11-17: Quake II maps "a few fps
slower" since the Quake III work). Every Quake III feature in the shaders sits
behind a runtime test that a Quake II map never passes, but the compiler sizes
the registers for the code all the same: measured on the Vulkan ray query
builds, indirect lighting went from 96 to 128 registers (bounce 2: 80 -> 96) for
the stage programs alone, god_rays from 80 to 100 for the fog brushes, direct
lighting with caustics from 96 to 128 for the glass caustics.

So this specialization constant decides, and the pipelines are made with it
(main.c's vkpt_q3_shaders_update): 0 on a map that has none of it, where the
driver drops the code; 1 (the default, so a pipeline made without it keeps
everything) on a Quake III map, or wherever a material uses one of the features.
Behind it: shader stage programs (q3_stages.glsl), Quake III sky clouds
(q3_sky.glsl), the map's own sun (map_sun_active), Quake III portals, fog
brushes (fog_q3.glsl), the quad damage look, alpha glass, glass caustics and
caustic_ripple. Not the cloak, which every map has.
=================
*/
layout(constant_id = SPEC_Q3_CONSTANT_ID) const uint spec_q3 = 1;
#define Q3_SHADERS (spec_q3 != 0u)

/*
=================
spec_q3_program_pass

THE PROGRAMS IN A PASS OF THEIR OWN (primary_rays.rgen; Matt, 2026-12-08, d3/enpro:
primary rays 2 ms at 4K "for an area that didn't seem to have alpha effects").
Measured there: the stage programs' code alone - not their work - takes the primary
rays from 128 registers to 168, 1.36 ms against 0.91 at 3253x1701; a Doom 3 map has
the code in for its programs (decals/splat3 the first). So with the code in:
  1 = the camera rays with every Quake III feature but the programs (caustic glass,
      masks, sky, portals kept), at 128; a pixel whose surface has a program adds
      its tile to PT_TILE_LIST_PROGRAMS (constants.h) and stops, writing nothing;
  2 = over that list only, everything, for those pixels alone (the rest of each
      tile was done by 1).
0 (the default) = one pass, the programs inline. pt_q3_program_pass 0 for an A/B.
=================
*/
layout(constant_id = SPEC_Q3_PROGRAM_PASS_CONSTANT_ID) const uint spec_q3_program_pass = 0;

/*
=================
fog_sun_is_the_sky

Whether the SKY's contribution to the map fog is left to cl_fog 1's sun term
instead of cl_fog 3's own ambient sky term. PHYSICAL SKY ONLY - a map drawing its
own skybox has no sun, so there would be nothing to leave it to, and cl_fog 3
there is unchanged.

WHAT THIS DOES, and what it deliberately does NOT do.

The froxel grid and the march BOTH already compute the sun term - shadow map,
Henyey-Greenstein phase about the sun direction, god_rays_intensity * 0.0001.
That term IS cl_fog 1's fog. So "use cl_fog 1's sky fog" needs nothing added and
nothing composited: the sun is already there in both estimators.

All this does is stop cl_fog 3 ALSO adding its ambient, isotropic, unshadowed sky
term on top of it - `fog_sky_inscatter` in fog_medium.glsl returns 0. One site.

An earlier version also cleared fog_lights in god_rays.comp and made
god_rays_filter.comp ADD the march to the grid rather than replacing it. That
DOUBLE-COUNTED THE SUN and is reverted; see the note at the assignment in
god_rays_filter.comp before trying it again.
=================
*/
bool fog_sun_is_the_sky()
{
	// pt_fog_sky_sun_only is the fog menu's "physical sky fog" choice: 1 = fast
	// (the march carries the shadow-mapped sun, no sky ray), 0 = accurate (the
	// grid adds the traced sky term too). The sun is pt_fog_scale_sun, the sky
	// term pt_fog_scale_skybox ("sky light"), so each can be tuned on its own.
	return global_ubo.pt_fog_sky_sun_only != 0
	    && global_ubo.environment_type == ENVIRONMENT_DYNAMIC;
}

/*
=================
fog_sun_in_march

Whether the shadow-mapped SUN is carried by the per-pixel march (god_rays.comp)
rather than by the froxel grid. Under the physical sky this is ALWAYS true, in
fast and accurate mode alike.

It used to be fog_sun_is_the_sky(), so accurate mode (pt_fog_sky_sun_only 0) put
the sun back in the grid - and the grid's coarse cells plus its 3x3x3 blur carry
sunlit air through walls, which is sun fog leaking indoors (Matt, 2026-10-02).
The two choices are separate: WHERE the sun is computed is fixed to the march;
pt_fog_sky_sun_only now only decides whether the grid ALSO adds the traced sky
ambient (fog_sky_inscatter). The three sun-split sites key off this predicate -
froxel_scatter.comp skips its sun, god_rays.comp drops its local half,
god_rays_filter.comp adds rather than replaces - so they cannot disagree.

A map's OWN sun (Quake III's q3map_sun, map_sun_active) is the same shadow-mapped
sun under a skybox, and it leaked the same way through q3dm0's roofs (Matt,
2026-11-16) while only the physical sky went to the march. Both now do.
main.c's god_rays_march_discarded mirrors this through fog_march_discarded.
=================
*/
bool fog_sun_in_march()
{
	return global_ubo.environment_type == ENVIRONMENT_DYNAMIC
	    || (Q3_SHADERS && global_ubo.map_sun_active != 0);
}

/*
=================
fog_sun_scale

The sun term's brightness. With fog on this is pt_fog_scale_sun - the "physical
sky" knob - on every map, so the same setting gives the same shafts everywhere.
With fog off (or underwater, where prepare_ubo clears fog_enable) the classic
god rays keep gr_intensity, exactly as the base game has always had them.
=================
*/
float fog_sun_scale()
{
	return (global_ubo.fog_enable != 0) ? global_ubo.pt_fog_scale_sun
	                                    : global_ubo.god_rays_intensity;
}

/* The fixed density the LOCAL-LIGHT half of the fog is rendered at, relative to
   the sun's. Every map's medium is normalised to a peak of 1 (mapfog.c), and at
   that density the local lights would be ~20x too bright against the sun - the
   old per-map cfgs carried this as cl_volumetric_fog_density / cl_fog_scale,
   which came out at 0.01 on most of them. It is a calibration constant, not a
   setting: the per-source pt_fog_scale_* knobs are what move it. */
#define FOG_LOCAL_DENSITY 0.05

/*
=================
fog_accum_march

PHOTO MODE FOG. True while accumulation rendering is running (the only time
temporal_blend_factor is non-zero - asvgf_taau.comp averages each frame into
IMG_HQ_COLOR_INTERLEAVED) and pt_fog_accum_march is on.

Accumulation mode is the ground-truth image, and the gameplay fog path cannot be
part of one. The froxel grid is a 160x88 volume with an EMA history and a 3x3x3
cross-cell blur, and even without the grid god_rays_filter.comp bilaterally
upsamples a HALF-resolution march whose sub-pixel (GetRotatedGridOffset) is the
same every frame. Every one of those is a filter: averaging more frames of them
converges to the filtered answer, not to the fog.

So in photo mode the march does all of it, per pixel, at full resolution:
  god_rays.comp          one march per pixel, white-noise sampling seeded by the
                         frame index (the blue-noise set repeats every 512
                         frames and would stop converging), local lights kept
                         even under fog_sun_is_the_sky()
  god_rays_filter.comp   reads that pixel's own march, no bilateral, no grid
  main.c                 does not dispatch the froxel passes at all
Each frame is then one independent estimate of the full integral, including the
reflected/refracted leg (pass_index 1) and the path tracer's own throughput
through glass and water, which the grid never had.
=================
*/
bool fog_accum_march()
{
	return global_ubo.temporal_blend_factor > 0.0
	    && global_ubo.pt_fog_accum_march != 0.0;
}

/* True when god_rays_filter.comp replaces the march with the froxel grid at
   EVERY pixel (`result = grid`), so the march's output is never read. The CPU
   skips both march passes under the same test (god_rays_march_discarded in
   main.c, pt_fog_march_skip) and the filter skips its 5x5 upsample. Keep the
   two in step: a case this returns true for that the filter does NOT replace
   would composite a stale image. */
/*
=================
fog_window_in_march

STAINED GLASS SHAFTS IN THE GOD RAYS MARCH (pt_fog_window_march). True when this
frame's window lights - the fog_num_windows the UBO lists - are shaded by the
march (god_rays.comp march_windows) instead of the froxel grid:
  froxel_scatter.comp    leaves exactly those lights out of its pick
                         (fog_medium.glsl fog_window_marched)
  god_rays.comp          marches them, with no randomness; where the grid
                         replaces the march (no sun in it) it marches ONLY them
  god_rays_filter.comp   ADDS the march to the grid instead of replacing it
  main.c                 dispatches the march (god_rays_march_discarded)
main.c (fog_window_list) decides the rest and lists none otherwise: the cvar on,
fog on at cl_fog 3, the grid running, pt_fog_froxel_reflect not 1 (the march
then keeps every light for the reflections). Never in photo mode, whose own
march samples them unbiased - what Matt saw looking right.
=================
*/
bool fog_window_in_march()
{
	return global_ubo.fog_num_windows > 0 && !fog_accum_march();
}

bool fog_march_discarded()
{
	return global_ubo.fog_enable != 0
	    && global_ubo.pt_fog_froxel > 0.0
	    && int(global_ubo.pt_fog_froxel_reflect) != 1
	    && !fog_accum_march()
	    && !fog_sun_in_march()
	    && !fog_window_in_march();
}

#endif

#undef UBO_CVAR_DO

#endif  /*_GLOBAL_UBO_H_*/


