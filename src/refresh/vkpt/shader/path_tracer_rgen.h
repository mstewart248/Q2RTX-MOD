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

#include "path_tracer.h"
#include "utils.glsl"
#include "path_tracer_transparency.glsl"

#define RAY_GEN_DESCRIPTOR_SET_IDX 0
layout(set = RAY_GEN_DESCRIPTOR_SET_IDX, binding = 0)
uniform accelerationStructureEXT topLevelAS[TLAS_COUNT];


#define GLOBAL_TEXTURES_DESC_SET_IDX 2
#include "global_textures.h"

#define VERTEX_BUFFER_DESC_SET_IDX 3
#define VERTEX_READONLY 1
#include "vertex_buffer.h"
#include "q3_stages.glsl"
#include "q3_sky.glsl"

#include "asvgf.glsl"
#include "brdf.glsl"
#include "water.glsl"

#define DESATURATE_ENVIRONMENT_MAP 1

#define RNG_SEED_SHIFT_X        0u
#define RNG_SEED_SHIFT_Y        8u
#define RNG_SEED_SHIFT_ISODD    16u
#define RNG_SEED_SHIFT_FRAME    17u

#define RNG_PRIMARY_OFF_X   0
#define RNG_PRIMARY_OFF_Y   1
#define RNG_PRIMARY_APERTURE_X   2
#define RNG_PRIMARY_APERTURE_Y   3

#define RNG_NEE_LIGHT_SELECTION(bounce)   		(4 + 0 + 12 * bounce)
#define RNG_NEE_TRI_X(bounce)             		(4 + 1 + 12 * bounce)
#define RNG_NEE_TRI_Y(bounce)             		(4 + 2 + 12 * bounce)
#define RNG_NEE_LIGHT_TYPE(bounce)        		(4 + 3 + 12 * bounce)
#define RNG_BRDF_X(bounce)                		(4 + 4 + 12 * bounce)
#define RNG_BRDF_Y(bounce)                		(4 + 5 + 12 * bounce)
#define RNG_BRDF_FRESNEL(bounce)          		(4 + 6 + 12 * bounce)
#define RNG_SUNLIGHT_X(bounce)			  		(4 + 7 + 12 * bounce)
#define RNG_SUNLIGHT_Y(bounce)			  		(4 + 8 + 12 * bounce)
#define RNG_RESTIR_SP_LIGHT_SELECTION(bounce) 	(4 + 9 + 12 * bounce)
#define RNG_RESTIR_SPATIAL_X(bounce)	  		(4 + 10 + 12 * bounce)
#define RNG_RESTIR_SPATIAL_Y(bounce)	  		(4 + 11 + 12 * bounce)
// Russian roulette for bounce rays from the third bounce on (indirect_lighting.rgen).
// Shares its slot with ReSTIR DI's spatial light pick, which only ever uses bounce 0.
#define RNG_RUSSIAN_ROULETTE(bounce)			RNG_RESTIR_SP_LIGHT_SELECTION(bounce)

// AS_FLAG_BLOOD is in all four: a droplet is visible, reflective, bounces light
// and casts a shadow exactly like any other opaque geometry. It is a separate bit
// only so the fog march can skip it - see constants.h.
#define PRIMARY_RAY_CULL_MASK        (AS_FLAG_OPAQUE | AS_FLAG_TRANSPARENT | AS_FLAG_VIEWER_WEAPON | AS_FLAG_SKY | AS_FLAG_BLOOD)
#define REFLECTION_RAY_CULL_MASK     (AS_FLAG_OPAQUE | AS_FLAG_SKY | AS_FLAG_BLOOD)
#define BOUNCE_RAY_CULL_MASK         (AS_FLAG_OPAQUE | AS_FLAG_SKY | AS_FLAG_CUSTOM_SKY | AS_FLAG_BLOOD)
#define SHADOW_RAY_CULL_MASK         (AS_FLAG_OPAQUE | AS_FLAG_BLOOD)

/* no BRDF sampling in last bounce */
#define NUM_RNG_PER_FRAME (RNG_NEE_STATIC_DYNAMIC(1) + 1)

#define BOUNCE_SPECULAR 1

#define MAX_OUTPUT_VALUE 1000

#ifdef KHR_RAY_QUERY

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

// Just global variables in RQ mode.
// No shadow payload necessary.
RayPayloadGeometry ray_payload_geometry;
RayPayloadEffects ray_payload_effects;

#include "path_tracer_hit_shaders.h"

#ifdef VKPT_D3D12
/* SHADER EXECUTION REORDERING (pt_ser, D3D12 only; Vulkan never sees this). spv2dxil
   --ser builds a pass as a ray generation shader and gives this function the body
   dx::MaybeReorderThread(hint, bits): the GPU may regroup the lanes by the low `bits`
   of `hint` before what follows. Empty in every other build (the compute pass, and the
   raygen one without --ser), so all of them run the same code and write the same
   pixels - only which lanes run together changes. */
void d3d12_ser_reorder(uint hint, uint bits)
{
}
#endif

#else // !KHR_RAY_QUERY

layout(location = RT_PAYLOAD_GEOMETRY) rayPayloadEXT RayPayloadGeometry ray_payload_geometry;
layout(location = RT_PAYLOAD_EFFECTS) rayPayloadEXT RayPayloadEffects ray_payload_effects;

#endif

uint rng_seed;

struct Ray {
	vec3 origin, direction;
	float t_min, t_max;
};

/* The sky in a direction. q1_fog: a Quake 1 sky's rerelease fog (q3_sky.glsl
   q3_sky_clouds_fogged) - the sky as drawn takes it, its light does not. */
vec3
env_map_sky(vec3 direction, bool remove_sun, vec4 q1_fog)
{
	direction = (global_ubo.environment_rotation_matrix * vec4(direction, 0)).xyz;

	vec3 envmap = vec3(0);
	if (global_ubo.environment_type == ENVIRONMENT_DYNAMIC)
	{
		envmap = textureLod(TEX_PHYSICAL_SKY, direction.xzy, 0).rgb;

		if (remove_sun)
		{
			// roughly remove the sun from the env map
			envmap = min(envmap, vec3((1 - dot(direction, global_ubo.sun_direction_envmap)) * 200));
		}
	}
	else if (global_ubo.environment_type == ENVIRONMENT_STATIC)
	{
		envmap = textureLod(TEX_ENVMAP, direction.xzy, 0).rgb;
		// a Quake III sky's cloud layers, over its far box
		if (Q3_SHADERS && global_ubo.q3_sky_num_layers > 0)
			envmap = q3_sky_clouds_fogged(direction, envmap, q1_fog);
#if DESATURATE_ENVIRONMENT_MAP
		float avg = (envmap.x + envmap.y + envmap.z) / 3.0;
		envmap = mix(envmap, avg.xxx, 0.1) * 0.5;
#endif
	}
	return envmap;
}

/* The sky in a direction, as DRAWN: the primary and reflected/refracted rays
   that see it (they apply pt_sky_brightness), with a Quake 1 sky's fog. Every
   lighting lookup goes through env_map, below. */
vec3
env_map_seen(vec3 direction, bool remove_sun)
{
	return env_map_sky(direction, remove_sun, global_ubo.q1_sky_fog);
}

/* The sky in a direction as LIGHT - sky lights, bounces, ReSTIR, SHaRC: as
   drawn but without its fog, times a Quake 1 sky's light colour (pt_q1_sky_light_r/g/b; 1 1 1
   otherwise), so the colour it casts can be set apart from how it looks, as
   pt_q1_sky_light is from pt_q1_sky_brightness. */
vec3
env_map(vec3 direction, bool remove_sun)
{
	return env_map_sky(direction, remove_sun, vec4(0.0)) * global_ubo.q1_sky_light_tint.rgb;
}

// depends on env_map
#include "light_lists.h"

// Screen pixel of the invocation at `launch` (its rt_LaunchID) - the flow pass's
// half-resolution dispatch asks it of the pixels round its own (flow_pass_main).
ivec2 get_image_position_of(uvec3 launch)
{
	ivec2 pos;

	// Full-resolution fields: each field is a complete width x height layer of the
	// screen, so the launch index *is* the screen position. Field 0 traces the
	// reflection path and field 1 the refraction path, and the two are summed back
	// together after lighting - no checkerboard, and every pixel gets both.
	if (global_ubo.pt_fullres_fields != 0)
		return ivec2(launch.xy);

	// Classic checkerboard: the field holds every other pixel, densely packed.
	bool is_even_checkerboard = push_constants.gpu_index == 0 || push_constants.gpu_index < 0 && launch.z == 0;
	if (global_ubo.pt_swap_checkerboard != 0)
		is_even_checkerboard = !is_even_checkerboard;

	if (is_even_checkerboard) {
		pos.x = int(launch.x * 2) + int(launch.y & 1);
	}
	else {
		pos.x = int(launch.x * 2 + 1) - int(launch.y & 1);
	}

	pos.y = int(launch.y);
	return pos;
}

// Screen pixel this invocation is responsible for.
ivec2 get_image_position()
{
	return get_image_position_of(uvec3(rt_LaunchID));
}

ivec2 get_image_size()
{
	return ivec2(global_ubo.width, global_ubo.height);
}

bool
found_intersection(RayPayloadGeometry rp)
{
	return rp.primitive_id != ~0u;
}

Triangle
get_hit_triangle(RayPayloadGeometry rp)
{
	return load_and_transform_triangle(
		/* instance_idx = */ rp.buffer_and_instance_idx >> 16,
		/* buffer_idx = */ rp.buffer_and_instance_idx & 0xffff,
		rp.primitive_id);
}

// get_hit_triangle(rp).material_id, without the rest of the triangle
uint
get_hit_material_id(RayPayloadGeometry rp)
{
	return load_and_transform_material_id(
		/* instance_idx = */ rp.buffer_and_instance_idx >> 16,
		/* buffer_idx = */ rp.buffer_and_instance_idx & 0xffff,
		rp.primitive_id);
}

vec3
get_hit_barycentric(RayPayloadGeometry rp)
{
	vec3 bary;
	bary.yz = rp.barycentric;
	bary.x = 1.0 - bary.y - bary.z;
	return bary;
}

// PCG hash. Low 'bigcrush' failure count, which is what DLSS-RR guide 3.5 asks for when it
// says to use a high quality hash function.
uint pcg_hash(uint v)
{
	uint state = v * 747796405u + 2891336453u;
	uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
	return (word >> 22u) ^ word;
}

// Permutation sampling (RTXDI_PermutationSampling): the previous-frame lookup is
// shuffled within 4x4 blocks that are shifted by a per-frame offset. RTXDI draws
// that offset from a random number generated per frame. It must not be the frame
// counter: with offset = frame & 3 the XOR-3 shuffle composes into a steady march -
// 1 in 4 reservoirs moved 3 pixels right every frame, the other 3 moved 1 pixel
// left - which is exactly the right-to-left crawl ReSTIR GI showed, since a GI
// reservoir carries its own radiance and so is visible wherever it goes.
ivec2 restir_permutation_offset()
{
	uint h = pcg_hash(global_ubo.current_frame_idx ^ 0x7e55a7edu);
	return ivec2(h & 3, (h >> 2) & 3);
}

float
get_rng(uint idx)
{
	// DLSS-RR guide 3.5 requires samples with minimal spatial and temporal correlation, and
	// explicitly lists "sharing of sampling patterns across the screen" and screen-space
	// dithering among the practices to avoid. The blue-noise path below does exactly that:
	// rng_seed packs ipos mod BLUE_NOISE_RES, so every pixel 256 apart draws an identical
	// sequence. A-SVGF was built around that; RR was not.
	if(global_ubo.pt_rr_white_noise != 0)
	{
		uint h = pcg_hash(rng_seed + idx * 0x9E3779B9u);
		return min(float(h) * (1.0 / 4294967296.0), 0.9999999999999);
	}

	uvec3 p = uvec3(rng_seed, rng_seed >> 10, rng_seed >> 20);
	p.z = (p.z + idx);
	p &= uvec3(BLUE_NOISE_RES - 1, BLUE_NOISE_RES - 1, NUM_BLUE_NOISE_TEX - 1);

	return min(texelFetch(TEX_BLUE_NOISE, ivec3(p), 0).r, 0.9999999999999);
}

// SPARSE RENDERING (pt_sparse, constants.h): whether this frame lights pixel `ipos`.
// global_ubo.pt_sparse is the rate the frontend settled on (main.c), 0 = every pixel.
// The test is RTX Remix's, blue noise below the rate, with two changes:
// - Remix's noise runs through 64 frames of a spatio-temporal texture; ours has
//   independent layers, so instead one layer is rotated by the golden ratio every
//   frame. Every frame's active set is still a blue-noise pattern, and each pixel
//   comes round at even intervals - a rate of 1/3 lights it every third frame or so,
//   never five frames running dark, which is what keeps DLSS-RR's history fed.
// - The layer is read 97 x 131 texels away from the pixel. get_rng draws from the
//   same layers at the pixel itself, and a pixel chosen for a low value there would
//   then sample its lights with a low value too.
// 16-bit noise, so a pixel is active with the rate's probability to 1/65536 - the
// 1/rate weight in compositing.comp needs that to be unbiased.
bool sparse_pixel_active(ivec2 ipos)
{
	float rate = global_ubo.pt_sparse;
	if(rate <= 0.0 || rate >= 1.0)
		return true;

	ivec2 p = (ipos + ivec2(97, 131)) & ivec2(BLUE_NOISE_RES - 1);
	float noise = texelFetch(TEX_BLUE_NOISE, ivec3(p, 0), 0).r;
	float shift = float((uint(global_ubo.current_frame_idx) * 0x9E3779B9u) >> 8) * (1.0 / 16777216.0);
	return fract(noise + shift) < rate;
}

bool
is_water(uint material)
{
	return (material & MATERIAL_KIND_MASK) == MATERIAL_KIND_WATER;
}

bool
is_blood(uint material)
{
	return (material & MATERIAL_KIND_MASK) == MATERIAL_KIND_BLOOD;
}

bool
is_slime(uint material)
{
	return (material & MATERIAL_KIND_MASK) == MATERIAL_KIND_SLIME;
}

bool
is_lava(uint material)
{
	return (material & MATERIAL_KIND_MASK) == MATERIAL_KIND_LAVA;
}

bool
is_glass(uint material)
{
	return (material & MATERIAL_KIND_MASK) == MATERIAL_KIND_GLASS;
}

bool
is_transparent(uint material)
{
	return (material & MATERIAL_KIND_MASK) == MATERIAL_KIND_TRANSPARENT;
}

/*
A TRANSLUCENT SPLAT MUST NOT SHADOW WHAT YOU ARE LOOKING THROUGH IT AT.

This is the trap in the whole idea, and it is invisible until you look for it. A
landed splat lies flush ON the surface - its base is sunk below the floor plane
so the rim feathers in - so the thing "behind" it is the floor directly beneath
it, at almost the same point. That floor point's shadow rays go straight back up
into the puddle, which is AS_FLAG_BLOOD, FORCE_OPAQUE and in the shadow mask. So
without this the transparency reveals a floor in the splat's own shadow: a black
hole with a red rim, which is worse than the solid splat it replaced.

Water and glass avoid it by not being in the shadow mask at all, and that is the
precedent followed here. Nothing is really lost: a splat's shadow falls entirely
underneath itself and a droplet in flight is 1.2 units across, so blood's
contribution to shadowing was never visible in the first place.

All or nothing, because the mask is per-INSTANCE and every droplet shares one
BLAS - so this only takes effect once splat transparency is actually turned on.
*/
int
shadow_ray_cull_mask()
{
	int mask = SHADOW_RAY_CULL_MASK;

	if (global_ubo.pt_blood_splat_alpha < 0.999)
		mask &= ~AS_FLAG_BLOOD;

	return mask;
}

/*
The opacity of a blood hit, thinned toward a landed splat's feather edge.

The edge of a translucent pool read MORE opaque than its body - not its colour
(pt_blood_thin_dark moves that and the edge stayed solid), its coverage. A
film is clearest where it is thinnest, so the alpha is scaled by the same
measured thickness get_material darkens with: dot of the dome normal with the
surface plane normal that write_blood_geometry carries in the tangent slot,
0 at the rim and 1 over the body.

Only while splats are translucent at all: at alpha 1 blood is FORCE_OPAQUE and
in the shadow mask (see shadow_ray_cull_mask), and thinning the edge then would
show the floor under it in the splat's own shadow.
*/
/*
A SURFACE BLOOD film (uv2.x 2, cl_blood_film) carries its depth per vertex in
custom.w - 0 at its outline, 1 where it reads as a full pool - because its
normals are the plane's (see write_film_geometry in blood.c).
*/
float
blood_film_depth(Triangle t, vec3 bary)
{
	return clamp(dot(t.custom_w, bary), 0.0, 1.0);
}

float
blood_hit_alpha(Triangle t, vec3 geo_normal, vec3 bary)
{
	if (!is_blood(t.material_id) || t.tex_coords[2].x <= 0.5)
		return t.alpha;

	float thickness = (t.tex_coords[2].x > 1.5)
		? blood_film_depth(t, bary)
		: clamp(abs(dot(geo_normal, t.tangents[0])), 0.0, 1.0);

	/*
	BLOOD DISSOLVING INTO WATER HAS NO EDGE. uv2.y marks the cloud (see
	write_blood_geometry). Its dome normals are NOT steepened by the flatten, so
	the measured thickness falls from 1 at the centre to 0 at the rim across the
	whole cloud instead of in a thin outer band, and the cloud's coverage follows
	it all the way to nothing. Before this a cloud was drawn as a splat: a dark
	outline at near-full alpha, which is the hard edge Matt saw on every cloud
	(2026-11-06). Regardless of pt_blood_splat_alpha - a cloud is always see-
	through, its alpha already carries the fade.
	*/
	if (t.tex_coords[2].y > 0.5)
		return t.alpha * smoothstep(0.0, 1.0, thickness);

	if (t.alpha >= 0.999 || global_ubo.pt_blood_splat_alpha >= 0.999)
		return t.alpha;

	thickness = pow(thickness, max(0.01, global_ubo.pt_blood_thin_power));
	return t.alpha * mix(clamp(global_ubo.pt_blood_edge_alpha, 0.0, 1.0), 1.0, thickness);
}

bool
is_chrome(uint material)
{
	uint kind = material & MATERIAL_KIND_MASK;
	return kind == MATERIAL_KIND_CHROME || kind == MATERIAL_KIND_CHROME_MODEL;
}

bool
is_sky(uint material)
{
	uint kind = material & MATERIAL_KIND_MASK;
	return kind == MATERIAL_KIND_SKY;
}

bool
is_screen(uint material)
{
	return (material & MATERIAL_KIND_MASK) == MATERIAL_KIND_SCREEN;
}

bool
is_camera(uint material)
{
	return (material & MATERIAL_KIND_MASK) == MATERIAL_KIND_CAMERA;
}

vec3
correct_emissive(uint material_id, vec3 emissive)
{
	return max(vec3(0), emissive.rgb + vec3(EMISSIVE_TRANSFORM_BIAS));
}

/* RAY COUNT (Matt, 2026-12-04: photo mode's stats panel should show "rays per
   sec, samples per sec and total rays and total samples", as cpu_bench does).
   Every ray into the scene's geometry - the camera's, bounces, shadow rays,
   the glass and water a shadow ray looks for - counted at its trace below:
   one atomic a subgroup for its active lanes, into readback.ray_count, only
   while the panel is up (global_ubo.count_rays; a uniform branch otherwise).
   Not counted: the particles' TLAS (trace_effects_ray, which rides along
   with these) and the fog's own marches.
   One atomic a ray - except under COUNT_RAYS_SUBGROUP (direct_lighting,
   indirect_lighting: most of the rays; they enable the subgroup arithmetic
   it needs, which the rest have only in some builds), one a subgroup.
   Measured 12-04 (spvstats, D3D12 compile, against counting compiled out):
   the subgroup form took primary_rays from 168 registers and 16 B of local
   memory to 128 and 320 B, restir_gi likewise to 176 B, reflect_refract from
   64 B to 80; one a ray leaves all three as they were. direct_lighting 256
   -> 208 B with the subgroup form, indirect_lighting 160 -> 176 B with either. */
void count_ray()
{
	if (global_ubo.count_rays != 0)
	{
#ifdef COUNT_RAYS_SUBGROUP
		const uint n = subgroupAdd(1u);
		if (subgroupElect())
			atomicAdd(readback.ray_count, n);
#else
		atomicAdd(readback.ray_count, 1u);
#endif
	}
}

