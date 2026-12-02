/*
Copyright (C) 2020-2021, NVIDIA CORPORATION. All rights reserved.
Copyright (C) 2021 Frank Richter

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

layout(set = 0, binding = 1)
uniform textureBuffer particle_color_buffer;

layout(set = 0, binding = 2)
uniform textureBuffer beam_color_buffer;

layout(set = 0, binding = 3)
uniform utextureBuffer sprite_texure_buffer;

layout(set = 0, binding = 4)
uniform utextureBuffer beam_info_buffer;

void get_model_index_and_prim_offset(int instanceID, int geometryIndex, out int model_index, out uint prim_offset)
{
	model_index = instance_buffer.tlas_instance_model_indices[instanceID];
	if (model_index >= 0)
	{
		model_index += geometryIndex;
		prim_offset = instance_buffer.model_instances[model_index].render_prim_offset;
	}
	else
	{
		// a per-frame dynamic BLAS. Built from clusters (pt_clusters, vkpt/clusters.h),
		// each cluster is a geometry of PT_CLUSTER_TRIANGLES triangles of the run and
		// the primitive index counts within it; built whole, it is one geometry (0) -
		// as every other BLAS without a model index is
		prim_offset = instance_buffer.tlas_instance_prim_offsets[instanceID]
		            + uint(geometryIndex) * PT_CLUSTER_TRIANGLES;
	}
}

void pt_logic_rchit(inout RayPayloadGeometry ray_payload, int primitiveID, int instanceID, int geometryIndex, uint instanceCustomIndex, float hitT, vec2 bary)
{
	int model_index;
	uint prim_offset;
	get_model_index_and_prim_offset(instanceID, geometryIndex, model_index, prim_offset);

	ray_payload.barycentric = bary.xy;
	ray_payload.primitive_id = primitiveID + prim_offset;
	ray_payload.buffer_and_instance_idx = (int(instanceCustomIndex) & 0xffff)
	                                    | (model_index << 16);
	ray_payload.hit_distance = hitT;
}

/* A Quake III shader's cut-out moves with its stage. The mask is the colour
   stage's alpha (material.c, apply_q3_shader), but that stage draws its image
   through tcMods: q3dm11's fan (textures/sfx/fan: clampmap, tcMod rotate 256,
   alphaFunc GE128) turned its blades while the holes stayed put, so the slime
   showed through the spinning blades and the gaps came out black (Matt,
   2026-11-18: "the mask needs to spin too"). So: the mask is read where the
   program's first alpha-tested stage reads its image - its matrices
   (re-written each frame), its turb, its clamp - as q3_stage_coords does. */
void q3_mask_coords(uint material_id, vec3 position, inout vec2 tex_coord)
{
	if (!Q3_SHADERS)
		return;
	uint prog = light_buffer.material_table[(material_id & MATERIAL_INDEX_MASK) * MATERIAL_UINTS + 9] >> 16;
	if (prog == 0u)
		return;

	uint base = prog - 1u;
	uint num_stages = min(floatBitsToUint(light_buffer.q3_stages[base].x) & 0xffu, uint(Q3P_MAX_STAGES));
	for (uint i = 0u; i < num_stages; i++)
	{
		uint o = base + 1u + i * uint(Q3P_STAGE_VEC4S);
		uvec4 info = floatBitsToUint(light_buffer.q3_stages[o]);
		uint flags = info.x >> 16;
		if (((info.y >> 8) & 3u) == 0u ||
			(flags & (Q3P_STAGE_LIGHTMAP | Q3P_STAGE_WHITE | Q3P_STAGE_ENV | Q3P_STAGE_NO_IMAGE)) != 0u)
			continue;

		vec4 m1 = light_buffer.q3_stages[o + 1u];     // a1 b1 c1 d1
		vec4 m12 = light_buffer.q3_stages[o + 2u];    // e1 f1 a2 b2
		vec4 m2 = light_buffer.q3_stages[o + 3u];     // c2 d2 e2 f2
		vec2 st = vec2(m1.x * tex_coord.x + m1.y * tex_coord.y + m12.x, m1.z * tex_coord.x + m1.w * tex_coord.y + m12.y);
		if ((flags & Q3P_STAGE_TURB) != 0u)
		{
			float amp = uintBitsToFloat(info.z);
			float now = uintBitsToFloat(info.w);
			st.x += sin(2.0 * M_PI * ((position.x + position.z) * (1.0 / 1024.0) + now)) * amp;
			st.y += sin(2.0 * M_PI * (position.y * (1.0 / 1024.0) + now)) * amp;
		}
		st = vec2(m12.z * st.x + m12.w * st.y + m2.z, m2.x * st.x + m2.y * st.y + m2.w);
		if ((flags & Q3P_STAGE_CLAMP) != 0u)
			st = clamp(st, vec2(0), vec2(1));
		tex_coord = st;
		return;
	}
}

