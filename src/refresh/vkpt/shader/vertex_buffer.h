/*
Copyright (C) 2018 Christoph Schied
Copyright (C) 2019-2021, NVIDIA CORPORATION. All rights reserved.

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

#ifndef _VERTEX_BUFFER_H_
#define _VERTEX_BUFFER_H_

#include "shader_structs.h"

//#define MAX_LIGHT_LISTS         (1 << 15)
#define MAX_LIGHT_LISTS         (1 << 14)
/* Every (cluster, light) pair the light lists hold. 1 << 22 in stock, cut to
   3200000 in 2023 when the whole LightBuffer was copied every frame; now
   pt_upload_ranges copies only as far as the lists were ever written, so the
   room costs memory only (4 B an entry, in the device buffer and each staging
   one). e1u1 with is_light 1 on many textures needed 3301397 and lost every
   model light (Matt, 2026-12-03: "Can we handle all these light sources?"). */
#define MAX_LIGHT_LIST_NODES    (1 << 23)
// PINNED LIGHTS (pt_light_pin, vertex_buffer.c LIGHT PINS): at most this many per
// cluster - a uvec4 in the samplers (light_lists.h light_pins)
#define LIGHT_PIN_MAX           4
#define LIGHT_COUNT_HISTORY     3 // one for previous frame rendered, one for current frame rendering, one for upload

#define MAX_IQM_MATRICES        32768

/* 8192 until 2026-11-30 (GitHub #35, "many indoor areas are way too dark"). A
   map past it lost every light from there on - and its light lists still named
   them, so those reads ran off the array into the lists. A Quake III light is
   one per texture repeat per triangle (bsp_mesh.c collect_one_light_poly), and
   Team Arena's maps reach about 21000 (mpteam5 Teamwerkz, the Dredwerkz remake;
   mpteam8 19000, q3dm12 and mpteam6 15000, q3dm11 11000 - counted offline from
   the .bsp files). A light's index is a ReSTIR id, 16 bits with 0xFFFD up
   reserved (restir.h). The upload copies only the lights in use
   (vkpt_light_upload_regions), so the size costs a map with fewer nothing. */
#define MAX_LIGHT_POLYS         32768
// Fog-only lights (lava): stored at the TOP of light_polys, from
// MAX_LIGHT_POLYS - num_fog_light_polys up, so their indices stay put while the
// model lights below them come and go. Read through fog_light_list_*.
#define MAX_FOG_LIGHT_POLYS     2048
#define MAX_FOG_LIGHT_LIST_NODES (1 << 19)
// 4 until the per-light volumetric scale arrived; p0..p3 were completely full
// (positions in xyz, colour in the three w's, then style/prev-style/type/spot
// profile), so there was no spare lane to steal and a fifth vec4 is the honest
// answer. Costs MAX_LIGHT_POLYS * 16 bytes = 512 KB of the light buffer.
/* 7 since 2026-12-03, the PER-TEXEL LIGHT (pt_light_texel): the sixth vec4 and
   the seventh's xy are the texture coordinates at the corners, the seventh's zw
   the texel-to-radiance scale and the emissive map's index (vertex_buffer.c
   copy_light, light_lists.h light_texel_color). Read only there - not by
   get_light_polygon, so nothing else holds them. Another 1 MB of the buffer;
   the upload copies only the lights in use. */
#define LIGHT_POLY_VEC4S        7
// 7th uint carries the dedicated roughness/metallic texture indices
/* Raised from 7 for dlss_guide_field. There are three spare bits beside
   next_frame in data[4] (MAX_PBR_MATERIALS is 8192, so next_frame needs 13 of
   the top 16) and the value would have fitted there, but a named word costs
   32KB across the whole table and leaves the next per-material knob somewhere
   obvious to go. */
/* Raised from 9 for albedo_strength: words 7 and 8 are full since the height
   map moved in. Low half of word 9 only, so the top half is the next knob's. */
/* Raised from 10 for caustic_ripple (2026-11-16): word 9's top half went to the
   Quake III program offset. Low half of word 10; its top half is spare. */
/* Raised from 11 for stained glass (2026-11-21): its switches and spread in
   the top half of word 10, its four other numbers as halves in 11 and 12. */
/* Raised from 13 for Quake 1's alternate frame set (2026-11-25): its first
   material + 1 in the low half of word 13 (animate_material); the top half is
   the next knob's. */
/* Raised from 14 for uv_scale (2026-12-11): its x,y as halves in word 14,
   normal_uv_scale's in word 15 (material_uv_scale). */
#define MATERIAL_UINTS          16

/* ModelInstance.frame on a Quake 1 brush entity: the world's animation step,
   with this bit when the entity's frame is not 0 - draw the other frame set
   ("+abasebtn" for "+0basebtn", main.c process_bsp_entity). */
#define ANIM_FRAME_ALTERNATE    0x40000000

// should match the same constant declared in material.h
#define MAX_PBR_MATERIALS      8192

#define LIGHT_TEXTURE_SCALE     0

#define ALIGN_SIZE_4(x, n)  ((x * n + 3) & (~3))

#define PRIMITIVE_BUFFER_BINDING_IDX 0
#define POSITION_BUFFER_BINDING_IDX 1
#define LIGHT_BUFFER_BINDING_IDX 2
#define LIGHT_COUNTS_HISTORY_BUFFER_BINDING_IDX 3
#define IQM_MATRIX_BUFFER_BINDING_IDX 4
#define READBACK_BUFFER_BINDING_IDX 5
#define TONE_MAPPING_BUFFER_BINDING_IDX 6
#define SUN_COLOR_BUFFER_BINDING_IDX 7
#define SUN_COLOR_UBO_BINDING_IDX 8
#define LIGHT_STATS_BUFFER_BINDING_IDX 9
#define SHARC_KEY_BUFFER_BINDING_IDX 10
#define SHARC_ACCUM_BUFFER_BINDING_IDX 11
#define SHARC_RESOLVED_BUFFER_BINDING_IDX 12
#define BLOOD_MOVE_BUFFER_BINDING_IDX 13      // BloodMove[], blood_move.comp's only
#define BLOOD_SKIN_BUFFER_BINDING_IDX 14      // cl_blood_skin's masks (blood_skin.c)
#define CAUSTIC_KEY_BUFFER_BINDING_IDX 15      // pt_caustics 2 - see shader/caustics.h
#define CAUSTIC_ACCUM_BUFFER_BINDING_IDX 16
#define CAUSTIC_RESOLVED_BUFFER_BINDING_IDX 17

// cl_blood_skin: one mask is BLOOD_SKIN_RES x BLOOD_SKIN_RES bytes over a mesh's
// texture space (0..1, wrapped), amount 0..255; mask s starts at byte s * RES * RES
#define BLOOD_SKIN_RES 256

// Spatial hash radiance cache (pt_sharc) - see shader/sharc.h. Must be a power of two.
#define SHARC_CAPACITY          (1 << 20)
#define SHARC_ACCUM_UINTS       8   // per entry: indirect rgb, sample count, direct rgb, unused
#define SHARC_RESOLVED_VEC4S    2   // per entry: indirect rgb + sample count, direct rgb + last frame