void
trace_geometry_ray(Ray ray, bool cull_back_faces, int instance_mask)
{
	count_ray();
	uint rayFlags = 0;
	if (cull_back_faces)
		rayFlags |= gl_RayFlagsCullBackFacingTrianglesEXT;
	rayFlags |= gl_RayFlagsSkipProceduralPrimitives;

	ray_payload_geometry.barycentric = vec2(0);
	ray_payload_geometry.primitive_id = ~0u;
	ray_payload_geometry.buffer_and_instance_idx = 0;
	ray_payload_geometry.hit_distance = 0;

#ifdef KHR_RAY_QUERY

	rayQueryEXT rayQuery;
	rayQueryInitializeEXT(rayQuery, topLevelAS[TLAS_INDEX_GEOMETRY], rayFlags, instance_mask,
		ray.origin, ray.t_min, ray.direction, ray.t_max);

	// Start traversal: return false if traversal is complete
	while (rayQueryProceedEXT(rayQuery))
	{
		uint sbtOffset = rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(rayQuery, false);
		int primitiveID = rayQueryGetIntersectionPrimitiveIndexEXT(rayQuery, false);
		int instanceID = rayQueryGetIntersectionInstanceIdEXT(rayQuery, false);
		int geometryIndex = rayQueryGetIntersectionGeometryIndexEXT(rayQuery, false);
		uint instanceCustomIndex = rayQueryGetIntersectionInstanceCustomIndexEXT(rayQuery, false);
		float hitT = rayQueryGetIntersectionTEXT(rayQuery, false);
		vec2 bary = rayQueryGetIntersectionBarycentricsEXT(rayQuery, false);
		bool isProcedural = rayQueryGetIntersectionTypeEXT(rayQuery, false) == gl_RayQueryCandidateIntersectionAABBEXT;

		switch (sbtOffset)
		{
		case SBTO_MASKED:
			if (pt_logic_masked(primitiveID, instanceID, geometryIndex, instanceCustomIndex, bary))
				rayQueryConfirmIntersectionEXT(rayQuery);
			break;
		}
	}

	if (rayQueryGetIntersectionTypeEXT(rayQuery, true) == gl_RayQueryCommittedIntersectionTriangleEXT)
	{
		pt_logic_rchit(ray_payload_geometry,
			rayQueryGetIntersectionPrimitiveIndexEXT(rayQuery, true),
			rayQueryGetIntersectionInstanceIdEXT(rayQuery, true),
			rayQueryGetIntersectionGeometryIndexEXT(rayQuery, true),
			rayQueryGetIntersectionInstanceCustomIndexEXT(rayQuery, true),
			rayQueryGetIntersectionTEXT(rayQuery, true),
			rayQueryGetIntersectionBarycentricsEXT(rayQuery, true));
	}

#else

	traceRayEXT(topLevelAS[TLAS_INDEX_GEOMETRY], rayFlags, instance_mask,
		SBT_RCHIT_GEOMETRY /*sbtRecordOffset*/, 0 /*sbtRecordStride*/, SBT_RMISS_EMPTY /*missIndex*/,
		ray.origin, ray.t_min, ray.direction, ray.t_max, RT_PAYLOAD_GEOMETRY);

#endif
}

#ifdef KHR_RAY_QUERY
// trace_geometry_ray that sees straight through water and slime: every triangle is
// forced through the candidate loop (NoOpaque) so the liquid ones can be refused.
// Used to recover the surface behind a liquid face that is coplanar with it - see the
// refraction fallback in reflect_refract.rgen.
void
trace_geometry_ray_skip_liquid(Ray ray, bool cull_back_faces, int instance_mask)
{
	count_ray();
	uint rayFlags = gl_RayFlagsNoOpaqueEXT | gl_RayFlagsSkipProceduralPrimitives;
	if (cull_back_faces)
		rayFlags |= gl_RayFlagsCullBackFacingTrianglesEXT;

	ray_payload_geometry.barycentric = vec2(0);
	ray_payload_geometry.primitive_id = ~0u;
	ray_payload_geometry.buffer_and_instance_idx = 0;
	ray_payload_geometry.hit_distance = 0;

	rayQueryEXT rayQuery;
	rayQueryInitializeEXT(rayQuery, topLevelAS[TLAS_INDEX_GEOMETRY], rayFlags, instance_mask,
		ray.origin, ray.t_min, ray.direction, ray.t_max);

	while (rayQueryProceedEXT(rayQuery))
	{
		uint sbtOffset = rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(rayQuery, false);
		int primitiveID = rayQueryGetIntersectionPrimitiveIndexEXT(rayQuery, false);
		int instanceID = rayQueryGetIntersectionInstanceIdEXT(rayQuery, false);
		int geometryIndex = rayQueryGetIntersectionGeometryIndexEXT(rayQuery, false);
		uint instanceCustomIndex = rayQueryGetIntersectionInstanceCustomIndexEXT(rayQuery, false);
		vec2 bary = rayQueryGetIntersectionBarycentricsEXT(rayQuery, false);

		int model_index;
		uint prim_offset;
		get_model_index_and_prim_offset(instanceID, geometryIndex, model_index, prim_offset);
		Triangle t = load_and_transform_triangle(model_index, instanceCustomIndex, primitiveID + prim_offset);
		if (is_water(t.material_id) || is_slime(t.material_id))
			continue;

		if (sbtOffset != SBTO_MASKED || pt_logic_masked(primitiveID, instanceID, geometryIndex, instanceCustomIndex, bary))
			rayQueryConfirmIntersectionEXT(rayQuery);
	}

	if (rayQueryGetIntersectionTypeEXT(rayQuery, true) == gl_RayQueryCommittedIntersectionTriangleEXT)
	{
		pt_logic_rchit(ray_payload_geometry,
			rayQueryGetIntersectionPrimitiveIndexEXT(rayQuery, true),
			rayQueryGetIntersectionInstanceIdEXT(rayQuery, true),
			rayQueryGetIntersectionGeometryIndexEXT(rayQuery, true),
			rayQueryGetIntersectionInstanceCustomIndexEXT(rayQuery, true),
			rayQueryGetIntersectionTEXT(rayQuery, true),
			rayQueryGetIntersectionBarycentricsEXT(rayQuery, true));
	}
}
#endif

float vmin(vec3 v) { return min(v.x, min(v.y, v.z)); }
float vmax(vec3 v) { return max(v.x, max(v.y, v.z)); }

// Loops over the defined fog volumes and finds the two closest ones along the ray.
// They are stored in the order of min distance in rp.fog1 (closer) and rp.fog2 (further away).
// If the ray starts in a fog volume, that volume will be rp.fog1 with t_min = ray.t_min.
void find_fog_volumes(inout RayPayloadEffects rp, Ray ray)
{
	vec3 inv_dir = vec3(1.0) / ray.direction;
	for (int i = 0; i < MAX_FOG_VOLUMES; i++)
	{
		const ShaderFogVolume volume = global_ubo.fog_volumes[i];

		// 0 ends the list; 2 is a Quake III fog brush, which follows the
		// command's boxes and belongs to the volumetric medium (fog_q3.glsl)
		if (volume.is_active != 1)
			return;

		vec3 t1 = (volume.mins - ray.origin) * inv_dir;
		vec3 t2 = (volume.maxs - ray.origin) * inv_dir;
		float t_in = vmax(min(t1, t2));
		float t_out = vmin(max(t1, t2));
		t_in = max(t_in, ray.t_min);
		t_out = min(t_out, ray.t_max);

		if (t_out > t_in)
		{
			vec2 first_t_min_max = unpackHalf2x16(rp.fog1.w);
			vec2 second_t_min_max = unpackHalf2x16(rp.fog2.w);

			bool replaces_first = t_in < first_t_min_max.x || first_t_min_max.y == 0;
			bool replaces_second = t_in < second_t_min_max.x || second_t_min_max.y == 0;

			if (replaces_first || replaces_second)
			{
				uvec4 packed;
				packed.xy = packHalf4x16(vec4(volume.color * global_ubo.pt_fog_brightness, 0));
				packed.z = packHalf2x16(vec2(t_in, t_out));

				// Convert the volumetric density function into a 1D function along the ray
				float density_variable = dot(volume.density.xyz, ray.direction) * 0.5;
				float density_constant = dot(volume.density.xyz, ray.origin) + volume.density.w;
				// Scale the density stored here because typical values are very small, in fp16 denormal range
				packed.w = packHalf2x16(vec2(density_variable, density_constant) * 65536.0);

				if (replaces_first)
				{
					// Push fog1 to fog2, replace fog1 with the new volume
					rp.fog2 = rp.fog1;
					rp.fog1 = packed;
				}
				else // if (replaces_second) -- must be true
				{
					// Replace fog2 with the new volume
					rp.fog2 = packed;
				}
			}
		}
	}
}

vec4
trace_effects_ray(Ray ray, bool skip_procedural, bool reflection_ray)
{
	uint rayFlags = 0;
	if (skip_procedural)
		rayFlags |= gl_RayFlagsSkipProceduralPrimitives;

	uint instance_mask = AS_FLAG_EFFECTS;

	ray_payload_effects.reflection_ray = reflection_ray ? 1 : 0;
	ray_payload_effects.transparency = uvec2(0);
	ray_payload_effects.distances = 0;
	ray_payload_effects.fog1 = uvec4(0);
	ray_payload_effects.fog2 = uvec4(0);
	ray_payload_effects.dominant_particle = 0u;
	ray_payload_effects.dominant_t = 0.0;
	ray_payload_effects.dominant_alpha = 0.0;
	ray_payload_effects.decal_filter = 0xffffffffu;
	ray_payload_effects.d3_glow = uvec2(0);
#ifndef KHR_RAY_QUERY
	ray_payload_effects.rayTmax = ray.t_max;
#endif

	if (!skip_procedural)
		find_fog_volumes(ray_payload_effects, ray);

#ifdef KHR_RAY_QUERY

	rayQueryEXT rayQuery;
	rayQueryInitializeEXT(rayQuery, topLevelAS[TLAS_INDEX_EFFECTS], rayFlags, instance_mask,
		ray.origin, ray.t_min, ray.direction, ray.t_max);

	// Start traversal: return false if traversal is complete
	while (rayQueryProceedEXT(rayQuery))
	{
		uint sbtOffset = rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(rayQuery, false);
		int primitiveID = rayQueryGetIntersectionPrimitiveIndexEXT(rayQuery, false);
		int instanceID = rayQueryGetIntersectionInstanceIdEXT(rayQuery, false);
		uint instanceCustomIndex = rayQueryGetIntersectionInstanceCustomIndexEXT(rayQuery, false);
		float hitT = rayQueryGetIntersectionTEXT(rayQuery, false);
		vec2 bary = rayQueryGetIntersectionBarycentricsEXT(rayQuery, false);
		bool isProcedural = rayQueryGetIntersectionTypeEXT(rayQuery, false) == gl_RayQueryCandidateIntersectionAABBEXT;

		vec4 transparent = vec4(0);

		if (isProcedural)
		{
			if (!skip_procedural) // this should be a compile-time constant
			{
				// We only have one type of procedural primitives: beams.

				// Run the intersection shader first...
				float tShapeHit;
				vec2 beam_fade_and_thickness;
				bool intersectsWithBeam = pt_logic_beam_intersection(primitiveID,
					ray.origin, ray.direction, ray.t_min, ray.t_max,
					beam_fade_and_thickness, tShapeHit);

				// Then the any-hit shader.
				if (intersectsWithBeam)
				{
					transparent = pt_logic_beam(primitiveID, beam_fade_and_thickness, tShapeHit, ray.t_max);
					hitT = tShapeHit;
				}
			}
		}
		else
		{
			switch (sbtOffset)
			{
			case SBTO_PARTICLE: // particles
				transparent = pt_logic_particle(primitiveID, bary, reflection_ray);
				break;

			case SBTO_EXPLOSION: // explosions
				transparent = pt_logic_explosion(primitiveID, instanceID, instanceCustomIndex, ray.direction, bary, reflection_ray);
				break;

			case SBTO_SPRITE: // sprites
				transparent = pt_logic_sprite(primitiveID, bary);
				// a Doom 3 added particle: summed in the display's values (pt_d3_glow)
				if (transparent.a < -1.5)
				{
					update_payload_d3glow(ray_payload_effects, transparent.rgb);
					update_payload_dominant(ray_payload_effects, clamp(0.05 * luminance(transparent.rgb), 1e-3, 1.0), hitT, 0u);
					transparent = vec4(0);
				}
				// a darkening decal: a multiply of what is behind (pt_decal_filter);
				// a Doom 3 wound or pool (-1.25) only on the surface right behind
				// it, not the wall past a body's edge (pt_d3_wound_reach)
				else if (transparent.a < 0)
				{
					if (transparent.a > -1.1 || global_ubo.pt_d3_wound_reach <= 0.0 ||
					    ray.t_max - hitT <= global_ubo.pt_d3_wound_reach)
						update_payload_filter(ray_payload_effects, transparent.rgb);
					transparent = vec4(0);
				}
				break;
			}
		}

		if (transparent.a > 0)
		{
			update_payload_transparency(ray_payload_effects, transparent, hitT);
			// pt_dlss_particle_layer 2 - see update_payload_dominant
			update_payload_dominant(ray_payload_effects, transparent.a, hitT,
				(!isProcedural && sbtOffset == SBTO_PARTICLE) ? uint(primitiveID / 2 + 1) : 0u);
		}
	}

#else

	traceRayEXT(topLevelAS[TLAS_INDEX_EFFECTS], rayFlags, instance_mask,
		SBT_RCHIT_EFFECTS /*sbtRecordOffset*/, 0 /*sbtRecordStride*/, SBT_RMISS_EMPTY /*missIndex*/,
		ray.origin, ray.t_min, ray.direction, ray.t_max, RT_PAYLOAD_EFFECTS);

#endif

	if (skip_procedural)
		return get_payload_transparency(ray_payload_effects);

	return get_payload_transparency_with_fog(ray_payload_effects, ray.t_max);
}

/*
SHADOW TERMINATOR - where a smooth-shaded triangle's rays should start.

A low-poly model shaded with interpolated normals is lit as if it were round,
but its rays leave from the flat triangle.  Near the light/shadow boundary the
smooth normal still faces the light after the triangle itself has turned away
from it, so the shadow ray heads INTO the model and hits the back of its own
triangles (shadow rays do not cull back faces).  The lit/shadow edge then
steps along the polygon edges and the model reads as faceted, however smooth
its normals are - the rerelease soldier's helmet with md5 normals that were
already perfectly smooth (2026-10-26).  A rasterizer never traces those rays,
which is why KEX shows the same mesh round.

Hanika, "Hacking the Shadow Terminator" (Ray Tracing Gems II, ch. 4), as used
by Blender Cycles: project the hit point onto each vertex's tangent plane,
only where it lies below that plane (a convex patch), and take the
barycentric mean of the three.  On a flat triangle every projection is the
point itself, so flat geometry is untouched; on a curved one the origin rises
onto the implied smooth surface by a fraction of a unit.

geo_normal is the interpolated normal after primary_rays.rgen flipped it to
the side the ray arrived on; the same flip is carried to the vertex normals.
*/
vec3
terminator_offset_position(Triangle t, vec3 bary, vec3 position, vec3 geo_normal)
{
	vec3 n_interp = t.normals * bary;

	// vertex normals that disagree with the winding (a mirrored transform,
	// a broken mesh) give no meaningful convexity; leave the point alone
	vec3 flat_raw = cross(t.positions[1] - t.positions[0], t.positions[2] - t.positions[1]);
	if (dot(n_interp, flat_raw) <= 0)
		return position;

	float side = dot(n_interp, geo_normal) < 0 ? -1.0 : 1.0;

	vec3 offset = vec3(0);
	for (int i = 0; i < 3; i++)
	{
		vec3 n = t.normals[i] * side;
		offset -= bary[i] * min(0.0, dot(position - t.positions[i], n)) * n;
	}

	return position + offset;
}

Ray get_shadow_ray(vec3 p1, vec3 p2, float tmin)
{
	vec3 l = p2 - p1;
	float dist = length(l);
	l /= dist;

	Ray ray;
	ray.origin = p1 + l * tmin;
	ray.t_min = 0;
	ray.t_max = dist - tmin - 0.01;
	ray.direction = l;

	return ray;
}

float
trace_shadow_ray(Ray ray, int cull_mask)
{
	count_ray();
	const uint rayFlags = gl_RayFlagsTerminateOnFirstHitEXT | gl_RayFlagsSkipProceduralPrimitives;


#ifdef KHR_RAY_QUERY

	rayQueryEXT rayQuery;
	rayQueryInitializeEXT(rayQuery, topLevelAS[TLAS_INDEX_GEOMETRY], rayFlags, cull_mask,
		ray.origin, ray.t_min, ray.direction, ray.t_max);

	while (rayQueryProceedEXT(rayQuery))
	{
		uint sbtOffset = rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(rayQuery, false);
		int primitiveID = rayQueryGetIntersectionPrimitiveIndexEXT(rayQuery, false);
		int instanceID = rayQueryGetIntersectionInstanceIdEXT(rayQuery, false);
		int geometryIndex = rayQueryGetIntersectionGeometryIndexEXT(rayQuery, false);
		uint instanceCustomIndex = rayQueryGetIntersectionInstanceCustomIndexEXT(rayQuery, false);
		vec2 bary = rayQueryGetIntersectionBarycentricsEXT(rayQuery, false);
		bool isProcedural = rayQueryGetIntersectionTypeEXT(rayQuery, false) == gl_RayQueryCandidateIntersectionAABBEXT;

		if (!isProcedural && sbtOffset == SBTO_MASKED)
		{
			if (pt_logic_masked(primitiveID, instanceID, geometryIndex, instanceCustomIndex, bary))
				rayQueryConfirmIntersectionEXT(rayQuery);
		}
	}

	if (rayQueryGetIntersectionTypeEXT(rayQuery, true) != gl_RayQueryCommittedIntersectionNoneEXT)
		return 0.0f;
	else
		return 1.0f;

#else

	ray_payload_geometry.barycentric = vec2(0);
	ray_payload_geometry.primitive_id = ~0u;
	ray_payload_geometry.buffer_and_instance_idx = 0;
	ray_payload_geometry.hit_distance = -1;

	traceRayEXT(topLevelAS[TLAS_INDEX_GEOMETRY], rayFlags, cull_mask,
		SBT_RCHIT_GEOMETRY /*sbtRecordOffset*/, 0 /*sbtRecordStride*/, SBT_RMISS_EMPTY /*missIndex*/,
		ray.origin, ray.t_min, ray.direction, ray.t_max, RT_PAYLOAD_GEOMETRY);

	return found_intersection(ray_payload_geometry) ? 0.0 : 1.0;

#endif
}

/*
=================
alpha_glass_solid

ALPHA GLASS (.mat alpha_glass 1 / kind ALPHA_GLASS, material.h): a GLASS
material whose base texture paints a frame round a pane - Quake III's
textures/base_wall/glass_frame. It is glass only where that texture's alpha is
under a half; this says the hit is on the FRAME, which every caller then treats
as an ordinary opaque surface:
  primary_rays.rgen / reflect_refract.rgen   shade it REGULAR, no split
  trace_caustic_ray                          it blocks light outright
A pane pixel stays glass, but CLEAR: the base texture's colour there is only
what Quake III never drew (the frame image's cut-out, black on glass_frame), and
as glass's base colour it would tint everything behind the pane that colour.
=================
*/
bool alpha_glass_solid(MaterialInfo minfo, vec2 tex_coord, vec2 tex_coord_x, vec2 tex_coord_y, float mip_level)
{
	if (!minfo.alpha_glass || minfo.base_texture == 0)
		return false;
	float alpha = (mip_level >= 0)
		? global_textureLod(minfo.base_texture, tex_coord, mip_level).a
		: global_textureGrad(minfo.base_texture, tex_coord, tex_coord_x, tex_coord_y).a;
	return alpha >= 0.5;
}

/*
=================
glass_caustic

GLASSCAUSTIC (.mat caustic <s> / kind GLASSCAUSTIC, material.h): a lamp INSIDE
a glass shape, such as a Quake III kmlamp bulb, whose light the shape bends on
the way out. There is no texture: the pattern comes from the mesh's vertex
normals, the direction each bit of the surface faces.

The shadow ray still runs straight from the lit point to the light sample, and
crosses the glass at P. This asks how much a small PATCH of glass round P
spreads or squeezes the light leaving it, against no glass at all:
  - the light (the far end of the ray; the sun's ray is ~10000 long and counts
    as parallel light) reaches P and two neighbours a few percent of the
    triangle away;
  - each of the three directions is bent by Snell's law at that point's
    interpolated normal, glass (1.52) into air;
  - carried on for the distance from the glass to the lit point, the three bent
    rays and the three straight ones each span a small triangle;
  - straight area over bent area is how much brighter the lit point gets: the
    same light squeezed into less area.
Right at the glass both triangles are the patch itself and the ratio is ~1;
further off it becomes the shape's focusing. Where the bent rays cross (a focus)
the bent area goes to zero, so the ratio is capped at GLASS_CAUSTIC_MAX, like
water's 8. Total internal reflection (light meeting the surface past ~41 deg)
lets nothing out: 0. Fresnel takes its 4% and more off the rest.

WHICH patch: not simply P. The light that reaches the lit point left the glass
somewhere else - wherever the bend sends it there - and reading the squeeze at
P instead piles the light up in the bright spots: over all directions, a
kmlamp bulb then gave out 1.3 to 2.8 times its light. So GLASS_CAUSTIC_STEPS
Newton steps walk from P to the point whose BENT ray lands on the lit point,
using the patch's own footprint as the slope, and the squeeze is read there.
Tested in Python on q3dm0's bulb mesh (2026-11-16): the output over all
directions then stays at 0.6 to 1.2 of the light's (under 1 where total
internal reflection traps some of it, as it would in a solid lump of glass).
Past a focus, where several points land on the same spot, it finds only one,
so a caustic's brightest line comes out a little dim.

The steps stay within one triangle's width of P; beyond the hit triangle the
normals are its own, carried on in a straight line.

`strength` scales the bend: index 1 + 0.52 * strength. 1 = real glass, 0 = no
effect at all (no bend, no Fresnel).
=================
*/
#define GLASS_CAUSTIC_MAX   8.0
#define GLASS_CAUSTIC_EPS   0.05 // the neighbours' offset, in barycentric units
#define GLASS_CAUSTIC_STEPS 3

struct GlassCausticPatch
{
	vec3 N;          // the surface normal there
	vec3 d;          // the light's direction arriving there, inside the glass
	vec3 o;          // ... and leaving, bent
	vec3 b1;         // the bent footprint's two edges at the lit point's distance
	vec3 b2;
	float a_straight; // footprint areas across the beam: no glass ...
	float a_bent;     // ... and bent
	bool tir;        // total internal reflection: nothing leaves
};

