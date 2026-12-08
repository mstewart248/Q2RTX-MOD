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

/*
// ========================================================================== //
   This file contains declarations used by all path tracer shaders, including 
   rgen and all the hit shaders.

General notes about the Q2RTX path tracer.

The path tracer is separated into 4 stages for performance reasons:

  1. `primary_rays.rgen` - responsible for shooting primary rays from the 
     camera. It can work with different projections, see `projection.glsl` for
     more information. The primary rays stage will find the primary visible 
     surface or test the visibility of a gradient sample. For the visible 
     surface, it will compute motion vectors and texture gradients. 
     This stage will also collect transparent objects such as sprites and 
     particles between the camera and the primary surface, and store them in 
     the transparency channel. Surface information is stored as a visibility
     buffer, which is enough to reconstruct the position and material parameters
     of the surface in a later shader stage.

     The primary rays stage can potentially be replaced with a rasterization 
     pass, but that pass would have to process checkerboarding and per-pixel
     offsets for temporal AA using programmable sample positions. Also, a 
     rasterization pass will not be able to handle custom projections like 
     the cylindrical projection.

  2. `reflect_refract.rgen` - shoots a single reflection or refraction ray 
     per pixel if the G-buffer surface is a special material like water, glass, 
     mirror, or a security camera. The surface found with this ray replaces the
     surface that was in the G-buffer originally. This shaded is executed a 
     number of times to support recursive reflections, and that number is 
     specified with the `pt_reflect_refract` cvar.

     To support surfaces that need more than just a reflection, the frame is
     separated into two checkerboard fields that can follow different paths:
     for example, reflection in one field and refraction in another. Most of
     that logic is implemented in the shader for stage (2). For additional
     information about the checkerboard rendering approach, see the comments
     in `checkerboard_interleave.comp`.

     Between stages (1) and (2), and also between the first and second 
     iterations of stage (2), the volumetric lighting tracing shader is 
     executed, `god_rays.comp`. That shader accumulates the inscatter through 
     the media (air, glass or water) along the primary or reflection ray
     and accumulates that inscatter.

  3. `direct_lighting.rgen` - computes direct lighting from local polygonal and 
     sphere lights and sun light for the surface stored in the G-buffer.

  4. `indirect_lighting.rgen` - takes the opaque surface from the G-buffer,
     as produced by stages (1-2) or previous iteration of stage (4). From that
     surface, it traces a single bounce ray - either diffuse or specular,
     depending on whether it's the first or second bounce (second bounce 
     doesn't do specular) and depending on material roughness and incident
     ray direction. For the surface hit by the bounce ray, this stage will
     compute direct lighting in the same way as stage (3) does, including 
     local lights and sun light. 

     Stage (4) can be invoked multiple times, currently that number is limited
     to 2. First invocation computes the first lighting bounce and replaces 
     the surface parameters in the G-buffer with the surface hit by the bounce
     ray. Second invocation computes the second lighting bounce.

     Second bounce does not include local lights because they are very 
     expensive, yet their contribution from the second bounce is barely 
     noticeable, if at all.


Also note that "local lights" in this path tracer includes skybox triangles in
some cases. Generally, if there is an area with a relatively small opening 
that exposes the sky, that opening will be marked as an analytic local light.
Quake 2 geometry includes these skyboxes that are often placed right where
we would need a portal light. But in many cases, they are also big and complex
meshes that enclose large outdoor areas, and we don't want to create analytic
light from those. So specific places in the game where portal lights make sense
are marked in a sky clusters file (maps/sky/<mapname>.txt) in the game directory.
Same conversion is applied for lava geometry in many places in the game, and is
guided by the same file.

Converting skyboxes to local lights provides two benefits:

  - Reducing noise that comes from small openings. For example, if there is a 
    room with a window, and that window is visible as a 0.3 steradian opening
    from a wall on the other side (which corresponds to a roughly 36 degree 
    cone), that window covers only 5% of the hemisphere above the surface,
    so the probability of a diffuse bounce ray of hitting that window is also 
    about 5%. If we place a portal light, and there are no other lights in the 
    room, that probability becomes 100%.

  - Adding a free bounce of sky light. Without portal lights, the first bounce
    stage will compute direct lighting from the sky, and the second bounce
    stage will compute bounce lighting from the sky. With portal lights, the
    direct lighting stage will compute direct sky lighting, and the first 
    bounce stage will compute bounce lighting. For this reason, you might
    notice that some areas lose sky lighting when you disable all bounce passes,
    and some do not.

// ========================================================================== //
*/

#ifndef PATH_TRACER_H_
#define PATH_TRACER_H_