// Photon-traced caustics (pt_caustics 2) - see shader/caustics.h. Must be a power of two.
#define CAUSTIC_CAPACITY        (1 << 20)
#define CAUSTIC_ACCUM_UINTS     4   // per entry: this frame's light rgb (fixed point), photon count
#define CAUSTIC_RESOLVED_VEC4S  2   // per entry: the running mean rgb + frames behind it, then photons per frame
// (light, caustic glass) pairs the photons are shot for, written by caustics.c each
// frame into LightBuffer.caustic_emitters: vec4 0 = the glass's bounding sphere,
// vec4 1 = light index, first photon, photon count (as uint bits), expected count,
// vec4 2 = x: the reach, from the sphere's centre (caustic_reach_share).
#define MAX_CAUSTIC_EMITTERS    2048
#define CAUSTIC_EMITTER_VEC4S   3
// The photon pass's launch is CAUSTIC_LAUNCH_WIDTH wide and as tall as it needs.
#define CAUSTIC_LAUNCH_WIDTH    1024

#define VERTEX_BUFFER_WORLD 0
#define VERTEX_BUFFER_INSTANCED 1
#define VERTEX_BUFFER_FIRST_MODEL 2

#define SUN_COLOR_ACCUMULATOR_FIXED_POINT_SCALE 0x100000
#define SKY_COLOR_ACCUMULATOR_FIXED_POINT_SCALE 0x100

// A structure that is used in primitive buffers to store complete information about one triangle. 
// Its size is 8x float4 or 128 bytes to align with GPU cache lines.
// Path tracing accesses the primitive information in a very incoherent way, where every thread
// is likely to read a different primitive. Packing the info into one struct should reduce the
// total traffic from video memory by reading entire cache lines instead of sparse values from
// different buffers.
BEGIN_SHADER_STRUCT( VboPrimitive )
{
	vec3 pos0;
	uint material_id;

	vec3 pos1;
	int cluster;

	vec3 pos2;
	uint texture_flags;   // TEXTURE_FLAG_* - per-face, unlike material_id

	uvec3 normals;
	uint instance;

	uvec3 tangents;
	uint emissive_and_alpha;

	vec2 uv0;
	vec2 uv1;
	vec2 uv2;
	uvec2 custom0;  // The custom fields store motion for instanced meshes in the animated buffer,
	uvec2 custom1;  // or blend indices and weights for skinned meshes before they're animated.
	uvec2 custom2;
}
END_SHADER_STRUCT( VboPrimitive )


BEGIN_SHADER_STRUCT( LightBuffer )
{
	uint material_table[MAX_PBR_MATERIALS * MATERIAL_UINTS];
	// Quake III shader programs (q3stages.c) - see MAX_Q3_STAGE_VEC4S
	vec4 q3_stages[MAX_Q3_STAGE_VEC4S];
	vec4 light_polys[MAX_LIGHT_POLYS * LIGHT_POLY_VEC4S];
	uint light_list_offsets[MAX_LIGHT_LISTS];
	uint light_list_lights[MAX_LIGHT_LIST_NODES];
	float light_styles[MAX_LIGHT_STYLES];
	// Doom 3's lights as the game has them now (LIVE LIGHTS): rgb against each
	// one's _color, for the faces that stand for them (TEXTURE_FLAG_D3_LIGHT).
	// In the light upload's always-copied tail, after light_styles.
	vec4 d3_lights[MAX_D3_LIGHTS];
	// SPECTRUM LIGHTS' REACH (client doom3.c, vertex_buffer.c d3_spectrum_frame):
	// header x = how many; each light two vec4s - origin and the light style its
	// spectrum's glows wear, half-size and its level against its spectrum's.
	// Also in the always-copied tail.
	uvec4 d3_spectrum_header;
	vec4 d3_spectrum_lights[MAX_D3_SPECTRUM_LIGHTS * 2];
	uint cluster_debug_mask[MAX_LIGHT_LISTS / 32];
	uint sky_visibility[MAX_LIGHT_LISTS / 32];
	uint sky_cluster_mask[MAX_LIGHT_LISTS / 32];
	// THIS FRAME'S PART OF EVERY CLUSTER'S LIST (pt_light_list_split, vertex_buffer.c
	// THE KEPT LISTS AND THIS FRAME'S): cluster c's lights are light_list_lights
	// [light_list_offsets[c], [c + 1]) - the kept build - and then [light_list_dyn_offsets
	// [c], [c + 1]), read as one list (cluster_list_* below). All equal (no entries) when
	// the split is off. In the light upload's always-copied tail.
	uint light_list_dyn_offsets[MAX_LIGHT_LISTS];
	// pt_caustics 2 (caustics.c): x = emitters in caustic_emitters, y = photons
	// this frame, z = 1 when the photon pass runs and its grid is to be read.
	// Inside the light upload's always-copied tail (vkpt_light_upload_regions).
	uvec4 caustic_header;
	vec4 caustic_emitters[MAX_CAUSTIC_EMITTERS * CAUSTIC_EMITTER_VEC4S];
	// per-cluster lists of the fog-only lights; the fog walks light_list_* and
	// then these, the path tracer never sees them
	uint fog_light_list_offsets[MAX_LIGHT_LISTS];
	uint fog_light_list_lights[MAX_FOG_LIGHT_LIST_NODES];
}
END_SHADER_STRUCT( LightBuffer )


BEGIN_SHADER_STRUCT( IqmMatrixBuffer )
{
	vec4 iqm_matrices[MAX_IQM_MATRICES * 3];
}
END_SHADER_STRUCT( IqmMatrixBuffer )


BEGIN_SHADER_STRUCT( ToneMappingBuffer )
{
	int accumulator[HISTOGRAM_BINS];
	float curve[HISTOGRAM_BINS];
	float normalized[HISTOGRAM_BINS];
	float adapted_luminance;
	float tonecurve;
	/* HDR output (tone_mapping_hdr.glsl): where this frame's SDR curve reaches
	   tm_hdr_knee. Below it the HDR picture is the SDR one; above it highlights
	   carry on into the display's headroom. tone_mapping_curve.comp writes them. */
	float hdr_knee_log_lum;     // log2 of the scene luminance at the knee
	float hdr_knee_value;       // the SDR curve's output there (1 = SDR white)
	float hdr_knee_slope;       // the SDR curve's log-log slope there
	float hdr_knee_pad;
	/* HOW MUCH THE EYE ADAPTS (d3_eye_adapt, tone_mapping_curve.comp): a
	   steady eye beside the usual one (flashes taken out), and how far the
	   picture is lifted back toward it. All zero after a reset, which is "no
	   lift". */
	float eye_steady_log_lum;   // log2 of the steady eye's luminance
	float eye_age;              // seconds of tone mapping since the last reset
	float eye_log_scale;        // log2 of what tone_mapping_apply.comp scales the frame by
	float eye_flash_time;       // seconds the measurement has stood over the steady eye
}
END_SHADER_STRUCT( ToneMappingBuffer )