// The patch `beta` neighbour-offsets from the hit (bary): beta.x along vertex
// 0 -> 1, beta.y along 0 -> 2, in GLASS_CAUSTIC_EPS steps.
GlassCausticPatch glass_caustic_patch(Triangle tri, vec3 bary, vec2 beta, vec3 to_p, bool directional,
                                      float z, float eta)
{
	GlassCausticPatch g;
	g.tir = false;
	g.a_straight = 0.0;
	g.a_bent = 0.0;

	vec3 dp1 = (tri.positions[1] - tri.positions[0]) * GLASS_CAUSTIC_EPS;
	vec3 dp2 = (tri.positions[2] - tri.positions[0]) * GLASS_CAUSTIC_EPS;
	vec3 dn1 = (tri.normals[1] - tri.normals[0]) * GLASS_CAUSTIC_EPS;
	vec3 dn2 = (tri.normals[2] - tri.normals[0]) * GLASS_CAUSTIC_EPS;

	vec3 n = tri.normals * bary + dn1 * beta.x + dn2 * beta.y;
	if (dot(n, n) < 1e-8)
		return g; // no normal to speak of: a_straight 0, the caller's "no effect"

	vec3 N0 = normalize(n);
	vec3 N1 = normalize(n + dn1);
	vec3 N2 = normalize(n + dn2);

	// the way the light travels: from the light through each of the three points
	vec3 d0 = normalize(to_p);
	vec3 d1 = d0;
	vec3 d2 = d0;
	if (!directional)
	{
		vec3 v = to_p + dp1 * beta.x + dp2 * beta.y;
		d0 = normalize(v);
		d1 = normalize(v + dp1);
		d2 = normalize(v + dp2);
	}

	vec3 o0 = refract(d0, faceforward(N0, d0, N0), eta);
	vec3 o1 = refract(d1, faceforward(N1, d1, N1), eta);
	vec3 o2 = refract(d2, faceforward(N2, d2, N2), eta);
	if (dot(o0, o0) == 0.0 || dot(o1, o1) == 0.0 || dot(o2, o2) == 0.0)
	{
		g.tir = true;
		return g;
	}

	// the two small triangles, carried on to the lit point's distance
	vec3 s1 = dp1 + z * (d1 - d0);
	vec3 s2 = dp2 + z * (d2 - d0);
	g.b1 = dp1 + z * (o1 - o0);
	g.b2 = dp2 + z * (o2 - o0);
	g.a_straight = abs(dot(cross(s1, s2), d0));
	g.a_bent = abs(dot(cross(g.b1, g.b2), o0));
	g.N = N0;
	g.d = d0;
	g.o = o0;
	return g;
}

/*
=================
glass_ball_caustic

A light OUTSIDE a glass ball - the sun, a lamp across the room - shining
through it onto something behind: Quake III's health orbs (Matt, 2026-11-18,
q3dm17: the sun through an orb threw a dark ring round a dim disc the size of
the ball onto the wall; a real glass ball throws a dark shadow with a small
bright spot in it). pt_caustic_ball.

glass_caustic bends the light once, where it leaves the glass, as for a lamp
INSIDE the shape (the cross in an orb, a kmlamp bulb's lamp). Light from
outside a ball is bent twice, going in and coming out, which focuses about four
times as hard: half a radius past the ball's far side instead of two radii.

The ball is the sphere the hit triangle's own corners stand on (p = C + R n, as
glass_ripple fits it): exact on the orbs, which models.c rounds. Light and ball
are then symmetric about the axis from the light through C, and a ray is one
number, b - how far from C its line passes. The ball turns that line about C,
towards the axis, by
  psi(b) = 2 (asin(b/R) - asin(b/(eta R))) - asin(b/D)
(the last term: a lamp D away, whose rays spread; 0 for the sun) and the line
keeps its distance b. The lit point X, z along the axis from C and rho off it,
is reached by every b with
  z sin psi + rho cos psi = b
found by scanning b across the ball for sign changes. Each brings
  |b| K / (rho |1 - psi'(b) s|),   s = z cos psi - rho sin psi
times what the straight ray would bring: the squeeze of a thin ring of rays
across the beam (K: a lamp's spread, 1 for the sun), and two Fresnel losses.
Rays crossing over from the far side of the axis add in, which is how the spot
past the focus fills in. A point no ray reaches gets 0 - the ring round the
spot, where the edge of the ball throws its light inwards. Across the beam, as
glass_caustic's ratio is: the lit point's cosine stays the straight ray's.

Checked against brute-force tracing through a ball (scratchpad ballcheck.py,
2026-11-18): within 2% off the focus, for the sun and a lamp 3 radii away.

Only where the corners fit one sphere (each corner's centre within
GLASS_BALL_FIT radii of their mean) and the lit point and the light are both
outside it; false otherwise, and glass_caustic's one bend stands.
=================
*/
#define GLASS_BALL_SCAN 16
#define GLASS_BALL_FIT  0.02

// psi(b) above: how far the ball turns the line `b` from its centre
float glass_ball_turn(float b, float R, float eta, float inv_D)
{
	float si = clamp(b / R, -1.0, 1.0);
	return 2.0 * (asin(si) - asin(si / eta)) - asin(clamp(b * inv_D, -1.0, 1.0));
}

bool glass_ball_caustic(Triangle tri, Ray ray, float eta, out float ratio)
{
	ratio = 1.0;

	// the sphere: R from p = C + R n over two edges, then C from each corner
	vec3 dn1 = tri.normals[1] - tri.normals[0];
	vec3 dn2 = tri.normals[2] - tri.normals[0];
	float nn = dot(dn1, dn1) + dot(dn2, dn2);
	if (!(nn > 1e-8))
		return false; // flat
	float R = (dot(tri.positions[1] - tri.positions[0], dn1) + dot(tri.positions[2] - tri.positions[0], dn2)) / nn;
	if (!(R > 0.0))
		return false; // hollow side out: no ball
	vec3 c0 = tri.positions[0] - R * tri.normals[0];
	vec3 c1 = tri.positions[1] - R * tri.normals[1];
	vec3 c2 = tri.positions[2] - R * tri.normals[2];
	vec3 C = (c0 + c1 + c2) * (1.0 / 3.0);
	if (max(max(distance(c0, C), distance(c1, C)), distance(c2, C)) > GLASS_BALL_FIT * R)
		return false; // not a ball

	vec3 v = ray.origin - C; // the shadow ray starts at the lit point
	if (dot(v, v) <= R * R)
		return false;

	// the axis: the way the light travels. The sun's shadow ray is 10000 long.
	vec3 axis = -ray.direction;
	float inv_D = 0.0;
	float k_lamp = 1.0; // |X - L|^2 / D^2
	if (ray.t_max < 9000.0)
	{
		vec3 lc = C - (ray.origin + ray.direction * ray.t_max);
		float D = length(lc);
		if (D <= R * 1.001)
			return false; // the lamp is in the ball: one bend
		axis = lc / D;
		inv_D = 1.0 / D;
		k_lamp = ray.t_max * ray.t_max * inv_D * inv_D;
	}

	float z = dot(v, axis);
	float rho = max(length(v - z * axis), 1e-3 * R);
	float lim = R * 0.9995;

	float total = 0.0;
	float b0 = -lim;
	float p0 = glass_ball_turn(b0, R, eta, inv_D);
	float f0 = z * sin(p0) + rho * cos(p0) - b0;
	for (int i = 1; i <= GLASS_BALL_SCAN; i++)
	{
		float b1 = lim * (2.0 * float(i) / float(GLASS_BALL_SCAN) - 1.0);
		float p1 = glass_ball_turn(b1, R, eta, inv_D);
		float f1 = z * sin(p1) + rho * cos(p1) - b1;
		if (f0 * f1 < 0.0)
		{
			// secant steps, kept inside the bracket
			float lo = b0, hi = b1, flo = f0, fhi = f1;
			for (int k = 0; k < 5; k++)
			{
				float m = lo - flo * (hi - lo) / (fhi - flo);
				if (!(m > min(lo, hi) && m < max(lo, hi)))
					m = 0.5 * (lo + hi);
				float pm = glass_ball_turn(m, R, eta, inv_D);
				float fm = z * sin(pm) + rho * cos(pm) - m;
				if (fm * flo < 0.0) { hi = m; fhi = fm; }
				else                { lo = m; flo = fm; }
			}
			float b = (fhi != flo) ? lo - flo * (hi - lo) / (fhi - flo) : 0.5 * (lo + hi);
			float psi = glass_ball_turn(b, R, eta, inv_D);
			float s = z * cos(psi) - rho * sin(psi);

			// only once the ray has left the ball
			float si = b / R;
			float ci = sqrt(max(1.0 - si * si, 1e-8));
			if (s >= R * ci - 1e-4 * R)
			{
				float st = si / eta;
				float ct = sqrt(max(1.0 - st * st, 1e-8));
				float sd = sqrt(max(1.0 - b * b * inv_D * inv_D, 1e-8));
				float dpsi = 2.0 * (1.0 / (R * ci) - 1.0 / (eta * R * ct)) - inv_D / sd;
				float r = abs(b) * k_lamp / (sd * rho * max(abs(1.0 - dpsi * s), 1e-6));

				// Fresnel, in and out
				float rs = (ci - eta * ct) / (ci + eta * ct);
				float rp = (eta * ci - ct) / (eta * ci + ct);
				float t = 1.0 - 0.5 * (rs * rs + rp * rp);
				total += r * t * t;
			}
		}
		b0 = b1;
		f0 = f1;
	}

	ratio = min(total, GLASS_CAUSTIC_MAX);
	return true;
}

float glass_caustic(Triangle triangle, vec3 bary, Ray ray, float hit_distance, float strength)
{
	float eta = 1.0 + 0.52 * strength; // glass over air
	float z = hit_distance;            // glass -> lit point

	// thick double-sided glass (glass_is_thick_sheet): the one face the shadow ray
	// knows is where the light goes IN - air over glass, and no ball to look for
	bool into_glass = global_ubo.pt_caustic_thin == 3 && (triangle.material_id & MATERIAL_FLAG_DOUBLE_SIDED) != 0u;
	if (into_glass)
		eta = 1.0 / eta;

	// a light outside a ball: bent going in as well (glass_ball_caustic)
	float ball;
	if (!into_glass && global_ubo.pt_caustic_ball != 0 && glass_ball_caustic(triangle, ray, eta, ball))
		return ball;

	// light -> P. The sun's shadow ray (get_sunlight) is 10000 long: parallel light.
	bool directional = ray.t_max >= 9000.0;
	vec3 to_p = -ray.direction * max(ray.t_max - hit_distance, 0.01);

	vec2 beta = vec2(0);
	GlassCausticPatch g = glass_caustic_patch(triangle, bary, beta, to_p, directional, z, eta);
	if (g.tir)
		return 0.0;
	if (!(g.a_straight > 0.0))
		return 1.0;

	// Where the straight ray reaches the lit point, from P. Walk beta until the
	// bent ray from P + offset lands there too.
	vec3 target = z * g.d;
	vec3 dp1 = (triangle.positions[1] - triangle.positions[0]) * GLASS_CAUSTIC_EPS;
	vec3 dp2 = (triangle.positions[2] - triangle.positions[0]) * GLASS_CAUSTIC_EPS;
	for (int newton = 0; newton < GLASS_CAUSTIC_STEPS; newton++)
	{
		vec3 miss = target - (dp1 * beta.x + dp2 * beta.y + z * g.o);
		float a11 = dot(g.b1, g.b1);
		float a12 = dot(g.b1, g.b2);
		float a22 = dot(g.b2, g.b2);
		float det = a11 * a22 - a12 * a12;
		if (!(det > 1e-6 * a11 * a22))
			break; // at a focus the footprint is flat: no way to step
		vec2 rb = vec2(dot(g.b1, miss), dot(g.b2, miss));
		vec2 next = beta + vec2(a22 * rb.x - a12 * rb.y, a11 * rb.y - a12 * rb.x) / det;
		// no further than one triangle's width
		float reach = max(max(abs(next.x), abs(next.y)), abs(next.x + next.y)) * GLASS_CAUSTIC_EPS;
		if (reach > 1.0)
			next /= reach;
		GlassCausticPatch g2 = glass_caustic_patch(triangle, bary, next, to_p, directional, z, eta);
		if (g2.tir)
			return 0.0;
		if (!(g2.a_straight > 0.0))
			break;
		g = g2;
		beta = next;
	}

	float ratio = g.a_straight / max(g.a_bent, g.a_straight * (1.0 / GLASS_CAUSTIC_MAX));

	// Fresnel transmission, glass -> air
	float ci = abs(dot(g.N, g.d));
	float ct = abs(dot(g.N, g.o));
	float rs = (eta * ci - ct) / (eta * ci + ct);
	float rp = (ci - eta * ct) / (ci + eta * ct);
	float transmit = 1.0 - 0.5 * (rs * rs + rp * rp);

	return ratio * transmit;
}

/*
=================
glass_ripple

caustic_ripple <s> (material.h): the light through this glass thrown in moving
water ripples - Matt's Quake III health orbs (2026-11-16), "so it looks mystical
and ethereal". The ripples are water's own: the animated water normal map and
its three drifting octaves (get_water_normal, water.glsl). Read as a rippling
surface, they bunch the light up where they focus it:
  brightness = 1 / |det(I + k * grad tilt)|
bright along the lines where the ripples fold the light together and dim in
between - a caustic network, capped at GLASS_CAUSTIC_MAX like water's.

WHERE in the pattern - not where the shadow ray crosses the glass. An orb's lamp
is the cross inside it, 13 units in a 24-unit ball: every lit point gets light
through most of the ball, so a pattern fixed on the glass would average away to
nothing. The pattern hangs instead on the directions out of the shape's centre
of curvature, and a lit point reads the direction it lies in: the same spot
whichever part of the lamp the ray came from, so the lines stay sharp at any
lamp size. The centre is fitted on the hit triangle, corner positions against
corner normals (p = C + R n on a sphere: exact on the orbs, which models.c
rounds). A nearly flat triangle has none, and the pattern then lies in its plane
in world units under the lit point, the way water's lies under the sun.

That is for a light INSIDE the shape. A light outside it - the sun, a lamp
across the room - reaches each lit point through one small spot of glass, and
its lit patch (the ring under an orb) is a narrow cone seen from the centre: it
read a sliver of one ripple, stretched smooth (Matt, 2026-11-16: the sun's
caustic under the orb didn't ripple). So an outside light reads the pattern
where its ray crosses the glass - the ball's own ripples, projected through it
like a lens. For a light at the centre the two directions are the same one, so
it is still one pattern.

Directions are mapped round the centre without a seam: azimuth, a whole number
of tiles round for every octave, by polar angle; straight down and up, where the
azimuth pinches, a planar cap blended in over 50 -> 30 degrees off the vertical.

Read at mip GLASS_RIPPLE_LOD: the map's per-texel grain only makes speckle, its
broad swells make lines. Tuned offline (scratchpad tools/ripple_proto.py on
water_n.tga): k = 2 per unit of strength is a clear network. The mean
brightness over the pattern (glass_ripple_mean, 1.74 at k = 2) is divided out,
so the glass passes the same light in total, only rearranged.
=================
*/
#define GLASS_RIPPLE_TILES      4.0    // pattern tiles round the centre (first octave)
#define GLASS_RIPPLE_LOD        4.0
#define GLASS_RIPPLE_K          2.0    // the fold strength at caustic_ripple 1
#define GLASS_RIPPLE_SPEED      1.5    // water's drift (water.glsl) is 2.5
#define GLASS_RIPPLE_FLAT_TILE  128.0  // world units per tile on flat glass
#define GLASS_RIPPLE_FLAT_R     256.0  // a radius of curvature past this is flat

// water.glsl's three octaves, scales made whole numbers of tiles round (1, 1/2, 5/4)
vec2 glass_ripple_tilt(vec2 uv)
{
	float t = global_ubo.time * GLASS_RIPPLE_SPEED;
	vec2 a = global_textureLod(global_ubo.water_normal_texture, uv + t * vec2(0.01, 0.02), GLASS_RIPPLE_LOD).xy;
	vec2 b = global_textureLod(global_ubo.water_normal_texture, uv * 0.5 + t * vec2(0.013, 0.014), GLASS_RIPPLE_LOD).xy;
	vec2 c = global_textureLod(global_ubo.water_normal_texture, uv * 1.25 + t * vec2(-0.01, -0.02), GLASS_RIPPLE_LOD).xy;
	return (a * 2.0 - 1.0) * 0.3 + (b * 2.0 - 1.0) * 0.5 + (c * 2.0 - 1.0) * 0.3;
}

float glass_ripple_bright(vec2 uv, float k, float h)
{
	vec2 o0 = glass_ripple_tilt(uv);
	vec2 du = (glass_ripple_tilt(uv + vec2(h, 0.0)) - o0) * (k / h);
	vec2 dv = (glass_ripple_tilt(uv + vec2(0.0, h)) - o0) * (k / h);
	float det = (1.0 + du.x) * (1.0 + dv.y) - du.y * dv.x;
	return 1.0 / max(abs(det), 1.0 / GLASS_CAUSTIC_MAX);
}

// the mean of glass_ripple_bright over the pattern at k = 0, 1, ... 8 (offline,
// averaged over time); it rises while the folds sharpen, then falls as the
// light gathers into ever thinner lines
float glass_ripple_mean(float k)
{
	const float m[9] = float[9](1.0, 1.110, 1.740, 2.275, 2.318, 2.151, 1.921, 1.700, 1.501);
	float x = clamp(k, 0.0, 7.999);
	int i = int(x);
	return mix(m[i], m[i + 1], x - float(i));
}

float glass_ripple(Triangle tri, vec3 bary, Ray ray, float hit_distance, float strength)
{
	vec3 N = tri.normals * bary;
	if (dot(N, N) < 1e-8)
		return 1.0;
	N = normalize(N);

	vec3 lit = ray.origin;                                  // the shadow ray starts at the lit point
	vec3 P = ray.origin + ray.direction * hit_distance;     // ... and crosses the glass here

	float k = GLASS_RIPPLE_K * strength;
	float h = exp2(GLASS_RIPPLE_LOD) / max(float(global_textureSize(global_ubo.water_normal_texture, 0).x), 1.0);

	// centre of curvature: R from p = C + R n over the triangle's two edges
	vec3 dp1 = tri.positions[1] - tri.positions[0];
	vec3 dp2 = tri.positions[2] - tri.positions[0];
	vec3 dn1 = tri.normals[1] - tri.normals[0];
	vec3 dn2 = tri.normals[2] - tri.normals[0];
	float nn = dot(dn1, dn1) + dot(dn2, dn2);
	float pn = dot(dp1, dn1) + dot(dp2, dn2);

	float bright;
	if (nn > 1e-8 && pn > 0.0 && pn < GLASS_RIPPLE_FLAT_R * nn)
	{
		float R = pn / nn;
		vec3 C = P - R * N;
		// a light outside the shape reads the pattern where it crosses the glass
		// (the sun's shadow ray is 10000 long - see glass_caustic)
		vec3 light_pos = ray.origin + ray.direction * ray.t_max;
		bool outside = ray.t_max >= 9000.0 || distance(light_pos, C) > R;
		vec3 d = normalize((outside ? P : lit) - C);

		const float per_radian = GLASS_RIPPLE_TILES / (2.0 * M_PI);
		float w_cap = smoothstep(0.643, 0.866, abs(d.z));   // cos 50, cos 30
		bright = 0.0;
		if (w_cap < 1.0)
		{
			vec2 uv = vec2(atan(d.y, d.x), acos(clamp(-d.z, -1.0, 1.0))) * per_radian;
			bright += (1.0 - w_cap) * glass_ripple_bright(uv, k, h);
		}
		if (w_cap > 0.0)
		{
			// straight up gets its own part of the pattern, not straight down's mirrored
			vec2 uv = d.xy * per_radian + (d.z > 0.0 ? vec2(0.5) : vec2(0.0));
			bright += w_cap * glass_ripple_bright(uv, k, h);
		}
	}
	else
	{
		mat3 basis = construct_ONB_frisvad(abs(N));
		vec2 uv = vec2(dot(lit, basis[0]), dot(lit, basis[2])) * (1.0 / GLASS_RIPPLE_FLAT_TILE);
		bright = glass_ripple_bright(uv, k, h);
	}

	return bright / glass_ripple_mean(k);
}

/*
=================
caustic_light_anchor

pt_caustic_anchor (global_ubo.h): the point a light's CAUSTIC is worked out from
- the light's centre - where the shadow ray goes to a random point on it. In play
only: photo mode is the reference and averages the per-sample bend.

A caustic glass bends a lamp's light by the faces the shadow ray crosses
(glass_caustic, glass_ripple). Aimed at a fresh random point on the lamp each
frame, the ray crosses a different patch of glass each frame: on q3dm0's kmlamp
(a 3-unit sphere light in a 12-unit bulb whose faces turn ~33 degrees apiece) a
spot on the floor read 0 (total internal reflection) on one frame and 8 (a
focus) on the next. The pattern never moves, but every frame showed a different
one - Matt, 2026-11-17: sparse white blobs that RR could not settle and photo
mode never cleared, gone with `light edit radius 0.5`. Worked out from the
centre, each lit point gets the same caustic every frame. The shadow itself
still uses the random point, so soft shadows stay soft; only the bend is sharp,
as a point lamp's would be.

Sphere and spot lights: their centre. Triangle lights: the centroid. Sky
portals keep the sample (the sky is not a point). The sun is the caller's own
case: its disc centre.
=================
*/
vec3 caustic_light_anchor(int light_index, vec3 pos_on_light)
{
	if (light_index < 0)
		return pos_on_light;

	LightPolygon light = get_light_polygon(uint(light_index));
	if (light.color.r < 0)
		return pos_on_light; // sky portal

	if (uint(light.type) == DYNLIGHT_POLYGON)
		return (light.positions[0] + light.positions[1] + light.positions[2]) * (1.0 / 3.0);
	// a window light's positions are its texture axes, not points; its sample is
	// already the one spot on the glass the light comes through
	if (uint(light.type) == DYNLIGHT_WINDOW)
		return pos_on_light;
	return light.positions[0]; // DYNLIGHT_SPHERE, DYNLIGHT_SPOT: the centre
}