#ifdef KHR_RAY_QUERY
#extension GL_EXT_ray_query : enable
#if defined(PT_TILE_LAUNCH) || defined(PT_PATH_LAUNCH)
// A pass that can be dispatched over a tile list (TILE COMPACTION, constants.h)
// takes its launch ID from the tile, not the workgroup: pt_tile_launch_init()
// sets this first thing in main(). One dispatched over a PATH LIST (constants.h)
// takes it from the list: pt_path_launch_init().
uvec3 pt_tile_launch_id;
#ifdef PT_TILE_LAUNCH_PROGRAM_PASS
// the primary rays: only their second pass of two walks a list (spec_q3_program_pass 2,
// global_ubo.h); the others keep the built-in ID - held in a variable it cost them 16
// bytes of local memory (12-08)
#define rt_LaunchID (spec_q3_program_pass == 2u ? pt_tile_launch_id : gl_GlobalInvocationID)
#else
#define rt_LaunchID pt_tile_launch_id
#endif
#if defined(VKPT_D3D12) || defined(PT_PATH_LAUNCH)
// a group with no tile (D3D12's last row, past the list's end: constants.h), or a
// thread past a path list's end, gets this launch ID, outside every image; main()
// returns on pt_tile_launch_none()
#define PT_TILE_NO_LAUNCH 0xfffffu
bool pt_tile_launch_none() { return pt_tile_launch_id.x == PT_TILE_NO_LAUNCH; }
#endif
#else
#define rt_LaunchID gl_GlobalInvocationID
#endif
#else
#define rt_LaunchID gl_LaunchIDEXT
#endif

#extension GL_EXT_ray_tracing             : require
#extension GL_ARB_separate_shader_objects : enable
#extension GL_EXT_nonuniform_qualifier    : enable

#define gl_RayFlagsSkipProceduralPrimitives 0x200 // not defined in GLSL

#define INSTANCE_DYNAMIC_FLAG        (1u << 31)
#define PRIM_ID_MASK (~INSTANCE_DYNAMIC_FLAG)

#define GLOBAL_UBO_DESC_SET_IDX 1
#include "global_ubo.h"


layout (push_constant) uniform push_constant_block {
   int gpu_index;
   int bounce_index;
   // TILE COMPACTION (constants.h), ray query only. Both are a list index + 1, 0 = none.
   // In the lighting passes (PT_PATH_LAUNCH) they are PATH LIST numbers, 1..7, or
   // PT_PATH_LIST_SPARSE (8).
   uint tile_read_list;    // this dispatch walks that tile list instead of the screen
   uint tile_append_list;  // tiles whose next vertex is a reflect/refract material go here
   uvec2 tile_buffer;      // buffer device address of the tile lists
} push_constants;

#ifdef KHR_RAY_QUERY
#ifndef VKPT_D3D12
#extension GL_EXT_buffer_reference       : require
#extension GL_EXT_buffer_reference_uvec2 : require
#endif
#extension GL_KHR_shader_subgroup_basic  : require
#extension GL_KHR_shader_subgroup_vote   : require
#ifdef PT_PATH_LAUNCH
#extension GL_KHR_shader_subgroup_arithmetic : require
#extension GL_KHR_shader_subgroup_ballot     : require
#endif

#ifdef VKPT_D3D12
/* The D3D12 renderer (src/refresh/d3d12) gets this shader through HLSL, which
   has no buffer device addresses, so there the tile lists are an ordinary
   storage buffer in a descriptor set of their own that only the D3D12 root
   signature has (D3D12_PT_TILE_DESC_SET in d3d12/d3d12.h must match).
   push_constants.tile_buffer is then unused. */
#define PT_TILE_DESC_SET_D3D12 15
layout(set = PT_TILE_DESC_SET_D3D12, binding = 0, std430) buffer PtTileBufferD3D12 {
	uint words[];
} pt_tile_buffer_d3d12;
#define PT_TILE_BUFFER_OPEN
#define PT_TILE_WORDS pt_tile_buffer_d3d12.words
#else
layout(buffer_reference, std430, buffer_reference_align = 4) buffer PtTileBuffer {
	uint words[];
};
#define PT_TILE_BUFFER_OPEN PtTileBuffer t = PtTileBuffer(push_constants.tile_buffer);
#define PT_TILE_WORDS t.words
#endif