BEGIN_SHADER_STRUCT( ReadbackBuffer )
{
	uint material;
	uint cluster;
	float sun_luminance;
	float sky_luminance;

	vec3 hdr_color;
	float adapted_luminance;

	/* TEMPORARY fog-fade probe, GENERATION 2. uint only, two groups of four.

	   GENERATION 1 IS RETRACTED. It stored every float as
	   `uint(clamp(x * 1e9, 0.0, 4e9))` and the self-ratio as
	   `uint(clamp(r * 1e6, 0.0, 4e9)) + 1u` with r = -1.0 as the "expect <= 0"
	   sentinel. clamp() sends BOTH a negative value and that sentinel to exactly
	   0, so "post = 0" and "selfratio = 0.000000" - the result sessions 9-10 read
	   as proof that `inscatter += vol * 0.005` does nothing - are equally
	   consistent with inscatter being NEGATIVE, or with a NaN (NaN > 0.0 is false,
	   so it takes the sentinel branch too). The encoding cannot tell the three
	   apart. That is the sixth probe defect to imitate this fault.

	   So: store the RAW IEEE BITS. No scaling, no clamping, no quantisation, no
	   sentinel - sign, zero, subnormal, Inf and NaN all survive exactly, and the
	   CPU bit-casts them back. Plain stores from one designated cell, which is the
	   lightest probe available and still reproduced at 744 frames/run. */
	uint dbg_pre_b;    /* floatBitsToUint(luminance(inscatter))     BEFORE the += */
	uint dbg_vol_b;    /* floatBitsToUint(luminance(vol_inscatter))               */
	uint dbg_post_b;   /* floatBitsToUint(luminance(inscatter))     AFTER  the += */
	uint dbg_frame;    /* frame tag, same store - stale tag = the cell never ran  */

	uint dbg_expect_b; /* floatBitsToUint(pre + vol*scale*0.005*ratio)            */
	uint dbg_scale_b;  /* floatBitsToUint(global_ubo.pt_fog_vol_scale)            */
	uint dbg_ratio_b;  /* floatBitsToUint(global_ubo.fog_vol_density_ratio)       */
	uint dbg_sunlum_b; /* floatBitsToUint(luminance(sun_color)) - the only term
	                      that writes inscatter before this line, so if pre is
	                      negative this is where it came from */

	/* GRID-WIDE CLASSIFIER, same site, MONOTONIC - the CPU takes deltas.
	   The single cell above says what ONE cell did; these say what the whole grid
	   did, and they are what decides whether a run manifested at all (no
	   screenshots needed: the collapse is "every cell contributes zero").
	   dbg_n_cells is the shared normaliser - it MUST delta to 1410835 at this
	   site, and a probe whose normaliser is wrong is a broken probe, not a
	   finding. Four atomics, one block: the weight memory records as reproducing
	   best (607-863 collapsed frames/run; 8 suppresses it). */
	uint dbg_n_cells;  /* cells reaching the accumulation                      */
	uint dbg_n_zero;   /* ... with post == 0.0 exactly                         */
	uint dbg_n_neg;    /* ... with post <  0.0   - invisible to a clamped probe */
	uint dbg_n_bad;    /* ... with post NaN/Inf  - invisible to a clamped probe */

	/* GRID-WIDE TOTALS, same site, same normaliser, monotonic (CPU deltas).
	   The counters above say how many cells are zero; these say how much light
	   the grid actually produced, which is what the screen shows.  Scales are
	   chosen so the PER-FRAME DELTA cannot exceed 2^32 - the halves are ~1.8e2x
	   larger than post, so they get 1e4 where post gets 1e7:
	     post  3e-5   * 1e7 =  3e2 per cell * 1.41e6 = 4.2e8  OK
	     halves 5.6e-3 * 1e4 = 5.6e1 per cell * 1.41e6 = 7.9e7 OK
	   Getting this wrong wraps the delta and fakes a collapse. */
	uint dbg_sum_q;    /* sum of luminance(inscatter) after the +=  * 1e7 */
	uint dbg_sum_sky;  /* sum of the SKY half of vol_inscatter      * 1e4 */
	uint dbg_sum_lit;  /* sum of the LIGHT half of vol_inscatter    * 1e4 */
	uint dbg_n_tiny;   /* cells with 0 < post < 1e-9 - a collapse that is not
	                      an exact zero would hide from dbg_n_zero entirely */

	/* WHICH CODE RAN.  dbg_sum_sky / dbg_sum_lit are captured from locals that
	   are only ASSIGNED inside the ReSTIR branch - so "sky = 0 and lit = 0" is
	   equally consistent with the fog collapsing and with the ELSE branch
	   running and leaving those locals at their initial 0.0.  Likewise the
	   single-cell store's frame tag stops advancing on collapsed frames, which
	   says the centre cell never reached it.  These two counters separate
	   "the fog went dark" from "different code ran", which no counter so far
	   can do.  (Session 10's own NEXT list asked for exactly this.) */
	uint dbg_n_restir; /* cells that took the pt_fog_restir branch  */
	uint dbg_n_centre; /* times the designated centre cell was hit  */
	uint dbg_n_lt7;    /* cells with 0 < post < 1e-7 - pins the magnitude claim */
	uint dbg_n_pad;    /* keep the group a multiple of four         */

	/* ONE SLICE, AT A HUNDRED TIMES THE RESOLUTION OF dbg_sum_q.

	   Every aggregate above accumulates uint(clamp(v * 1eN, ...)), an integer
	   truncation, so each one has a quantum below which it reads exactly zero.
	   dbg_sum_q's is 1e-7, and a healthy cell carries only ~100 of its quanta -
	   so a hundredfold DIMMING and a true zero produce the identical reading of
	   0, and every capture in this investigation has been unable to tell them
	   apart.

	   Restricting to the z = FROXEL_GRID_Z/2 slice is what buys the resolution
	   back: 14080 cells instead of 1.45M, so the sum can be scaled by 1e9
	   instead of 1e7 and still sit ~30x inside a uint32. A healthy cell reads
	   about 10^4 here, which leaves four decades of headroom below it before
	   this counter, too, bottoms out.

	   n is the cell count for the same slice, so q/n is a mean that does not
	   need the grid geometry to interpret. */
	uint dbg_slice_q;  /* sum over the centre z slice of post * 1e9 */
	uint dbg_slice_n;  /* cells contributing to it                  */

	/* WHICH TRIANGLE THE CROSSHAIR IS ON, so the material system can identify
	   a single surface and not just the texture on it - see MAT_FindInstance
	   and `mat create_instance`.

	   `instance` is ~0u for static BSP geometry, and only then does `primitive`
	   mean anything useful here: it is the index into the world primitive
	   buffer, which is the same index bsp_mesh_t::prim_instance_hash is keyed
	   on. For a model or a brush entity the pair identifies the instance and
	   its local primitive instead; for a brush entity the CPU adds the model's
	   render_prim_offset back to get the world primitive (process_render_
	   feedback in main.c). */
	uint primitive;
	uint instance;
	/* how far from the camera the crosshair's surface is (float bits; 1e30
	   the sky): 'mat' picks a Doom 3 effect quad only in front of it
	   (transparency.c MAT_PickEffectQuad) */
	uint view_distance;
	/* 1: the four above are the surface behind see-through glows that add
	   nothing now (primary_rays.rgen, 'mat' through what is not there), not
	   the primary hit; the shader's own, read back by it only */
	uint pick_through;
	/* NVIDIA Flow's primary-ray march, counted under pt_flow_stats (flow.glsl,
	   flow_stats_report); monotonic, the CPU takes deltas (vkpt_flow_stats).
	   Rays that entered the box round the gas, loop iterations, samples, block
	   lookups, and the samples that added at least 1e-3 of the pixel (seen)
	   or under 1e-4 of it (faint) - colour relative to the adapted luminance,
	   coverage as is. */
	uint flow_rays;
	uint flow_iterations;
	uint flow_samples;
	uint flow_blocks;
	uint flow_seen;
	uint flow_faint;
	uint flow_pad0;
	uint flow_pad1;

	/* 'mat author' (mat_author.c): what is under the brush cursor
	   (global_ubo.author_cursor), from primary_rays.rgen's author_readback.
	   author_seq is the global_ubo.author_seq of the frame that wrote it: an
	   old one means nothing was under the cursor (it was off the view).
	   author_material ~0u = the sky. author_u/v: the mesh UV, unwrapped.
	   author_t*: one render pixel right (tx) and down (ty), in the tangent
	   frame the normal map is read in - x along the tangent, y along the
	   bitangent - so a screen direction can be painted as a normal's tilt.
	   author_dudx/dvdx/dudy/dvdy: the UV per render pixel, right and down. */
	uint  author_seq;
	uint  author_material;
	float author_u;
	float author_v;
	float author_tx_x;
	float author_tx_y;
	float author_ty_x;
	float author_ty_y;
	float author_dudx;
	float author_dvdx;
	float author_dudy;
	float author_dvdy;
	/* The triangle under the cursor, for 'mat author's face and piece locks
	   (F, P): its three UVs as the mesh holds them, and its three corners
	   where they are drawn - a model's posed, the world's as built. The CPU
	   finds it in the model or the world by these. */
	float author_tri_u0;
	float author_tri_v0;
	float author_tri_u1;
	float author_tri_v1;
	float author_tri_u2;
	float author_tri_v2;
	float author_tri_p0x;
	float author_tri_p0y;
	float author_tri_p0z;
	float author_tri_p1x;
	float author_tri_p1y;
	float author_tri_p1z;
	float author_tri_p2x;
	float author_tri_p2y;
	float author_tri_p2z;
	uint  author_pad0;
	/* 'mat decal' (material.c): the Doom 3 multiply decal the crosshair's ray
	   went through to the surface it names above (primary_rays.rgen
	   skip_multiply_decals) - the nearest that shows there, else the nearest.
	   decal_material ~0u = none; decal_primitive and decal_instance as
	   primitive and instance above; decal_distance float bits. */
	uint  decal_material;
	uint  decal_primitive;
	uint  decal_instance;
	uint  decal_distance;
	/* RAY COUNT (path_tracer_rgen.h count_ray, global_ubo.count_rays): every
	   ray the path tracer has traced while photo mode's stats panel was up,
	   mod 2^32 - never cleared; main.c draw_accumulation_stats adds up the
	   change from one readback to the next. Three pads for the vec4. */
	uint  ray_count;
	uint  ray_count_pad0;
	uint  ray_count_pad1;
	uint  ray_count_pad2;
}
END_SHADER_STRUCT( ReadbackBuffer )