/* pt_caustics 2's EMITTERS - (light, caustic glass) pairs whose light the photons
   carry through that glass (shader/caustics.h, caustics.c). caustics.c writes them
   sorted by light index. */
vec4 caustic_emitter_sphere(uint i)
{
	return light_buffer.caustic_emitters[i * CAUSTIC_EMITTER_VEC4S + 0];
}

// light index, first photon, photon count
uvec3 caustic_emitter_info(uint i)
{
	return floatBitsToUint(light_buffer.caustic_emitters[i * CAUSTIC_EMITTER_VEC4S + 1].xyz);
}

float caustic_emitter_expected(uint i)
{
	return light_buffer.caustic_emitters[i * CAUSTIC_EMITTER_VEC4S + 1].w;
}

/* REACH (pt_caustics_cell_max - see caustic_top_level in caustics.h). How much of
   an emitter's light at `p` the photons carry: all of it out to half the emitter's
   reach from its glass's centre, none past the reach, and the shadow ray gives the
   rest (trace_caustic_ray's photon_share) - the same number on both sides, so the
   two always add up to the light once. */
float caustic_reach_share(uint emitter, vec3 p)
{
	float reach = light_buffer.caustic_emitters[emitter * CAUSTIC_EMITTER_VEC4S + 2].x;
	float d = distance(p, caustic_emitter_sphere(emitter).xyz);
	return 1.0 - smoothstep(0.5 * reach, reach, d);
}

// Centre and radius of a light, as caustics.c works them out: a sphere's or spot's
// own, a triangle's centroid and its farthest corner.
void caustic_light_bounds(LightPolygon light, out vec3 center, out float radius)
{
	if (uint(light.type) == DYNLIGHT_POLYGON)
	{
		center = (light.positions[0] + light.positions[1] + light.positions[2]) * (1.0 / 3.0);
		radius = sqrt(max(max(
			dot(light.positions[0] - center, light.positions[0] - center),
			dot(light.positions[1] - center, light.positions[1] - center)),
			dot(light.positions[2] - center, light.positions[2] - center)));
	}
	else
	{
		center = light.positions[0];
		radius = light.positions[1].x;
	}
}

// the light reaches into the glass's sphere: its photons go every way, not into a cone
bool caustic_light_inside(LightPolygon light, vec4 sphere)
{
	vec3 center;
	float radius;
	caustic_light_bounds(light, center, radius);
	return distance(center, sphere.xyz) <= sphere.w + radius;
}

/* The emitter of `light` that owns caustic glass at `p`: the first of the light's
   emitters whose sphere holds it, or -1. The photons of every other emitter of the
   light that reach that glass first are dropped (caustic_photons.rgen), and a
   shadow ray toward the light that crosses it gives no diffuse (trace_caustic_ray),
   so the light through each piece of glass is counted once, by photons. */
int caustic_owner(uint light, vec3 p)
{
	uint n = min(light_buffer.caustic_header.x, uint(MAX_CAUSTIC_EMITTERS));
	if (n == 0u)
		return -1;

	// the light's first emitter
	uint lo = 0u, hi = n;
	while (lo < hi)
	{
		uint mid = (lo + hi) >> 1;
		if (caustic_emitter_info(mid).x < light)
			lo = mid + 1u;
		else
			hi = mid;
	}

	for (uint i = lo; i < n && i < lo + 64u; i++)
	{
		if (caustic_emitter_info(i).x != light)
			break;
		vec4 s = caustic_emitter_sphere(i);
		if (distance(p, s.xyz) <= s.w)
			return int(i);
	}

	return -1;
}

// One ray at the see-through geometry only, its hit (if any) left in ray_payload_geometry.
void trace_caustic_hit(Ray ray)
{
	count_ray();
	ray_payload_geometry.barycentric = vec2(0);
	ray_payload_geometry.primitive_id = ~0u;
	ray_payload_geometry.buffer_and_instance_idx = 0;
	ray_payload_geometry.hit_distance = -1;


	uint rayFlags = gl_RayFlagsCullBackFacingTrianglesEXT | gl_RayFlagsOpaqueEXT | gl_RayFlagsSkipProceduralPrimitives;
	uint instance_mask = AS_FLAG_TRANSPARENT;

#ifdef KHR_RAY_QUERY

	rayQueryEXT rayQuery;
	rayQueryInitializeEXT(rayQuery, topLevelAS[TLAS_INDEX_GEOMETRY], rayFlags, instance_mask,
		ray.origin, ray.t_min, ray.direction, ray.t_max);

	rayQueryProceedEXT(rayQuery);

	if (rayQueryGetIntersectionTypeEXT(rayQuery, true) == gl_RayQueryCommittedIntersectionTriangleEXT)
	{
		pt_logic_rchit(ray_payload_geometry,
			rayQueryGetIntersectionPrimitiveIndexEXT(rayQuery, true),
			rayQueryGetIntersectionInstanceIdEXT(rayQuery, true),
			rayQueryGetIntersectionGeometryIndexEXT(rayQuery, true),
			rayQueryGetIntersectionInstanceCustomIndexEXT(rayQuery, true),
			rayQueryGetIntersectionTEXT(rayQuery, true),
			rayQueryGetIntersectionBarycentricsEXT(rayQuery, true));
	}

#else

	traceRayEXT(topLevelAS[TLAS_INDEX_GEOMETRY], rayFlags, instance_mask, SBT_RCHIT_GEOMETRY, 0, SBT_RMISS_EMPTY,
		ray.origin, ray.t_min, ray.direction, ray.t_max, RT_PAYLOAD_GEOMETRY);

#endif
}

/*
=================
trace_caustic_hit_cut

A SEE-THROUGH SURFACE CUT TO ITS SHAPE (Matt, 2026-12-05, Swann's sunglasses:
"It looks like for some reason the roung glasses are casting square shadows").
trace_caustic_hit asks no mask (gl_RayFlagsOpaque). A spectacle lens is a
rectangle cut round by its mask (material.c d3_lens_mask, pt_d3_lens_cut), and
only rays whose masked hit reads the mask saw it round: the shadow ray took the
whole rectangle's tint, a dark square on his cheek. Where the mask cuts the
surface away the light goes on past it, as the camera's ray does, to the next
see-through surface - CAUSTIC_CUT_STEPS of them at most.
=================
*/
#define CAUSTIC_CUT_STEPS 3

void trace_caustic_hit_cut(Ray ray)
{
	trace_caustic_hit(ray);
	for (int k = 0; k < CAUSTIC_CUT_STEPS && found_intersection(ray_payload_geometry); k++)
	{
		Triangle t = get_hit_triangle(ray_payload_geometry);
		MaterialInfo mi = get_material_info(t.material_id);
		if (mi.mask_texture == 0u)
			return;
		vec3 b = get_hit_barycentric(ray_payload_geometry);
		vec2 uv = t.tex_coords * b;
		perturb_tex_coord(t.material_id, t.texture_flags, global_ubo.time, uv);
#ifdef KHR_RAY_QUERY
		// a Quake III stage's moving cut-out (path_tracer_hit_shaders.h, which
		// the pipeline build's ray generation does not include)
		q3_mask_coords(t.material_id, t.positions * b, uv);
#endif
		if (global_textureLod(mi.mask_texture, uv, 0).x >= 0.5)
			return;   // the surface itself

		// cut away: on past it
		ray.t_min = ray_payload_geometry.hit_distance + 0.01;
		if (ray.t_min >= ray.t_max)
		{
			ray_payload_geometry.primitive_id = ~0u;
			ray_payload_geometry.hit_distance = -1;
			return;
		}
		trace_caustic_hit(ray);
	}
}

/*
=================
glass_thin

THIN CAUSTIC GLASS (pt_caustic_thin). glass_caustic, glass_ball_caustic and
pt_caustics 2's photons take caustic glass for the surface of a SOLID: one bend
from glass into air where the light leaves it (a lamp in a bulb), or in and out
of a ball. A double-sided glass is not a solid but a sheet - Doom 3's twoSided
panes, both faces in one surface (bsp_mesh.c face_has_back) - and was bent as if
it were the face of a lump of glass behind it: mars_city2's specimen cases
(textures/sfx/fridgeglass1, one curved pane each, 30 units across with 4 of
curve) threw hard stripes of light and dark - focused down each facet, nothing
past ~41 degrees - and the photons went on bent, inside "glass" that never
ended (Matt, 2026-12-05: "I wanted to change these two to caustic glass but it
looks buggy when I do"). Quake III's caustic glass (the kmlamp bulbs, the health
orbs) is single-sided and keeps the solid's bends.

A thin pane's two faces are parallel: the light comes out going the way it went
in, a fraction of a unit to one side. All the pane changes is how much: each face
reflects some (Fresnel, index 1 + 0.52 * caustic as the solid's), and the light
between them goes back and forth - 2R / (1 + R) of it thrown back in all,
(1 - R) / (1 + R) let through: 8% back face-on, more and more toward grazing.
So the shadow ray keeps the light that goes through, straight, less what the
pane reflects - it is no caustic, and the photons would only draw it noisier -
and pt_caustics 2's photons carry only what the pane throws back: the curve of
the pane gathers that into the real caustic of a glass case, the bright line it
throws on the floor round it. 0 = the solid's bends for these too, as before.
Live.
=================
*/
bool glass_is_thin(uint material_id)
{
	return (global_ubo.pt_caustic_thin == 1 || global_ubo.pt_caustic_thin == 2)
		&& (material_id & MATERIAL_FLAG_DOUBLE_SIDED) != 0u;
}

/* THICK DOUBLE-SIDED GLASS (pt_caustic_thin 3; Matt, 2026-12-06: "all that glass in
   doom3 that I mark should have caustics. even if it's double side it's thick
   glass"). The camera already sees it so: under pt_thick_glass 2 a view ray bends
   INTO the glass at the first face it meets, whichever way that face looks, and
   out again at the next (reflect_refract.rgen) - a double-sided tube is drawn as
   a glass rod, a lone pane as the face of a block. The light now takes the same
   road: air into glass at the first crossing, glass into air at the second, by
   COUNT, not by which way the face looks (a double-sided face looks both ways).
   One crossing - a lamp in a tube, a pane - is one bend toward the normal: no
   total internal reflection, so none of the hard dark stripes the lamp-inside-a-
   lump bend (0) threw past 41 degrees on mars_city2's panes. */
bool glass_is_thick_sheet(uint material_id)
{
	return global_ubo.pt_caustic_thin == 3 && (material_id & MATERIAL_FLAG_DOUBLE_SIDED) != 0u;
}

// what a thin pane of index `ior` throws back, both faces, at cosine `ci` to it
float glass_thin_reflect(float ci, float ior)
{
	ci = clamp(ci, 0.0, 1.0);
	float st2 = (1.0 - ci * ci) / (ior * ior);
	float ct = sqrt(max(1.0 - st2, 0.0));
	float rs = (ci - ior * ct) / (ci + ior * ct);
	float rp = (ior * ci - ct) / (ior * ci + ct);
	float r = (ci > 0.0) ? 0.5 * (rs * rs + rp * rp) : 1.0;
	return 2.0 * r / (1.0 + r);
}

// ... at the hit `bary` on `tri`, for light going `direction`
float glass_thin_reflect_at(Triangle tri, vec3 bary, vec3 direction, float caustic)
{
	vec3 n = tri.normals * bary;
	float ci = dot(n, n) > 1e-8 ? abs(dot(normalize(n), direction)) : 1.0;
	return glass_thin_reflect(ci, 1.0 + 0.52 * caustic);
}

// A caustic glass's bend of the light crossing it at `bary` (see glass_caustic,
// glass_ripple): `caustic` and `ripple` are the material's strengths.
float glass_bend(Triangle tri, vec3 bary, Ray ray, float hit_distance, float caustic, float ripple)
{
	float f = 1.0;
	// GLASSCAUSTIC: the lamp's light bent by the shape (glass_caustic) - or a
	// thin pane's, straight through less what it reflects (glass_thin)
	if (caustic > 0.0)
	{
		if (glass_is_thin(tri.material_id))
			f *= 1.0 - glass_thin_reflect_at(tri, bary, ray.direction, caustic);
		else
			f *= glass_caustic(tri, bary, ray, hit_distance, caustic);
	}
	// caustic_ripple: and thrown in moving water ripples (glass_ripple)
	if (ripple > 0.0 && f > 0.0)
		f *= glass_ripple(tri, bary, ray, hit_distance, ripple);
	return f;
}

// `anchor`: the light's centre - see caustic_light_anchor. Pass the ray's own far
// end to work the caustic out where the shadow ray goes (the pt_caustic_anchor 0 way).
// `light_index`: the light's, -1 for the sun. `photon_share` comes back as the part
// of this light's diffuse that pt_caustics 2's photons carry to the ray's start
// through the caustic glass it crosses (caustic_owner, caustic_reach_share): the
// caller gives only the rest, and the specular uses what this returns as it is.
vec3
trace_caustic_ray(Ray ray, int surface_medium, vec3 anchor, int light_index, out float photon_share)
{
	photon_share = 0.0;
	// a masked surface's cut-away part lets the light by (trace_caustic_hit_cut)
	trace_caustic_hit_cut(ray);

	float extinction_distance = ray.t_max - ray.t_min;
	vec3 throughput = vec3(1);

	if (found_intersection(ray_payload_geometry))
	{
		Triangle triangle = get_hit_triangle(ray_payload_geometry);

		vec3 geo_normal = triangle.normals[0];
		bool is_vertical = abs(geo_normal.z) < 0.1;

		if ((triangle.texture_flags & TEXTURE_FLAG_CLOAK) != 0)
		{
			// a cloaked player lets the light through untouched: no shadow, no
			// caustic, and no water from it to the light
			throughput = vec3(1);
		}
		else if ((is_water(triangle.material_id) || is_slime(triangle.material_id)) && !is_vertical)
		{
			vec3 position = ray.origin + ray.direction * ray_payload_geometry.hit_distance;
			vec3 w = get_water_normal(triangle.material_id, geo_normal, triangle.tangents[0], position, true);

			float caustic = clamp((1 - pow(clamp(1 - length(w.xz), 0, 1), 2)) * 100, 0, 8);
			caustic = mix(1, caustic, clamp(ray_payload_geometry.hit_distance * 0.02, 0, 1));
			throughput = vec3(caustic);

			if (surface_medium != MEDIUM_NONE)
			{
				extinction_distance = ray_payload_geometry.hit_distance;
			}
			else
			{
				if (is_water(triangle.material_id))
					surface_medium = MEDIUM_WATER;
				else
					surface_medium = MEDIUM_SLIME;

				extinction_distance = max(0, ray.t_max - ray_payload_geometry.hit_distance);
			}
		}
		else if (is_glass(triangle.material_id) || is_water(triangle.material_id) && is_vertical)
		{
			vec3 bary = get_hit_barycentric(ray_payload_geometry);
			vec2 tex_coord = triangle.tex_coords * bary;

			MaterialInfo minfo = get_material_info(triangle.material_id);

			vec3 base_color = vec3(minfo.base_factor);
			// alpha glass: the frame stops the light, the pane is clear
			if (minfo.alpha_glass && is_glass(triangle.material_id))
				base_color = alpha_glass_solid(minfo, tex_coord, vec2(0), vec2(0), 2) ? vec3(0) : base_color;
			else if (minfo.base_texture > 0)
				base_color *= global_textureLod(minfo.base_texture, tex_coord, 2).rgb;
			base_color = clamp(base_color, vec3(0), vec3(1));

			if (is_glass(triangle.material_id) && (minfo.glass_caustic > 0.0 || minfo.caustic_ripple > 0.0)
				&& any(greaterThan(base_color, vec3(0))))
			{
				// a thin pane (glass_thin): the light through it goes straight on, the
				// shadow ray's to give - the photons carry only what it throws back
				const bool thin = glass_is_thin(triangle.material_id) && minfo.glass_caustic > 0.0;

				// pt_caustics 2: is this light through this glass the photons'?
				if (!thin && light_index >= 0 && light_buffer.caustic_header.x != 0u)
				{
					int owner = caustic_owner(uint(light_index),
						ray.origin + ray.direction * ray_payload_geometry.hit_distance);
					if (owner >= 0)
						photon_share = caustic_reach_share(uint(owner), ray.origin);
				}

				Ray c_ray = ray;
				bool bend = true;

				vec3 to_anchor = anchor - ray.origin;
				float anchor_dist = length(to_anchor);
				// play only: photo mode (the reference) averages the per-sample bend instead;
				// nothing to anchor on a thin pane that only lets light through (no ripple)
				if (!(thin && minfo.caustic_ripple <= 0.0)
					&& global_ubo.pt_caustic_anchor != 0 && global_ubo.temporal_blend_factor == 0.0 && anchor_dist > 0.02
					&& distance(anchor, ray.origin + ray.direction * ray.t_max) > 0.05) // not the sample itself
				{
					// pt_caustic_anchor: work the bend out along the line to the light's
					// centre, not to this frame's random point on it (caustic_light_anchor).
					// Nothing of the first hit but base_color lives past this trace.
					c_ray.direction = to_anchor / anchor_dist;
					c_ray.t_max = max(anchor_dist - 0.01, c_ray.t_min);
					trace_caustic_hit_cut(c_ray);

					// The line to the centre misses the caustic glass (round its rim,
					// or through a gap): that light arrives unbent - only the sample's
					// glass tint above.
					bend = found_intersection(ray_payload_geometry)
						&& is_glass(get_hit_triangle(ray_payload_geometry).material_id);
				}

				// ray_payload_geometry now holds the hit to bend at: the line to the
				// centre's, or still the shadow ray's own
				if (bend)
				{
					Triangle c_tri = get_hit_triangle(ray_payload_geometry);
					MaterialInfo c_minfo = get_material_info(c_tri.material_id);
					base_color *= glass_bend(c_tri, get_hit_barycentric(ray_payload_geometry), c_ray,
						ray_payload_geometry.hit_distance, c_minfo.glass_caustic, c_minfo.caustic_ripple);
				}
			}

			throughput = base_color;
		}
		else if (global_ubo.pt_d3_no_shadow != 0 && (light_buffer.material_table[
			(triangle.material_id & MATERIAL_INDEX_MASK) * MATERIAL_UINTS + 13] & MATERIAL_W13_NO_SHADOW) != 0u)
		{
			// a Doom 3 decal or glow: "noshadows" - the floor 0.2 under a stain
			// was in its shadow from every light (pt_d3_no_shadow)
			throughput = vec3(1);
		}
		else
		{
			throughput = vec3(clamp(1.0 - triangle.alpha, 0.0, 1.0));
		}
	}

	//return vec3(caustic);
	return extinction(surface_medium, extinction_distance) * throughput;
}

// The sun and the other callers without a light that photons could carry.
vec3
trace_caustic_ray(Ray ray, int surface_medium, vec3 anchor)
{
	float photon_share;
	return trace_caustic_ray(ray, surface_medium, anchor, -1, photon_share);
}

vec3 rgbToNormal(vec3 rgb, out float len)
{
	vec3 n = vec3(rgb.xy * 2 - 1, rgb.z);

	len = length(n);
	return len > 0 ? n / len : vec3(0);
}


float
AdjustRoughnessToksvig(float roughness, float normalMapLen, float mip_level)
{
	float effect = global_ubo.pt_toksvig * clamp(mip_level, 0, 1);
	float shininess = RoughnessSquareToSpecPower(roughness) * effect; // not squaring the roughness here - looks better this way
	float ft = normalMapLen / mix(shininess, 1.0f, normalMapLen);
	ft = max(ft, 0.01f);
	return SpecPowerToRoughnessSquare(ft * shininess / effect);
}

float
get_specular_sampled_lighting_weight(float roughness, vec3 N, vec3 V, vec3 L, float pdfw)
{
	float ggxVndfPdf = ImportanceSampleGGX_VNDF_PDF(max(roughness, 0.01), N, V, L);

	// Balance heuristic assuming one sample from each strategy: light sampling and BRDF sampling
	return clamp(pdfw / (pdfw + ggxVndfPdf), 0, 1);
}

/* pt_light_mis - see global_ubo.h. The share of a BSP-world lamp's highlight on the
   first surface that LIGHT SAMPLING keeps; the specular bounce ray that hits the same
   point on the lamp keeps the rest. get_direct_illumination, process_selected_light_restir
   and indirect_lighting.rgen call this with the same inputs for the same point, so the
   two shares add up to 1 and the sum stays unbiased whatever the pdfs are worth.
   The light-sampling pdf is a stand-in both sides can compute: the bounce ray sees the
   lamp's triangle, not the trimmed light polygon sample_lights used, so it is the
   chance a pixel looks at this lamp at all (1 / partitions, as sample_lights
   partitions the list) times the solid-angle density of a pt_light_mis_area lamp at
   this distance and angle. light_positions only supply the lamp's plane. */
float
get_polygon_light_mis_weight(float roughness, vec3 N, vec3 V, vec3 L, uint cluster_idx, mat3 light_positions, float dist)
{
	float partitions = 1.0;
	if (cluster_idx != ~0u)
	{
		uint list_len = cluster_list_count(cluster_idx);
		partitions = max(1.0, ceil(float(list_len) / float(MAX_BRUTEFORCE_SAMPLING)));
	}

	vec3 light_n = cross(light_positions[1] - light_positions[0], light_positions[2] - light_positions[0]);
	float n_len = length(light_n);
	float cos_light = n_len > 0 ? abs(dot(light_n / n_len, L)) : 0;

	float area = max(global_ubo.pt_light_mis_area, 1.0);
	float light_pdf = dist * dist / (area * max(cos_light, 0.01) * partitions);
	float brdf_pdf = ImportanceSampleGGX_VNDF_PDF(max(roughness, 0.01), N, V, L);

	float w = light_pdf / (light_pdf + brdf_pdf);
	return (isnan(w) || isinf(w)) ? 1.0 : clamp(w, 0, 1);
}