// Adds this thread's launch tile to `list` (0-based), once per tile.
void pt_tile_append(uint list, uvec3 launch_id)
{
	PT_TILE_BUFFER_OPEN
	uint tile_id = launch_id.z * PT_TILE_WORDS[PT_TILE_HDR_PER_FIELD]
	             + (launch_id.y >> 3) * PT_TILE_WORDS[PT_TILE_HDR_TILES_X]
	             + (launch_id.x >> 3);

	// With 8x8 workgroups a subgroup never spans two tiles, so one lane speaks for
	// all of them; the mask below is what makes it correct if one ever did.
	if (subgroupAllEqual(tile_id) && !subgroupElect())
		return;

	uint bit = 1u << (tile_id & 31u);
	uint mask_word = PT_TILE_WORDS[PT_TILE_HDR_MASK] + list * PT_TILE_WORDS[PT_TILE_HDR_MASK_STRIDE] + (tile_id >> 5);
	if ((atomicOr(PT_TILE_WORDS[mask_word], bit) & bit) != 0u)
		return;

	uint slot = atomicAdd(PT_TILE_WORDS[PT_TILE_HDR_ARGS + list * 4u], 1u);
#ifdef VKPT_D3D12
	// rows of word 1's groups (constants.h): a row's first tile adds the row
	if (slot % PT_TILE_WORDS[PT_TILE_HDR_ARGS + list * 4u + 1u] == 0u)
		atomicAdd(PT_TILE_WORDS[PT_TILE_HDR_ARGS + list * 4u + 2u], 1u);
#endif
	PT_TILE_WORDS[PT_TILE_WORDS[PT_TILE_HDR_DATA] + list * PT_TILE_WORDS[PT_TILE_HDR_DATA_STRIDE] + slot] = tile_id;
}

#ifdef PT_PATH_LAUNCH
// PATH LISTS (constants.h): word offset of list `list`'s (1..7) slot `slot`
uint pt_path_word(uint list, uint slot)
{
	PT_TILE_BUFFER_OPEN
	return PT_TILE_WORDS[PT_TILE_HDR_PATH_DATA] + ((list - 1u) & 1u) * PT_TILE_WORDS[PT_TILE_HDR_PATH_STRIDE] + slot;
}

// Every thread still running calls this at the same point, with whether its path goes
// on to the next bounce; those that do are added to `list`. One atomic per subgroup,
// so a subgroup's survivors stay together in the list - the next bounce runs them
// side by side.
void pt_path_append(uint list, bool alive, uvec3 launch_id)
{
	uint a = alive ? 1u : 0u;
	uint n = subgroupAdd(a);
	if (n == 0u)
		return;
	uint prefix = subgroupExclusiveAdd(a);

	PT_TILE_BUFFER_OPEN
	uint h = PT_PATH_HDR(list);
	uint base = 0u;
	if (subgroupElect())
	{
		base = atomicAdd(PT_TILE_WORDS[h], n);
		// a group of 64 starting inside [base, base + n) - at most one, n <= 64 - is a
		// new row when it is a row's first
		uint group = (base + 63u) >> 6;
		if ((group << 6) < base + n && group % PT_TILE_WORDS[h + 1u] == 0u)
			atomicAdd(PT_TILE_WORDS[h + 2u], 1u);
	}
	base = subgroupBroadcastFirst(base);

	uint slot = base + prefix;
	if (alive && slot < PT_TILE_WORDS[PT_TILE_HDR_PATH_STRIDE])
		PT_TILE_WORDS[pt_path_word(list, slot)] = (launch_id.z << 31) | (launch_id.y << 15) | launch_id.x;
}
#endif
#endif

#ifdef PT_PATH_LAUNCH
// The pixel this thread takes: entry gl_GlobalInvocationID of path list
// push_constants.tile_read_list (64 per 8x8 group, groups in rows of the list's
// word 1), or with no list the launch ID as it is.
void pt_path_launch_init()
{
#ifdef KHR_RAY_QUERY
	pt_tile_launch_id = gl_GlobalInvocationID;
	if (push_constants.tile_read_list == 0u)
		return;

	PT_TILE_BUFFER_OPEN
	uint list = push_constants.tile_read_list;
	uint h = PT_PATH_HDR(list);
	uvec3 g = gl_GlobalInvocationID;
	uint index = (((g.y >> 3) * PT_TILE_WORDS[h + 1u] + (g.x >> 3)) << 6) + ((g.y & 7u) << 3) + (g.x & 7u);
#ifdef VKPT_D3D12
	// SER (pt_ser) over a list: DispatchRays has no 8x8 groups, so the renderer launches
	// rows of (word 1's groups x 64) threads, `rows` (word 2) of them, and says so here
	// (passes.c's trace_raygen_paths; the field is unused on D3D12 otherwise). The
	// same entries in the same order as the groups walk them.
	if (push_constants.tile_buffer.x != 0u)
		index = g.y * (PT_TILE_WORDS[h + 1u] << 6) + g.x;
#endif
	if (index >= min(PT_TILE_WORDS[h], PT_TILE_WORDS[PT_TILE_HDR_PATH_STRIDE]))
	{
		pt_tile_launch_id = uvec3(PT_TILE_NO_LAUNCH, PT_TILE_NO_LAUNCH, 0u);
		return;
	}
	uint id = PT_TILE_WORDS[pt_path_word(list, index)];
	pt_tile_launch_id = uvec3(id & 0x7fffu, (id >> 15) & 0x7fffu, id >> 31);
#endif
}
#endif