BEGIN_SHADER_STRUCT( SunColorBuffer )
{
	ivec3 accum_sun_color;
	int padding1;

	ivec4 accum_sky_color;

	vec3 sun_color;
	float sun_luminance;

	vec3 sky_color;
	float sky_luminance;
}
END_SHADER_STRUCT( SunColorBuffer )

// A blood droplet that only SLID this frame (blood.c, pt_blood_gpu_move): its mesh
// in the instanced buffers is last frame's, moved by `move`. blood_move.comp adds
// that to every corner of its `count` primitives from `first`, and sets the two
// things that go with the position - the leaf's cluster and the motion vector -
// rather than the whole mesh being sent again from the CPU. 32 bytes.
// With BLOOD_MOVE_CLEAR in mv_z it is a CLEAR instead: `count` primitives from
// `first` zeroed, the stale tail of a region whose mesh shrank or went (blood.c,
// ZEROS ON THE GPU) - `move`, `cluster` and the motion vector unused.
#define BLOOD_MOVE_CLEAR 0x80000000u
BEGIN_SHADER_STRUCT( BloodMove )
{
	vec3 move;
	uint first;     // the droplet's first primitive in the instanced buffers
	uint count;     // its primitives
	int cluster;
	uint mv_xy;     // custom0..2: the motion vector as halves, x | y << 16
	uint mv_z;      // ... and z (a half, so bit 31 is free: BLOOD_MOVE_CLEAR)
}
END_SHADER_STRUCT( BloodMove )


#ifdef VKPT_SHADER

#ifdef VERTEX_READONLY
#define VERTEX_READONLY_FLAG readonly
#else
#define VERTEX_READONLY_FLAG
#endif

struct MaterialInfo
{
	uint base_texture;
	uint normals_texture;
	uint emissive_texture;
	uint mask_texture;
	uint roughness_texture;
	uint metallic_texture;
	uint height_texture;
	float displace_in;
	float displace_out;
	/* displace_clamp: the texture is drawn once on its face, so POM stays
	   inside the tile the hit is in - see parallax_occlusion(). */
	bool displace_clamp;
	/* alpha_glass: a GLASS material that is glass only where the base
	   texture's alpha is under a half - see alpha_glass_solid(). */
	bool alpha_glass;
	/* caustic: light from inside this GLASS is bent by the mesh normals on
	   its way out; 1 = real glass, 0 = off - see glass_caustic(). */
	float glass_caustic;
	/* caustic_ripple: that light thrown in moving water ripples, projected out
	   from the glass's centre of curvature - see glass_ripple(). 0 = off. */
	float caustic_ripple;
	/* stained_glass: thick coloured glass with a made-up light behind it -
	   material.h, stained_glass.h. The rest only mean anything when it is set:
	   the light's height up the tile (1 = top), its distance back in tile
	   heights, sun or lamp, its radius seen from the glass (radians), how much
	   the glass spreads (0..1) and the bloom's half-width (radians). */
	bool stained_glass;
	/* kind BLOOD: a pool of thick liquid - material.h blood_liquid - and its
	   roughness, which only means anything when it is set */
	bool blood_liquid;
	float blood_liquid_roughness;
	bool stained_sun;
	float stained_height;
	float stained_distance;
	float stained_size;
	float stained_scatter;
	float stained_spread;
	/* the stained glass mask's texture, 0 = none: glass where it is white
	   (stained_glass_texel), an ordinary surface where it is black */
	uint stained_mask;
	float bump_scale;
	float roughness_override;
	/* roughness_override IS the roughness, all over, rather than a floor: the
	   material has no map that carries one (material.c MAT_RoughnessIsWhole) */
	bool roughness_whole;
	float metalness_factor;
	float emissive_factor;
	float specular_factor;
	float base_factor;
	float light_style_scale;
	uint num_frames;
	uint next_frame;
	/* Which split field supplies this surface's DLSS-RR guide buffers,
	   overriding pt_dlss_guide_field, in the cvar's own 0..3 numbering.
	   -1 means the material said nothing - see CHECKERBOARD_FLAG_GUIDE_SET. */
	int dlss_guide_field;
	/* The material's own pt_bounce_albedo_power, from albedo_strength in its
	   .mat entry. 0 means the material said nothing and the cvar decides. */
	float albedo_strength;
};