bool pt_logic_masked(int primitiveID, int instanceID, int geometryIndex, uint instanceCustomIndex, vec2 bary)
{
	int model_index;
	uint prim_offset;
	get_model_index_and_prim_offset(instanceID, geometryIndex, model_index, prim_offset);

	uint prim = primitiveID + prim_offset;
	uint buffer_idx = instanceCustomIndex;

	Triangle triangle = load_and_transform_triangle(model_index, buffer_idx, prim);

	/* THE BURN AWAY (vkpt main.c d3_burn_instance): a dead Doom 3 monster's
	   skin is gone where its burn picture's alpha is under the edge level; at
	   or over it, its skin or the fire at the hole's edge (get_material). The
	   picture is laid as the skin is, read at its finest, as Doom 3's
	   alphaTest read it. */
	if (triangle.instance_index != ~0u)
	{
		const uint burn = instance_buffer.model_instances[triangle.instance_index].instance_pad0;
		if (burn != 0u)
		{
			const vec3 bw = vec3(1.0 - bary.x - bary.y, bary.x, bary.y);
			const vec2 burn_st = triangle.tex_coords * bw;
			const float edge = uintBitsToFloat(instance_buffer.model_instances[triangle.instance_index].instance_pad2);
			float level = global_textureLod(burn & 0xffffu, burn_st, 0).a;
			/* THE BLOODY MELT (bit 30; client doom3.c d3_melt): mixed toward
			   1 - the height over the floor it lies on, so it goes from the top
			   down (pt_d3_melt_height; get_material wets the edge) */
			if ((burn & 0x40000000u) != 0u)
			{
				const float z0 = instance_buffer.model_instances[triangle.instance_index].melt_z0;
				const float height = max(instance_buffer.model_instances[triangle.instance_index].melt_height, 1.0);
				const float z = (triangle.positions * bw).z;
				level = mix(level, 1.0 - clamp((z - z0) / height, 0.0, 1.0), clamp(global_ubo.pt_d3_melt_height, 0.0, 1.0));
			}
			if (level < edge)
				return false;
		}
	}

	MaterialInfo minfo = get_material_info(triangle.material_id);

	if (minfo.mask_texture == 0)
		return true;

	vec2 tex_coord = triangle.tex_coords * vec3(1.0 - bary.x - bary.y, bary.x, bary.y);

	perturb_tex_coord(triangle.material_id, triangle.texture_flags, global_ubo.time, tex_coord);
	q3_mask_coords(triangle.material_id, triangle.positions * vec3(1.0 - bary.x - bary.y, bary.x, bary.y), tex_coord);

	vec4 mask_value = global_textureLod(minfo.mask_texture, tex_coord, /* mip_level = */ 0);

	return mask_value.x >= 0.5;
}

/* pt_dlss_particle_layer 2: how far particle `particle_index` moved in the world since the
   previous frame (particle_t.motion), from the texel after its colour - transparency.c
   writes the two side by side. */
vec3 particle_motion(int particle_index)
{
	return texelFetch(particle_color_buffer, particle_index * 2 + 1).xyz;
}

