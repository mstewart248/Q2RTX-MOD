/*
Copyright (C) 2026 Q2RTX contributors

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
NVIDIA Flow's volume as the shaders see it: where it is bound, how a block of
it is found, and what colour its heat glows. flow.glsl marches it along rays;
flow_lights.comp adds up its glow into lights. See flow.c for where it comes
from. Needs global_textures.h first.

The volume is SPARSE: Flow only allocates blocks of cells where there is
something, and packs them into one 3D atlas. A world position becomes a
virtual cell index, its block is looked up in Flow's hash table to find
where that block sits in the atlas, and the atlas is sampled there. Each
block in the atlas carries a one-cell border copied from its neighbours, so
linear filtering across a block edge is right. This is NvFlowGlobalVirtualToReal
from Flow's NvFlowShader.hlsli. Each layer (FLOW_LAYERS) has blocks of its
own in the same table and atlas, under its own layerAndLevel.

A cell holds temperature, fuel, burn and smoke - or, when flow.c runs Flow's
shadow pass, temperature, fuel, the shadow toward one light, and smoke.
*/

#ifndef FLOW_COMMON_GLSL_
#define FLOW_COMMON_GLSL_

#include "flow.h"

layout(set = GLOBAL_TEXTURES_DESC_SET_IDX, binding = BINDING_OFFSET_FLOW_DENSITY)
uniform sampler3D TEX_FLOW_DENSITY;

layout(set = GLOBAL_TEXTURES_DESC_SET_IDX, binding = BINDING_OFFSET_FLOW_TABLE, std430)
readonly buffer FLOW_TABLE_BUFFER { uint flow_table[]; };

// A uniform buffer: every thread reads the same values, which the constant
// cache serves best, and a march reading it needs fewer registers than one
// reading a storage buffer - a fifth faster again, after the colour maps.
// FlowParams is all vec4s, so std140 lays it out as the C struct is.
layout(set = GLOBAL_TEXTURES_DESC_SET_IDX, binding = BINDING_OFFSET_FLOW_PARAMS, std140)
uniform FLOW_PARAMS_BUFFER { FlowParams flow_params; };

// The atlas texel of the first cell of a block, past its one-cell border,
// from the block's table value; NvFlowTableValueToIndexRead at thread 0.
ivec3 flow_block_base(uint value)
{
	return ivec3(
		int((value << 1u) | 1u) & 0xFFF,
		int((value >> 10u) | 1u) & 0x7FF,
		int((value >> 20u) | 1u) & 0x7FF);
}

// The table value of the block at `location` (in blocks) of the layer
// `layer_and_level`: where it is in the density atlas (flow_block_base), and
// in the top bit whether it is allocated; 0 when there is no such block.
// `index` is its place in the table, as flow_lights.comp and
// flow_occupancy.comp number blocks. NvFlowLocationToBlockIdx.
uint flow_block_value(ivec3 location, int layer_and_level, out uint index)
{
	const uvec3 bucket = uvec3(location) & flow_params.table_dim_less_one.xyz;
	const uint bucket_1d = (bucket.z << flow_params.table_offsets.x)
	                     | (bucket.y << flow_params.table_dim_less_one.w)
	                     | bucket.x;

	const uint range_begin = flow_table[(bucket_1d << 1u) + 0u];
	const uint range_end = min(flow_table[(bucket_1d << 1u) + 1u], range_begin + flow_params.limits.y);

	uint value = 0u;
	index = 0u;
	for (uint block_idx = range_begin; block_idx < range_end; block_idx++)
	{
		const uint i = (block_idx << 2u) + flow_params.table_offsets.y;
		if (int(flow_table[i + 0u]) == location.x &&
			int(flow_table[i + 1u]) == location.y &&
			int(flow_table[i + 2u]) == location.z &&
			int(flow_table[i + 3u]) == layer_and_level)
		{
			value = flow_table[block_idx + flow_params.table_offsets.z];
			index = block_idx;
			break;
		}
	}
	return value;
}

// The density atlas offset of the block at `location` of the layer
// `layer_and_level`, so that virtual cell + offset is the atlas texel; w is 0
// when the block is not allocated. NvFlowLocationToBlockIdx +
// NvFlowGlobalVirtualToRealOffset.
ivec4 flow_block_find(ivec3 location, int layer_and_level, out uint index)
{
	const uint value = flow_block_value(location, layer_and_level, index);
	// The top bit marks an allocated block.
	const ivec3 base = flow_block_base(value);
	return ivec4(base - (location << ivec3(flow_params.block_dim_bits.xyz)), int(value >> 31u));
}

ivec4 flow_block_offset(ivec3 location, int layer_and_level)
{
	uint index;
	return flow_block_find(location, layer_and_level, index);
}