float get_unshadowed_env_path_contrib(
	vec3 normal,
	vec3 view_direction,
	float phong_exp,
	float phong_scale,
	float phong_weight,
	vec2 rng)
{
	vec3 direction = global_ubo.sun_direction;
	float NoL = dot(direction, normal);
	if (NoL <= 0.0001) return 0.0;

	float specular = phong(normal, direction, view_direction, phong_exp) * phong_scale;
	float m = mix(1.0, specular, phong_weight);

	float light_lum = SUN_LUMINANCE_RESOLVED;// / global_ubo.sun_solid_angle;

	m *= abs(light_lum); // abs because sky lights have negative color

	return m;
}

void
get_direct_illumination(
	vec3 position,
	vec3 normal,
	vec3 geo_normal,
	uint cluster_idx,
	uint material_id,
	int shadow_cull_mask,
	vec3 view_direction,
	vec3 albedo,
	vec3 base_reflectivity,
	float specular_factor,
	float roughness,
	int surface_medium,
	bool enable_caustics,
	float direct_specular_weight,
	bool enable_polygonal,
	bool enable_dynamic,
	bool is_gradient,
	int bounce,
	out vec3 diffuse,
	out vec3 specular)
{
	diffuse = vec3(0);
	specular = vec3(0);

	vec3 pos_on_light;

	vec3 contrib = vec3(0);

	float alpha = square(roughness);
	float phong_exp = RoughnessSquareToSpecPower(alpha);
	float phong_scale = min(100, 1 / (M_PI * square(alpha)));
	float phong_weight = clamp(specular_factor * luminance(base_reflectivity) / (luminance(base_reflectivity) + luminance(albedo)), 0, 0.9);

	int light_index = -1;
	float light_pdfw = 0;
	bool polygonal_light_is_sky = false;
	uint light_stats_addr = ~0u;	// the picked light's counts (light_lists.h)

	vec3 rng = vec3(
		get_rng(RNG_NEE_LIGHT_SELECTION(bounce)),
		get_rng(RNG_NEE_TRI_X(bounce)),
		get_rng(RNG_NEE_TRI_Y(bounce)));

	// pt_bounce_dlight_cap - see global_ubo.h. Bounces only, and never in photo mode,
	// which must stay unbiased.
	float max_dyn_irradiance = 2 * M_PI;
	if (bounce > 0 && global_ubo.pt_bounce_dlight_cap > 0 && global_ubo.temporal_blend_factor == 0)
		max_dyn_irradiance = global_ubo.pt_bounce_dlight_cap;

	if (enable_polygonal || enable_dynamic)
	{
		sample_lights(
			cluster_idx,
			position,
			normal,
			geo_normal,
			view_direction,
			phong_exp,
			phong_scale,
			phong_weight,
			is_gradient,
			pos_on_light,
			contrib,
			light_index,
			light_pdfw,
			polygonal_light_is_sky,
			rng,
			max_dyn_irradiance,
			light_stats_addr);
	}

	bool is_polygonal = true;
	float vis = 1.0;

	float spec_polygonal = phong(normal, normalize(pos_on_light - position), view_direction, phong_exp) * phong_scale;

	float l_polygonal = luminance(abs(contrib)) * mix(1, spec_polygonal, phong_weight);

	bool null_light = (l_polygonal == 0);

	pos_on_light = null_light ? position : pos_on_light;

	Ray shadow_ray = get_shadow_ray(position - view_direction * 0.01, pos_on_light, 0);

	if (light_index >= 0)
		shadow_cull_mask = light_shadow_mask(uint(light_index), shadow_cull_mask);
	vis *= trace_shadow_ray(shadow_ray, null_light ? 0 : shadow_cull_mask);
	float photon_share = 0.0; // the part of this light's diffuse pt_caustics 2 carries (trace_caustic_ray)
#ifdef ENABLE_SHADOW_CAUSTICS
	// contrib only reaches the result as vis * contrib, so skip the caustic ray of an
	// occluded or null light (same as get_sunlight already does).
	if (enable_caustics && vis > 0.0 && !null_light)
	{
		contrib *= trace_caustic_ray(shadow_ray, surface_medium, caustic_light_anchor(light_index, pos_on_light),
			light_index, photon_share);
	}
#endif

	/*
		Accumulate light shadowing statistics to guide importance sampling on the next frame.
		Inspired by paper called "Adaptive Shadow Testing for Ray Tracing" by G. Ward, EUROGRAPHICS 1994.

		The algorithm counts the shadowed and unshadowed rays towards each light, per cluster,
		per surface orientation in each cluster. Orientation helps improve accuracy in cases
		when a single cluster has different parts which have the same light mostly shadowed and
		mostly unshadowed.

		On the next frame, the light CDF is built using the counts from this frame, or the frame
		before that in case of gradient rays. See light_lists.h for more info.

		Only applies to polygonal polygon lights (i.e. no model or beam lights) because the spherical
		polygon lights do not have polygonal indices, and it would be difficult to map them
		between frames.
	*/
	// light_stats_addr: sample_lights' entry for the light it picked from this
	// cluster's list - ~0u unless that is a static light (THE LIGHT STATISTICS,
	// ONE SLOT PER LIST ENTRY, light_lists.h), the same normal's orientation
	if (global_ubo.pt_light_stats != 0
		&& !null_light
		&& light_index >= 0
		&& light_index < global_ubo.num_static_lights
		&& light_stats_addr != ~0u)
	{
		uint addr = light_stats_addr;

		// Offset 0 is unshadowed rays,
		// Offset 1 is shadowed rays
		if (vis == 0) addr += 1;

		// Increment the ray counter
		atomicAdd(light_stats_bufers[global_ubo.current_frame_idx % NUM_LIGHT_STATS_BUFFERS].stats[addr], 1);
	}

	if (null_light)
		return;

	vec3 radiance = vis * contrib;

	vec3 L = pos_on_light - position;
	L = normalize(L);

	if (direct_specular_weight > 0 && polygonal_light_is_sky && global_ubo.pt_specular_mis != 0 && bounce == 0)
	{
		// MIS with direct specular and indirect specular.
		// Only applied to sky lights, for two reasons:
		//  1) Non-sky lights are trimmed to match the light texture, and indirect rays don't see that;
		//  2) Non-sky lights are usually away from walls, so the direct sampling issue is not as pronounced.
		// Only on the primary surface (bounce 0): only its specular ray applies the other
		// half (indirect_lighting.rgen). At a bounce hit this used to be applied too, with
		// no ray to make up the rest, so a glossy surface's sky highlight seen by a bounce
		// came out short; there the plain direct_specular_weight split is used on both sides.

		direct_specular_weight *= get_specular_sampled_lighting_weight(roughness,
			normal, -view_direction, L, light_pdfw);
	}
	else if (direct_specular_weight > 0 && bounce == 0 && !polygonal_light_is_sky
		&& global_ubo.pt_light_mis != 0 && global_ubo.pt_specular_mis != 0
		&& light_index >= 0 && light_index < global_ubo.num_static_lights
		&& uint(get_light_polygon(light_index).type) == DYNLIGHT_POLYGON)
	{
		// pt_light_mis: a BSP-world lamp on the first surface. indirect_lighting.rgen
		// gives the specular bounce ray that hits it the other share.
		direct_specular_weight *= get_polygon_light_mis_weight(roughness, normal, -view_direction, L,
			cluster_idx, get_light_polygon(light_index).positions, length(pos_on_light - position));
	}

	vec3 F = vec3(0);

	if (vis > 0 && direct_specular_weight > 0)
	{
		vec3 specular_brdf = GGX_times_NdotL(view_direction, normalize(pos_on_light - position),
			normal, roughness, base_reflectivity, 0.0, specular_factor, F);
		specular = radiance * specular_brdf * direct_specular_weight;
	}

	float NdotL = max(0, dot(normal, L));

	float diffuse_brdf = NdotL / M_PI;
	diffuse = radiance * diffuse_brdf * (vec3(1.0) - F) * (1.0 - photon_share);
}


/* The sun's highlight, shaded once toward the sun's centre with the lobe widened to cover
   its disk. pt_sun_disk_lobe - see global_ubo.h: 1 folds the disk into GGX's alpha (the
   disk's half-vector radius is half its angular radius), so D stays normalised; 0 is the
   upstream NoH offset, which held D at its peak across the disk and gave glossy surfaces
   up to hundreds of times the sun's light. get_sunlight and process_selected_light_restir
   both call this. */
vec3
sun_specular_times_NdotL(vec3 view_direction, vec3 normal, float roughness, vec3 base_reflectivity, float specular_factor, out vec3 F)
{
	if (global_ubo.pt_sun_disk_lobe != 0)
	{
		float alpha = square(max(roughness, 0.02));
		float disk = 0.5 * global_ubo.sun_tan_half_angle;
		float disk_roughness = sqrt(sqrt(square(alpha) + square(disk)));
		return GGX_times_NdotL(view_direction, global_ubo.sun_direction,
			normal, disk_roughness, base_reflectivity, 0.0, specular_factor, F);
	}

	float NoH_offset = 0.5 * square(global_ubo.sun_tan_half_angle);
	return GGX_times_NdotL(view_direction, global_ubo.sun_direction,
		normal, roughness, base_reflectivity, NoH_offset, specular_factor, F);
}

void
get_sunlight(
	uint cluster_idx,
	uint material_id,
	vec3 position,
	vec3 normal,
	vec3 geo_normal,
	vec3 view_direction,
	vec3 base_reflectivity,
	float specular_factor,
	float roughness,
	int surface_medium,
	bool enable_caustics,
	out vec3 diffuse,
	out vec3 specular,
	int shadow_cull_mask)
{
	diffuse = vec3(0);
	specular = vec3(0);

	if (global_ubo.sun_visible == 0)
		return;

	bool visible = (cluster_idx == ~0u) || (light_buffer.sky_visibility[cluster_idx >> 5] & (1 << (cluster_idx & 31))) != 0;

	if (!visible)
		return;

	vec2 rng3 = vec2(get_rng(RNG_SUNLIGHT_X(0)), get_rng(RNG_SUNLIGHT_Y(0)));
	vec2 disk = sample_disk(rng3);
	disk.xy *= global_ubo.sun_tan_half_angle;

	vec3 direction = normalize(global_ubo.sun_direction + global_ubo.sun_tangent * disk.x + global_ubo.sun_bitangent * disk.y);

	float NdotL = dot(direction, normal);
	float GNdotL = dot(direction, geo_normal);

	if (NdotL <= 0 || GNdotL <= 0)
		return;

	/* pt_sun_needs_sky (global_ubo.h): the sun only through a sky face. A Doom 3
	   map has no hull, and a ray through a hairline crack between a floor and a
	   wall got out to the void, hit nothing and was taken for the sun - thin
	   lines in its colour along the seams (Matt, 2026-11-28). The sky faces
	   alone first, front faces only (the void sees their backs), then the solid
	   ones up to there, as the fog march's FOG_SKY_REQUIRE_HIT. */
	float sun_reach = 10000.0;
	if (global_ubo.pt_sun_needs_sky != 0)
	{
		Ray sky_ray = get_shadow_ray(position - view_direction * 0.01, position + direction * 65536.0, 0);
		trace_geometry_ray(sky_ray, true, AS_FLAG_SKY | AS_FLAG_CUSTOM_SKY);
		if (!found_intersection(ray_payload_geometry))
			return;
		sun_reach = ray_payload_geometry.hit_distance;
	}

	Ray shadow_ray = get_shadow_ray(position - view_direction * 0.01, position + direction * sun_reach, 0);

	float vis = trace_shadow_ray(shadow_ray, shadow_cull_mask);

	if (vis == 0)
		return;

#ifdef ENABLE_SUN_SHAPE
	// Fetch the sun color from the environment map. 
	// This allows us to get properly shaped shadows from the sun that is partially occluded
	// by clouds or landscape.

	vec3 radiance;
	if (Q3_SHADERS && global_ubo.map_sun_active != 0)
	{
		// the map's own sun (q3map_sun): no sky texture has it in
		radiance = global_ubo.sun_color;
	}
	else
	{
		vec3 envmap_direction = (global_ubo.environment_rotation_matrix * vec4(direction, 0)).xyz;

		vec3 envmap = textureLod(TEX_PHYSICAL_SKY, envmap_direction.xzy, 0).rgb;

		// sun_cone_gain: a sun smaller than its disc (Mars), physical_sky.c
		radiance = (global_ubo.sun_solid_angle * global_ubo.pt_env_scale * (1.0 + global_ubo.sun_cone_gain)) * envmap;
	}
#else
	// Fetch the average sun color from the resolved UBO - it's faster.

	vec3 radiance = SUN_COLOR_RESOLVED;
#endif

	// the sky's clouds passing between it and the sun (q3_sky.glsl)
	radiance *= q3_cloud_shadow(position);

#ifdef ENABLE_SHADOW_CAUSTICS
	if (enable_caustics)
	{
		// the caustic from the sun disc's centre - see caustic_light_anchor
		radiance *= trace_caustic_ray(shadow_ray, surface_medium, shadow_ray.origin + global_ubo.sun_direction * 10000.0);
	}
#endif

	vec3 F = vec3(0);

	if (global_ubo.pt_sun_specular > 0)
	{
		vec3 specular_brdf = sun_specular_times_NdotL(view_direction, normal, roughness,
			base_reflectivity, specular_factor, F);
		specular = radiance * specular_brdf;
	}

	float diffuse_brdf = NdotL / M_PI;
	diffuse = radiance * diffuse_brdf * (vec3(1.0) - F);
}

vec3 clamp_output(vec3 c)
{
	if (any(isnan(c)) || any(isinf(c)))
		return vec3(0);
	else
		return clamp(c, vec3(0), vec3(MAX_OUTPUT_VALUE));
}

vec3
sample_emissive_texture(uint material_id, MaterialInfo minfo, vec2 tex_coord, vec2 tex_coord_x, vec2 tex_coord_y, float mip_level)
{
	if (minfo.emissive_texture != 0)
	{
		vec4 image3;
		if (mip_level >= 0)
			image3 = global_textureLod(minfo.emissive_texture, tex_coord, mip_level);
		else
			image3 = global_textureGrad(minfo.emissive_texture, tex_coord, tex_coord_x, tex_coord_y);

		vec3 corrected = correct_emissive(material_id, image3.rgb);

		return corrected * minfo.emissive_factor;
	}

	return vec3(0);
}

/* ============================================================================
   THE ARCADE MACHINE'S TUBE (client d3_arcade_crt; Matt, 2026-12-09: "Would
   it be possible to add the CRT filter just on the arcade machine screen?").
   Mars City's arcade cabinet shows its picture - Quake on the cabinet, or
   Doom 3's own game - through the CRT filter's tube (crt.frag, pt_crt), here
   in the screen's own texture space instead of the frame's pixels: the same
   barrel bulge, rounded corners and vignette, the same Gaussian scanline
   beams (wider when bright, unit area so the picture keeps its brightness),
   the same signal softness along the line, glow and aperture grille, with
   the per-tube numbers of draw.c's crt_params - mode 1 its TV (240 lines,
   the picture's 320 x 240 mip), 2 its VGA monitor (480 lines, the picture).

   On a surface in the world the tube is seen at every size, so each detail
   fades out as it gets too small for the ray's footprint, as a mip would
   take it out: the beams never narrower than half a pixel (crt.frag's own
   limit), the lines handed over to the plain mip-filtered picture as they
   close in on a pixel apart, the grille's stripes the same nearer two
   pixels, the tube's edge about a pixel soft. A bounce's mip gives the
   footprint where there is no pixel (mip_level >= 0).
   ============================================================================ */
#define CRT_SCREEN_W        640.0   // D3_GUI_WIDTH x D3_GUI_HEIGHT (refresh.h): a GUI screen's picture
#define CRT_SCREEN_H        480.0
#define CRT_SCREEN_ASPECT   (CRT_SCREEN_W / CRT_SCREEN_H)

vec3
crt_screen_fetch(uint tex, int x, int y, ivec2 grid, float lod)
{
	ivec2 p = clamp(ivec2(x, y), ivec2(0), grid - 1);
	return global_textureLod(tex, (vec2(p) + 0.5) / vec2(grid), lod).rgb;
}

/* One line at x, in grid pixels: crt.frag's crt_line. */
vec3
crt_screen_line(uint tex, int line, float x, ivec2 grid, float lod, float hard_pix)
{
	float cx = x - 0.5;
	float i0 = floor(cx);
	float f = cx - i0;
	vec3 sum = vec3(0);
	float weight_sum = 0.0;
	for (int t = -1; t <= 2; t++)
	{
		float d = float(t) - f;
		float w = exp2(hard_pix * d * d);
		sum += crt_screen_fetch(tex, int(i0) + t, line, grid, lod) * w;
		weight_sum += w;
	}
	return sum / weight_sum;
}

/* The tube's light at the screen's (uv): linear, before correct_emissive.
   (dx, dy): uv per pixel; (mip_level) >= 0 instead: a bounce's mip. */
vec3
crt_screen(uint tex, int mode, vec2 uv, vec2 dx, vec2 dy, float mip_level)
{
	bool tv = mode == 1;
	ivec2 grid = tv ? ivec2(320, 240) : ivec2(640, 480);
	float grid_lod = tv ? 1.0 : 0.0;
	float hard_pix = tv ? -2.5 : -4.0;
	float scan_dark = tv ? -12.0 : -10.0;
	float scan_bright = tv ? -6.0 : -5.0;
	float mask_strength = tv ? 0.4 : 0.3;
	float glow = tv ? 0.15 : 0.08;
	float vignette = tv ? 0.15 : 0.12;
	// crt_params at pt_crt_curvature's 0.5: Lottes' warp, corners 3% of the height
	const vec2 warp = vec2(0.5 / 16.0, 0.5 / 12.0);
	const float corner = 0.03;

	// the footprint: how much of the screen one pixel covers, across and down
	vec2 per_px;
	if (mip_level >= 0.0)
		per_px = vec2(exp2(mip_level)) / vec2(CRT_SCREEN_W, CRT_SCREEN_H);
	else
		per_px = vec2(length(vec2(dx.x, dy.x)), length(vec2(dx.y, dy.y)));
	per_px = max(per_px, vec2(1e-6));

	// the bulge: crt.frag's crt_warp
	vec2 p = uv * 2.0 - 1.0;
	p *= vec2(1.0 + p.y * p.y * warp.x, 1.0 + p.x * p.x * warp.y);
	vec2 picture_uv = p * 0.5 + 0.5;

	// the tube face, in screen heights: crt.frag's crt_face, its soft edge a pixel
	vec2 size = vec2(CRT_SCREEN_ASPECT, 1.0);
	vec2 q = abs((picture_uv - 0.5) * size) - 0.5 * size + corner;
	float outside = length(max(q, vec2(0))) + min(max(q.x, q.y), 0.0) - corner;
	float face = clamp(0.5 - outside / max(per_px.y, 1e-4), 0.0, 1.0);
	if (face <= 0.0)
		return vec3(0);

	// pixels to a grid pixel (the worse way), and to a grille stripe
	vec2 px_per_cell = 1.0 / (per_px * vec2(grid));
	float px_per_line = min(px_per_cell.x, px_per_cell.y);
	float stripes = float(grid.x) * 3.0;
	float px_per_stripe = 1.0 / (per_px.x * stripes);

	// the plain picture where the lines are too small to draw (1 pixel a line), the
	// beams where they are not (2), the two blended between
	float scan_amount = clamp(px_per_line - 1.0, 0.0, 1.0);
	vec3 color = vec3(0);
	if (scan_amount < 1.0)
	{
		vec4 plain = mip_level >= 0.0
			? global_textureLod(tex, picture_uv, mip_level)
			: global_textureGrad(tex, picture_uv, dx, dy);
		color = plain.rgb * (1.0 - scan_amount);
	}
	if (scan_amount > 0.0)
	{
		vec2 pos = picture_uv * vec2(grid);
		int line = int(floor(pos.y));
		float dy_line = pos.y - (float(line) + 0.5);
		// crt.frag's beam: never narrower than half a pixel
		float h_limit = -2.885 * px_per_line * px_per_line;
		vec3 beams = vec3(0);
		for (int k = -1; k <= 1; k++)
		{
			int l = line + k;
			if (l < 0 || l >= grid.y)
				continue;
			vec3 c = crt_screen_line(tex, l, pos.x, grid, grid_lod, hard_pix);
			float lum = clamp(dot(c, vec3(0.2126, 0.7152, 0.0722)), 0.0, 1.0);
			float h = max(mix(scan_dark, scan_bright, lum), h_limit);
			float d = dy_line - float(k);
			beams += c * (exp2(h * d * d) * sqrt(-h * 0.693147 / 3.14159265));
		}
		// the glow: a soft copy, from a mip about three grid pixels across
		vec3 soft = global_textureLod(tex, picture_uv, grid_lod + 1.6).rgb;
		color += mix(beams, soft, glow) * scan_amount;
	}

	// the aperture grille: crt.frag's crt_mask, on the glass (not bent), one
	// triad a grid pixel, gone as its stripes close in on a pixel
	float mask_amount = mask_strength * clamp(px_per_stripe - 1.0, 0.0, 1.0);
	if (mask_amount > 0.0)
	{
		int stripe = int(uint(max(floor(uv.x * stripes), 0.0)) % 3u);
		vec3 lit = vec3(equal(ivec3(0, 1, 2), ivec3(stripe)));
		color *= mix(vec3(1.0 - 0.5 * mask_amount), vec3(1.0 + mask_amount), lit);
	}

	vec2 edge = picture_uv * (1.0 - picture_uv);
	color *= pow(clamp(16.0 * edge.x * edge.y, 0.0, 1.0), vignette);
	return color * face;
}