vec4 pt_logic_particle(int primitiveID, vec2 bary, bool reflection_ray)
{
	const vec3 barycentric = vec3(1.0 - bary.x - bary.y, bary.x, bary.y);
	const vec2 uv = vec2(0.0, 0.0) * barycentric.x + vec2(1.0, 0.0) * barycentric.y + vec2(1.0, 1.0) * barycentric.z;

	const float factor = pow(clamp(1.0 - length(vec2(0.5) - uv) * 2.0, 0.0, 1.0), global_ubo.pt_particle_softness);

	if (factor > 0.0)
	{
		const int particle_index = primitiveID / 2;
		// two texels per particle: the colour, then its motion (particle_motion below)
		vec4 color = texelFetch(particle_color_buffer, particle_index * 2);

		// [Q2RTX] A particle that belongs to the other view contributes
		// nothing - the particle twin of the MATERIAL_FLAG_FX_* test in
		// pt_logic_explosion. transparency.c sets the sign bit of G for
		// first-person-only particles (RF_FIRST_PERSON_FX) and of B for
		// mirror-only ones (RF_REFLECTION_FX): your own plasma beam's sparkle
		// rings, one set on the beam down the barrel, one on its mirror twin.
		const bool first_person_only = (floatBitsToUint(color.g) & 0x80000000u) != 0u;
		const bool reflection_only   = (floatBitsToUint(color.b) & 0x80000000u) != 0u;
		if (reflection_ray ? first_person_only : reflection_only)
			return vec4(0);
		color.gb = abs(color.gb);

		/* CLAMPED, so an alpha ABOVE 1 means "solid disc with a soft rim".

		   `factor` is a radial falloff that only reaches 1 at the exact centre,
		   so a particle submitted at alpha 1 is a translucent blob rather than a
		   disc - right for smoke and sparks, useless for a debug marker you are
		   trying to SEE against a dark room. Submitting alpha 4 makes the
		   falloff saturate out to ~87% of the radius instead.

		   The clamp is what makes that safe: alpha_blend_premultiplied computes
		   bottom.rgb * (1 - top.a), so an unclamped alpha above 1 goes NEGATIVE
		   and subtracts light from whatever is behind it. Every ordinary
		   particle submits alpha <= 1, where this is exactly a no-op. */
		color.a = clamp(color.a * factor, 0.0, 1.0);
		color.rgb *= color.a;

		color.rgb *= global_ubo.prev_adapted_luminance * global_ubo.pt_particle_brightness;

		return color;
	}

	return vec4(0);
}

vec4 pt_logic_beam(int primitiveID, vec2 beam_fade_and_thickness, float hitT, float maxT)
{
	const float x = beam_fade_and_thickness.x;
	const float factor = pow(clamp(x, 0.0, 1.0), global_ubo.pt_beam_softness);

	if (factor > 0.0)
	{
		const int beam_index = primitiveID;
		vec4 color = texelFetch(beam_color_buffer, beam_index);

		color.a *= factor;
		color.rgb *= color.a;

		color.rgb *= global_ubo.prev_adapted_luminance * 20;

	    int texnum = global_ubo.current_frame_idx & (NUM_BLUE_NOISE_TEX - 1);
	    ivec2 texpos = ivec2(rt_LaunchID.xy) & ivec2(BLUE_NOISE_RES - 1);
	    float noise = texelFetch(TEX_BLUE_NOISE, ivec3(texpos, texnum), 0).r;
	    color.rgb *= noise * noise + 0.1;

	    float thickness = beam_fade_and_thickness.y;
	    if (thickness > 0)
	    {
	    	float ratio = clamp((maxT - hitT) / thickness, 0.0, 1.0);
	    	color.rgba *= ratio;
	    }

	    return color;
	}

	return vec4(0);
}