#ifdef PT_TILE_LAUNCH
void pt_tile_launch_init()
{
#ifdef KHR_RAY_QUERY
	if (push_constants.tile_read_list == 0u)
	{
		pt_tile_launch_id = gl_GlobalInvocationID;
		return;
	}

	PT_TILE_BUFFER_OPEN
	uint list = push_constants.tile_read_list - 1u;
#ifdef VKPT_D3D12
	// rows of word 1's groups (constants.h); the last row's groups past the list's
	// end have no tile
	uint index = gl_WorkGroupID.y * PT_TILE_WORDS[PT_TILE_HDR_ARGS + list * 4u + 1u] + gl_WorkGroupID.x;
	if (index >= PT_TILE_WORDS[PT_TILE_HDR_ARGS + list * 4u])
	{
		pt_tile_launch_id = uvec3(PT_TILE_NO_LAUNCH, PT_TILE_NO_LAUNCH, 0u);
		return;
	}
#else
	uint index = gl_WorkGroupID.x;
#endif
	uint tile_id = PT_TILE_WORDS[PT_TILE_WORDS[PT_TILE_HDR_DATA] + list * PT_TILE_WORDS[PT_TILE_HDR_DATA_STRIDE] + index];
	uint per_field = PT_TILE_WORDS[PT_TILE_HDR_PER_FIELD];
	uint tiles_x = PT_TILE_WORDS[PT_TILE_HDR_TILES_X];
	uint field = tile_id / per_field;
	uint rest = tile_id - field * per_field;
	uint ty = rest / tiles_x;
	uint tx = rest - ty * tiles_x;
	pt_tile_launch_id = uvec3(uvec2(tx, ty) * 8u + gl_LocalInvocationID.xy, field);
#endif
}
#endif

struct RayPayloadGeometry {
   vec2 barycentric;
   int buffer_and_instance_idx;
   uint primitive_id;
   float hit_distance;
};

struct RayPayloadEffects {
   // [Q2RTX] non-zero when this is a reflection ray, so the explosion any-hit
   // shader can drop first-person-only effects. The ray-query path passes the
   // same thing as a plain argument; this field exists for the pipeline path,
   // where the any-hit shader has no other way to know.
   uint reflection_ray;
   uvec2 transparency; // half4x16
   uint distances; // half2x16 - min and max
   uvec4 fog1; // half8x16: .xy = color.rgba; .z = t_min, t_max; .w = density: a and b for (a*t + b)
   uvec4 fog2; // same as fog1 but for a fog volume further away
   // pt_dlss_particle_layer 2: the most opaque single effect hit so far, whose motion the
   // layer's motion vector follows - update_payload_dominant. Particle index + 1, or 0 for
   // anything that stays put with the world (beams, sprites, explosions).
   uint dominant_particle;
   float dominant_t;
   float dominant_alpha;
   // pt_decal_filter: what the darkening decals the ray went through multiply the
   // surface behind them by, packUnorm4x8 (0xffffffff = nothing). Multiplying
   // does not care about the order the hits come in.
   uint decal_filter;
   // pt_d3_glow: Doom 3's added particles' sum in the display's values (half4x16,
   // rgb), clipped and turned into light when read (d3_glow_radiance). Adding
   // does not care about the order the hits come in.
   uvec2 d3_glow;
#ifndef KHR_RAY_QUERY
   // Store TMax in the payload because gl_RayTmaxEXT changes while the ray is being traced.
   // See the GLSL_EXT_ray_tracing spec near "description for gl_RayTminEXT and gl_RayTmaxEXT"
   // https://github.com/KhronosGroup/GLSL/blob/master/extensions/ext/GLSL_EXT_ray_tracing.txt 
   float rayTmax; 
#endif
};

struct HitAttributeBeam {
	uint fade_and_thickness; // half2x16
};

#endif // PATH_TRACER_H_

// vim: shiftwidth=4 noexpandtab tabstop=4 cindent