vec3 get_emissive_shell(uint material_id)
{
	vec3 c = vec3(0);

	if ((material_id & (MATERIAL_FLAG_SHELL_RED | MATERIAL_FLAG_SHELL_GREEN | MATERIAL_FLAG_SHELL_BLUE)) != 0)
	{
		if ((material_id & MATERIAL_FLAG_SHELL_RED) != 0) c.r += 1;
		if ((material_id & MATERIAL_FLAG_SHELL_GREEN) != 0) c.g += 1;
		if ((material_id & MATERIAL_FLAG_SHELL_BLUE) != 0) c.b += 1;

		if ((material_id & MATERIAL_FLAG_WEAPON) != 0) c *= 0.2;
	}

	if (tonemap_buffer.adapted_luminance > 0)
		c.rgb *= tonemap_buffer.adapted_luminance * 100;

	return c;
}

/*
QUAKE III QUAD DAMAGE (TEXTURE_FLAG_Q3_QUAD; q3stages.c "QUAKE III QUAD DAMAGE").
On a Quake III map the quad's shell is Quake III's powerups/quad stage instead of
the blue: textures/effects/quadmap2 added over the model, at tcGen environment's
coordinates (RB_CalcEnvironmentTexCoords - the eye reflected in the surface,
here in world space rather than the model's) through the stage's tcMods
(q3_quad_layer, a sky cloud layer's layout). Added, as GL_ONE GL_ONE did: not
tinted by the skin the way the blue shell is. Scaled like the shell, so the
exposure does not change how it reads; pt_q3_quad_emissive is in the layer
colour.

Only the lightning glows, over the skin, which stays lit and visible under it
(Matt, 2026-11-17). quadmap2 is bright veins on a dark blue haze (~88% of it
below sRGB 100); in Quake III that haze was a faint tint, but at the shell's
scale it outshone the lit skin and the whole body read as lightning. So each
texel counts by its brightest channel: nothing below Q3_QUAD_VEIN_LO (linear,
~sRGB 97), all of it from Q3_QUAD_VEIN_HI (~sRGB 170).
`normal` is the interpolated vertex normal, `direction` the ray's.
*/
#define Q3_QUAD_VEIN_LO 0.12
#define Q3_QUAD_VEIN_HI 0.40

vec3 get_emissive_q3_quad(uint material_id, uint texture_flags, vec3 normal, vec3 direction)
{
	if (!Q3_SHADERS || (texture_flags & TEXTURE_FLAG_Q3_QUAD) == 0 || global_ubo.q3_quad_active == 0)
		return vec3(0);

	vec3 viewer = -direction;
	vec3 reflected = normal * (2.0 * dot(normal, viewer)) - viewer;
	vec2 st = vec2(0.5 + 0.5 * reflected.y, 0.5 - 0.5 * reflected.z);

	vec4 m = global_ubo.q3_quad_layer[0];
	vec4 k = global_ubo.q3_quad_layer[1];
	vec4 colour = global_ubo.q3_quad_layer[2];
	vec2 uv = vec2(m.x * st.x + m.y * st.y + k.x,
	               m.z * st.x + m.w * st.y + k.y);

	// mip 0: the picture is 64x64, so already magnified over a player - a
	// smaller mip blurs the veins into the haze the key below takes out
	vec3 c = global_textureLod(floatBitsToUint(k.z), uv, 0.0).rgb;
	c *= smoothstep(Q3_QUAD_VEIN_LO, Q3_QUAD_VEIN_HI, max(c.r, max(c.g, c.b)));
	c *= colour.rgb;

	if ((material_id & MATERIAL_FLAG_WEAPON) != 0) c *= 0.2;    // as the shell's

	if (tonemap_buffer.adapted_luminance > 0)
		c *= tonemap_buffer.adapted_luminance * 100;

	return c;
}

bool get_is_gradient(ivec2 ipos)
{
	if (global_ubo.flt_enable != 0)
	{
		uint u = texelFetch(TEX_ASVGF_GRAD_SMPL_POS_A, ipos / GRAD_DWN, 0).r;

		ivec2 grad_strata_pos = ivec2(
			u >> (STRATUM_OFFSET_SHIFT * 0),
			u >> (STRATUM_OFFSET_SHIFT * 1)) & STRATUM_OFFSET_MASK;

		return (u > 0 && all(equal(grad_strata_pos, ipos % GRAD_DWN)));
	}

	return false;
}

/*
Parallax occlusion mapping, ported from RTX Remix
(dxvk-remix: rtx/concept/surface_material/opaque_surface_material_interaction.slangh).
Returns the texture coordinate where the view ray really meets the height field;
every map the material has is then sampled there.

pt_pom 1 is Remix's default QuadtreePOM (pomTraceRay): an exact walk through the
height map's texels, using the mip chain as a quadtree of maximum heights to skip
empty space. It needs max-filtered height mips, which the texture upload builds
for images flagged IF_HEIGHT_MAP. pt_pom 2 is Remix's RaymarchPOM: fixed layers,
sampled at mip 0. Both follow Remix line for line, so displace_in / displace_out
carry over unchanged.

Only the texture lookup moves. The hit position, depth and motion vectors stay on
the triangle, and shadow rays still see the flat surface.
*/

/* displace_clamp (set per trace by parallax_occlusion). A texture drawn ONCE on its
face - a light fixture - has nothing beyond its own tile, but the height texture
repeats, so a grazing trace that leaves the tile climbed the neighbouring copy and
showed the lens twice. With the clamp, everything outside the tile the hit lands in
reads as flat at the surface (neutral height). Box boundaries line up with tile
boundaries at every mip of a power-of-two map, so a quadtree box is wholly in or out. */
bool pom_clamp = false;
vec2 pom_clamp_tile = vec2(0);
float pom_clamp_height = 0;

bool pom_outside_tile(vec2 uv)
{
	return pom_clamp && any(notEqual(floor(uv), pom_clamp_tile));
}

// Remix pomSampleHeight: depth below the top of the slab, sampled at mip 0.
float pom_sample_depth(uint height_texture, vec2 uv)
{
	if (pom_outside_tile(uv))
		return 1.0 - pom_clamp_height;
	return 1.0 - global_textureLod(height_texture, uv, 0).r;
}

// Remix pomGetBoxHeight: the maximum height inside one texel of a mip level. Sampling a
// texel centre at an exact lod returns that texel unfiltered.
float pom_box_height(uint height_texture, vec2 box_center, int level)
{
	if (pom_outside_tile(box_center))
		return pom_clamp_height;
	return global_textureLod(height_texture, box_center, float(level)).r;
}

// Remix pomGetBoxSize: the size, in UV, of one texel of a mip level.
vec2 pom_box_size(int level, ivec2 full_size)
{
	return 1.0 / vec2(max(full_size >> level, ivec2(1)));
}

// Remix pomGetPatchCorners: each corner of the box takes the minimum of the four boxes
// around it, so neighbouring boxes share corners and the level-0 surface is watertight.
// Returned as the corners 00, 01, 10, 11 in the ray's forward frame.
vec4 pom_patch_corners(uint tex, vec2 box_center, vec2 box_step, float height, int level)
{
	float box00 = pom_box_height(tex, box_center + box_step * vec2(-1, -1), level);
	float box01 = pom_box_height(tex, box_center + box_step * vec2(-1,  0), level);
	float box02 = pom_box_height(tex, box_center + box_step * vec2(-1,  1), level);
	float box10 = pom_box_height(tex, box_center + box_step * vec2( 0, -1), level);
	float box12 = pom_box_height(tex, box_center + box_step * vec2( 0,  1), level);
	float box20 = pom_box_height(tex, box_center + box_step * vec2( 1, -1), level);
	float box21 = pom_box_height(tex, box_center + box_step * vec2( 1,  0), level);
	float box22 = pom_box_height(tex, box_center + box_step * vec2( 1,  1), level);

	return vec4(
		min(min(box00, box01), min(box10, height)),
		min(min(box01, box02), min(height, box12)),
		min(min(box10, height), min(box20, box21)),
		min(min(height, box12), min(box21, box22)));
}

// Remix pomTraceRay. origin.z = 1 is the top of the slab and z = 0 its floor; xy is UV.
vec2 pom_trace_quadtree(uint tex, vec3 origin, vec3 direction,
                        vec2 tex_coord_x, vec2 tex_coord_y, float mip_level, float neutral_height)
{
	ivec2 full_size = global_textureSize(tex, 0);
	int num_mips = global_textureQueryLevels(tex);
	bool outwards = direction.z > 0;

	float pixel_mip;
	if (mip_level >= 0)
		pixel_mip = mip_level;
	else
	{
		vec2 ddx_tex = tex_coord_x * vec2(full_size);
		vec2 ddy_tex = tex_coord_y * vec2(full_size);
		float dd_max_sq = max(dot(ddx_tex, ddx_tex), dot(ddy_tex, ddy_tex));
		pixel_mip = max(0.0, 0.5 * log2(max(dd_max_sq, 1e-20)));
	}
	// Not in Remix: finer than the pixel by pt_pom_detail levels. A max-filtered level
	// the size of a pixel shuts narrow slots and shows moire at a slant (see the cvar).
	int min_mip = clamp(int(pixel_mip - global_ubo.pt_pom_detail), 0, num_mips - 1);

	origin.xy += direction.xy * (1.0 - neutral_height) / direction.z;

	// Remix starts inward rays halfway down the quadtree, outward ones at the bottom.
	int level = outwards ? 0 : max((num_mips - 1) / 2, min_mip);
	vec3 cur_pos = origin;

	vec2 forward_step = vec2(direction.x >= 0 ? 1.0 : -1.0, direction.y >= 0 ? 1.0 : -1.0);
	vec2 forward_half_step = forward_step * 0.5;
	int max_iterations = int(clamp(global_ubo.pt_pom_max_steps, 4.0, 256.0));
	int iterations = 0;
	float prev_height = 1.0;

	while (level >= min_mip && iterations < max_iterations && (!outwards || cur_pos.z <= 1.0))
	{
		iterations++;
		vec2 box_size = pom_box_size(level, full_size);
		vec2 box_center = floor(cur_pos.xy / box_size) * box_size + 0.5 * box_size;
		float height = pom_box_height(tex, box_center, level);

		// Below the box's maximum height above the finest level: descend one level.
		if (level != min_mip && cur_pos.z <= height)
		{
			level--;
			continue;
		}

		// Where the ray leaves the box sideways, and where it meets the box's top.
		vec2 box_far_corner = box_center + forward_half_step * box_size;
		vec3 intersect_dist = (vec3(box_far_corner, height) - origin) / direction;
		float bounds_intersect = min(intersect_dist.x, intersect_dist.y);
		vec3 box_exit = origin + bounds_intersect * direction;

		if (!outwards && intersect_dist.z <= bounds_intersect)
		{
			if (level == 0)
			{
				// Intersect a bilinear patch through the box corners rather than the
				// flat top of the texel, so magnified height maps stay smooth.
				vec2 box_near_corner = box_center - forward_half_step * box_size;
				vec2 box_entrance_dist = (box_near_corner - origin.xy) / direction.xy;
				vec3 box_entrance = origin + max(0.0, max(box_entrance_dist.x, box_entrance_dist.y)) * direction;

				vec2 forward_box_step = box_size * forward_step;
				vec4 corners = pom_patch_corners(tex, box_center, forward_box_step, height, min_mip);
				iterations += 8;

				vec2 entrance_coord = (box_entrance.xy - box_near_corner) / forward_box_step;
				vec2 exit_coord = (box_exit.xy - box_near_corner) / forward_box_step;

				float entrance_height = mix(mix(corners[0], corners[2], entrance_coord.x),
				                            mix(corners[1], corners[3], entrance_coord.x), entrance_coord.y);
				float exit_height = mix(corners[2], mix(corners[1], corners[3], exit_coord.x), exit_coord.y);

				float frac = (box_entrance.z - entrance_height)
				           / ((exit_height - entrance_height) - (box_exit.z - box_entrance.z));
				vec3 intercept = box_entrance + (box_exit - box_entrance) * frac;

				if (entrance_height > box_entrance.z || (frac <= 1.0 && intercept.z <= height && frac >= 0.0))
					return intercept.xy;
				// Missed the patch: carry on into the next box.
			}
			else if (level == min_mip)
			{
				// Too far away for level 0: interpolate between the previous box's height
				// at the entrance and this box's at the exit.
				// Not in Remix: kept inside the box. Where the heights and the ray run
				// level the divisor nears 0, and a pixel read the map up to half a
				// texture away - specks in a relief, and streaks of a door's screen
				// beside it (Matt, 2026-12-23, mcitydoor2 with pt_pom_overlay).
				float divisor = (height - prev_height) - (box_exit.z - cur_pos.z);
				float frac = abs(divisor) > 1e-6 ? clamp((cur_pos.z - prev_height) / divisor, 0.0, 1.0) : 0.0;
				return (cur_pos + (box_exit - cur_pos) * frac).xy;
			}
			else
			{
				// Drop onto the box's top and descend.
				cur_pos = origin + intersect_dist.z * direction;
				level--;
				continue;
			}
		}

		// Left the box through a side: step just past it, and climb a level if the next
		// box is in a different parent.
		int next_level = min(num_mips - 1, level + 1);
		vec3 next_pos = box_exit + direction * min(box_size.x, box_size.y) * 0.01;
		vec2 next_box_size = pom_box_size(next_level, full_size);
		if (any(notEqual(floor(cur_pos.xy / next_box_size), floor(next_pos.xy / next_box_size))))
			level = next_level;
		cur_pos = next_pos;
		prev_height = height;
	}

	// Outward rays can pass the top of the slab; stop them there.
	if (cur_pos.z > 1.0)
		return (origin + ((1.0 - origin.z) / direction.z) * direction).xy;

	return cur_pos.xy;
}

// Remix RaymarchPOM (the first branch of pomCalculateTexcoord).
vec2 pom_trace_raymarch(uint tex, vec2 tex_coord, vec3 view_dir, float total_height, float neutral_height)
{
	float max_samples = clamp(global_ubo.pt_pom_max_steps, 4.0, 256.0);
	float num_layers = mix(max_samples, max_samples * 0.25, abs(view_dir.z));
	float layer_size = 1.0 / num_layers;
	vec2 step = view_dir.xy / view_dir.z * total_height * layer_size;

	vec2 uv = tex_coord + step * num_layers * (1.0 - neutral_height);
	float curr_height = pom_sample_depth(tex, uv);

	float curr_depth = 0.0, prev_height = 0.0;
	int max_iterations = int(num_layers) + 2;
	for (int i = 0; i < max_iterations && curr_depth < curr_height; i++)
	{
		uv -= step;
		prev_height = curr_height;
		curr_height = pom_sample_depth(tex, uv);
		curr_depth += layer_size;
	}

	// Interpolate the last two samples to reduce sample aliasing.
	float depth_n_minus_1 = prev_height - curr_depth + layer_size;
	float depth_n = curr_height - curr_depth;
	float weight = clamp(depth_n / (depth_n - depth_n_minus_1), 0.0, 1.0);
	return uv + step * weight;
}

vec2 parallax_occlusion(Triangle triangle, MaterialInfo minfo, vec3 geo_normal, vec3 ray_direction,
                        vec2 tex_coord, vec2 tex_coord_x, vec2 tex_coord_y, float mip_level)
{
	float displace_in  = max(minfo.displace_in, 0.0) * global_ubo.pt_pom_scale;
	float displace_out = max(minfo.displace_out, 0.0) * global_ubo.pt_pom_scale;
	float total_height = displace_in + displace_out;
	if (total_height <= 0)
		return tex_coord;
	float neutral_height = displace_in / total_height;

	// Remix genTangSpace: the raw dP/du and dP/dv, both scaled by the length of the
	// longer one. The texture-space frame is (rawTangent, rawBitangent, normal), so a
	// displacement of 1 is one texture repeat along the longer axis, in world units.
	vec2 duv0 = triangle.tex_coords[1] - triangle.tex_coords[0];
	vec2 duv1 = triangle.tex_coords[2] - triangle.tex_coords[0];
	vec3 dp0  = triangle.positions[1] - triangle.positions[0];
	vec3 dp1  = triangle.positions[2] - triangle.positions[0];

	float det = duv0.x * duv1.y - duv1.x * duv0.y;
	if (abs(det) < 1e-10)
		return tex_coord;

	vec3 dPdu = (dp0 * duv1.y - dp1 * duv0.y) / det;
	vec3 dPdv = (dp1 * duv0.x - dp0 * duv1.x) / det;
	float longer = sqrt(max(dot(dPdu, dPdu), dot(dPdv, dPdv)));
	if (longer <= 0)
		return tex_coord;

	vec3 V = -ray_direction;
	vec3 N = geo_normal;
	if (dot(N, V) < 0)
		N = -N;

	/* Raised relief (displace_out) is drawn by starting the trace ABOVE the surface,
	   displace_out * tan(angle) toward the eye. Near grazing that start runs off the
	   feature: a lamp's lens dome (tomf/tf_light01_2, displace_out 0.209) slid its
	   glowing top into a crescent at the far edge of the face, and POM has no
	   silhouette to show what really sticks out there. So the raised part fades away
	   between pt_pom_fade_start and pt_pom_fade_end (degrees from the normal), and the
	   surface eases back to its flat, painted look. Sunken relief (displace_in) traces
	   from the real surface inward, holds up at any angle, and is left alone. */
	if (displace_out > 0 && global_ubo.pt_pom_fade_end > global_ubo.pt_pom_fade_start)
	{
		float view_angle = degrees(acos(clamp(dot(N, normalize(V)), 0.0, 1.0)));
		displace_out *= 1.0 - smoothstep(global_ubo.pt_pom_fade_start, global_ubo.pt_pom_fade_end, view_angle);
		total_height = displace_in + displace_out;
		if (total_height < 1e-5)
			return tex_coord;
		neutral_height = displace_in / total_height;
	}

	// Remix: worldToTexture = inverse(transpose(mat3(rawTangent, rawBitangent, normal))).
	mat3 texture_to_world = mat3(dPdu / longer, dPdv / longer, N);
	if (abs(determinant(texture_to_world)) < 1e-6)
		return tex_coord;
	vec3 view_dir = normalize(inverse(texture_to_world) * V);
	if (view_dir.z < 1e-3)
		return tex_coord;

	pom_clamp = minfo.displace_clamp;
	pom_clamp_tile = floor(tex_coord);
	pom_clamp_height = neutral_height;

	vec2 result;
	if (global_ubo.pt_pom == 2)
	{
		result = pom_trace_raymarch(minfo.height_texture, tex_coord, view_dir, total_height, neutral_height);
	}
	else
	{
		// A ray exactly along a texture axis would divide 0 by 0 at the box planes.
		vec3 direction = -vec3(view_dir.xy, view_dir.z / total_height);
		if (abs(direction.x) < 1e-7) direction.x = 1e-7;
		if (abs(direction.y) < 1e-7) direction.y = 1e-7;
		result = pom_trace_quadtree(minfo.height_texture, vec3(tex_coord, 1.0), direction,
		                            tex_coord_x, tex_coord_y, mip_level, neutral_height);
	}

	pom_clamp = false;

	// Remix WAR for REMIX-3709: POM sometimes produces NaNs.
	if (any(isnan(result)) || any(isinf(result)))
		return tex_coord;

	// and every map is then sampled inside the tile too, not on the next copy
	if (minfo.displace_clamp)
		result = clamp(result, pom_clamp_tile + 1e-4, pom_clamp_tile + (1.0 - 1e-4));
	return result;
}

// Cleared by callers that shade a hit nobody looks at directly - the indirect
// bounce (pt_bounce_material 1) - where parallax occlusion would cost a whole
// height-field trace per pixel for detail the bounce light cannot show.
bool get_material_allow_pom = true;
// a Quake III program's STAGE SETTINGS pass in get_material (set from a constant,
// so the code goes where it is false: indirect_lighting.rgen's second bounce)
bool get_material_stage_props = true;

/* EMISSION IS NOT PREFILTERED BY THE BOUNCE LOBE. Set by the indirect bounce
   (pt_bounce_material 1) to the mip of the PIXEL footprint alone - what photo
   mode uses for everything - and reset to -1 after; at -1 the emissive map
   takes get_material's mip_level like the other maps.

   The bounce picks its mip from a cone widened by the lobe's spread
   (pt_bounce_cone_diffuse, 2 roughness^2 for a glossy ray) and 1/cos at a
   grazing hit - up to mip 5 or 6 of a 256 map. That is a fine blur for
   colour, but a glow map's small mips smear its bright islands over the
   TEXTURE ATLAS, onto whatever sits next to them there, and those neighbours
   are not neighbours in the world: the Quake rerelease guns' flash glow
   reached their bodies at mip 5-6 (grenade launcher: 48 body triangles up to
   118/255 at 4x4; nailgun and super nailgun alike, clean through mip 4), so
   the glossy barrels reflected an orange glow off the gun's own body - live
   only, as photo mode drops the lobe spread (Matt, 2026-11-23, "light
   glowing on the grenade launcher, nail gun and super nail gun", also seen
   on map surfaces at grazing angles). Light from a glow belongs where the
   glow is. */
float get_material_emissive_lod = -1.0;

/* A DOOM 3 CROSS-FADE (vkpt main.c d3_fade_instance): a mesh's material part
   of the way to its second look - Poppy's face rotting in enpro over two
   seconds, where Doom 3 draws both looks, each by its share. Each map below is
   mixed toward the same map of the look by that share, where the look has one.
   Cleared by indirect_lighting.rgen: a bounce's hit keeps the first look, for
   the registers (12-03: that shader spills at one more held value). */
bool get_material_fade = true;