vec4 pt_logic_sprite(int primitiveID, vec2 bary)
{
	const vec3 barycentric = vec3(1.0 - bary.x - bary.y, bary.x, bary.y);
	
	vec2 uv;
	if((primitiveID & 1) == 0)
	   uv = vec2(0.0, 1.0) * barycentric.x + vec2(0.0, 0.0) * barycentric.y + vec2(1.0, 0.0) * barycentric.z;
	else
	   uv = vec2(1.0, 0.0) * barycentric.x + vec2(1.0, 1.0) * barycentric.y + vec2(0.0, 1.0) * barycentric.z;

	const int sprite_index = primitiveID / 2;

	// two texels a sprite (transparency.c TR_SPRITE_INFO_SIZE): texture, alpha,
	// tint, flags - then its corners' texture coordinates
	uvec4 info = texelFetch(sprite_texure_buffer, sprite_index * 2);

	// flags bit 2 (SPRITE_INFO_UV): each corner's own (s, t), 16-bit fixed
	// point (1/4096ths) - a Doom 3 muzzle flash's frame of its strip, a turned
	// plasma bolt; repeated past 0..1, or clamped with bit 3
	if ((info.w & 4u) != 0u)
	{
		uvec4 st = texelFetch(sprite_texure_buffer, sprite_index * 2 + 1);
		vec2 c[4];
		for (int k = 0; k < 4; k++)
			c[k] = vec2(float(int(st[k] << 16) >> 16), float(int(st[k]) >> 16)) * (1.0 / 4096.0);
		if ((primitiveID & 1) == 0)
			uv = c[0] * barycentric.x + c[1] * barycentric.y + c[2] * barycentric.z;
		else
			uv = c[2] * barycentric.x + c[3] * barycentric.y + c[0] * barycentric.z;
		uv = ((info.w & 8u) != 0u) ? clamp(uv, 0.0, 1.0) : fract(uv);
	}

	uint texture_index = info.x;
	float alpha = uintBitsToFloat(info.y);
	vec4 color = global_textureLod(texture_index, uv, 0);

	/* info.w bit 5 (SPRITE_INFO_GLOW): a Doom 3 added particle - fire, smoke
	   puffs (transparency.c EFFECT MATERIALS). Doom 3 added its picture times
	   its colour to the screen in the display's values: here the picture
	   (encoded back, as the hardware decoded it) times its colour (its
	   material's tint folded in) times its brightness (the alpha slot, its
	   material's emissive_factor), handed back with the alpha -2 for the
	   payload's display-space sum (RayPayloadEffects.d3_glow, pt_d3_glow),
	   clipped and made light once. Each added as light on its own, the pipe
	   fire was dim at 1 and bright smoke at 500 (Matt, 2026-11-30). */
	if ((info.w & 32u) != 0u)
	{
		vec3 tint = (info.z != 0u) ? vec3(float((info.z >> 24) & 0xffu), float((info.z >> 16) & 0xffu),
		                                  float((info.z >> 8) & 0xffu)) / 255.0 : vec3(1.0);
		vec3 shown = pow(clamp(color.rgb, vec3(0.0), vec3(1.0)), vec3(1.0 / 2.2)) * tint * max(alpha, 0.0);
		return vec4(shown, -2.0);
	}

	/* info.w bit 7 (SPRITE_INFO_STAIN, with FILTER): a melted Doom 3 monster's
	   blood pool on the floor (client doom3.c THE BLOODY MELT) - what is under
	   it multiplied toward its tint by its picture's alpha (bloodpool01_jim's
	   shape) times its own: a multiply on the surface's albedo, as a wound's */
	if ((info.w & 192u) == 192u)
	{
		vec3 stain = vec3(float((info.z >> 24) & 0xffu), float((info.z >> 16) & 0xffu),
		                  float((info.z >> 8) & 0xffu)) / 255.0;
		return vec4(mix(vec3(1.0), stain, clamp(color.a * alpha, 0.0, 1.0)), -1.25);   // on the floor only (pt_d3_wound_reach)
	}

	// info.z is a packed RGBA tint, written as 0xffffffff by ordinary sprites
	// and as the "rgba" key by a rerelease misc_flare. Zero means "no tint",
	// which only happens if something forgot to write it.
	if (info.z != 0u)
	{
		vec3 tint = vec3(float((info.z >> 24) & 0xffu),
		                 float((info.z >> 16) & 0xffu),
		                 float((info.z >>  8) & 0xffu)) / 255.0;
		color.rgb *= tint;
	}

	/* info.w bit 4 (SPRITE_INFO_COLOR): a Doom 3 blended particle - dust, smoke
	   not taken as gas - is a colour laid over the view at its alpha, not a
	   light. Below, every sprite is a glow at 2000 times the exposure, made
	   linear by its luminance (which keeps its display hue): mars_city1's
	   red-brown mc_blowdust (0.31 0.19 0.14) came out white puffs 13 times as
	   bright as the sky behind (2026-11-29; Doom 3 drew a brown haze darker
	   than the sky). Each channel to light, at the level the exposure shows
	   as that colour: the adapted luminance is its middle grey, 0.18. */
	if ((info.w & 16u) != 0u)
	{
		color.a *= alpha;
		color.rgb = pow(max(color.rgb, vec3(0.0)), vec3(2.2)) * color.a * (global_ubo.prev_adapted_luminance / 0.18);
		return color;
	}

	// info.w bit 1: a Quake III mark - a bullet hole or a scorch (client
	// q3weapons.c, RF_DECAL). Quake III blends them GL_ZERO
	// GL_ONE_MINUS_SRC_COLOR: what is under one is darkened by its brightness
	// and nothing is added, which is black over the surface at that coverage.
	// pt_decal_filter 1: as the game did it, what is under one times 1 - its
	// colour - in the display's values, as the game's blend was (a splat
	// black outside and cyan inside leaves the floor red) - handed back as a
	// multiply, the alpha -1 (update_payload_filter; primary_rays.rgen puts it
	// on the surface's albedo)
	if ((info.w & 2u) != 0u)
	{
		// info.w bit 6 (SPRITE_INFO_FILTER): a Doom 3 wound on a body (client
		// doom3.c WOUNDS: hurt02, GL_DST_COLOR GL_ZERO) - what is under it times
		// its picture, handed back as a multiply whatever pt_decal_filter says
		// (its old way would lay a black square over the skin)
		// (the alpha -1.25: only on the surface right behind it, pt_d3_wound_reach),
		// softened by pt_d3_wound_strength - stacked on a face they went black
		if ((info.w & 64u) != 0u)
		{
			const vec3 m = mix(vec3(1.0), clamp(color.rgb, vec3(0), vec3(1)), clamp(alpha, 0.0, 1.0));
			const float k = global_ubo.pt_d3_wound_strength;
			return vec4(k > 0.0 ? pow(max(m, vec3(1e-4)), vec3(k)) : vec3(1.0), -1.25);
		}
		if (global_ubo.pt_decal_filter != 0)
		{
			vec3 shown = pow(clamp(color.rgb, vec3(0), vec3(1)), vec3(1.0 / 2.2)) * clamp(alpha, 0.0, 1.0);
			return vec4(pow(vec3(1.0) - clamp(shown, vec3(0), vec3(1)), vec3(2.2)), -1.0);
		}
		return vec4(0.0, 0.0, 0.0, clamp(luminance(color.rgb) * alpha, 0.0, 1.0));
	}

	// info.w bit 0: the sprite is an additive corona - a rerelease misc_flare
	// image is greyscale with no alpha channel at all, so its brightness is
	// what decides how much of it covers the pixel.
	if ((info.w & 1u) != 0u)
		color.a = luminance(color.rgb);

	color.a *= alpha;
	float lum = luminance(color.rgb);
	if(lum > 0)
	{
		float lum2 = pow(lum, 2.2);
		color.rgb = color.rgb * (lum2 / lum) * color.a * alpha;

		color.rgb *= global_ubo.prev_adapted_luminance * 2000;
	}

	return color;
}