struct LightPolygon
{
	mat3 positions;
	vec3 color;
	float light_style_scale;
	float prev_style_scale;
	float type;
	// DYNLIGHT_SPOT only: DYNLIGHT_SPOT_EMISSION_PROFILE_*, which says how
	// positions[1].yz are to be read. See spotlight_falloff().
	float spot_emission_profile;
	// How much this light scatters into the volumetric medium, relative to how
	// much it lights surfaces - RTX Remix's per-light volumetricRadianceScale.
	// Already resolved on the CPU (copy_light), so it is never the "unset"
	// sentinel by the time a shader sees it: 1.0 means "same as the surface
	// lighting", 0 means "this light makes no fog at all".
	float volumetric_scale;
	// DYNLIGHT_WINDOW only: the tile's u and v offsets and the glass's plane
	// distance - see WindowLight in stained_glass.h. The fifth vec4's yzw.
	vec3 window;
};

// The buffers with primitive data, currently two of them: world and instanced.
// They are stored in an array to allow branchless access with nonuniformEXT.
layout(set = VERTEX_BUFFER_DESC_SET_IDX, binding = PRIMITIVE_BUFFER_BINDING_IDX) VERTEX_READONLY_FLAG buffer PRIMITIVE_BUFFER {
	VboPrimitive primitives[];
} primitive_buffers[];

// The buffer with just the position data for animated models.
layout(set = VERTEX_BUFFER_DESC_SET_IDX, binding = POSITION_BUFFER_BINDING_IDX) VERTEX_READONLY_FLAG buffer POSITION_BUFFER {
	float positions[];
} instanced_position_buffer;

layout(set = VERTEX_BUFFER_DESC_SET_IDX, binding = LIGHT_BUFFER_BINDING_IDX) readonly buffer LIGHT_BUFFER {
	LightBuffer light_buffer;
};

/* A CLUSTER'S LIGHTS: THE KEPT LIST, THEN THIS FRAME'S (pt_light_list_split;
   vertex_buffer.c THE KEPT LISTS AND THIS FRAME'S). Every reader of a cluster's
   list goes through these, so the two parts are one list to it: the same lights,
   in the same order - light index order, the kept part's all below this frame's -
   so a pick's odds, the fog's binary searches and the statistics' places (the
   kept part comes first) are what they were with one list. */
struct ClusterList
{
	uint start;     // the kept part, in light_list_lights
	uint kept;      // its length
	uint dyn;       // this frame's part, in light_list_lights
	uint count;     // both
};

ClusterList cluster_list(uint cluster)
{
	ClusterList l;
	l.start = light_buffer.light_list_offsets[cluster];
	l.kept = light_buffer.light_list_offsets[cluster + 1] - l.start;
	l.dyn = light_buffer.light_list_dyn_offsets[cluster];
	l.count = l.kept + (light_buffer.light_list_dyn_offsets[cluster + 1] - l.dyn);
	return l;
}

// the light at place i of the list, i < l.count
uint cluster_list_light(ClusterList l, uint i)
{
	return light_buffer.light_list_lights[i < l.kept ? l.start + i : l.dyn + (i - l.kept)];
}

uint cluster_list_count(uint cluster)
{
	return light_buffer.light_list_offsets[cluster + 1] - light_buffer.light_list_offsets[cluster]
	     + light_buffer.light_list_dyn_offsets[cluster + 1] - light_buffer.light_list_dyn_offsets[cluster];
}

/* History of light count in cluster, used for sampling.
 * This is used to make gradient estimation work correctly:
 * "The A-SVGF algorithm uses old random numbers to select lights for a subset of pixels,
 * and expects to get the same result if the lighting didn't change."
 * (quoted from discussion on GH PR 227).
 * One way to achieve this is to also keep a history of light numbers and use that for
 * sampling "old" data.
 *
 * We have multiple buffers b/c we may need to access the history for the current or any previous frame.
 * That'd be harder to do with a light_buffer member since that is backed by alternating buffers */
layout(set = VERTEX_BUFFER_DESC_SET_IDX, binding = LIGHT_COUNTS_HISTORY_BUFFER_BINDING_IDX) readonly buffer LIGHT_COUNTS_HISTORY_BUFFER {
	uint sample_light_counts[];
} light_counts_history[LIGHT_COUNT_HISTORY];

layout(set = VERTEX_BUFFER_DESC_SET_IDX, binding = IQM_MATRIX_BUFFER_BINDING_IDX) readonly buffer IQM_MATRIX_BUFFER {
	IqmMatrixBuffer iqm_matrix_buffer;
};

layout(set = VERTEX_BUFFER_DESC_SET_IDX, binding = READBACK_BUFFER_BINDING_IDX) buffer READBACK_BUFFER {
	ReadbackBuffer readback;
};

layout(set = VERTEX_BUFFER_DESC_SET_IDX, binding = TONE_MAPPING_BUFFER_BINDING_IDX) buffer TONE_MAPPING_BUFFER {
	ToneMappingBuffer tonemap_buffer;
};

layout(set = VERTEX_BUFFER_DESC_SET_IDX, binding = SUN_COLOR_BUFFER_BINDING_IDX) buffer SUN_COLOR_BUFFER {
	SunColorBuffer sun_color_buffer;
};

layout(set = VERTEX_BUFFER_DESC_SET_IDX, binding = SUN_COLOR_UBO_BINDING_IDX, std140) uniform SUN_COLOR_UBO {
	SunColorBuffer sun_color_ubo;
};

/* THE SUN'S LIGHT - its radiance summed over its disc. Under the physical sky
   that is what the sky pass sums from the sky it renders (sun_color_ubo). Under
   a map's own skybox there is no sky pass; a sun the map's sky brings with it
   (Quake III's q3map_sun) is set straight into the UBO, and map_sun_active says
   so. Macros, not functions: not everything that includes this has global_ubo,
   and a macro costs nothing until it is used. */
#define SUN_COLOR_RESOLVED ((Q3_SHADERS && global_ubo.map_sun_active != 0) ? global_ubo.sun_color : sun_color_ubo.sun_color)
#define SUN_LUMINANCE_RESOLVED ((Q3_SHADERS && global_ubo.map_sun_active != 0) ? dot(global_ubo.sun_color, vec3(0.299, 0.587, 0.114)) : sun_color_ubo.sun_luminance)

// spec_q3 (global_ubo.h), which every includer has read first; all of it otherwise
#ifndef Q3_SHADERS
#define Q3_SHADERS true
#endif

layout(set = VERTEX_BUFFER_DESC_SET_IDX, binding = LIGHT_STATS_BUFFER_BINDING_IDX) buffer LIGHT_STATS_BUFFERS {
	uint stats[];
} light_stats_bufers[3];

uint animate_material(uint material, int frame);

struct Triangle
{
	mat3x3 positions;
	mat3x3 positions_prev;
	mat3x3 normals;
	mat3x2 tex_coords;
	mat3x3 tangents;
	uint   material_id;
	uint   texture_flags;
	int    cluster;
	uint   instance_index;
	uint   instance_prim;
	float  emissive_factor;
	float  alpha;
	// The w half of each vertex's custom field, which motion leaves unused. Only
	// a blood film writes it: its depth (blood.c write_film_geometry). Never
	// stored back - store_triangle writes 0, as it always has.
	vec3   custom_w;
};

