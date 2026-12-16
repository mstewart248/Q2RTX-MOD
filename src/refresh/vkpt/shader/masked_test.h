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

/* THE CUT-OUT TEST, ON ITS OWN (2026-12-05).

   pt_logic_masked - is this hit on an alpha-tested surface solid or a hole -
   and the two helpers it needs, moved out of path_tracer_hit_shaders.h so a
   shader that is not a path tracer pass can run the SAME test. That header
   declares the particle/beam/sprite buffers on set 0, which the fog passes'
   layouts do not have. This one declares nothing: it needs constants.h,
   utils.glsl (perturb_tex_coord), global_ubo.h, vertex_buffer.h and
   global_textures.h included first.

   First user outside the path tracer: the fog's light ray (fog_medium.glsl
   fog_light_blocked, pt_fog_masked). Matt, Doom 3 admin: a light under a floor
   grate (textures/base_floor/sflgratetrans1, alphaTest 0.5) lit the panels
   above through the holes, but no fog came up through them - the fog's ray
   was forced opaque and took the grate for a solid sheet. */

#ifndef MASKED_TEST_H
#define MASKED_TEST_H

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

		/* HOLES IN A SKIN SUIT (vkpt main.c d3_holes_instance; client doom3.c):
		   a capsule round each wound on the bones under the suit, out along
		   their face - inside one, the suit is not there. Every ray that meets
		   the suit asks this, so light comes through the holes as the eye
		   sees through them. */
		const uint hole_count = min(instance_buffer.model_instances[triangle.instance_index].d3_hole_count,
		                            uint(D3_HOLES_PER_INSTANCE));
		if (hole_count != 0u)
		{
			const uint first = instance_buffer.model_instances[triangle.instance_index].d3_hole_first;
			const vec3 p = triangle.positions * vec3(1.0 - bary.x - bary.y, bary.x, bary.y);
			for (uint h = 0u; h < hole_count; h++)
			{
				const uint o = (first + h) * uint(D3_HOLE_FLOATS);
				if (o + 7u >= uint(MAX_D3_HOLES * D3_HOLE_FLOATS))
					break;
				const vec3 a = vec3(instance_buffer.d3_holes[o], instance_buffer.d3_holes[o + 1u], instance_buffer.d3_holes[o + 2u]);
				const float r = instance_buffer.d3_holes[o + 3u];
				const vec3 d = vec3(instance_buffer.d3_holes[o + 4u], instance_buffer.d3_holes[o + 5u], instance_buffer.d3_holes[o + 6u]);
				const float dd = dot(d, d);
				const float t = dd > 0.0 ? clamp(dot(p - a, d) / dd, 0.0, 1.0) : 0.0;
				const vec3 q = p - (a + d * t);
				if (dot(q, q) < r * r)
					return false;
			}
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

#endif // MASKED_TEST_H