vec4 pt_logic_explosion(int primitiveID, int instanceID, uint instanceCustomIndex, vec3 worldRayDirection, vec2 bary, bool reflection_ray)
{
	// NOTE: The explosions use a different primitive addressing scheme from the other geometry.
	// This is because the other geometry lives in the geometry TLAS, and the explosions are in the effects TLAS,
	// which makes the instanceID values point to wrong entries in the tlas_instance_model_indices array.
	// So the buffer index is fixed, and the prim offset is stored in instanceCustomIndex here.
	const uint primitive_id = primitiveID + instanceCustomIndex;
	const uint buffer_idx = VERTEX_BUFFER_INSTANCED;
	const Triangle triangle = load_triangle(buffer_idx, primitive_id);

	// [Q2RTX] An effect that belongs to the other view contributes nothing.
	// The first-person muzzle flash is drawn at the VIEW muzzle, which is up at
	// eye level - in a mirror that reads as a flash coming out of your model's
	// face. Its world-space twin is drawn at the third-person gun and is the one
	// mirrors should see. See MATERIAL_FLAG_FX_* in constants.h.
	if (reflection_ray)
	{
		if ((triangle.material_id & MATERIAL_FLAG_FX_FIRST_PERSON) != 0)
			return vec4(0);
	}
	else
	{
		if ((triangle.material_id & MATERIAL_FLAG_FX_REFLECTION) != 0)
			return vec4(0);
	}

	const vec3 barycentric = vec3(1.0 - bary.x - bary.y, bary.x, bary.y);
	const vec2 tex_coord = triangle.tex_coords * barycentric;

	MaterialInfo minfo = get_material_info(triangle.material_id);
	vec4 emission = global_textureLod(minfo.base_texture, tex_coord, 0);

	if((triangle.material_id & MATERIAL_KIND_MASK) == MATERIAL_KIND_EXPLOSION)
	{
		const vec3 normal = triangle.normals * barycentric;
		emission.rgb = mix(emission.rgb, get_explosion_color(normal, worldRayDirection.xyz), triangle.alpha);
		emission.rgb *= global_ubo.pt_explosion_brightness;
	}

	emission.a *= triangle.alpha;
	emission.rgb *= emission.a;

	emission.rgb *= global_ubo.prev_adapted_luminance * 500;

	return emission;
}