Triangle
load_triangle(uint buffer_idx, uint prim_id)
{
	VboPrimitive prim = primitive_buffers[nonuniformEXT(buffer_idx)].primitives[prim_id];

	Triangle t;
	t.positions[0] = prim.pos0;
	t.positions[1] = prim.pos1;
	t.positions[2] = prim.pos2;

	t.positions_prev[0] = t.positions[0] + unpackHalf4x16(prim.custom0).xyz;
	t.positions_prev[1] = t.positions[1] + unpackHalf4x16(prim.custom1).xyz;
	t.positions_prev[2] = t.positions[2] + unpackHalf4x16(prim.custom2).xyz;

	t.custom_w = vec3(unpackHalf2x16(prim.custom0.y).y,
	                  unpackHalf2x16(prim.custom1.y).y,
	                  unpackHalf2x16(prim.custom2.y).y);

	t.normals[0] = decode_normal(prim.normals.x);
	t.normals[1] = decode_normal(prim.normals.y);
	t.normals[2] = decode_normal(prim.normals.z);

	t.tangents[0] = decode_normal(prim.tangents.x);
	t.tangents[1] = decode_normal(prim.tangents.y);
	t.tangents[2] = decode_normal(prim.tangents.z);

	t.tex_coords[0] = prim.uv0;
	t.tex_coords[1] = prim.uv1;
	t.tex_coords[2] = prim.uv2;

	t.material_id = prim.material_id;
	t.texture_flags = prim.texture_flags;
	t.cluster = prim.cluster;
	t.instance_index = prim.instance;
	t.instance_prim = 0;
	
	vec2 emissive_and_alpha = unpackHalf2x16(prim.emissive_and_alpha);
	t.emissive_factor = emissive_and_alpha.x;
	t.alpha = emissive_and_alpha.y;

	return t;
}

/* A MATERIAL'S UV SCALE (uv_scale, normal_uv_scale; material.h): its texture
   coordinates times this, x and y as halves of one word of the material table.
   A row nothing registered is all zero: no scale. */
vec2
material_uv_word(uint material_id, uint word)
{
	const uint w = light_buffer.material_table[(material_id & MATERIAL_INDEX_MASK) * MATERIAL_UINTS + word];
	return (w == 0u) ? vec2(1) : unpackHalf2x16(w);
}
vec2 material_uv_scale(uint material_id)        { return material_uv_word(material_id, 14u); }
vec2 material_normal_uv_scale(uint material_id) { return material_uv_word(material_id, 15u); }

/* A MATERIAL'S LIGHT FACTOR (light_factor; material.h): the light it casts over
   the glow it is drawn with, from the top ten bits of word 13 of its row
   (constants.h MATERIAL_W13_LIGHT_FACTOR_SHIFT, vertex_buffer.c
   light_factor_code). Its light polygons are scaled by it on the CPU
   (copy_light); this is for a reflection ray that finds the lamp itself
   (indirect_lighting.rgen, pt_light_factor_rays). */
float
material_light_factor(uint material_id)
{
	const uint code = light_buffer.material_table[(material_id & MATERIAL_INDEX_MASK) * MATERIAL_UINTS + 13] >> MATERIAL_W13_LIGHT_FACTOR_SHIFT;
	if (code == 0u)
		return 1.0;
	if (code == 1u)
		return 0.0;
	return exp2((float(code) - 512.0) * (1.0 / 32.0));
}

Triangle
load_and_transform_triangle(int instance_idx, uint buffer_idx, uint prim_id)
{
	Triangle t = load_triangle(buffer_idx, prim_id);

	if (instance_idx >= 0)
	{
		// Instance of a static mesh: transform the vertices.

		ModelInstance mi = instance_buffer.model_instances[instance_idx];
		
		t.positions[0] = vec3(mi.transform * vec4(t.positions[0], 1.0));
		t.positions[1] = vec3(mi.transform * vec4(t.positions[1], 1.0));
		t.positions[2] = vec3(mi.transform * vec4(t.positions[2], 1.0));

		t.positions_prev[0] = vec3(mi.transform_prev * vec4(t.positions_prev[0], 1.0));
		t.positions_prev[1] = vec3(mi.transform_prev * vec4(t.positions_prev[1], 1.0));
		t.positions_prev[2] = vec3(mi.transform_prev * vec4(t.positions_prev[2], 1.0));

		t.normals[0] = normalize(vec3(mi.transform * vec4(t.normals[0], 0.0)));
		t.normals[1] = normalize(vec3(mi.transform * vec4(t.normals[1], 0.0)));
		t.normals[2] = normalize(vec3(mi.transform * vec4(t.normals[2], 0.0)));

		t.tangents[0] = normalize(vec3(mi.transform * vec4(t.tangents[0], 0.0)));
		t.tangents[1] = normalize(vec3(mi.transform * vec4(t.tangents[1], 0.0)));
		t.tangents[2] = normalize(vec3(mi.transform * vec4(t.tangents[2], 0.0)));

		if (mi.material != 0) {
			t.material_id = mi.material;
		}
		t.material_id = animate_material(t.material_id, mi.frame);
		t.cluster = mi.cluster;
		t.emissive_factor = 1.0;
		// Multiply, don't replace: a brush model's TRANS33/66 faces carry their
		// own alpha from bsp_mesh.c (e.g. the fire over the MGU drop pod
		// windows, a func_wall), and overwriting it with the entity alpha
		// (1.0 unless RF_TRANSLUCENT) drew them fully opaque. Every other
		// static-mesh prim stores alpha 1.0, so this is a no-op for those.
		t.alpha *= mi.alpha;
		// the entity's own (TEXTURE_FLAG_Q3_QUAD); its colour (TEXTURE_FLAG_D3_TINT)
		// never over a face's own light
		t.texture_flags |= ((t.texture_flags & TEXTURE_FLAG_D3_LIGHT) != 0u)
			? (mi.texture_flags & ~uint(TEXTURE_FLAG_D3_LIGHT_BITS)) : mi.texture_flags;

		// Store the index of that instance and the prim offset relative to the instance.
		t.instance_index = uint(instance_idx);
		t.instance_prim = prim_id - mi.render_prim_offset;
	}
	else if (buffer_idx == VERTEX_BUFFER_INSTANCED)
	{
		// Instance of an animated or skinned mesh, coming from the primbuf.
		// In this case, `instance_idx` is -1 because it's not a static mesh, 
		// so load the original animated instance to find out its prim offset.

		ModelInstance mi = instance_buffer.model_instances[t.instance_index];
		t.instance_prim = prim_id - mi.render_prim_offset;
	}
	else if (buffer_idx == VERTEX_BUFFER_WORLD)
	{
		// Static BSP primitive.
		
		t.instance_index = ~0u;
		t.instance_prim = prim_id;
	}

	// the material's uv_scale, on everything that reads the triangle's texture
	// coordinates from here: the hit's maps and their mip, a mask's cut, the
	// tint a shadow ray takes through glass. Here and not in load_triangle,
	// whose triangles instance_geometry.comp stores back.
	const vec2 uv_scale = material_uv_scale(t.material_id);
	if (uv_scale != vec2(1))
	{
		t.tex_coords[0] *= uv_scale;
		t.tex_coords[1] *= uv_scale;
		t.tex_coords[2] *= uv_scale;
	}

	return t;
}

/* The material_id load_and_transform_triangle gives, and nothing else: for a test
   that most hits fail (primary_rays' decal walk asks whether each hit is a Doom 3
   decal, on every pixel), before the whole triangle is fetched for the few that pass. */