// flow_occupancy.comp cuts each block into bricks of FLOW_BRICK^3 cells and
// marks those that can show anything, a bit each, in a uvec4 - room for a
// block of Flow's standard 32x16x16 cells or less. The bit of the brick
// holding `cell`, a cell index within its block:
#define FLOW_BRICK 4
#define FLOW_BRICK_BITS 2
uint flow_brick_bit(ivec3 cell)
{
	const ivec3 bricks = max(ivec3(1) << ivec3(flow_params.block_dim_bits.xyz), ivec3(FLOW_BRICK)) >> FLOW_BRICK_BITS;
	const ivec3 brick = cell >> FLOW_BRICK_BITS;
	return uint((brick.z * bricks.y + brick.y) * bricks.x + brick.x);
}

// flow_occupancy.comp also marks each group of blocks (FLOW_COARSE_BITS) of
// a grid that holds a block with a marked brick, a bit in a hashed bitset,
// so that the march crosses empty space a group at a time and not a block at
// a time with a table search each. On the railgun trail's fine grid a block
// is only 16x8x8 units, and as the trail starts at the gun the box round its
// blocks holds the camera: every ray on the screen walked it block by block
// (10-27). Two groups sharing a bit only cost the march a closer look. The
// bit of group `group` of grid `grid`:
uint flow_coarse_bit(ivec3 group, int grid)
{
	uint h = (uint(group.x) * 73856093u) ^ (uint(group.y) * 19349663u) ^ (uint(group.z) * 83492791u) ^ (uint(grid) * 2654435761u);
	h ^= h >> 15u;
	h *= 0x2c1b3c6du;
	h ^= h >> 12u;
	return h & (FLOW_COARSE_HASH_BITS - 1u);
}

// And the bit of block `location` of grid `grid` in the block bitset that
// follows the groups' (FLOW_BLOCK_HASH_BITS): set when the block has a marked
// brick. Its own constants, so that blocks sharing a group bit do not share
// this one too.
uint flow_block_bit(ivec3 location, int grid)
{
	uint h = (uint(location.x) * 2246822519u) ^ (uint(location.y) * 3266489917u) ^ (uint(location.z) * 668265263u) ^ (uint(grid) * 374761393u);
	h ^= h >> 15u;
	h *= 0x2c1b3c6du;
	h ^= h >> 12u;
	return h & (FLOW_BLOCK_HASH_BITS - 1u);
}

// Extinction per world unit below which flow_occupancy.comp calls a cell's
// smoke nothing. A brick is 12 units across at the default cell size, so
// skipping one of them like this leaves out less than 1e-3 of what is behind
// it, and as little of the smoke's own colour, which is a few times the
// adapted luminance at most.
#define FLOW_EMPTY_EXTINCTION 1e-5

// The colour maps are six points over 0..1, linear in between, written out a
// stretch at a time rather than looked up in arrays: NVIDIA's compiler puts
// constant arrays indexed in a loop in local memory, which made the march
// more than twice as slow (measured headless on a 5070 Ti, 10-25). One
// stretch, from c0 at x0 to c1 at x1:
vec3 flow_ramp_stretch(float t, float x0, float x1, vec3 c0, vec3 c1)
{
	return mix(c0, c1, (t - x0) / (x1 - x0));
}

// The glow of fire over temperature 0..1: Flow's default fire colour map
// (NvFlowRayMarchColormapParams_default_rgbaPoints_fire in NvFlowExt.h)
// times its default colour scale of 2.5 - dull red, orange, then
// yellow-white at the hottest - but black below 0.15, where Flow's own map
// has the dark grey of unlit smoke. Flow's renderer hides that grey wherever
// there is no smoke by weighting the map with it; here the glow does not
// depend on the smoke, so the grey would make every allocated block of
// cold, clear air glow. Points at 0, 0.05, 0.15 (all black), 0.6, 0.85, 1 -
// or black up to `start` rather than 0.15: the glow is so bright next to the
// room that the cooling gas shows orange all the way down to where it goes
// black, so that is what says when the fire has turned to smoke.
vec3 flow_fire_color(float temperature, float start)
{
	const float t = clamp(temperature, 0.0, 1.0);
	const vec3 c3 = vec3(1.0, 0.1594125, 0.0135315);
	const vec3 c4 = vec3(13.534992, 2.986956, 0.125991);
	const vec3 c5 = vec3(78.08, 39.04, 6.1);
	if (t <= start)
		return vec3(0);
	if (t <= 0.6)
		return flow_ramp_stretch(t, start, 0.6, vec3(0), c3) * 2.5;
	if (t <= 0.85)
		return flow_ramp_stretch(t, 0.6, 0.85, c3, c4) * 2.5;
	return flow_ramp_stretch(t, 0.85, 1.0, c4, c5) * 2.5;
}