// Adapted from: http://www.pbr-book.org/3ed-2018/Utilities/Mathematical_Routines.html#SolvingQuadraticEquations
bool solve_quadratic(in float a, in float b, in float c, out vec2 t)
{
	float discrim = b * b - 4 * a * c;
	if (discrim < 0) return false;
	float q;
	if (b < 0)
		q = -0.5 * (b - sqrt(discrim));
	else
		q = -0.5 * (b + sqrt(discrim));
	float t0 = q / a;
	float t1 = c / q;
	t = vec2(min(t0, t1), max(t0, t1));
	return true;
}

bool hit_cylinder(in vec3 o, in vec3 d, in float radius, out vec2 t)
{
	// Adapted from: http://www.pbr-book.org/3ed-2018/Shapes/Cylinders.html#IntersectionTests
	float a = dot(d.xy, d.xy);
	float b = 2 * dot(d.xy, o.xy);
	float c = dot(o.xy, o.xy) - radius * radius;

	return solve_quadratic(a, b, c, t);
}

bool hit_sphere(in vec3 o, in vec3 d, in float radius, out vec2 t)
{
	// Adapted from: http://www.pbr-book.org/3ed-2018/Shapes/Spheres.html#IntersectionTests
	float a = dot(d, d);
	float b = 2 * dot(d, o);
	float c = dot(o, o) - radius * radius;

	return solve_quadratic(a, b, c, t);
}