// the second look of this triangle's mesh, as its material index + 1 (0 =
// none), and its share now
uint material_fade(Triangle triangle, out float amount)
{
	amount = 0.0;
	if (!get_material_fade || triangle.instance_index == ~0u)
		return 0u;
	const uint look = instance_buffer.model_instances[triangle.instance_index].fade_material;
	if (look == 0u)
		return 0u;
	amount = instance_buffer.model_instances[triangle.instance_index].fade_amount;
	return look;
}

// map `a` at the hit, mixed by `amount` toward map `b` (0: none, a alone)
vec4 sample_faded(uint a, uint b, float amount, vec2 uv, vec2 uv_x, vec2 uv_y, float mip_level)
{
	vec4 v = mip_level >= 0 ? global_textureLod(a, uv, mip_level) : global_textureGrad(a, uv, uv_x, uv_y);
	if (b != 0u)
	{
		const vec4 w = mip_level >= 0 ? global_textureLod(b, uv, mip_level) : global_textureGrad(b, uv, uv_x, uv_y);
		v = mix(v, w, amount);
	}
	return v;
}

void
get_material(
	Triangle triangle,
	vec3 bary,
	vec2 tex_coord,
	vec2 tex_coord_x,
	vec2 tex_coord_y,
	float mip_level,
	vec3 geo_normal,
	vec3 ray_direction,
	out vec3 base_color,
	out vec3 normal,
	out float metallic,
	out float roughness,
	out vec3 emissive,
	out float specular_factor)
{
	q3_surface_alpha = -1.0;

	// Blood droplets (cl_blood_spheres) are procedurally generated geometry with
	// no material entry, no albedo texture and no UV unwrap - which is exactly
	// why get_blood_normal() is driven by the geometric normal rather than by a
	// tangent basis. Their per-droplet colour rides in the otherwise dead UV
	// slots; see write_blood_geometry() in blood.c for the packing. Intercepted
	// here, ahead of every texture fetch below.
	if (is_blood(triangle.material_id))
	{
		base_color = clamp(vec3(triangle.tex_coords[0].x,
		                        triangle.tex_coords[0].y,
		                        triangle.tex_coords[1].x), vec3(0), vec3(1));
		// uv2.x carries "this droplet has landed" - see write_blood_geometry.
		bool blood_landed = triangle.tex_coords[2].x > 0.5;
		// uv2.x 2 = a tile of SURFACE BLOOD (cl_blood_film): flat, with the plane's
		// normals and its depth per vertex (blood_film_depth) - see film_mesh in
		// src/client/blood_film.c. uv2.y 1 = a cloud dissolving into water, flat
		// too: shaded from the surface plane, not from the normals that measure it.
		bool blood_film = triangle.tex_coords[2].x > 1.5;
		bool blood_cloud = triangle.tex_coords[2].y > 0.5;
		vec3 blood_plane_n = triangle.tangents[0];
		if (dot(blood_plane_n, ray_direction) > 0)
			blood_plane_n = -blood_plane_n;

		/*
		pt_blood_spec_aa - WHAT ONE PIXEL OF BLOOD ACTUALLY SEES.

		The ripple is indexed by the geometric normal, so it moves across the
		surface at pt_blood_normal_scale times the rate the normal turns - the
		droplet's curvature. Measure that from the triangle (radians of normal per
		world unit, largest over its edges: 1/r on a sphere, ~1/radius on a landed
		dome, whose normals cl_blood_flatten steepens back to a hemisphere's), take
		the pixel's footprint from the camera distance, and fetch the ripple at the
		mip that footprint covers. The footprint is the camera leg only, so blood
		seen in a mirror or from a bounce is under-filtered, never over-filtered.

		Filtering removes detail, and a mirror over removed detail is too sharp:
		hand both what the mip hid and what the curvature turns within the pixel
		back as GGX alpha^2 - the geometric specular anti-aliasing of Kaplanyan
		et al. 2016 / Tokuyoshi & Kaplanyan 2019, with their 0.18 cap.
		*/
		float spec_aa = max(global_ubo.pt_blood_spec_aa, 0.0);
		float ripple_lod = 0.0;
		float geo_slope_var = 0.0;
		if (spec_aa > 0.0 && !blood_film && !blood_cloud)
		{
			float curvature = 0.0;
			for (int i = 0; i < 3; i++)
			{
				int j = (i + 1) % 3;
				float dp = length(triangle.positions[j] - triangle.positions[i]);
				if (dp > 1e-4)
					curvature = max(curvature, length(triangle.normals[j] - triangle.normals[i]) / dp);
			}

			// P[1][1] is negative (Vulkan Y flip) - see the same line in indirect_lighting.rgen.
			float pixel_angle = 2.0 / (abs(global_ubo.P[1][1]) * float(global_ubo.height));
			float footprint = pixel_angle * length(triangle.positions * bary - global_ubo.cam_pos.xyz);
			float cos_view = max(abs(dot(ray_direction, geo_normal)), 0.2);

			// Mip from the footprint's long axis, as hardware trilinear would pick it.
			float texels = float(global_textureSize(global_ubo.water_normal_texture, 0).x)
			             * global_ubo.pt_blood_normal_scale * curvature * (footprint / cos_view) * spec_aa;
			ripple_lod = max(0.0, log2(max(texels, 1e-6)));

			// The normal turns curvature * footprint across each screen axis of the pixel,
			// and a uniform sweep of width d has variance d^2 / 12; sum both axes.
			geo_slope_var = square(curvature * footprint) * (1.0 + 1.0 / square(cos_view)) / 12.0;
		}

		float ripple_slope_var = 0.0;
		if (blood_film)
		{
			// Ripple fixed in the surface plane and fetched at the mip the pixel
			// covers, ALWAYS - a pool can fill the screen or be a speck, and the
			// mip-0 sparkle pt_blood_spec_aa exists for would be far worse on it.
			vec3 film_pos = triangle.positions * bary;
			float pixel_angle = 2.0 / (abs(global_ubo.P[1][1]) * float(global_ubo.height));
			float cos_view = max(abs(dot(ray_direction, blood_plane_n)), 0.2);
			float footprint = pixel_angle * length(film_pos - global_ubo.cam_pos.xyz) / cos_view;
			float scale = global_ubo.pt_blood_normal_scale * BLOOD_FILM_RIPPLE_SCALE;
			float texels = float(global_textureSize(global_ubo.water_normal_texture, 0).x)
			             * scale * BLOOD_FILM_RIPPLE_SPREAD * footprint;
			float film_lod = max(0.0, log2(max(texels, 1e-6)));
			normal = get_blood_film_normal(blood_plane_n, film_pos, triangle.tex_coords[1].y,
			                               scale, film_lod, ripple_slope_var);
		}
		else if (blood_cloud)
		{
			// Under the water surface: no ripple of its own and no rim to light.
			normal = blood_plane_n;
		}
		else
			normal = get_blood_normal(geo_normal, triangle.tex_coords[1].y, blood_landed, ripple_lod, ripple_slope_var);

		/*
		A LANDED SPLAT IS A FILM, NOT A BEAD, AND IT IS THE ONE THAT MUST GO DARK.

		A droplet in flight is a lit sphere of blood and reads correctly as
		bright red; blood lying on a floor is a thin absorbing layer over a
		surface, and drawing it at the same saturated red is what makes a pool
		read as spilled paint. Only the landed branch is touched, so the spray
		keeps the look it has.

		The thickness is not stored anywhere - it is measured. For a splat,
		triangle.tangents carries the SURFACE PLANE NORMAL rather than a tangent
		(blood never reaches the tangent-space code; see the note in blood.c),
		and the puddle's dome runs from a rim whose normal lies in that plane to
		a body whose normal is along it. dot() of the two is therefore 0 at the
		feather edge and ~1 over the pool, with no new vertex channel, no
		interpolation of our own and no second ray.

		The dome's normals are steepened by the inverse of cl_blood_flatten, so
		that dot saturates within the outermost band of the disc - which is why
		pt_blood_thin_power exists and defaults above 1. It is what sets how far
		the dark edge reaches in, and it is the knob to reach for first.
		*/
		if (blood_landed)
		{
			float thickness = blood_film
				? blood_film_depth(triangle, bary)
				: clamp(dot(geo_normal, triangle.tangents[0]), 0.0, 1.0);
			thickness = pow(thickness, max(0.01, global_ubo.pt_blood_thin_power));

			// A cloud in water thins out to NOTHING (blood_hit_alpha) - it has no
			// dark rim, which was the outline that stayed visible as it faded.
			if (blood_cloud)
				thickness = 1.0;

			base_color *= mix(global_ubo.pt_blood_thin_dark,
			                  global_ubo.pt_blood_splat_dark,
			                  thickness);
		}

		metallic = 0;
		roughness = clamp(global_ubo.pt_blood_roughness, 0.0, 1.0);
		emissive = vec3(0);
		specular_factor = global_ubo.pt_blood_specular;

		// pt_blood_spec_aa - see above. GGX alpha is roughness^2 in this renderer.
		if (spec_aa > 0.0)
		{
			float alpha2 = square(square(roughness));
			alpha2 += min((geo_slope_var + ripple_slope_var) * spec_aa, 0.18);
			roughness = clamp(sqrt(sqrt(alpha2)), 0.0, 1.0);
		}

		/*
		THE RIM MUST NOT BE A MIRROR. Its dome normal lies in the floor plane, so
		with this roughness and specular - and the ripple on top - the outermost
		band is a grazing-Fresnel mirror that picks up every lamp in the room as
		a sparkling outline in the LAMP's colour, which no denoiser can hold.
		The film there is thinnest, so fade its specular and tip its normal back
		to the floor's over the same band the darkening uses.
		*/
		if (blood_cloud)
		{
			// Seen through the water, never on top of it: the surface above
			// carries the highlight, and one of its own read as a sheet of film
			// floating in the water.
			specular_factor = 0.0;
		}
		else if (blood_landed)
		{
			vec3 plane_n = triangle.tangents[0];
			if (dot(plane_n, geo_normal) < 0)
				plane_n = -plane_n;
			float thickness = blood_film
				? blood_film_depth(triangle, bary)
				: clamp(dot(geo_normal, plane_n), 0.0, 1.0);
			thickness = pow(thickness, max(0.01, global_ubo.pt_blood_thin_power));

			normal = normalize(mix(plane_n, normal, thickness));
			specular_factor *= mix(clamp(global_ubo.pt_blood_edge_spec, 0.0, 1.0), 1.0, thickness);
		}
		return;
	}

	MaterialInfo minfo = get_material_info(triangle.material_id);

	perturb_tex_coord(triangle.material_id, triangle.texture_flags, global_ubo.time, tex_coord);

	// After the warp, so a height-mapped surface that also scrolls or warps
	// is displaced where it is drawn.
	if (global_ubo.pt_pom != 0 && minfo.height_texture != 0 && get_material_allow_pom)
		tex_coord = parallax_occlusion(triangle, minfo, geo_normal, ray_direction,
		                               tex_coord, tex_coord_x, tex_coord_y, mip_level);

	// a Doom 3 cross-fade's second look (material_fade): read again at each
	// map, not held across the Quake III code between them
	float fade;
	uint fade_look = material_fade(triangle, fade);

	vec4 image1 = vec4(1);
	if (minfo.base_texture != 0)
		image1 = sample_faded(minfo.base_texture, fade_look != 0u ? get_material_info(fade_look - 1u).base_texture : 0u,
			fade, tex_coord, tex_coord_x, tex_coord_y, mip_level);

	base_color = image1.rgb * minfo.base_factor;
	base_color = clamp(base_color, vec3(0), vec3(1));

	/* A Quake III shader that animates or layers several images (q3stages.c,
	   q3_stages.glsl): its stages, composited at this hit, give the colour and
	   the glow - and for a see-through one, how much of it is there at all
	   (q3_surface_alpha). The maps below (normal, roughness, metal) still come
	   from the material, in the surface's own coordinates. */
	q3_surface_alpha = -1.0;
	vec3 q3_albedo, q3_emission;
	float q3_alpha;
	// alphaGen vertex: the map's vertex alpha here (1 - custom_w, bsp_mesh.c)
	q3_vertex_alpha = 1.0 - clamp(dot(triangle.custom_w, bary), 0.0, 1.0);
	bool q3_program = q3_program_material(triangle.material_id, triangle.positions * bary,
		tex_coord, tex_coord_x, tex_coord_y, mip_level, normalize(triangle.normals * bary),
		ray_direction, minfo.base_texture, false, q3_albedo, q3_emission, q3_alpha);
	// Glass with a program (an entry's kind GLASS over an animated shader,
	// material.c "GLASS THAT MOVES") takes only the program's glow. The base
	// tints what is seen through the glass, so it stays the material's own,
	// white unless the entry names one.
	if (q3_program && !is_glass(triangle.material_id))
	{
		base_color = clamp(q3_albedo * minfo.base_factor, vec3(0), vec3(1));
		if ((triangle.material_id & MATERIAL_KIND_MASK) == MATERIAL_KIND_TRANSPARENT)
			q3_surface_alpha = q3_alpha;
	}

	normal = geo_normal;
	metallic = 0;
	roughness = 1;

	// Dedicated roughness / metallic maps, RTX-Remix style.
	//
	// The legacy packing hides roughness in the BASE texture's alpha and
	// metallic in the NORMAL map's alpha, which means neither can be authored
	// without also authoring a normal map, and that both have to be smuggled
	// through an alpha channel. When a material supplies texture_roughness or
	// texture_metallic that map wins, and each works on its own.
	//
	// With neither supplied the behaviour below is exactly as it was.
	bool have_roughness_tex = (minfo.roughness_texture != 0);
	bool have_metallic_tex = (minfo.metallic_texture != 0);

	fade_look = material_fade(triangle, fade);

	if (have_roughness_tex)
		roughness = sample_faded(minfo.roughness_texture, fade_look != 0u ? get_material_info(fade_look - 1u).roughness_texture : 0u,
			fade, tex_coord, tex_coord_x, tex_coord_y, mip_level).r;

	if (have_metallic_tex)
	{
		const float metallic_sample = sample_faded(minfo.metallic_texture,
			fade_look != 0u ? get_material_info(fade_look - 1u).metallic_texture : 0u,
			fade, tex_coord, tex_coord_x, tex_coord_y, mip_level).r;

		metallic = clamp(metallic_sample * minfo.metalness_factor, 0, 1);
	}

	if (minfo.normals_texture != 0)
	{
		// normal_uv_scale: the normal map's coordinates on top of the material's
		// uv_scale, which the triangle's already carry (vertex_buffer.h)
		const vec2 normal_uv = material_normal_uv_scale(triangle.material_id);
		const vec2 n_tc = tex_coord * normal_uv;
		const vec2 n_tc_x = tex_coord_x * normal_uv;
		const vec2 n_tc_y = tex_coord_y * normal_uv;

		const vec4 image2 = sample_faded(minfo.normals_texture,
			fade_look != 0u ? get_material_info(fade_look - 1u).normals_texture : 0u,
			fade, n_tc, n_tc_x, n_tc_y, mip_level);

		float normalMapLen;
		vec3 local_normal = rgbToNormal(image2.rgb, normalMapLen);

		if (dot(triangle.tangents[0], triangle.tangents[0]) > 0)
		{
			vec3 tangent = normalize(triangle.tangents * bary);

			// The bitangent's sign belongs to THIS triangle's UV winding, not to
			// the mesh.  A mirrored UV island winds the opposite way from its
			// neighbours, so shading it with the mesh-wide MATERIAL_FLAG_HANDEDNESS
			// bit (one bool per mesh, taken from whichever triangle happened to be
			// first - see compute_missing_model_tangents in vkpt/models.c) inverts
			// local_normal.y across the whole island and leaves a hard lighting
			// seam along its boundary.  62 of the 136 rerelease md5 models have at
			// least one mirrored island; the soldier's runs down the centre of his
			// helmet.  Everything needed to get it right per triangle is already in
			// the Triangle, so derive it here and ignore the flag.
			//
			// The 3D winding term is what makes this independent of whether a
			// loader reversed its index order relative to the shading normal, so
			// BSP, MD2 and MD5 geometry all land on the same answer.  A degenerate
			// triangle gives 0 and is left unflipped, matching the CPU code that
			// skipped those when accumulating the tangent.
			vec2 duv0 = triangle.tex_coords[1] - triangle.tex_coords[0];
			vec2 duv1 = triangle.tex_coords[2] - triangle.tex_coords[0];
			vec3 dp0  = triangle.positions[1] - triangle.positions[0];
			vec3 dp1  = triangle.positions[2] - triangle.positions[0];

			float uv_winding = duv0.x * duv1.y - duv1.x * duv0.y;
			float tri_facing = dot(cross(dp0, dp1), geo_normal);

			vec3 bitangent = cross(geo_normal, tangent);

			if (uv_winding * tri_facing < 0)
				bitangent = -bitangent;

			normal = tangent * local_normal.x + bitangent * local_normal.y + geo_normal * local_normal.z;

			float bump_scale = global_ubo.pt_bump_scale * minfo.bump_scale;
			if (is_glass(triangle.material_id))
				bump_scale *= 0.2;

			normal = normalize(mix(geo_normal, normal, bump_scale));
		}

		if (!have_metallic_tex)
			metallic = clamp(image2.a * minfo.metalness_factor, 0, 1);

		if (!have_roughness_tex)
			roughness = image1.a;

		// a floor under the maps - or the roughness itself, where the entry
		// cleared its roughness map and stated one (MAT_RoughnessIsWhole)
		if (minfo.roughness_override >= 0)
			roughness = minfo.roughness_whole ? minfo.roughness_override
				: max(roughness, minfo.roughness_override);

		roughness = clamp(roughness, 0, 1);

		float effective_mip = mip_level;

		if (effective_mip < 0)
		{
			ivec2 texSize = global_textureSize(minfo.normals_texture, 0);
			vec2 tx = n_tc_x * texSize;
			vec2 ty = n_tc_y * texSize;
			float d = max(dot(tx, tx), dot(ty, ty));
			effective_mip = 0.5 * log2(d);
		}

		bool is_mirror = (roughness < MAX_MIRROR_ROUGHNESS) && (is_chrome(triangle.material_id) || is_screen(triangle.material_id));

		if (normalMapLen > 0 && global_ubo.pt_toksvig > 0 && effective_mip > 0 && !is_mirror)
		{
			roughness = AdjustRoughnessToksvig(roughness, normalMapLen, effective_mip);
		}
	}
	else
	{
		// no normal map, so the block above did not run.
		//
		// A metallic map must not need one. Legacy roughness lives in the base
		// alpha and was only ever read in the block above, so a metal map with
		// no normal map (and no _rough map) rendered at roughness 1 - a fully
		// rough metal reads as dull paint, and the map looked like it did
		// nothing until a normal map was added. Surfaces with neither map keep
		// the old pinned roughness of 1.
		if (have_metallic_tex && !have_roughness_tex)
			roughness = image1.a;

		// nothing says how rough it is: a stated roughness_override is the
		// roughness (material.c MAT_RoughnessIsWhole), not a floor under the 1
		if (minfo.roughness_override >= 0)
			roughness = minfo.roughness_whole ? minfo.roughness_override
				: max(roughness, minfo.roughness_override);

		roughness = clamp(roughness, 0, 1);
	}

	/* pt_q3_env_shine (constants.h): a Quake III program's reflection map is not
	   drawn (q3_stages.glsl); the surface reflects the scene instead, with the
	   material's roughness_override - a metal shader's all over, any other's
	   where the map showed - and its metalness_factor (material.c starts them;
	   'mat print' shows them). A roughness or metallic map wins over both. */
	if (q3_program && q3_shine_on)
	{
		if (!have_roughness_tex && minfo.roughness_override >= 0)
			roughness = q3_shine_metal ? minfo.roughness_override
				: mix(roughness, minfo.roughness_override, q3_shine);
		if (!have_metallic_tex)
			metallic = clamp(minfo.metalness_factor, 0, 1);
	}

	/* STAGE SETTINGS (q3_stages.glsl): a stage's own surface - the .mat's
	   stage<N>_roughness_override, _texture_normals, ... - over all of the
	   above, where that stage shows. The rest keeps the material's. A second
	   pass over the program, for the few that have them (see
	   q3_program_material's want_props). */
	float specular_own = minfo.specular_factor;
	/* get_material_stage_props false (indirect_lighting.rgen, the second bounce):
	   not there. This second pass over the program is what takes indirect
	   lighting past 96 registers with the Quake III code in (12-03, Matt:
	   "optimize everything you can"). Measured at mc_underground's start, D3D12:
	   without it the second bounce -0.10 ms, but the FIRST +0.21 ms (more spill),
	   so only the second goes without. Its hit keeps the material's own
	   roughness, metallic, specular and normal map under a stage's; roughness is
	   floored there anyway (pt_bounce_min_roughness). */
	if (get_material_stage_props && q3_program && q3_program_has_props(triangle.material_id))
	{
		vec3 props_albedo, props_emission;
		float props_alpha;
		q3_program_material(triangle.material_id, triangle.positions * bary,
			tex_coord, tex_coord_x, tex_coord_y, mip_level, normalize(triangle.normals * bary),
			ray_direction, minfo.base_texture, true, props_albedo, props_emission, props_alpha);

		roughness = clamp(q3_prop_sum.x + (1.0 - q3_prop_w.x) * roughness, 0.0, 1.0);
		metallic = clamp(q3_prop_sum.y + (1.0 - q3_prop_w.y) * metallic, 0.0, 1.0);
		specular_own = q3_prop_sum.z + (1.0 - q3_prop_w.z) * specular_own;

		if (q3_prop_w.w > 0.0 && dot(triangle.tangents[0], triangle.tangents[0]) > 0)
		{
			// the frame the material's normal map uses (above), this triangle's winding
			vec3 tangent = normalize(triangle.tangents * bary);
			vec3 bitangent = cross(geo_normal, tangent);
			vec2 duv0 = triangle.tex_coords[1] - triangle.tex_coords[0];
			vec2 duv1 = triangle.tex_coords[2] - triangle.tex_coords[0];
			vec3 dp0 = triangle.positions[1] - triangle.positions[0];
			vec3 dp1 = triangle.positions[2] - triangle.positions[0];
			if ((duv0.x * duv1.y - duv1.x * duv0.y) * dot(cross(dp0, dp1), geo_normal) < 0)
				bitangent = -bitangent;

			vec3 stage_normal = tangent * q3_prop_normal.x + bitangent * q3_prop_normal.y + geo_normal * q3_prop_normal.z;
			normal = normalize(stage_normal + (1.0 - q3_prop_w.w) * normal);
		}
	}

	/* kind BLOOD (material.h blood_liquid): a pool of thick liquid. Opaque, in
	   the texture's colour; its surface is slow waves, not the normal map, and
	   wet. mip_level is -1 where the caller has UV gradients instead. */
	if (minfo.blood_liquid)
	{
		normal = get_blood_pool_normal(geo_normal, triangle.positions * bary,
			global_ubo.pt_bump_scale * minfo.bump_scale, mip_level);
		roughness = minfo.blood_liquid_roughness;
		metallic = 0;
	}

	if (global_ubo.pt_roughness_override >= 0) roughness = global_ubo.pt_roughness_override;
	if (global_ubo.pt_metallic_override >= 0) metallic = global_ubo.pt_metallic_override;

	// The specular factor parameter should only affect dielectrics, so make it 1.0 for metals
	specular_factor = mix(specular_own, 1.0, metallic);

	if (triangle.emissive_factor > 0)
	{
		// a program's: corrected and scaled by the material's emissive_factor
		// already, plus its stage<N>_emissive_factor glow (q3_program_material)
		if (q3_program)
			emissive = q3_emission;
		else
		{
			// the bounce's pixel-footprint mip, never coarser than the rest
			// (get_material_emissive_lod)
			const float emissive_mip = (mip_level >= 0.0 && get_material_emissive_lod >= 0.0)
				? min(mip_level, get_material_emissive_lod) : mip_level;
			// the arcade machine's screen, through its tube (THE ARCADE MACHINE'S TUBE)
			if (global_ubo.crt_screen_mode != 0 && minfo.emissive_texture != 0
				&& minfo.emissive_texture == uint(global_ubo.crt_screen_texture))
				emissive = correct_emissive(triangle.material_id,
					crt_screen(minfo.emissive_texture, global_ubo.crt_screen_mode, tex_coord, tex_coord_x, tex_coord_y, emissive_mip))
					* minfo.emissive_factor;
			else
				emissive = sample_emissive_texture(triangle.material_id, minfo, tex_coord, tex_coord_x, tex_coord_y, emissive_mip);
		}
		// and a Doom 3 light's fixture as its light is lit now (LIVE LIGHTS), a
		// spectrum's glow where its lights reach (SPECTRUM LIGHTS' REACH)
		emissive *= triangle.emissive_factor * d3_light_level(triangle.texture_flags, triangle.material_id)
			* d3_spectrum_reach(triangle.material_id, triangle.positions * bary);
	}
	else
		emissive = vec3(0);

	emissive += get_emissive_shell(triangle.material_id) * base_color * (1 - metallic * 0.9);
	emissive += get_emissive_q3_quad(triangle.material_id, triangle.texture_flags, geo_normal, ray_direction);

	/* BLOOD ON THE BODY (cl_blood_skin, blood_skin.c): what droplets left on this
	   monster or item, in its texture space - so it follows the animation for free.
	   Two weights from the mask. The COLOUR comes in with the amount: a thin smear
	   tints the skin, a soaked patch is blood, darkened as a pool's is. WETNESS
	   comes in long before it: a film too thin to colour the skin is still liquid
	   on top of it, so the gloss (pt_blood_skin_roughness, specular, no metal) is
	   full at a third of the amount - 11-15, with the two together the stain read
	   matte, the skin's own roughness showing through most of it. And wet blood
	   fills the skin's bumps: the normal map's detail eases back toward the smooth
	   surface by up to 0.7 where it is soaked. Every model instance carries the
	   field; only meshes blood has reached have a slot. */
	if (triangle.instance_index != ~0u)
	{
		const uint skin = instance_buffer.model_instances[triangle.instance_index].blood_skin;
		if (skin != 0u)
		{
			const float amount = blood_skin_amount(skin - 1u, tex_coord);
			if (amount > 0.0)
			{
				const float w = smoothstep(0.0, 1.0, amount);
				const float wet = smoothstep(0.0, 0.35, amount);
				vec3 blood = vec3(instance_buffer.model_instances[triangle.instance_index].blood_r,
				                  instance_buffer.model_instances[triangle.instance_index].blood_g,
				                  instance_buffer.model_instances[triangle.instance_index].blood_b);
				base_color = mix(base_color, blood * global_ubo.pt_blood_skin_dark, w);
				metallic = mix(metallic, 0.0, wet);
				roughness = mix(roughness, clamp(global_ubo.pt_blood_skin_roughness, 0.0, 1.0), wet);
				specular_factor = mix(specular_factor, global_ubo.pt_blood_skin_specular, wet);
				emissive *= 1.0 - w;
				if (dot(geo_normal, geo_normal) > 0.0)
					normal = normalize(mix(normal, geo_normal, 0.7 * w));
			}
		}
	}

	/* THE BURN AWAY'S FIRE (vkpt main.c d3_burn_instance; pt_logic_masked cut
	   the hole): where a dead Doom 3 monster's burn picture's alpha is under
	   the cut level - the skin gone - but not under the fire's, its picture's
	   colour, unlit, as Doom 3 drew it there: glowing edges eating in
	   (pt_d3_burn_glow). Bit 31: the material has that fire. */
	if (triangle.instance_index != ~0u)
	{
		const uint burn = instance_buffer.model_instances[triangle.instance_index].instance_pad0;
		if ((burn & 0x80000000u) != 0u)
		{
			const vec4 fire = global_textureLod(burn & 0xffffu, triangle.tex_coords * bary, 0);
			if (fire.a < uintBitsToFloat(instance_buffer.model_instances[triangle.instance_index].instance_pad1))
			{
				base_color = vec3(0);
				metallic = 0.0;
				roughness = 1.0;
				specular_factor = 0.0;
				emissive = fire.rgb * max(global_ubo.pt_d3_burn_glow, 0.0);
			}
		}
		/* THE BLOODY MELT (bit 30; client doom3.c d3_melt): the level is the
		   picture's alpha mixed toward 1 - the height over the floor
		   (pt_d3_melt_height), as pt_logic_masked cut it - the top goes first.
		   At the edge, under the cut, wet blood; ahead of it the skin wet,
		   fading out over pt_d3_melt_wet - the blood's look the bodies' blood's
		   (BLOOD ON THE BODY, above). Nothing glows. */
		else if ((burn & 0x40000000u) != 0u)
		{
			const float a = global_textureLod(burn & 0xffffu, triangle.tex_coords * bary, 0).a;
			const vec3 pos = triangle.positions * bary;
			const float z0 = instance_buffer.model_instances[triangle.instance_index].melt_z0;
			const float height = max(instance_buffer.model_instances[triangle.instance_index].melt_height, 1.0);
			const float level = mix(a, 1.0 - clamp((pos.z - z0) / height, 0.0, 1.0),
			                        clamp(global_ubo.pt_d3_melt_height, 0.0, 1.0));
			const float cut = uintBitsToFloat(instance_buffer.model_instances[triangle.instance_index].instance_pad1);
			const float front = max(global_ubo.pt_d3_melt_wet, 0.0);
			const float wet = level < cut ? 1.0
			                : front > 0.0 ? 1.0 - smoothstep(0.0, front, level - cut) : 0.0;
			if (wet > 0.0)
			{
				base_color = mix(base_color, vec3(0.16, 0.008, 0.005), wet);
				metallic = mix(metallic, 0.0, wet);
				roughness = mix(roughness, clamp(global_ubo.pt_blood_skin_roughness, 0.0, 1.0), wet);
				specular_factor = mix(specular_factor, global_ubo.pt_blood_skin_specular, wet);
				emissive *= 1.0 - wet;
				if (dot(geo_normal, geo_normal) > 0.0)
					normal = normalize(mix(normal, geo_normal, 0.7 * wet));
			}
		}
	}

	/* STAINED GLASS (stained_glass.h): what the glass shows is the light behind
	   it, through it - lit up inside round the light's way through, the light
	   itself seen through the clear share - in place of any emissive texture.
	   The irradiance on the glass at the middle of the tile is pi x
	   emissive_factor x the face's scale (the window light's own, bsp_mesh.c).
	   The room's light on it is mostly let through, not sent back:
	   STAINED_ALBEDO of the texture's colour is its diffuse. Compiled out
	   with spec_q3 0 (STAINED_GLASS_CODE).
	   With a glass mask (texture_stained_mask), a black texel is not glass
	   but the surface round it - a frame, the wall - shaded as the REGULAR
	   material it is, without the glow of the emissive texture the glass
	   replaces. */
	// (not in the primary rays' first pass of two, spec_q3_program_pass 1: it hands a
	// stained glass pixel to the second, primary_rays.rgen - 64 -> 32 B local memory)
	bool stained_texel = STAINED_GLASS_CODE && spec_q3_program_pass != 1u && minfo.stained_glass
		&& dot(geo_normal, geo_normal) > 0.0;
	if (stained_texel && minfo.stained_mask != 0u)
	{
		emissive = vec3(0);
		float glass_mask = (mip_level >= 0)
			? global_textureLod(minfo.stained_mask, tex_coord, mip_level).r
			: global_textureGrad(minfo.stained_mask, tex_coord, tex_coord_x, tex_coord_y).r;
		stained_texel = glass_mask >= 0.5;
	}
	if (stained_texel)
	{
		const float STAINED_ALBEDO = 0.35;
		vec3 glass = base_color;
		base_color *= STAINED_ALBEDO;
		emissive = vec3(0);

		vec3 p = triangle.positions * bary;
		vec2 uv = triangle.tex_coords * bary;
		vec3 corner, e_u, e_v;
		if (triangle.emissive_factor > 0 && stained_tile_frame(triangle.positions, triangle.tex_coords, p, uv, corner, e_u, e_v))
		{
			vec3 n_room = dot(geo_normal, ray_direction) < 0.0 ? geo_normal : -geo_normal;
			vec3 n_shade = dot(normal, n_room) > 0.0 ? normal : n_room;
			StainedLight sl = stained_light(corner, e_u, e_v, n_room, minfo);
			float E_c = M_PI * minfo.emissive_factor * triangle.emissive_factor;
			// a Doom 3 light's fixture as its light is lit now (LIVE LIGHTS), as
			// its fill and window light are (vertex_buffer.c copy_light)
			emissive = stained_glass_radiance(sl, minfo, p, n_shade, -ray_direction, glass) * E_c
				* d3_light_level(triangle.texture_flags, triangle.material_id);
		}
	}
}