// The BFG's plasma: black when cool, then the green of its sprite and light,
// going yellow-white at the hottest. About as bright as the fire map at the top.
// Points at 0, 0.05 (both black), 0.2, 0.5, 0.8, 1.
vec3 flow_plasma_color(float temperature)
{
	const float t = clamp(temperature, 0.0, 1.0);
	const vec3 c2 = vec3(0.03, 0.2, 0.02);
	const vec3 c3 = vec3(0.5, 3.0, 0.3);
	const vec3 c4 = vec3(5.0, 20.0, 3.0);
	const vec3 c5 = vec3(35.0, 55.0, 20.0);
	if (t <= 0.05)
		return vec3(0);
	if (t <= 0.2)
		return flow_ramp_stretch(t, 0.05, 0.2, vec3(0), c2) * 2.5;
	if (t <= 0.5)
		return flow_ramp_stretch(t, 0.2, 0.5, c2, c3) * 2.5;
	if (t <= 0.8)
		return flow_ramp_stretch(t, 0.5, 0.8, c3, c4) * 2.5;
	return flow_ramp_stretch(t, 0.8, 1.0, c4, c5) * 2.5;
}

// The railgun's spiral: the cyan-blue of the classic trail's particles
// (palette 0x74, linear about 0.05 : 0.55 : 1), deep blue as it cools out,
// blue-white at the hottest. As bright as the plasma map, point for point.
// Points at 0, 0.05 (both black), 0.2, 0.5, 0.8, 1.
vec3 flow_rail_color(float temperature)
{
	const float t = clamp(temperature, 0.0, 1.0);
	const vec3 c2 = vec3(0.002, 0.03, 0.06);
	const vec3 c3 = vec3(0.15, 1.6, 3.0);
	const vec3 c4 = vec3(2.0, 12.0, 20.0);
	const vec3 c5 = vec3(30.0, 50.0, 60.0);
	if (t <= 0.05)
		return vec3(0);
	if (t <= 0.2)
		return flow_ramp_stretch(t, 0.05, 0.2, vec3(0), c2) * 2.5;
	if (t <= 0.5)
		return flow_ramp_stretch(t, 0.2, 0.5, c2, c3) * 2.5;
	if (t <= 0.8)
		return flow_ramp_stretch(t, 0.5, 0.8, c3, c4) * 2.5;
	return flow_ramp_stretch(t, 0.8, 1.0, c4, c5) * 2.5;
}

// The plasma beam's rings start hotter than the top of the fire map
// (FLOW_COLORMAP_WEIGHTED_FIRE only): `colour` is the map's at `temperature`
// with the layer's balance on, golden yellow at 1, and from there to 1 +
// FLOW_WHITE_HOT_SPAN it goes white - a little brighter, as hotter. Unchanged
// at 1 and below, so the core and the hot spot look as they did (Matt, 11-12:
// rings that "start out as white hot and fade to yellow to orange to smoke").
#define FLOW_WHITE_HOT_SPAN 0.25
vec3 flow_white_hot(vec3 colour, float temperature)
{
	const float f = clamp((temperature - 1.0) * (1.0 / FLOW_WHITE_HOT_SPAN), 0.0, 1.0);
	return mix(colour, vec3(230.0, 214.0, 189.0), f);
}

// FlowLayerParams.info.z, a FLOW_COLORMAP_*. `start` is the layer's albedo.w,
// the temperature fire starts to glow at. FLOW_COLORMAP_WEIGHTED_FIRE is fire
// here, as bright as it can be: its fuel's weight is put on in flow_layer_add.
vec3 flow_colormap(uint map, float temperature, float start)
{
	if (map == FLOW_COLORMAP_FIRE || map == FLOW_COLORMAP_WEIGHTED_FIRE)
		return flow_fire_color(temperature, start);
	if (map == 2u)
		return flow_plasma_color(temperature);
	if (map == 3u)
		return flow_rail_color(temperature);
	return vec3(0);
}

float flow_luminance(vec3 c)
{
	return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

/* FLOW'S LIGHTS STOP AT WALLS (pt_flow_light_near, FlowParams.env_more.w;
   Matt, 2026-12-05, mars_city2 by the elevator: "The fog light looks wrong
   on all of them ... I can tell it's lit incorrectly"). A fire's own light
   (a fire jet's, pt_flow_d3_jet_light; an explosion's) lit every smoke near
   it straight, through any wall: a jet round the corner turned the steam
   blast and the vents orange while the walls beside them, which the path
   tracer lights with a shadow, stayed grey. How much of a Flow light at
   distance d the smoke takes straight (flow.glsl flow_lit): all of it within
   env_more.w, none past twice that; the rest the probes carry
   (flow_ambient.comp), each with a shadow ray to the light. 0 (the probes
   off): all of it straight, everywhere, as before. */
float flow_light_near(float d)
{
	const float r = flow_params.env_more.w;
	return r > 0.0 ? 1.0 - smoothstep(r, 2.0 * r, d) : 1.0;
}

#endif // FLOW_COMMON_GLSL_