/*
  A lightning beam is a thin bolt that wanders inside a fatter cylinder rather
  than a straight tube. Two sine pairs at different rates give a rope that never
  visibly repeats, and scrolling them ALONG the bolt (rather than just phasing in
  place) is what reads as energy travelling down it.

  LIGHTNING_BOUNDS is how much wider than the bolt the test cylinder has to be to
  contain that wander - it must not exceed the AABB padding in transparency.c.
*/
#define LIGHTNING_BOUNDS   2.2
#define LIGHTNING_CORE     0.55
#define LIGHTNING_STEPS    12
// How fast the crackle travels. One knob for the whole effect - the per-octave
// rates below keep their ratios, which is what stops the pattern visibly
// repeating, so scale them together rather than editing them individually.
//
// Worth knowing what this buys, because the first two values here were far too
// slow to read as lightning. The octaves run at 4.1 / 6.1 / 9.0 rad/s BEFORE
// this multiplier - so at 1.0 the finest detail is a 1.4 Hz wallow, and even at
// 2.2 it was only 3.2 Hz. At 11.0 they land at roughly 7 / 11 / 16 Hz, which is
// where the eye stops tracking individual waves and just sees it crackle.
// (60 Hz display, so ~16 Hz is still well inside Nyquist - going much past
// ~25 Hz would start to strobe rather than flicker.)
#define LIGHTNING_SPEED    11.0

/*
  THREE octaves, not one. A single sine at high amplitude does not read as
  lightning - it reads as a rope or a snake, which is what the first attempt at
  this looked like. What sells it is a modest overall displacement carrying
  progressively finer, faster detail, so the eye sees crackle rather than a
  smooth curve.

  Amplitude is deliberately under half the beam radius: the retail beam wanders
  by about its own thickness, not several times it.
*/
vec2 lightning_offset(float z, float radius, float t)
{
	t *= LIGHTNING_SPEED;

	float s = z * 0.09;
	vec2 a = vec2(sin(s * 1.00 + t * 4.1), cos(s * 1.13 - t * 3.3));
	vec2 b = vec2(sin(s * 2.70 - t * 6.1), cos(s * 3.10 + t * 5.2));
	vec2 c = vec2(sin(s * 6.30 + t * 9.0), cos(s * 7.10 - t * 8.0));
	return (a * 0.55 + b * 0.30 + c * 0.15) * radius * 0.45;
}