// The picture rectangle inside a security-camera screen texture, in texture coordinates.
// Shared by get_camera_uv and by pt_dlss_camera_mv 2's portal motion vector in
// reflect_refract.rgen, which maps a camera UV back onto the screen through it.
#define CAMERA_SCREEN_MIN_UV vec2(11.0 / 256.0, 14.0 / 256.0)
#define CAMERA_SCREEN_MAX_UV vec2(245.0 / 256.0, 148.0 / 256.0)

/* A Quake III portal (cameras.c, vkpt_cameras_load_q3): its camera slot holds no
   picture but a rigid transform of the ray, from the portal surface to the view
   it opens on - the rotation's rows in columns 1..3 .xyz, the translation in
   their .w, and -1 in column 0's .w to say so. The whole surface is the portal,
   with no screen rectangle (get_camera_uv) and no picture to cut between. */
uint camera_id_of_material(uint material_id)
{
	return ((material_id & MATERIAL_LIGHT_STYLE_MASK) >> (MATERIAL_LIGHT_STYLE_SHIFT + 2)) & (MAX_CAMERAS - 1);
}

bool is_portal_camera(uint camera_id)
{
	return Q3_SHADERS && global_ubo.security_camera_data[camera_id & (MAX_CAMERAS - 1)][0].w < 0.0;
}

vec3 portal_transform_point(mat4 portal, vec3 p)
{
	return vec3(dot(portal[1].xyz, p), dot(portal[2].xyz, p), dot(portal[3].xyz, p))
	     + vec3(portal[1].w, portal[2].w, portal[3].w);
}

vec3 portal_transform_vector(mat4 portal, vec3 v)
{
	return vec3(dot(portal[1].xyz, v), dot(portal[2].xyz, v), dot(portal[3].xyz, v));
}

/* WHERE A RAY GOES ON FROM A PORTAL it met at `position`, on a face whose normal is
   `normal` (either way round), for a camera slot is_portal_camera says is one. Shared
   by reflect_refract.rgen - what the eye sees through it - and indirect_lighting.rgen
   (pt_portal_light) - the light that comes through it.

   A Quake 1 teleporter's gate (cameras.c, vkpt_cameras_q1_gate, column 0's .w below
   -1.5): the ray goes on from the destination, turned so that "into the gate" is the
   way the destination faces - by the face it met, so either side of a gate looks where
   walking in from that side sends you. The gate's floor is the destination's floor,
   and a point on the gate is the same point across the destination's view - in a
   window there scaled by portal_window_scale and moved into the open (cameras.c,
   q1_gate_fit: e1m1's 80-unit gate opens on a corridor 65 tall), the ray's way kept.
   Then it wavers, as Quake's water does. Column 0: the gate's floor; 1: the window's
   floor at the destination, and its yaw; 2: the waver's size (radians), the window's
   size.

   A Quake III portal: the ray goes on from the matching point of the far side, turned
   as the portal turns it - Quake III's R_MirrorPoint and R_MirrorVector. */
#define PORTAL_WAVER_SPEED 2.0      // radians a second

// A Quake 1 gate's window at its destination, 1 the gate's size (column 2's .y,
// cameras.c q1_gate_fit); anything else - an older game - 1.
float portal_window_scale(mat4 camera_data)
{
	float scale = camera_data[2].y;
	return scale > 0.0 && scale <= 1.0 ? scale : 1.0;
}

void portal_carry_ray(mat4 camera_data, vec3 normal, inout vec3 position, inout vec3 direction)
{
	if(camera_data[0].w < -1.5)
	{
		vec3 n = dot(normal, direction) > 0.0 ? -normal : normal;   // toward the eye
		vec2 into = normalize(-n.xy);       // standing faces only (cameras.c)
		vec2 across = vec2(-into.y, into.x);
		float turn = camera_data[1].w - atan(into.y, into.x);
		float c = cos(turn), s = sin(turn);

		vec3 rel = position - camera_data[0].xyz;
		rel.xy -= into * dot(rel.xy, into);     // onto the gate's plane
		float along = dot(rel.xy, across);

		position = camera_data[1].xyz + portal_window_scale(camera_data) * vec3(c * rel.x - s * rel.y, s * rel.x + c * rel.y, rel.z);
		direction = vec3(c * direction.x - s * direction.y, s * direction.x + c * direction.y, direction.z);

		float waver = camera_data[2].x;
		vec3 side = cross(direction, vec3(0, 0, 1));
		if(waver > 0.0 && dot(side, side) > 1e-6)
		{
			// Quake's water, sines across the surface moving with time: one
			// wave a 64-unit tile, along the gate and up it
			const float k = 6.2831853 / 64.0;
			float t = global_ubo.time * PORTAL_WAVER_SPEED;
			side = normalize(side);
			vec3 up = cross(side, direction);
			vec2 w = waver * vec2(sin(rel.z * k + t), sin(along * k + 1.3 * t + 1.7));
			direction += side * w.x + up * w.y;
		}
		direction = normalize(direction);
	}
	else
	{
		position = portal_transform_point(camera_data, position);
		direction = normalize(portal_transform_vector(camera_data, direction));
	}
}

/* pt_portal_light: HOW MUCH A QUAKE 1 TELEPORTER'S GATE (camera slot data `gate`) IS
   WORTH SAMPLING THE LIGHTS BEHIND FROM `position`. direct_lighting.rgen's
   add_portal_light picks one gate in proportion to it, and indirect_lighting.rgen asks
   it whether the lights a bounce ray meets through that gate were sampled - so the two
   must agree on which gates are 0. Its solid angle as a flat rectangle seen from here,
   a little more for one behind the normal, which a corner of it could still light.
   0 for a gate with no light through it (cameras.c, q1_gate_shapes: no faces, or a
   destination in the solid), from inside its slab, or so far that it looks smaller
   than PORTAL_LIGHT_MIN_ANGLE - from there a light through it is lost. Column 0: the
   gate's floor; column 2's .w its height; column 3 the way it stands (.xy), its half
   width and half thickness. */
#define PORTAL_LIGHT_MIN_ANGLE 0.002    // steradians: a 64 x 128 gate head on from 2000 units
float portal_light_gate_weight(mat4 gate, vec3 position, vec3 normal)
{
	if (gate[0].w > -1.5 || gate[2].w <= 0.0)
		return 0.0;
	float s = dot(position.xy - gate[0].xy, gate[3].xy);
	float d_plane = abs(s) - gate[3].w;
	if (d_plane < 1.0)
		return 0.0;
	vec3 to_gate = vec3(gate[0].xy + sign(s) * gate[3].w * gate[3].xy, gate[0].z + 0.5 * gate[2].w) - position;
	float dist = length(to_gate);
	float omega = 2.0 * gate[3].z * gate[2].w * d_plane / (dist * dist * dist);
	if (!(omega >= PORTAL_LIGHT_MIN_ANGLE))
		return 0.0;
	return min(omega, 2.0 * M_PI) * (max(0.0, dot(normal, to_gate) / dist) + 0.1);
}

bool get_camera_uv(vec2 tex_coord, out vec2 cameraUV)
{
	const vec2 minUV = CAMERA_SCREEN_MIN_UV;
	const vec2 maxUV = CAMERA_SCREEN_MAX_UV;

	tex_coord = fract(tex_coord);
	cameraUV = (tex_coord - minUV) / (maxUV - minUV);

	//vec2 resolution = vec2(7, 4) * 50;
	//cameraUV = (floor(cameraUV * resolution) + vec2(0.5)) / resolution;

	return all(greaterThan(cameraUV, vec2(0))) && all(lessThan(cameraUV, vec2(1)));
}

/* Where world point p lands in a security camera's picture, in the 0..1 camera UV that
   reflect_refract.rgen builds the camera ray from - the inverse of
   direction = data[1] + data[2] * u + data[3] * v. prepare_camera (main.c) makes data[0]
   the camera position, data[1] the corner ray at forward distance 1, and data[2]/data[3]
   the picture's edges, both perpendicular to forward, so forward is the centre ray
   data[1] + (data[2] + data[3]) / 2 (unit length). False behind the camera. */
bool camera_uv_of_point(mat4 camera_data, vec3 p, out vec2 uv)
{
	vec3 d = p - camera_data[0].xyz;
	vec3 forward = camera_data[1].xyz + 0.5 * (camera_data[2].xyz + camera_data[3].xyz);
	float depth = dot(d, forward);
	uv = vec2(0);
	if(depth <= 1e-3)
		return false;
	vec3 on_plane = d / depth - camera_data[1].xyz;
	uv.x = dot(on_plane, camera_data[2].xyz) / dot(camera_data[2].xyz, camera_data[2].xyz);
	uv.y = dot(on_plane, camera_data[3].xyz) / dot(camera_data[3].xyz, camera_data[3].xyz);
	return true;
}

// Anisotropic texture sampling algorithm from 
// "Improved Shader and Texture Level of Detail Using Ray Cones"
// by T. Akenine-Moller et al., JCGT Vol. 10, No. 1, 2021.
// See section 5. Anisotropic Lookups.
void compute_anisotropic_texture_gradients(
	vec3 intersection,
	vec3 normal,
	vec3 ray_direction,
	float cone_radius,
	mat3 positions,
	mat3x2 tex_coords,
	vec2 tex_coords_at_intersection,
	out vec2 texGradient1,
	out vec2 texGradient2,
	out float fwidth_depth)
{
	// Compute ellipse axes.
	vec3 a1 = ray_direction - dot(normal, ray_direction) * normal;
	vec3 p1 = a1 - dot(ray_direction, a1) * ray_direction;
	a1 *= cone_radius / max(0.0001, length(p1));

	vec3 a2 = cross(normal, a1);
	vec3 p2 = a2 - dot(ray_direction, a2) * ray_direction;
	a2 *= cone_radius / max(0.0001, length(p2));

	// Compute texture coordinate gradients.
	vec3 eP, delta = intersection - positions[0];
	vec3 e1 = positions[1] - positions[0];
	vec3 e2 = positions[2] - positions[0];
	float inv_tri_area = 1.0 / dot(normal, cross(e1, e2));

	eP = delta + a1;
	float u1 = dot(normal, cross(eP, e2)) * inv_tri_area;
	float v1 = dot(normal, cross(e1, eP)) * inv_tri_area;
	texGradient1 = (1.0 - u1 - v1) * tex_coords[0] + u1 * tex_coords[1] +
		v1 * tex_coords[2] - tex_coords_at_intersection;

	eP = delta + a2;
	float u2 = dot(normal, cross(eP, e2)) * inv_tri_area;
	float v2 = dot(normal, cross(e1, eP)) * inv_tri_area;
	texGradient2 = (1.0 - u2 - v2) * tex_coords[0] + u2 * tex_coords[1] +
		v2 * tex_coords[2] - tex_coords_at_intersection;

	fwidth_depth = 1.0 / max(0.1, abs(dot(a1, ray_direction)) + abs(dot(a2, ray_direction)));
}