uint
load_and_transform_material_id(int instance_idx, uint buffer_idx, uint prim_id)
{
	uint material_id = primitive_buffers[nonuniformEXT(buffer_idx)].primitives[prim_id].material_id;
	if (instance_idx >= 0)
	{
		const uint instance_material = instance_buffer.model_instances[instance_idx].material;
		if (instance_material != 0)
			material_id = instance_material;
		material_id = animate_material(material_id, instance_buffer.model_instances[instance_idx].frame);
	}
	return material_id;
}

#ifndef VERTEX_READONLY
void
store_triangle(Triangle t, uint buffer_idx, uint prim_id)
{
	VboPrimitive prim;

	prim.pos0 = t.positions[0];
	prim.pos1 = t.positions[1];
	prim.pos2 = t.positions[2];

	prim.custom0 = packHalf4x16(vec4(t.positions_prev[0] - t.positions[0], 0));
	prim.custom1 = packHalf4x16(vec4(t.positions_prev[1] - t.positions[1], 0));
	prim.custom2 = packHalf4x16(vec4(t.positions_prev[2] - t.positions[2], 0));

	prim.normals.x = encode_normal(t.normals[0]);
	prim.normals.y = encode_normal(t.normals[1]);
	prim.normals.z = encode_normal(t.normals[2]);

	prim.tangents.x = encode_normal(t.tangents[0]);
	prim.tangents.y = encode_normal(t.tangents[1]);
	prim.tangents.z = encode_normal(t.tangents[2]);

	prim.uv0 = t.tex_coords[0];
	prim.uv1 = t.tex_coords[1];
	prim.uv2 = t.tex_coords[2];

	prim.material_id = t.material_id;
	prim.texture_flags = t.texture_flags;
	prim.cluster = t.cluster;
	prim.instance = t.instance_index;
	prim.emissive_and_alpha = packHalf2x16(vec2(t.emissive_factor, t.alpha));
	
	primitive_buffers[nonuniformEXT(buffer_idx)].primitives[prim_id] = prim;

	if (buffer_idx == VERTEX_BUFFER_INSTANCED)
	{
		for (int vert = 0; vert < 3; vert++)
		{
			for (int axis = 0; axis < 3; axis++)
			{
				instanced_position_buffer.positions[prim_id * 9 + vert * 3 + axis] 
					= t.positions[vert][axis];
			}
		}
	}
}
#endif

MaterialInfo
get_material_info(uint material_id)
{
	uint material_index = material_id & MATERIAL_INDEX_MASK;
	
	uint data[MATERIAL_UINTS];
	data[0] = light_buffer.material_table[material_index * MATERIAL_UINTS + 0];
	data[1] = light_buffer.material_table[material_index * MATERIAL_UINTS + 1];
	data[2] = light_buffer.material_table[material_index * MATERIAL_UINTS + 2];
	data[3] = light_buffer.material_table[material_index * MATERIAL_UINTS + 3];
	data[4] = light_buffer.material_table[material_index * MATERIAL_UINTS + 4];
	data[5] = light_buffer.material_table[material_index * MATERIAL_UINTS + 5];
	data[6] = light_buffer.material_table[material_index * MATERIAL_UINTS + 6];
	data[7] = light_buffer.material_table[material_index * MATERIAL_UINTS + 7];
	data[8] = light_buffer.material_table[material_index * MATERIAL_UINTS + 8];
	data[9] = light_buffer.material_table[material_index * MATERIAL_UINTS + 9];
	data[10] = light_buffer.material_table[material_index * MATERIAL_UINTS + 10];
	data[11] = light_buffer.material_table[material_index * MATERIAL_UINTS + 11];
	data[12] = light_buffer.material_table[material_index * MATERIAL_UINTS + 12];

	MaterialInfo minfo;
	minfo.base_texture = data[0] & 0xffff;
	minfo.normals_texture = data[0] >> 16;
	minfo.emissive_texture = data[1] & 0xffff;
	minfo.mask_texture = data[1] >> 16;
	minfo.roughness_texture = data[6] & 0xffff;
	minfo.metallic_texture = data[6] >> 16;
	minfo.height_texture = data[7] >> 16;
	minfo.displace_in = unpackHalf2x16(data[8]).x;
	minfo.displace_out = unpackHalf2x16(data[8]).y;
	minfo.displace_clamp = (data[7] & 8u) != 0;
	// the Quake III glass features: compiled out with spec_q3 (global_ubo.h)
	minfo.alpha_glass = Q3_SHADERS && (data[7] & 16u) != 0;
	minfo.glass_caustic = Q3_SHADERS ? float((data[7] >> 5) & 0x7ffu) * (1.0 / 128.0) : 0.0;
	minfo.caustic_ripple = Q3_SHADERS ? unpackHalf2x16(data[10]).x : 0.0;
	// stained glass (vertex_buffer.c): bit 16 on, bit 17 sun, spread in degrees
	// in bits 24..31, the rest as halves
	minfo.stained_glass = (data[10] & 0x10000u) != 0u;
	minfo.stained_sun = (data[10] & 0x20000u) != 0u;
	minfo.blood_liquid = (data[10] & 0x40000u) != 0u;
	minfo.blood_liquid_roughness = unpackHalf2x16(data[11]).x;
	minfo.stained_spread = float(data[10] >> 24) * 0.017453293;
	minfo.stained_height = unpackHalf2x16(data[11]).x;
	minfo.stained_distance = unpackHalf2x16(data[11]).y;
	minfo.stained_size = unpackHalf2x16(data[12]).x * 0.017453293;
	minfo.stained_scatter = unpackHalf2x16(data[12]).y;
	// the glass mask (texture_stained_mask): caustic_ripple's low half, which
	// only a GLASS material uses; 0 = none, every texel is glass
	minfo.stained_mask = minfo.stained_glass ? (data[10] & 0xffffu) : 0u;
	minfo.bump_scale = unpackHalf2x16(data[2]).x;
	minfo.roughness_override = unpackHalf2x16(data[2]).y;
	minfo.roughness_whole = (data[4] & 0x80000000u) != 0u;
	minfo.metalness_factor = unpackHalf2x16(data[3]).x;
	minfo.emissive_factor = unpackHalf2x16(data[3]).y;
	minfo.specular_factor = unpackHalf2x16(data[5]).x;
	minfo.base_factor = unpackHalf2x16(data[5]).y;
	minfo.num_frames = data[4] & 0xffff;
	minfo.next_frame = (data[4] >> 16) & (MAX_PBR_MATERIALS - 1);
	// Stored as value+1 so that zero - which is what an unregistered material's
	// cleared table row holds - reads as "nothing stated".
	minfo.dlss_guide_field = int(data[7] & 7) - 1;
	minfo.albedo_strength = unpackHalf2x16(data[9]).x;

	// Apply the light style for non-camera materials.
	// Camera materials use the same bits to store the camera ID.
	if((material_id & MATERIAL_KIND_MASK) != MATERIAL_KIND_CAMERA)
	{
		uint light_style = (material_id & MATERIAL_LIGHT_STYLE_MASK) >> MATERIAL_LIGHT_STYLE_SHIFT;
		if(light_style != 0) 
		{
			minfo.emissive_factor *= light_buffer.light_styles[light_style];
		}
	}

	return minfo;
}

/* SPECTRUM LIGHTS' REACH (client doom3.c): a Doom 3 glow seen only in its
   spectrum's light shows where one of that spectrum's lights reaches - by the
   falloff of the nearest, roundfire's ((1 - r^2)^2 across its half-size, the
   same up and down), times how lit that one is against its spectrum's style,
   which get_material_info has applied already. 1 for any other face, and for a
   spectrum's glows when none of its lights is listed (d3_spectrum_reach 0). */