bool pt_logic_beam_intersection(int beam_index,
	vec3 worldRayOrigin, vec3 worldRayDirection,
	float rayTmin, float rayTmax, out vec2 beam_fade_and_thickness, out float tShapeHit)
{
	beam_fade_and_thickness = vec2(0);
	tShapeHit = 0;

	const uvec4 beam_info[3] = { texelFetch(beam_info_buffer, beam_index * 3),
								 texelFetch(beam_info_buffer, beam_index * 3 + 1),
								 texelFetch(beam_info_buffer, beam_index * 3 + 2) };
	/* Transform from world space to "beam space" (really, object space),
	   where the beam starts at the origin and points towards +Z */
	const mat4 world_to_beam = mat4(unpackHalf4x16(beam_info[1].xy),
									unpackHalf4x16(beam_info[1].zw),
									unpackHalf4x16(beam_info[2].xy),
									uintBitsToFloat(beam_info[0]));
	// Negative radius is the "this is lightning" flag - see transparency.c.
	const float beam_radius_raw = uintBitsToFloat(beam_info[2].z);
	const bool  beam_lightning  = beam_radius_raw < 0.0;
	const float beam_radius     = abs(beam_radius_raw);
	const float beam_length     = uintBitsToFloat(beam_info[2].w);

	// the bolt wanders, so test against the volume it can wander in
	const float test_radius = beam_lightning ? beam_radius * LIGHTNING_BOUNDS
	                                         : beam_radius;

	// Ray origin, direction in "beam space"
	const vec3 o = (world_to_beam * vec4(worldRayOrigin, 1)).xyz;
	const vec3 d = (world_to_beam * vec4(worldRayDirection, 0)).xyz;

	vec2 t;
	if(!hit_cylinder(o, d, test_radius, t)) 
		return false;

	// The intersection Z values (ie "height on beam")
	vec2 hit_z = vec2(o.z) + vec2(d.z) * t;
	/* Check if we hit outside the cylinder bounds -
	   if so, see if we hit the "end spheres",
	   and update the hit location */
	bvec2 hit_below_0 = lessThan(hit_z, vec2(0));
	if(any(hit_below_0))
	{
		vec2 t_sphere;
		if(!hit_sphere(o, d, test_radius, t_sphere))
			return false;

		if(hit_below_0.x) t.x = max(t.x, t_sphere.x);
		if(hit_below_0.y) t.y = min(t.y, t_sphere.y);
	}

	bvec2 hit_above_end = greaterThan(hit_z, vec2(beam_length));
	if(any(hit_above_end))
	{
		vec2 t_sphere;
		if(!hit_sphere(o - vec3(0, 0, beam_length), d, test_radius, t_sphere))
			return false;

		if(hit_above_end.x) t.x = max(t.x, t_sphere.x);
		if(hit_above_end.y) t.y = min(t.y, t_sphere.y);
	}

	if((t.x >= rayTmax) || (t.y < rayTmin))
		return false;

	tShapeHit = t.x;
	if (tShapeHit < rayTmin)
	{
		tShapeHit = t.y;
		if (tShapeHit >= rayTmax)
			return false;
	}

	// Compute points on ray and beam center where they're closest to each other
	const vec3 perp_norm = normalize(vec3(d.y, -d.x, 0));
	const vec3 n2 = vec3(-perp_norm.y, perp_norm.x, 0);
	const float t1 = dot(-o, n2) / dot(d, n2);
	const vec3 n1 = cross(d, perp_norm);
	const float t2 = dot(o, n1) / n1.z;

	const vec3 c_ray = o + t1 * d; // Point on ray closest to beam center
	const vec3 c_beam = vec3(0, 0, t2); // Point on beam closest to ray

	/* Compute "distance" to beam center used for beam intensity.
	   Using the closest distance between the ray and the beam line segment
	   looks best when the beam is seen from the side;
	   Using the closest distance between the ray and the beam infinitely
	   extended looks looks best when looking at the beam "head on"
	   (ray parallel to beam) -
	   so mix between those two, based on the ray/beam angle.
	 */
	const float dist_side = distance(c_ray, vec3(0, 0, clamp(t2, 0, beam_length)));
	const float dist_head = distance(c_ray, c_beam);
	const float dist = mix(dist_side, dist_head, abs(d.z));

	float fade;
	float thickness = t.y - t.x;

	if (beam_lightning)
	{
		/* Measure to the DISPLACED centre line, which is what bends the beam.
		   c_ray CANNOT be reused for this: it is the point on the ray closest to
		   the STRAIGHT axis, which is not the point closest to a curve that has
		   been pushed sideways - using it made the bolt break up into sparse
		   speckle instead of a line. So walk the ray's span inside the cylinder
		   and keep the closest approach to the curve. */
		const float core = beam_radius * LIGHTNING_CORE;
		const float t_lo = max(t.x, rayTmin);
		const float t_hi = min(t.y, rayTmax);

		float closest = 1e9;
		for (int si = 0; si < LIGHTNING_STEPS; si++)
		{
			const float f = (float(si) + 0.5) / float(LIGHTNING_STEPS);
			const vec3 p = o + d * mix(t_lo, t_hi, f);
			const float z = clamp(p.z, 0, beam_length);
			const vec2 off = lightning_offset(z, beam_radius, global_ubo.time);
			closest = min(closest, distance(p, vec3(off, z)));
		}

		fade = 1.0 - closest / core;

		// depth fade should behave like the thin bolt, not the wide test volume
		thickness = 2 * core;
	}
	else
	{
		fade = 1.0 - dist / beam_radius;
		fade *= clamp(thickness / (2 * beam_radius), 0, 1);
	}

	beam_fade_and_thickness = vec2(fade, thickness);
	return true;
}