float
d3_spectrum_reach(uint material_id, vec3 p)
{
	const uint n = min(light_buffer.d3_spectrum_header.x, uint(MAX_D3_SPECTRUM_LIGHTS));
	if (n == 0u || (material_id & MATERIAL_KIND_MASK) == MATERIAL_KIND_CAMERA)
		return 1.0;
	const uint style = (material_id & MATERIAL_LIGHT_STYLE_MASK) >> MATERIAL_LIGHT_STYLE_SHIFT;
	if (style == 0u)
		return 1.0;
	float reach = -1.0;
	for (uint i = 0u; i < n; i++)
	{
		const vec4 o = light_buffer.d3_spectrum_lights[i * 2u];
		if (uint(o.w + 0.5) != style)
			continue;
		const vec4 r = light_buffer.d3_spectrum_lights[i * 2u + 1u];
		const vec3 d = (p - o.xyz) / max(r.xyz, vec3(1.0));
		const float across = max(1.0 - dot(d.xy, d.xy), 0.0);
		const float along = max(1.0 - d.z * d.z, 0.0);
		reach = max(reach, across * across * along * along * r.w);
	}
	return reach < 0.0 ? 1.0 : reach;
}

/* LIVE LIGHTS (client/doom3.c, bsp_d3.c light_pass): a Doom 3 light's fixture
   glows as its light is lit now - flickering, switched on and off and faded by
   the game's script, recoloured - as the light it casts does (vertex_buffer.c
   copy_light). 1 for every other face. */
vec3
d3_light_level(uint texture_flags, uint material_id)
{
	if ((texture_flags & TEXTURE_FLAG_D3_LIGHT) == 0u)
		return vec3(1.0);
	// an entity's colour: on its "colored" glows only
	if ((texture_flags & TEXTURE_FLAG_D3_TINT) != 0u &&
		(light_buffer.material_table[(material_id & MATERIAL_INDEX_MASK) * MATERIAL_UINTS + 13] & MATERIAL_W13_D3_COLORED) == 0u)
		return vec3(1.0);
	return light_buffer.d3_lights[(texture_flags >> TEXTURE_FLAG_D3_LIGHT_SHIFT) & uint(MAX_D3_LIGHTS - 1)].rgb;
}

uint
animate_material(uint material, int frame)
{
	// Apply frame-based material animation: go through the linked list of materials.
	if (frame != 0)
	{
		uint new_material = material;

		/* A Quake 1 brush entity whose frame is not 0 draws the other frame
		   set, from its first frame (Quake's alternate_anims): a held button's
		   "+a" frames for its "+0" ones. The low half of word 13 is that
		   material + 1, read on its own so get_material_info's callers carry
		   nothing more. Inside this branch rather than ahead of it: there it
		   took primary_rays from 48 to 64 B of local memory (11-25). */
		if ((frame & ANIM_FRAME_ALTERNATE) != 0)
		{
			frame &= ~ANIM_FRAME_ALTERNATE;
			uint alt = light_buffer.material_table[(material & MATERIAL_INDEX_MASK) * MATERIAL_UINTS + 13] & 0xffffu;
			if (alt != 0u)
				new_material = alt - 1u;
		}

		MaterialInfo minfo = get_material_info(new_material);
		frame = frame % int(minfo.num_frames);

		while (frame --> 0) {
			new_material = minfo.next_frame;
			minfo = get_material_info(new_material);
		}

		material = (new_material & MATERIAL_INDEX_MASK) | (material & ~MATERIAL_INDEX_MASK); // preserve flags
	}
	return material;
}

LightPolygon
get_light_polygon(uint index)
{
	vec4 p0 = light_buffer.light_polys[index * LIGHT_POLY_VEC4S + 0];
	vec4 p1 = light_buffer.light_polys[index * LIGHT_POLY_VEC4S + 1];
	vec4 p2 = light_buffer.light_polys[index * LIGHT_POLY_VEC4S + 2];
	vec4 p3 = light_buffer.light_polys[index * LIGHT_POLY_VEC4S + 3];
	vec4 p4 = light_buffer.light_polys[index * LIGHT_POLY_VEC4S + 4];

	LightPolygon light;
	light.positions = mat3x3(p0.xyz, p1.xyz, p2.xyz);
	light.color = vec3(p0.w, p1.w, p2.w);
	light.light_style_scale = p3.x;
	light.prev_style_scale = p3.y;
	light.type = p3.z;
	light.spot_emission_profile = p3.w;
	light.volumetric_scale = p4.x;
	light.window = p4.yzw;
	return light;
}

/* The shadow mask for a light: a sphere or spot light the player carries
   (dlight_t.carried - Doom 3's flashlight beam and gun flashes, client doom3.c)
   casts no shadow of the player's own body or gun, as in Doom 3
   (g_showPlayerShadow 0): the beam starts inside his arms. copy_light puts the
   flag in the fifth vec4's y, which only a window light otherwise uses. */
int
light_shadow_mask(uint index, int mask)
{
	vec4 p3 = light_buffer.light_polys[index * LIGHT_POLY_VEC4S + 3];
	uint type = uint(p3.z);
	if (type != DYNLIGHT_SPHERE && type != DYNLIGHT_SPOT)
		return mask;
	if (light_buffer.light_polys[index * LIGHT_POLY_VEC4S + 4].y < 0.5)
		return mask;
	return mask & ~int(AS_FLAG_VIEWER_MODELS | AS_FLAG_VIEWER_WEAPON);
}

mat3x4
get_iqm_matrix(uint index)
{
	mat3x4 result;
	result[0] = iqm_matrix_buffer.iqm_matrices[index * 3 + 0];
	result[1] = iqm_matrix_buffer.iqm_matrices[index * 3 + 1];
	result[2] = iqm_matrix_buffer.iqm_matrices[index * 3 + 2];
	return result;
}

layout(set = VERTEX_BUFFER_DESC_SET_IDX, binding = BLOOD_SKIN_BUFFER_BINDING_IDX) readonly buffer BLOOD_SKIN_BUFFER {
	uint blood_skin_texels[];   // four mask bytes a word
};

// cl_blood_skin: how much blood mask `slot` holds at texture coordinate st, 0..1,
// filtered between the four nearest texels; wrapped as blood_skin.c paints it
float
blood_skin_amount(uint slot, vec2 st)
{
	vec2 p = fract(st) * float(BLOOD_SKIN_RES) - 0.5;
	ivec2 i0 = ivec2(floor(p));
	vec2 f = p - vec2(i0);
	uint base = slot * uint(BLOOD_SKIN_RES * BLOOD_SKIN_RES);
	vec4 v;
	for (int k = 0; k < 4; k++)
	{
		ivec2 q = (i0 + ivec2(k & 1, k >> 1)) & (BLOOD_SKIN_RES - 1);
		uint idx = base + uint(q.y * BLOOD_SKIN_RES + q.x);
		v[k] = float((blood_skin_texels[idx >> 2] >> ((idx & 3u) * 8u)) & 0xffu);
	}
	return mix(mix(v.x, v.y, f.x), mix(v.z, v.w, f.x), f.y) * (1.0 / 255.0);
}

#endif
#endif


