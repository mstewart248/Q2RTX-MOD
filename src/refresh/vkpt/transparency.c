/*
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


#include <assert.h>
#include "shared/shared.h"
#include "system/system.h"	// Sys_Milliseconds: cl_q3_debug's once a second
#include "vkpt.h"
#include "material.h"	// EFFECT MATERIALS
#include "vk_util.h"
#include "color.h"
#include "conversion.h"


#define TR_PARTICLE_MAX_NUM    MAX_PARTICLES
#define TR_BEAM_MAX_NUM        MAX_ENTITIES
#define TR_SPRITE_MAX_NUM      MAX_ENTITIES
#define TR_VERTEX_MAX_NUM      ((TR_PARTICLE_MAX_NUM + TR_SPRITE_MAX_NUM) * 4)
#define TR_INDEX_MAX_NUM       ((TR_PARTICLE_MAX_NUM + TR_SPRITE_MAX_NUM) * 6)
#define TR_BEAM_AABB_SIZE      sizeof(VkAabbPositionsKHR)
#define TR_POSITION_SIZE       (3 * sizeof(float))
#define TR_COLOR_SIZE          (4 * sizeof(float))
// A particle's two RGBA32F texels: its colour, then its motion since the previous frame
// (particle_t.motion, xyz) for pt_dlss_particle_layer 2 - see particle_motion() in
// path_tracer_hit_shaders.h. Interleaved rather than a stream of its own so that D3D12,
// which sizes this view from vkpt_transparency_capacity, needs nothing new.
#define TR_PARTICLE_DATA_SIZE  (2 * TR_COLOR_SIZE)
#define TR_BEAM_INTERSECT_SIZE (12 * sizeof(float))
// texture index, alpha, packed RGBA tint, flags - then (2026-11-28, two texels
// a sprite) the four corners' texture coordinates, read only under
// SPRITE_INFO_UV. The tint is what lets a rerelease misc_flare colour its
// corona; ordinary sprites write white.
#define TR_SPRITE_INFO_SIZE    (8 * sizeof(float))

// sprite_info[3] flags, read by pt_logic_sprite()
#define SPRITE_INFO_ADDITIVE   1
#define SPRITE_INFO_DARKEN     2    // a Quake III mark: darkens by its brightness
#define SPRITE_INFO_UV         4    // sprite_info[4..7]: each corner's (s, t), SPRITE_UV_SCALE fixed point, repeated
#define SPRITE_INFO_UV_CLAMP   8    // ... clamped instead
#define SPRITE_INFO_COLOR      16   // r_quad_t R_QUAD_COLOR: a colour over the view, not a light (pt_logic_sprite)
#define SPRITE_INFO_GLOW       32   // r_quad_t R_QUAD_FX: added as Doom 3 added it, at the exposure; alpha = brightness (EFFECT MATERIALS)
#define SPRITE_INFO_FILTER     64   // r_quad_t R_QUAD_FILTER (with SPRITE_INFO_DARKEN): what is under it times its picture (a Doom 3 wound)
#define SPRITE_INFO_STAIN      128  // r_quad_t R_QUAD_STAIN (with FILTER): what is under it toward its tint by its picture's alpha (a melted monster's blood pool)
#define SPRITE_UV_SCALE        4096.0f  // 16 bits signed: +-8, in 1/4096ths


struct
{
	size_t vertex_position_host_offset;
	size_t beam_aabb_host_offset;
	size_t particle_color_host_offset;
	size_t beam_color_host_offset;
	size_t sprite_info_host_offset;
	size_t current_upload_size;

	size_t beam_intersect_host_offset;

	size_t sprite_vertex_device_offset;

	size_t host_buffer_size;
	size_t host_frame_size;
	unsigned int particle_num;
	unsigned int beam_num;
	unsigned int sprite_num;
	unsigned int host_frame_index;
	unsigned int host_buffered_frame_num;
	char* mapped_host_buffer;
	char* host_buffer_shadow;
	BufferResource_t vertex_buffer;
	BufferResource_t index_buffer;
	BufferResource_t beam_aabb_buffer;
	BufferResource_t particle_color_buffer;
	BufferResource_t beam_color_buffer;
	BufferResource_t sprite_info_buffer;
	BufferResource_t beam_intersect_buffer;
	VkBufferView particle_color_buffer_view;
	VkBufferView beam_color_buffer_view;
	VkBufferView sprite_info_buffer_view;
	VkBufferView beam_intersect_buffer_view;
	VkBuffer host_buffer;
	VkDeviceMemory host_buffer_memory;
	VkBufferMemoryBarrier transfer_barriers[6];
} transparency;

typedef struct {
	float* view_matrix;
	particle_t* particles;
	int particle_num;
} ParticleData;

// initialization
static void create_buffers(void);
static bool allocate_and_bind_memory_to_buffers(void);
static void create_buffer_views(void);
static void fill_index_buffer(void);
void threaded_particles();

// update
static void write_particle_geometry(const float* view_matrix, const particle_t* particles, int particle_num);
static void write_beam_geometry(const entity_t* entities, int entity_num);
static void write_sprite_geometry(const float* view_matrix, const entity_t* entities, int entity_num);
static uint32_t count_quads(void);
static bool quad_drawable(const r_quad_t* q);
static void effect_pick_remember(void);
static pbr_material_t* quad_effect_material(const r_quad_t* q);
static void effect_image_stats(const image_t* image, vec3_t mean, float* cover);
static void upload_geometry(VkCommandBuffer command_buffer);

cvar_t* cvar_pt_particle_size = NULL;
cvar_t* cvar_pt_beam_width = NULL;
cvar_t* cvar_pt_beam_lights = NULL;
static cvar_t* cvar_pt_spark_lights = NULL;
static cvar_t* cvar_pt_spark_lights_max = NULL;
static cvar_t* cvar_pt_fx_light_inside = NULL;
static cvar_t* cvar_pt_fog_froxel_map_beams = NULL;
extern cvar_t* cvar_pt_enable_particles;
extern cvar_t* cvar_pt_particle_emissive;
extern cvar_t* cvar_pt_projection;
float particle_size;
vec3_t view_y;
vec3_t view_origin;
float* thisViewMatrix;
SDL_mutex* mutex;

void cast_u32_to_f32_color(int color_index, const color_t* pcolor, float* color_f32, float hdr_factor)
{
	color_t color;
	if (color_index < 0)
		color.u32 = pcolor->u32;
	else
		color.u32 = d_8to24table[color_index & 0xff];

	for (int i = 0; i < 3; i++)
		color_f32[i] = hdr_factor * decode_srgb(color.u8[i]);
}

// vkpt_init_frontend: vkpt_build_beam_lights reads them in the frame's CPU half
void vkpt_transparency_init_cvars(void)
{
	cvar_pt_particle_size = Cvar_Get("pt_particle_size", "0.5", 0);
	cvar_pt_beam_width = Cvar_Get("pt_beam_width", "1.0", 0);
	cvar_pt_beam_lights = Cvar_Get("pt_beam_lights", "1.0", 0);
	// EMISSIVE SPARKS (vkpt_build_quad_lights): how bright a spark's light is,
	// against the eye's exposure as pt_beam_lights is; 0 = none. Live.
	cvar_pt_spark_lights = Cvar_Get("pt_spark_lights", "1.0", 0);
	// the most spark triangles that light a frame (4 a spark: both faces)
	cvar_pt_spark_lights_max = Cvar_Get("pt_spark_lights_max", "1024", 0);
	// how much an effect's light (a fire puff's ball, build_effect_lights)
	// lights what is inside it - the lost soul's face sits in its fire's: 1 =
	// the fire round it at the light's own colour, 0.5 = half that; 0 = the
	// card-sized ball lighting nothing inside, as before 12-07. Live.
	cvar_pt_fx_light_inside = Cvar_Get("pt_fx_light_inside", "0.5", 0);
	// 1 = a map's lasers light the fog on the froxel grid's long history (see
	// vkpt_build_beam_lights); 0 = every beam on the short one, as before 11-14
	cvar_pt_fog_froxel_map_beams = Cvar_Get("pt_fog_froxel_map_beams", "1", 0);
}

/* THE CPU HALF, shared with the D3D12 backend (d3d12/frontend.c): the sizes,
   the frame's geometry written into host_buffer_shadow by
   vkpt_transparency_prepare, its layout (vkpt_transparency_frame) and the
   quads' index pattern. Each backend copies the shadow to its own buffers. */
static void transparency_cpu_sizes(void)
{
	const size_t particle_vertex_position_max_size = TR_VERTEX_MAX_NUM * TR_POSITION_SIZE;
	const size_t particle_color_size = TR_PARTICLE_MAX_NUM * TR_PARTICLE_DATA_SIZE;
	const size_t particle_data_size = particle_vertex_position_max_size + particle_color_size;

	const size_t beam_aabb_max_size = TR_BEAM_MAX_NUM * TR_BEAM_AABB_SIZE;
	const size_t beam_color_size = TR_BEAM_MAX_NUM * TR_COLOR_SIZE;
	const size_t beam_intersect_size = TR_BEAM_MAX_NUM * TR_BEAM_INTERSECT_SIZE;
	const size_t beam_data_size = beam_aabb_max_size + beam_color_size + beam_intersect_size;

	const size_t sprite_vertex_position_max_size = TR_SPRITE_MAX_NUM * TR_POSITION_SIZE;
	const size_t sprite_info_size = TR_SPRITE_MAX_NUM * TR_SPRITE_INFO_SIZE;
	const size_t sprite_data_size = sprite_vertex_position_max_size + sprite_info_size;
	
	transparency.host_buffered_frame_num = MAX_FRAMES_IN_FLIGHT;
	transparency.host_frame_size = particle_data_size + beam_data_size + sprite_data_size;
	transparency.host_buffer_size = transparency.host_buffered_frame_num * transparency.host_frame_size;
}

bool vkpt_transparency_cpu_init(void)
{
	if (!transparency.host_buffer_shadow)
	{
		transparency_cpu_sizes();
		transparency.host_buffer_shadow = Z_Mallocz(transparency.host_frame_size);
	}
	return true;
}

void vkpt_transparency_cpu_shutdown(void)
{
	if (transparency.host_buffer_shadow)
	{
		Z_Free(transparency.host_buffer_shadow);
		transparency.host_buffer_shadow = NULL;
	}
}

size_t vkpt_transparency_frame_capacity(void)
{
	return transparency.host_frame_size;
}

size_t vkpt_transparency_capacity(int stream)
{
	switch (stream)
	{
	case VKPT_TR_VERTICES:        return TR_VERTEX_MAX_NUM * TR_POSITION_SIZE;
	case VKPT_TR_BEAM_AABBS:      return TR_BEAM_MAX_NUM * TR_BEAM_AABB_SIZE;
	case VKPT_TR_PARTICLE_COLORS: return TR_PARTICLE_MAX_NUM * TR_PARTICLE_DATA_SIZE;
	case VKPT_TR_BEAM_COLORS:     return TR_BEAM_MAX_NUM * TR_COLOR_SIZE;
	case VKPT_TR_SPRITE_INFOS:    return TR_SPRITE_MAX_NUM * TR_SPRITE_INFO_SIZE;
	case VKPT_TR_BEAM_INTERSECT:  return TR_BEAM_MAX_NUM * TR_BEAM_INTERSECT_SIZE;
	case VKPT_TR_INDICES:         return TR_INDEX_MAX_NUM * sizeof(uint16_t);
	default:                      return 0;
	}
}

void vkpt_transparency_fill_indices(uint16_t* indices)
{
	for (size_t i = 0; i < TR_INDEX_MAX_NUM / 6; i++)
	{
		uint16_t* quad = indices + i * 6;

		const uint16_t base_vertex = i * 4;
		quad[0] = base_vertex + 0;
		quad[1] = base_vertex + 1;
		quad[2] = base_vertex + 2;
		quad[3] = base_vertex + 2;
		quad[4] = base_vertex + 3;
		quad[5] = base_vertex + 0;
	}
}

void vkpt_transparency_frame(vkpt_transparency_frame_t* f)
{
	memset(f, 0, sizeof(*f));
	f->data = transparency.host_buffer_shadow;
	f->particle_num = transparency.particle_num;
	f->beam_num = transparency.beam_num;
	f->sprite_num = transparency.sprite_num;
	f->sprite_vertex_offset = transparency.sprite_vertex_device_offset;
	f->offset[VKPT_TR_VERTICES]        = transparency.vertex_position_host_offset;
	f->size[VKPT_TR_VERTICES]          = (transparency.particle_num + transparency.sprite_num) * 4 * TR_POSITION_SIZE;
	f->offset[VKPT_TR_BEAM_AABBS]      = transparency.beam_aabb_host_offset;
	f->size[VKPT_TR_BEAM_AABBS]        = transparency.beam_num * TR_BEAM_AABB_SIZE;
	f->offset[VKPT_TR_PARTICLE_COLORS] = transparency.particle_color_host_offset;
	f->size[VKPT_TR_PARTICLE_COLORS]   = transparency.particle_num * TR_PARTICLE_DATA_SIZE;
	f->offset[VKPT_TR_BEAM_COLORS]     = transparency.beam_color_host_offset;
	f->size[VKPT_TR_BEAM_COLORS]       = transparency.beam_num * TR_COLOR_SIZE;
	f->offset[VKPT_TR_SPRITE_INFOS]    = transparency.sprite_info_host_offset;
	f->size[VKPT_TR_SPRITE_INFOS]      = transparency.sprite_num * TR_SPRITE_INFO_SIZE;
	f->offset[VKPT_TR_BEAM_INTERSECT]  = transparency.beam_intersect_host_offset;
	f->size[VKPT_TR_BEAM_INTERSECT]    = transparency.beam_num * TR_BEAM_INTERSECT_SIZE;
	f->upload_size = transparency.beam_intersect_host_offset + transparency.beam_num * TR_BEAM_INTERSECT_SIZE;
}

bool initialize_transparency()
{
	vkpt_transparency_init_cvars();

	memset(&transparency, 0, sizeof(transparency));
	transparency_cpu_sizes();

	create_buffers();

	if (allocate_and_bind_memory_to_buffers() != VK_TRUE)
		return false;

	create_buffer_views();
	fill_index_buffer();

	return true;
}

void destroy_transparency()
{
	vkDestroyBufferView(qvk.device, transparency.particle_color_buffer_view, NULL);
	vkDestroyBufferView(qvk.device, transparency.beam_color_buffer_view, NULL);
	vkDestroyBufferView(qvk.device, transparency.sprite_info_buffer_view, NULL);
	vkDestroyBufferView(qvk.device, transparency.beam_intersect_buffer_view, NULL);
	buffer_destroy(&transparency.vertex_buffer);
	buffer_destroy(&transparency.index_buffer);
	buffer_destroy(&transparency.beam_aabb_buffer);
	buffer_destroy(&transparency.particle_color_buffer);
	buffer_destroy(&transparency.beam_color_buffer);
	buffer_destroy(&transparency.sprite_info_buffer);
	buffer_destroy(&transparency.beam_intersect_buffer);

	vkDestroyBuffer(qvk.device, transparency.host_buffer, NULL);
	vkFreeMemory(qvk.device, transparency.host_buffer_memory, NULL);

	vkpt_transparency_cpu_shutdown();
}

void update_transparency(VkCommandBuffer command_buffer, const float* view_matrix,
	const particle_t* particles, int particle_num, const entity_t* entities, int entity_num)
{
	if (vkpt_transparency_prepare(view_matrix, particles, particle_num, entities, entity_num))
		upload_geometry(command_buffer);
}

bool vkpt_transparency_prepare(const float* view_matrix,
	const particle_t* particles, int particle_num, const entity_t* entities, int entity_num)
{
	transparency.host_frame_index = (transparency.host_frame_index + 1) % transparency.host_buffered_frame_num;
	particle_num = min(particle_num, TR_PARTICLE_MAX_NUM);

	uint32_t beam_num = 0;
	uint32_t sprite_num = 0;
	for (int i = 0; i < entity_num; i++)
	{
		if (entities[i].flags & RF_BEAM)
		{
			// write_beam_geometry skips zero-width beams as well
			if(entities[i].frame > 0)
				++beam_num;
		}
		else if (entities[i].flags & RF_FLARE)
		{
			// rerelease misc_flare - drawn as a sprite quad with no model
			++sprite_num;
		}
		else if ((entities[i].model & 0x80000000) == 0)
		{
			const model_t* model = MOD_ForHandle(entities[i].model);
			if (model && model->type == MOD_SPRITE)
				++sprite_num;
		}
	}
	// the refdef's own quads (r_quad_t: Doom 3's particles and decals), as
	// write_quad_geometry takes them
	sprite_num += count_quads();
	// the effect under the crosshair, for 'mat' (A FLASH UNDER THE CROSSHAIR)
	effect_pick_remember();
	beam_num = min(beam_num, TR_BEAM_MAX_NUM);
	sprite_num = min(sprite_num, TR_SPRITE_MAX_NUM);

	// cl_q3_debug 1 (client q3weapons.c): what reached the renderer, once a
	// second - Matt's Quake III plasma ball and marks drew nothing (11-18), and
	// this says whether their RF_FLARE entities get here, with which image
	{
		static cvar_t* q3_debug;
		static unsigned last_print;
		if (!q3_debug)
			q3_debug = Cvar_Get("cl_q3_debug", "0", 0);
		unsigned now = Sys_Milliseconds();
		if (q3_debug->integer && now - last_print >= 1000)
		{
			int flares = 0, decals = 0, first = -1;
			for (int i = 0; i < entity_num; i++)
			{
				if (!(entities[i].flags & RF_FLARE) || (entities[i].flags & RF_BEAM))
					continue;
				if (entities[i].flags & RF_DECAL)
					decals++;
				else
					flares++;
				if (first < 0)
					first = i;
			}
			last_print = now;
			Com_Printf("renderer: %d entities, %u sprites (%d flares, %d decals), %d particles, %u beams\n",
				entity_num, sprite_num, flares, decals, particle_num, beam_num);
			if (first >= 0)
			{
				const entity_t* e = &entities[first];
				const image_t* image = IMG_ForHandle(e->frame);
				Com_Printf("  first: image %d '%s' %dx%d, scale %.2f, alpha %.2f, rgba %08x, skinnum %d, at %.0f %.0f %.0f\n",
					e->frame, image->name, image->width, image->height, e->scale, e->alpha, e->rgba.u32,
					e->skinnum, e->origin[0], e->origin[1], e->origin[2]);
			}
		}
	}

	transparency.beam_num = beam_num;
	transparency.particle_num = particle_num;
	transparency.sprite_num = sprite_num;
	// profiler_log's facts of this frame (profiler.c PROFILER_LOG)
	vkpt_profiler_note_transparency((uint32_t)particle_num, sprite_num, beam_num);

	const size_t particle_vertices_size = particle_num * (4 * TR_POSITION_SIZE);
	const size_t sprite_vertices_size = sprite_num * (4 * TR_POSITION_SIZE);

	transparency.vertex_position_host_offset = 0;
	transparency.particle_color_host_offset = transparency.vertex_position_host_offset + particle_vertices_size + sprite_vertices_size;
	transparency.sprite_info_host_offset = transparency.particle_color_host_offset + particle_num * TR_PARTICLE_DATA_SIZE;
	transparency.beam_aabb_host_offset = transparency.sprite_info_host_offset + sprite_num * TR_SPRITE_INFO_SIZE;
	transparency.beam_color_host_offset = transparency.beam_aabb_host_offset + beam_num * TR_BEAM_AABB_SIZE;
	transparency.beam_intersect_host_offset = transparency.beam_color_host_offset + beam_num * TR_COLOR_SIZE;
	transparency.current_upload_size = transparency.beam_intersect_host_offset + beam_num * TR_BEAM_INTERSECT_SIZE;
	transparency.sprite_vertex_device_offset = particle_num * 4 * TR_POSITION_SIZE;

	if (particle_num > 0 || beam_num > 0 || sprite_num > 0)
	{
		
		//if (particle_num > 10000) {
		//	ParticleData* data = malloc(sizeof(ParticleData));

		//	data->view_matrix = view_matrix;
		//	data->particles = particles;
		//	data->particle_num = particle_num;
		//	write_particle_geometry_threaded(data);
		//}
		//else {
		//	write_particle_geometry(view_matrix, particles, particle_num);
		//}
		write_particle_geometry(view_matrix, particles, particle_num);
		write_beam_geometry(entities, entity_num);
		write_sprite_geometry(view_matrix, entities, entity_num);
		return true;
	}
	return false;
}

void vkpt_get_transparency_buffers(
	vkpt_transparency_t ttype,
	BufferResource_t** vertex_buffer,
	uint64_t* vertex_offset,
	BufferResource_t** index_buffer,
	uint64_t* index_offset,
	uint32_t* num_vertices,
	uint32_t* num_indices)
{
	*vertex_buffer = &transparency.vertex_buffer;
	*index_buffer = &transparency.index_buffer;
	*index_offset = 0;

	switch (ttype)
	{
	case VKPT_TRANSPARENCY_PARTICLES:
		*vertex_offset = 0;
		*num_vertices = transparency.particle_num * 4;
		*num_indices = transparency.particle_num * 6;
		return;

	case VKPT_TRANSPARENCY_SPRITES:
		*vertex_offset = transparency.sprite_vertex_device_offset;
		*num_vertices = transparency.sprite_num * 4;
		*num_indices = transparency.sprite_num * 6;
		return;

	default:
		*vertex_offset = transparency.sprite_vertex_device_offset;
		*num_vertices = 0;
		*num_indices = 0;
		return;
	}
}

void vkpt_get_beam_aabb_buffer(
	BufferResource_t** aabb_buffer,
	uint64_t* aabb_offset,
	uint32_t* num_aabbs)
{
	*aabb_buffer = &transparency.beam_aabb_buffer;
	*aabb_offset = 0;
	*num_aabbs = transparency.beam_num;
}

VkBufferView get_transparency_particle_color_buffer_view()
{
	return transparency.particle_color_buffer_view;
}

VkBufferView get_transparency_beam_color_buffer_view()
{
	return transparency.beam_color_buffer_view;
}

VkBufferView get_transparency_sprite_info_buffer_view()
{
	return transparency.sprite_info_buffer_view;
}

VkBufferView get_transparency_beam_intersect_buffer_view()
{
	return transparency.beam_intersect_buffer_view;
}

void get_transparency_counts(int* particle_num, int* beam_num, int* sprite_num)
{
	*particle_num = transparency.particle_num;
	*beam_num = transparency.beam_num;
	*sprite_num = transparency.sprite_num;
}

static void write_particle_geometry(const float* view_matrix, const particle_t* particles, int particle_num)
{
	const float particle_size = cvar_pt_particle_size->value;

	const vec3_t view_y = { view_matrix[1], view_matrix[5], view_matrix[9] };

	// TODO: remove vkpt_refdef.fd, it's better to calculate it from the view matrix
	const vec3_t view_origin = { vkpt_refdef.fd->vieworg[0], vkpt_refdef.fd->vieworg[1], vkpt_refdef.fd->vieworg[2] };

	// TODO: use better alignment?
	vec3_t* vertex_positions = (vec3_t*)(transparency.host_buffer_shadow + transparency.vertex_position_host_offset);
	float* particle_colors = (float*)(transparency.host_buffer_shadow + transparency.particle_color_host_offset);

	for (int i = 0; i < particle_num; i++)
	{
		const particle_t* particle = particles + i;

		cast_u32_to_f32_color(particle->color, &particle->rgba, particle_colors, particle->brightness);
		particle_colors[3] = particle->alpha;

		// Which view the particle belongs to, carried in the SIGN BITS of G
		// (first person only) and B (mirrors only). The colour channels are
		// never negative, so the bits are free, and a sign bit survives the
		// RGBA32F texel buffer even on a channel that is exactly 0 - both
		// backends' views are R32G32B32A32 float. pt_logic_particle strips
		// them again.
		if (particle->flags & (RF_FIRST_PERSON_FX | RF_REFLECTION_FX))
		{
			uint32_t bits;
			if (particle->flags & RF_FIRST_PERSON_FX)
			{
				memcpy(&bits, &particle_colors[1], sizeof(bits));
				bits |= 0x80000000u;
				memcpy(&particle_colors[1], &bits, sizeof(bits));
			}
			if (particle->flags & RF_REFLECTION_FX)
			{
				memcpy(&bits, &particle_colors[2], sizeof(bits));
				bits |= 0x80000000u;
				memcpy(&particle_colors[2], &bits, sizeof(bits));
			}
		}

		// the second texel: the world-space distance it moved since the previous frame
		// (pt_dlss_particle_layer 2), 0 for a particle that holds still
		VectorCopy(particle->motion, &particle_colors[4]);
		particle_colors[7] = 0.f;

		particle_colors = particle_colors + 8;

		vec3_t origin;
		VectorCopy(particle->origin, origin);

		vec3_t z_axis;
		VectorSubtract(view_origin, origin, z_axis);
		VectorNormalize(z_axis);

		vec3_t x_axis;
		vec3_t y_axis;
		CrossProduct(z_axis, view_y, x_axis);
		CrossProduct(x_axis, z_axis, y_axis);

		const float size_factor = pow(particle->alpha, 0.05f);
		if (particle->radius == 0.f)
		{
			VectorScale(y_axis, particle_size * size_factor, y_axis);
			VectorScale(x_axis, particle_size * size_factor, x_axis);
		}
		else
		{
			VectorScale(y_axis, particle->radius, y_axis);
			VectorScale(x_axis, particle->radius, x_axis);
		}

		vec3_t temp;
		VectorSubtract(origin, x_axis, temp);
		VectorAdd(temp, y_axis, vertex_positions[0]);

		VectorAdd(origin, x_axis, temp);
		VectorAdd(temp, y_axis, vertex_positions[1]);

		VectorAdd(origin, x_axis, temp);
		VectorSubtract(temp, y_axis, vertex_positions[2]);

		VectorSubtract(origin, x_axis, temp);
		VectorSubtract(temp, y_axis, vertex_positions[3]);

		vertex_positions += 4;
	}
}

static void write_beam_geometry(const entity_t* entities, int entity_num)
{
	const float hdr_factor = cvar_pt_particle_emissive->value;

	if (transparency.beam_num == 0)
		return;

	const size_t beam_aabb_offset = transparency.beam_aabb_host_offset;

	// TODO: use better alignment?
	VkAabbPositionsKHR* aabb_positions = (VkAabbPositionsKHR*)(transparency.host_buffer_shadow + beam_aabb_offset);
	uint32_t* beam_infos = (uint32_t*)(transparency.host_buffer_shadow + transparency.beam_intersect_host_offset);
	float* beam_colors = (float*)(transparency.host_buffer_shadow + transparency.beam_color_host_offset);

	for (int i = 0; i < entity_num; i++)
	{
		if ((entities[i].flags & RF_BEAM) == 0)
			continue;

		const entity_t* beam = entities + i;

		// Adjust beam width. Default "narrow" beams have a width of 4, "fat" beams have 16.
		if (beam->frame == 0)
			continue;
		const float beam_radius = cvar_pt_beam_width->value * beam->frame * 0.5;

		/* [rerelease] RF_BEAM | RF_GLOW is their RF_BEAM_LIGHTNING: draw a
		   lightning bolt rather than a straight laser. The beam info block below
		   is exactly three uvec4 with no field to spare, and a radius is never
		   legitimately negative - so the sign bit carries the flag and the
		   shader takes abs(). A bolt wanders inside its cylinder, so the bolt
		   itself stays thin while the volume it may wander in grows; see
		   LIGHTNING_BOUNDS in path_tracer_hit_shaders.h. */
		const bool beam_is_lightning = (beam->flags & RF_GLOW) != 0;
		const float beam_aabb_radius = beam_is_lightning ? beam_radius * 2.5f : beam_radius;

		cast_u32_to_f32_color(beam->skinnum, &beam->rgba, beam_colors, hdr_factor);
		beam_colors[3] = beam->alpha;
		beam_colors += 4;

		vec3_t begin;
		vec3_t end;
		VectorCopy(beam->oldorigin, begin);
		VectorCopy(beam->origin, end);

		// Compute AABB for beam beam
		vec3_t beam_aabb_min;
		vec3_t beam_aabb_max;
		for (int i = 0; i < 3; i++) {
			if(begin[i] < end[i]) {
				beam_aabb_min[i] = begin[i];
				beam_aabb_max[i] = end[i];
			} else {
				beam_aabb_min[i] = end[i];
				beam_aabb_max[i] = begin[i];
			}
			// must cover the wander, or the bolt is clipped at the box edge
			beam_aabb_min[i] -= beam_aabb_radius; // bit of an overestimation for 'tilted' beams
			beam_aabb_max[i] += beam_aabb_radius;
		}
		aabb_positions->minX = beam_aabb_min[0];
		aabb_positions->minY = beam_aabb_min[1];
		aabb_positions->minZ = beam_aabb_min[2];
		aabb_positions->maxX = beam_aabb_max[0];
		aabb_positions->maxY = beam_aabb_max[1];
		aabb_positions->maxZ = beam_aabb_max[2];
		++aabb_positions;

		vec3_t to_end;
		VectorSubtract(end, begin, to_end);

		vec3_t norm_dir;
		VectorCopy(to_end, norm_dir);
		VectorNormalize(norm_dir);

		// Compute a transform from a beam at origin, pointing towards +Z, to actual beam origin/direction
		vec3_t beam_coordsys_x, beam_coordsys_y;
		MakeNormalVectors(norm_dir, beam_coordsys_x, beam_coordsys_y);
		mat4_t world_to_beam;

		world_to_beam[0] = beam_coordsys_x[0];
		world_to_beam[1] = beam_coordsys_y[0];
		world_to_beam[2] = norm_dir[0];
		world_to_beam[3] = 0;

		world_to_beam[4] = beam_coordsys_x[1];
		world_to_beam[5] = beam_coordsys_y[1];
		world_to_beam[6] = norm_dir[1];
		world_to_beam[7] = 0;

		world_to_beam[8] = beam_coordsys_x[2];
		world_to_beam[9] = beam_coordsys_y[2];
		world_to_beam[10] = norm_dir[2];
		world_to_beam[11] = 0;

		world_to_beam[12] = -DotProduct(begin, beam_coordsys_x);
		world_to_beam[13] = -DotProduct(begin, beam_coordsys_y);
		world_to_beam[14] = -DotProduct(begin, norm_dir);
		world_to_beam[15] = 1;

		Vector4Copy((world_to_beam + 12), (float *)(beam_infos));
		// First three columns are normals, so it's fine to pack them to half floats
		packHalf4x16(beam_infos + 4, world_to_beam);
		packHalf4x16(beam_infos + 6, world_to_beam + 4);
		packHalf4x16(beam_infos + 8, world_to_beam + 8);
		*(float *)(beam_infos + 10) = beam_is_lightning ? -beam_radius : beam_radius;
		*(float *)(beam_infos + 11) = VectorLength(to_end);
		beam_infos += TR_BEAM_INTERSECT_SIZE / sizeof(uint32_t);
	}
}

#define MAX_BEAMS 64

static int compare_beams(const void* _a, const void* _b)
{
	const entity_t* a = *(void**)_a;
	const entity_t* b = *(void**)_b;

	if (a->origin[0] < b->origin[0]) return -1;
	if (a->origin[0] > b->origin[0]) return 1;
	if (a->origin[1] < b->origin[1]) return -1;
	if (a->origin[1] > b->origin[1]) return 1;
	if (a->origin[2] < b->origin[2]) return -1;
	if (a->origin[2] > b->origin[2]) return 1;
	if (a->oldorigin[0] < b->oldorigin[0]) return -1;
	if (a->oldorigin[0] > b->oldorigin[0]) return 1;
	if (a->oldorigin[1] < b->oldorigin[1]) return -1;
	if (a->oldorigin[1] > b->oldorigin[1]) return 1;
	if (a->oldorigin[2] < b->oldorigin[2]) return -1;
	if (a->oldorigin[2] > b->oldorigin[2]) return 1;
	return 0;
}

bool vkpt_build_cylinder_light(light_poly_t* light_list, int* num_lights, int max_lights, bsp_t* bsp, vec3_t begin, vec3_t end, vec3_t color, float radius, entity_hash_t hash, int* light_entity_ids)
{
	vec3_t dir, norm_dir;
	VectorSubtract(end, begin, dir);
	VectorCopy(dir, norm_dir);
	VectorNormalize(norm_dir);

	vec3_t up = { 0.f, 0.f, 1.f };
	vec3_t left = { 1.f, 0.f, 0.f };
	if (fabsf(norm_dir[2]) < 0.9f)
	{
		CrossProduct(up, norm_dir, left);
		VectorNormalize(left);
		CrossProduct(norm_dir, left, up);
		VectorNormalize(up);
	}
	else
	{
		CrossProduct(norm_dir, left, up);
		VectorNormalize(up);
		CrossProduct(up, norm_dir, left);
		VectorNormalize(left);
	}


	vec3_t vertices[6] = {
		{ 0.f, 1.f, 0.f },
		{ 0.866f, -0.5f, 0.f },
		{ -0.866f, -0.5f, 0.f },
		{ 0.f, -1.f, 1.f },
		{ -0.866f, 0.5f, 1.f },
		{ 0.866f, 0.5f, 1.f },
	};

	const int indices[18] = {
		0, 4, 2,
		2, 4, 3,
		2, 3, 1,
		1, 3, 5,
		1, 5, 0,
		0, 5, 4
	};

	for (int vert = 0; vert < 6; vert++)
	{
		vec3_t transformed;
		VectorCopy(begin, transformed);
		VectorMA(transformed, vertices[vert][0] * radius, up, transformed);
		VectorMA(transformed, vertices[vert][1] * radius, left, transformed);
		VectorMA(transformed, vertices[vert][2], dir, transformed);
		VectorCopy(transformed, vertices[vert]);
	}

	for (int tri = 0; tri < 6; tri++)
	{
		if (*num_lights >= max_lights)
			return false;

		int i0 = indices[tri * 3 + 0];
		int i1 = indices[tri * 3 + 1];
		int i2 = indices[tri * 3 + 2];

		light_poly_t* light = light_list + *num_lights;

		VectorCopy(vertices[i0], light->positions + 0);
		VectorCopy(vertices[i1], light->positions + 3);
		VectorCopy(vertices[i2], light->positions + 6);
		get_triangle_off_center(light->positions, light->off_center, NULL, 1.f);

		light->cluster = BSP_PointLeaf(bsp->nodes, light->off_center)->cluster;
		light->material = NULL;
		light->style = 0;
		light->type = DYNLIGHT_POLYGON;
		light->volumetric_scale = LIGHT_VOLUMETRIC_SCALE_UNSET;

		VectorCopy(color, light->color);

		if (light->cluster >= 0)
		{
			hash.mesh = tri;
			light_entity_ids[(*num_lights)] = *(uint32_t*)&hash;
			(*num_lights)++;
		}
	}

	return true;
}

static int beam_entity_id(const entity_t *beam)
{
	if (beam->id)
		return beam->id;

	uint32_t h = 2166136261u;
	for (int k = 0; k < 3; k++) {
		h = (h ^ (uint32_t)(int32_t)floorf(beam->origin[k])) * 16777619u;
		h = (h ^ (uint32_t)(int32_t)floorf(beam->oldorigin[k])) * 16777619u;
	}
	h ^= h >> 15;
	return (int)((h & 0x3FFF) | 1);   // nonzero: 0 means "no identity"
}

void vkpt_build_beam_lights(light_poly_t* light_list, int* num_lights, int max_lights, bsp_t* bsp, entity_t* entities, int num_entites, float adapted_luminance, int* light_entity_ids, int* num_light_entities)
{
	const float hdr_factor = cvar_pt_beam_lights->value * adapted_luminance * 20.f;

	if (hdr_factor <= 0.f)
		return;

	int num_beams = 0;

	static entity_t* beams[MAX_BEAMS];

	for (int i = 0; i < num_entites; i++)
	{
		if(num_beams == MAX_BEAMS)
			break;

		if ((entities[i].flags & RF_BEAM) != 0)
			beams[num_beams++] = entities + i;
	}

	if (num_beams == 0)
		return;

	qsort(beams, num_beams, sizeof(entity_t*), compare_beams);

	for (int i = 0; i < num_beams; i++)
	{
		if (*num_lights >= max_lights)
			return;
		
		const entity_t* beam = beams[i];

		/* The beam light's identity for ReSTIR's frame-to-frame remap. It was
		   the beam's INDEX in this frame's entity list, which shifts whenever
		   anything before it comes or goes, and hash.bsp was never set - so a
		   beam light almost never matched itself from the last frame, its
		   lighting on nearby walls was re-picked from scratch every frame, and
		   frame generation interpolated between two different lightings: a
		   pulsing, washed-out band around laser beams. The entity's own id is
		   stable; temp-entity beams without one fall back to their endpoints,
		   which hold still for as long as the beam does. */
		uint32_t beam_id = (uint32_t)beam_entity_id(beams[i]);
		entity_hash_t hash;
		hash.entity = beam_id & 0x3FFF;
		hash.model = RF_BEAM;
		hash.mesh = 0;   // set per triangle by vkpt_build_cylinder_light

		/* WHICH FOG HISTORY (pt_fog_froxel_dyn_split). A beam the MAP placed - a
		   target_laser, which the game marks RF_BEAM_FIXTURE - is a fixture: it
		   gets hash.bsp, so partition_bmodel_lights (main.c) packs it with the
		   brush-entity lights and the placed dlights and the froxel grid lights
		   the fog from it on the LONG history. On the short one (~2.5 frames) a
		   laser's fog sparkled red all along it (Matt, 11-14): a beam is six
		   triangles as long as the beam and a few units wide, and the RIS
		   estimate prices each from its centroid, so a cell beside the beam
		   rarely picks it and then gets a huge sample. Beams a monster fires
		   (the lasergun soldier, the brain, the guardian, the fixbot) and the
		   player's stay on the short history with the other weapon light, so
		   the fog lets go of them as soon as they stop. Shared with D3D12:
		   both renderers build their lights here, in vkpt_prepare_frame. */
		hash.bsp = ((beam->flags & RF_BEAM_FIXTURE) != 0
		            && cvar_pt_fog_froxel_map_beams->integer != 0) ? 1 : 0;

		// Adjust beam width. Default "narrow" beams have a width of 4, "fat" beams have 16.
		if (beam->frame == 0)
			continue;
		const float beam_radius = cvar_pt_beam_width->value * beam->frame * 0.5;

		vec3_t begin;
		vec3_t end;
		VectorCopy(beam->oldorigin, begin);
		VectorCopy(beam->origin, end);

		vec3_t to_end;
		VectorSubtract(end, begin, to_end);

		vec3_t norm_dir;
		VectorCopy(to_end, norm_dir);
		VectorNormalize(norm_dir);
		VectorMA(begin, -5.f, norm_dir, begin);
		VectorMA(end, 5.f, norm_dir, end);

		vec3_t color;
		cast_u32_to_f32_color(beam->skinnum, &beam->rgba, color, hdr_factor);

		vkpt_build_cylinder_light(light_list, num_lights, max_lights, bsp, begin, end, color, beam_radius, hash, light_entity_ids);
	}
}

/* AN EFFECT'S LIGHT (EFFECT MATERIALS, is_light). Matt, 2026-11-30, the pipe
   fire: "it's not casting any light. I turned up the light factor to 80 and I
   am not seeing light ... I should be able to control the amount of light with
   the light_factor parameter" - and the fire as drawn "looks perfect", so only
   its light changes here.

   It was each puff's quad at its picture's LINEAR mean (pfiresmall 0.0013 red,
   pfiresmall2 0.009) times its colour decoded. But the drawing adds the puffs
   in the display's values and makes light of the clipped sum (pt_d3_glow,
   d3_glow_radiance), which grows far faster than the puffs do: 4 puffs over
   each other are drawn at 13 times the exposure's middle grey, 8 at 260, where
   their light came to 1 and 2. 10 to 140 times short.

   Now each puff sheds its part of what is drawn where it shows: its picture's
   mean in the display's values over the share of the picture that shows,
   times its colour, tint and emissive_factor (as the shader adds it); the sum
   there with every other effect puff a sight line through it crosses, as the
   screen stacks them; that sum made light as the drawing
   makes it; this puff's share of the sum; over the share of its quad that
   shows. As a sphere its size, as bright all round as the card is on average:
   the card faces the eye, and as a flat light it lit a wall beside it edge-on
   - Doom 3's own light for the fire (tim_light_1, lights/roundfire2) lit all
   round. Times light_factor and pt_spark_lights.

   How much at light_factor 1: Doom 3's own light for it - the light the
   emissive replaces. Worked out offline (firejet's 50 puffs, 20 moments): the
   fire's light exactly as drawn lights a wall 64 units off to 0.03 x the
   exposure's middle grey - 0.07 on the screen, about black. tim_light_1
   (0.84 0.58 0.16, radius 200; Doom 3 multiplies the wall's display value by
   colour x projection x falloff x N.L, about 0.22 there) is about 3.5 times
   that. So FX_LIGHT_SCALE 4: light_factor 0.25 = just what is drawn. */
#define FX_LIGHT_PUFFS  512
#define FX_LIGHT_SCALE  4.f

typedef struct {
	int                     index;  // fd->quads
	const pbr_material_t*   mat;
	vec3_t                  mid;
	float                   half;   // half its size
	vec3_t                  shown;  // the display's values it adds where it shows
	float                   cover;  // the share of its picture that shows
} fx_puff_t;

// tone_mapping / utils.glsl luminance
static float display_luminance(const vec3_t c)
{
	return 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2];
}

static void build_effect_lights(light_poly_t* light_list, int* num_lights, int max_lights, bsp_t* bsp, float adapted_luminance, int* light_entity_ids, int* budget)
{
	const refdef_t* fd = vkpt_refdef.fd;
	extern cvar_t *cvar_tm_exposure_bias, *cvar_pt_d3_glow;
	// d3_glow_radiance: lum = adapted x 2^(2 - bias) x m / (1 - m), x pt_d3_glow
	const float exposure = adapted_luminance * exp2f(2.f - cvar_tm_exposure_bias->value) * max(cvar_pt_d3_glow->value, 0.f);
	if (exposure <= 0.f || cvar_pt_spark_lights->value <= 0.f || *budget <= 0)
		return;

	static fx_puff_t puffs[FX_LIGHT_PUFFS];
	int num_puffs = 0, num_lit = 0;
	for (int i = 0; i < fd->num_quads && num_puffs < FX_LIGHT_PUFFS; i++)
	{
		const r_quad_t* q = fd->quads + i;
		if (q->blend != DECAL_ADD || (q->flags & R_QUAD_NO_LIGHT) || !quad_drawable(q))
			continue;
		const pbr_material_t* fx = quad_effect_material(q);
		if (!fx)
			continue;
		fx_puff_t* p = &puffs[num_puffs];
		vec3_t mean;
		effect_image_stats(IMG_ForHandle(q->image), mean, &p->cover);
		// as write_quad_geometry packs it and the shader adds it: the picture
		// in the display's values x its colour x tint / top x emissive_factor x top
		const uint32_t rgba = q->rgba ? q->rgba : 0xffffffffu;
		for (int c = 0; c < 3; c++)
		{
			const float vc = (float)((rgba >> (24 - 8 * c)) & 0xffu) / 255.f;
			p->shown[c] = mean[c] / p->cover * vc * max(fx->tint[c], 0.f) * fx->emissive_factor;
		}
		if (display_luminance(p->shown) <= 0.f)
			continue;
		VectorClear(p->mid);
		for (int k = 0; k < 4; k++)
			VectorAdd(p->mid, q->corner[k], p->mid);
		VectorScale(p->mid, 0.25f, p->mid);
		p->half = 0.25f * (Distance(q->corner[1], q->corner[2]) + Distance(q->corner[1], q->corner[0]));
		if (!(p->half > 0.f))
			continue;
		p->index = i;
		p->mat = fx;
		num_lit += (fx->flags & MATERIAL_FLAG_LIGHT) && fx->light_factor > 0.f;
		num_puffs++;
	}
	if (!num_lit)
		return;

	entity_hash_t hash = { 0 };
	hash.model = 0xFB;
	hash.mesh = 4;      // a spark's triangles are 0..3
	for (int a = 0; a < num_puffs && *budget > 0; a++)
	{
		const fx_puff_t* p = &puffs[a];
		const pbr_material_t* fx = p->mat;
		if (!(fx->flags & MATERIAL_FLAG_LIGHT) || fx->light_factor <= 0.f)
			continue;

		/* the display's sum where it shows: itself, and every puff a sight line
		   through it crosses, as the screen stacks them - from all round, the
		   chance a line through its middle passes within another's size (1
		   inside it; 1 - cos of the angle it fills, out to 4 sizes off) times
		   the chance that one shows there (its share) */
		vec3_t sum;
		VectorCopy(p->shown, sum);
		for (int b = 0; b < num_puffs; b++)
		{
			const fx_puff_t* o = &puffs[b];
			const float r2 = o->half * o->half;
			const float d2 = DistanceSquared(p->mid, o->mid);
			if (b == a || d2 >= 16.f * r2)
				continue;
			const float crossed = d2 <= r2 ? 1.f : 1.f - sqrtf(1.f - r2 / d2);
			VectorMA(sum, crossed * o->cover, o->shown, sum);
		}

		// made light as the drawing makes it (d3_glow_radiance)
		vec3_t shown;
		for (int c = 0; c < 3; c++)
			shown[c] = powf(min(max(sum[c], 0.f), 1.f), 2.2f);
		const float lum_shown = display_luminance(shown);
		if (lum_shown <= 0.f)
			continue;
		const float m = min(lum_shown, 0.97f);
		const float lum = exposure * m / (1.f - m);

		/* its share of that, over its quad; as a sphere as wide as the card,
		   as bright all round as the card on average - 2 x the card's colour.
		   The shader takes a card's colour x its solid angle x sqrt(cos) at
		   the light: from all round, on average 0.4 x its area (4 half^2) /
		   d^2. A sphere's colour x its solid angle / pi x sqrt(cos) over the
		   disc it shows (sample_projected_sphere): 0.8 x half^2 / d^2. */
		const float share = display_luminance(p->shown) / display_luminance(sum);
		// light_factor and default_radiance: the light it casts only (EFFECT MATERIALS)
		const float k = lum / lum_shown * share * p->cover * 2.f * FX_LIGHT_SCALE * fx->light_factor
			* max(fx->default_radiance, 0.f) * cvar_pt_spark_lights->value;

		if (*num_lights >= max_lights)
			return;
		light_poly_t* light = light_list + *num_lights;
		light->cluster = BSP_PointLeaf(bsp->nodes, p->mid)->cluster;
		if (light->cluster < 0)
			continue;
		/* how much it lights what is INSIDE it (shader light_sampling.h A POINT
		   INSIDE THE BALL): the lost soul's face sits in its fire's puffs. With
		   that on, the ball is the size of the FLAME - a disc as big as the
		   share of its picture that shows (pfiresmall2 0.68 of the card,
		   boomboom3 0.5) - and as much brighter as it is smaller, so it sends
		   out what it did: the card's ball, from the joint in the middle of the
		   lost soul's skull, swallowed the whole head and lit the side away
		   from the fire too. pt_fx_light_inside 0: the card's ball, nothing
		   inside it, as before 12-07. */
		const float inside = max(cvar_pt_fx_light_inside->value, 0.f);
		float radius = p->half, power = 1.f;
		if (inside > 0.f)
		{
			const float flame = min(1.f, sqrtf(4.f * p->cover / 3.14159265f));
			if (flame > 0.f)
			{
				radius = p->half * flame;
				power = 1.f / (flame * flame);
			}
		}
		VectorCopy(p->mid, light->positions + 0);
		light->positions[3] = radius;
		light->positions[4] = inside;
		light->positions[5] = 0.f;
		VectorScale(shown, k * power, light->color);
		light->material = NULL;
		light->style = 0;
		light->type = DYNLIGHT_SPHERE;
		light->volumetric_scale = LIGHT_VOLUMETRIC_SCALE_UNSET;
		light->window[0] = light->window[1] = light->window[2] = 0.f;
		hash.entity = (unsigned)(p->index & 0x3FFF);
		light_entity_ids[*num_lights] = *(uint32_t*)&hash;
		(*num_lights)++;
		(*budget)--;
	}
}

/* EMISSIVE SPARKS (r_quad_t R_QUAD_EMIT). Matt, 2026-11-29, mc_underground's
   broken lamps throwing sparks (fx/sparks: 64 of sparks.prt in 1.2 s, warm
   white fading to orange): "these spark particles should give off light",
   "Can we make the sparks emissive?". A spark the client marks is a glowing
   surface of its own here: its quad as light polygons - both faces, as it
   faces the eye and lights the wall behind it too - at its colour now, as
   the railgun's beam is (vkpt_build_beam_lights). How bright: against the
   eye's exposure, times pt_spark_lights (0 none, live), so a burst of sparks
   about lights a wall a few feet off as Doom 3's own light for it did
   (lights/sparks_sound, radius 96, half a second). Up to
   pt_spark_lights_max triangles a frame. Not lights of the light editor's:
   they are what is drawn glowing, as a lamp's surface is. */
void vkpt_build_quad_lights(light_poly_t* light_list, int* num_lights, int max_lights, bsp_t* bsp, float adapted_luminance, int* light_entity_ids)
{
	const refdef_t* fd = vkpt_refdef.fd;
	if (!cvar_pt_spark_lights || !fd || !fd->quads || fd->num_quads <= 0 || !bsp)
		return;
	// as bright as it is drawn: pt_logic_sprite shows an added sprite at its
	// image times its tint times 2000 times the exposure; a spark's image
	// (textures/particles/spark3) covers about a quarter of its quad
	const float hdr_factor = cvar_pt_spark_lights->value * adapted_luminance * 2000.f * 0.25f;
	if (hdr_factor <= 0.f)
		return;
	int budget = max(0, cvar_pt_spark_lights_max->integer);

	static const int tris[4][3] = { { 0, 1, 2 }, { 0, 2, 3 }, { 0, 2, 1 }, { 0, 3, 2 } };
	for (int i = 0; i < fd->num_quads && budget >= 4; i++)
	{
		const r_quad_t* q = fd->quads + i;
		if (q->blend != DECAL_ADD || !(q->flags & R_QUAD_EMIT) || !quad_drawable(q))
			continue;
		// an effect picture's light is build_effect_lights' (below)
		if (quad_effect_material(q))
			continue;
		vec3_t color;
		const uint32_t rgba = q->rgba ? q->rgba : 0xffffffffu;
		// the tint as the sprite pass takes it: straight, not decoded
		color[0] = (float)((rgba >> 24) & 0xff) / 255.f * hdr_factor;
		color[1] = (float)((rgba >> 16) & 0xff) / 255.f * hdr_factor;
		color[2] = (float)((rgba >> 8) & 0xff) / 255.f * hdr_factor;
		if (max(color[0], max(color[1], color[2])) <= 0.f)
			continue;

		entity_hash_t hash = { 0 };
		hash.model = 0xFB;
		hash.entity = (unsigned)(i & 0x3FFF);
		for (int k = 0; k < 4; k++)
		{
			if (*num_lights >= max_lights)
				return;
			light_poly_t* light = light_list + *num_lights;
			for (int v = 0; v < 3; v++)
				VectorCopy(q->corner[tris[k][v]], light->positions + v * 3);
			if (!get_triangle_off_center(light->positions, light->off_center, NULL, 1.f))
				continue;
			light->cluster = BSP_PointLeaf(bsp->nodes, light->off_center)->cluster;
			light->material = NULL;
			light->style = 0;
			light->type = DYNLIGHT_POLYGON;
			light->volumetric_scale = LIGHT_VOLUMETRIC_SCALE_UNSET;
			VectorCopy(color, light->color);
			if (light->cluster < 0)
				continue;
			hash.mesh = (unsigned)k;
			light_entity_ids[*num_lights] = *(uint32_t*)&hash;
			(*num_lights)++;
			budget--;
		}
	}

	build_effect_lights(light_list, num_lights, max_lights, bsp, adapted_luminance, light_entity_ids, &budget);
}

/*
EFFECT MATERIALS (r_quad_t R_QUAD_FX). Matt, 2026-11-30, mc_underground's pipe
fire (firejet.prt: 50 added pfiresmall/pfiresmall2 particles, dim orange
pictures - the brightest texel 113 78 25 - and tan smokepuffs): "The flame
effect is back but it's not emissive and I am unable to edit it the material
editor so it looks wrong". It came out white: every added sprite was drawn at
2000 times the exposure (the generic path below, Quake II's), a fire puff
about 3 times white in red alone, and 40 of them together bleached white by
the tone mapping, where Doom 3 added the orange pictures on the display.

Now a Doom 3 added particle is drawn as Doom 3 added it (pt_logic_sprite
SPRITE_INFO_GLOW): its picture, decoded, times its colour, at the level the
exposure shows as that colour (the adapted luminance is its middle grey,
0.18) - one puff looks as it did in Doom 3, and they sum in light. And its
picture has a material of its own, by name ("doom3/textures/particles/
pfiresmall", MAT_ForEffectImage), which 'mat' picks under the crosshair
when the effect is in front of the surface there (MAT_PickEffectQuad) and
'mat save' writes to doom3.mat:
  emissive_factor  how bright it is drawn (0 = hidden: not drawn, no light)
  tint r,g,b       its colour times this
  is_light         it lights what is round it (fire, flames, sparks and embers
                   by default) - each puff a sphere light, at its part of the
                   fire as drawn (build_effect_lights)
  light_factor     the light it casts only: 1 = about Doom 3's own light for it
                   (FX_LIGHT_SCALE), 0.25 = as bright as it is drawn
  default_radiance the light it casts only, times this too (1 as it was) -
                   Matt, 2026-12-05, a gun's flash: "I need to be able to mark
                   it is_light and tweak the emissive_factor, light_factor and
                   default_radiance"
All read every frame. pt_spark_lights scales every effect's light (0 none).
A world gun's added flash (a deform quad) is such an effect too (client
doom3.c A GUN'S FLASH IS AN EFFECT TOO), and 'mat' keeps one it saw under the
crosshair a moment ago (A FLASH UNDER THE CROSSHAIR).

Since 12-01 a particle system's picture has an entry of its own (r_quad_t
system, MAT_ForEffectQuad): the imp's fireball is smokepuff added in orange,
"doom3/particles/impfireball2/smokepuff", lit without lighting every smoke
puff. What it does not state is the picture's entry's. pt_d3_fx_own 0: the
picture's entry for every system, as before.
*/

// the material of an effect picture - its particle system's own entry for it
// (MAT_ForEffectQuad: "doom3/particles/impfireball2/smokepuff"), else the
// picture's - made on first use (material.c)
static pbr_material_t* quad_effect_material(const r_quad_t* q)
{
	if (!(q->flags & R_QUAD_FX) || !q->image)
		return NULL;
	return MAT_ForEffectQuad(IMG_ForHandle(q->image), q->system);
}

// an effect picture as the glow shader adds it (build_effect_lights): its mean
// in the display's values (each texel decoded as the hardware samples it, then
// to the 1 / 2.2 as the shader takes it back), and the share of it that shows
// (brightest channel over 2%); grey and whole when its pixels are not kept
static void effect_image_stats(const image_t* image, vec3_t mean, float* cover)
{
	static struct { int seq; vec3_t mean; float cover; } cache[MAX_RIMAGES];
	VectorSet(mean, 0.25f, 0.25f, 0.25f);
	*cover = 1.f;
	const ptrdiff_t slot = image - r_images;
	if (slot < 0 || slot >= MAX_RIMAGES)
		return;
	if (cache[slot].seq == image->registration_sequence && cache[slot].seq)
	{
		VectorCopy(cache[slot].mean, mean);
		*cover = cache[slot].cover;
		return;
	}
	const int w = image->upload_width > 0 ? image->upload_width : image->width;
	const int h = image->upload_height > 0 ? image->upload_height : image->height;
	if (image->pix_data && w > 0 && h > 0)
	{
		float shown[256];
		for (int v = 0; v < 256; v++)
			shown[v] = powf(image->is_srgb ? decode_srgb((byte)v) : v / 255.f, 1.f / 2.2f);
		double sum[3] = { 0, 0, 0 };
		int showing = 0;
		const byte* p = image->pix_data;
		const int n = w * h;
		for (int i = 0; i < n; i++, p += 4)
		{
			float top = 0.f;
			for (int c = 0; c < 3; c++)
			{
				sum[c] += shown[p[c]];
				top = max(top, shown[p[c]]);
			}
			showing += top > 0.02f;
		}
		for (int c = 0; c < 3; c++)
			mean[c] = (float)(sum[c] / n);
		*cover = max(showing, 1) / (float)n;
	}
	cache[slot].seq = image->registration_sequence;
	VectorCopy(mean, cache[slot].mean);
	cache[slot].cover = *cover;
}

// how much of an effect picture shows at (s, t): its brightest channel, or
// its alpha when it has one that is not all opaque; 1 when its pixels are not kept
static float effect_image_cover(const image_t* image, float s, float t)
{
	const int w = image->upload_width > 0 ? image->upload_width : image->width;
	const int h = image->upload_height > 0 ? image->upload_height : image->height;
	if (!image->pix_data || w <= 0 || h <= 0)
		return 1.f;
	int x = (int)(s * w), y = (int)(t * h);
	x = max(0, min(x, w - 1));
	y = max(0, min(y, h - 1));
	const byte* p = image->pix_data + 4 * (y * w + x);
	return max(p[0], max(p[1], p[2])) / 255.f * (p[3] / 255.f);
}

/* 'mat' on an effect: the nearest Doom 3 effect quad the crosshair's ray goes
   through where its picture shows, in front of the surface the crosshair is
   on (ref_feedback_t.view_distance) - the pipe's fire, not the wall behind */
static pbr_material_t* pick_effect_quad_now(void)
{
	const refdef_t* fd = vkpt_refdef.fd;
	if (!fd || !fd->quads || fd->num_quads <= 0)
		return NULL;
	vec3_t dir;
	AngleVectors(fd->viewangles, dir, NULL, NULL);
	const float* o = fd->vieworg;
	float best = fd->feedback.view_distance > 0.f ? fd->feedback.view_distance : 1e30f;
	pbr_material_t* picked = NULL;

	static const float corner_st[4][2] = { { 0, 1 }, { 0, 0 }, { 1, 0 }, { 1, 1 } };
	static const int tris[2][3] = { { 0, 1, 2 }, { 0, 2, 3 } };
	for (int i = 0; i < fd->num_quads; i++)
	{
		const r_quad_t* q = fd->quads + i;
		if (!(q->flags & R_QUAD_FX) || !q->image)
			continue;
		const image_t* image = IMG_ForHandle(q->image);
		for (int k = 0; k < 2; k++)
		{
			// Moller-Trumbore, both faces
			const float *p0 = q->corner[tris[k][0]], *p1 = q->corner[tris[k][1]], *p2 = q->corner[tris[k][2]];
			vec3_t e1, e2, pv, tv, qv;
			VectorSubtract(p1, p0, e1);
			VectorSubtract(p2, p0, e2);
			CrossProduct(dir, e2, pv);
			const float det = DotProduct(e1, pv);
			if (fabsf(det) < 1e-8f)
				continue;
			const float inv = 1.f / det;
			VectorSubtract(o, p0, tv);
			const float u = DotProduct(tv, pv) * inv;
			if (u < 0.f || u > 1.f)
				continue;
			CrossProduct(tv, e1, qv);
			const float v = DotProduct(dir, qv) * inv;
			if (v < 0.f || u + v > 1.f)
				continue;
			const float t = DotProduct(e2, qv) * inv;
			if (t <= 0.f || t >= best)
				continue;
			// its texture coordinates there: its corners' own, or the picture's corners
			float st[2];
			for (int c = 0; c < 2; c++)
			{
				const float a = (q->flags & R_QUAD_ST) ? q->st[tris[k][0]][c] : corner_st[tris[k][0]][c];
				const float b = (q->flags & R_QUAD_ST) ? q->st[tris[k][1]][c] : corner_st[tris[k][1]][c];
				const float d = (q->flags & R_QUAD_ST) ? q->st[tris[k][2]][c] : corner_st[tris[k][2]][c];
				st[c] = a * (1.f - u - v) + b * u + d * v;
				st[c] = (q->flags & R_QUAD_CLAMP) ? max(0.f, min(st[c], 1.f)) : st[c] - floorf(st[c]);
			}
			if (effect_image_cover(image, st[0], st[1]) < 0.03f)
				continue;
			pbr_material_t* mat = MAT_ForEffectQuad(image, q->system);
			if (mat)
			{
				best = t;
				picked = mat;
			}
		}
	}
	return picked;
}

/* A FLASH UNDER THE CROSSHAIR (Matt, 2026-12-05, a Z-Sec's machine-gun flash:
   "Can we just make it selectable the normal way with mat and the cross hair?").
   A muzzle flash is drawn for an eighth of a second ("if ( time + parm4 ) * 8 <
   1.0"), and 'mat' asked only the frame it was typed in - the flash long gone.
   Each frame the effect under the crosshair is kept, with where the view stood
   and looked (effect_pick_remember, from vkpt_transparency_prepare). Asked with
   none there now, 'mat' takes the kept one while the view still looks where it
   did - within EFFECT_PICK_KEEP_DEG and EFFECT_PICK_KEEP_MOVE units - and it
   was there within EFFECT_PICK_KEEP_MS: aim at the gun while it fires, open the
   console, 'mat print'. Turn away, and the crosshair's surface is picked again. */
#define EFFECT_PICK_KEEP_MS     15000
#define EFFECT_PICK_KEEP_DEG    2.f
#define EFFECT_PICK_KEEP_MOVE   16.f

static struct {
	pbr_material_t* material;
	unsigned        time;       // Sys_Milliseconds when it was last under the crosshair
	vec3_t          org, dir;   // where the view stood and looked then
} effect_pick_kept;

static void effect_pick_remember(void)
{
	const refdef_t* fd = vkpt_refdef.fd;
	if (!fd || !fd->quads || fd->num_quads <= 0)
		return;
	pbr_material_t* mat = pick_effect_quad_now();
	if (!mat)
		return;
	effect_pick_kept.material = mat;
	effect_pick_kept.time = Sys_Milliseconds();
	VectorCopy(fd->vieworg, effect_pick_kept.org);
	AngleVectors(fd->viewangles, effect_pick_kept.dir, NULL, NULL);
}

pbr_material_t* MAT_PickEffectQuad(void)
{
	pbr_material_t* now = pick_effect_quad_now();
	if (now)
		return now;

	// none there this frame: the one kept, while the view looks where it did
	const refdef_t* fd = vkpt_refdef.fd;
	pbr_material_t* kept = effect_pick_kept.material;
	if (!fd || !kept || !kept->registration_sequence)
		return NULL;
	if (Sys_Milliseconds() - effect_pick_kept.time > EFFECT_PICK_KEEP_MS)
		return NULL;
	vec3_t dir;
	AngleVectors(fd->viewangles, dir, NULL, NULL);
	if (DotProduct(dir, effect_pick_kept.dir) < cosf(DEG2RAD(EFFECT_PICK_KEEP_DEG)) ||
		Distance(fd->vieworg, effect_pick_kept.org) > EFFECT_PICK_KEEP_MOVE)
		return NULL;
	return kept;
}

/* THE REFDEF'S QUADS (refresh.h r_quad_t): Doom 3's particles and decals
   (client/doom3.c), each a sprite with its own four corners - in the order
   whose texture coordinates pt_logic_sprite gives the vertices (0, 1),
   (0, 0), (1, 0), (1, 1) - blended as an RF_DECAL mark is. */
static bool quad_drawable(const r_quad_t* q)
{
	// not until its picture is on the GPU: one the client asked for this frame
	// would be drawn with the invalid texture, a magenta square (vkpt_texture_on_gpu).
	// A heat haze is never drawn (vkpt_haze_fill_ubo)
	if (!q->image || (q->flags & R_QUAD_HAZE) || !vkpt_texture_on_gpu(IMG_ForHandle(q->image)))
		return false;
	// nor an effect its material hides (emissive_factor 0)
	const pbr_material_t* mat = quad_effect_material(q);
	return !mat || mat->emissive_factor > 0.f;
}

/* HEAT HAZE (r_quad_t R_QUAD_HAZE, pt_heat_haze): Doom 3's heatHaze quads for
   primary_rays.rgen's bend_through_haze, the nearest MAX_HAZE_QUADS to the eye,
   each as HAZE_QUAD_VEC4S vec4s (global_ubo.h haze_quads):
     0: its (s, t) (0, 0) corner, and its plane's distance along its normal
     1: its normal (unit), and its magnitude (heatHaze's vertexParm 1)
     2, 3: the in-plane duals of its two edges - a point's dot with one is how
        far along that edge (0..1) - and its scroll in s, in t (vertexParm 0)
     4: its (s, t) at (0, 0), and along the first edge
     5: its (s, t) along the second edge, its normal map, its mask (~0 none)
   Its corners as r_quad_t has them: (0, 1), (0, 0), (1, 0), (1, 1). */
typedef struct {
	int     index;
	float   dist2;
} haze_pick_t;

static int compare_haze_picks(const void* a, const void* b)
{
	const float da = ((const haze_pick_t*)a)->dist2, db = ((const haze_pick_t*)b)->dist2;
	return da < db ? -1 : da > db ? 1 : 0;
}

static float haze_uint_bits(uint32_t u)
{
	float f;
	memcpy(&f, &u, sizeof(f));
	return f;
}

void vkpt_haze_fill_ubo(QVKUniformBuffer_t* ubo)
{
	ubo->haze_count = 0;
	const refdef_t* fd = vkpt_refdef.fd;
	if (!fd || !fd->quads || fd->num_quads <= 0)
		return;

	static haze_pick_t picks[1024];
	int num_picks = 0;
	for (int i = 0; i < fd->num_quads && num_picks < (int)q_countof(picks); i++)
	{
		const r_quad_t* q = fd->quads + i;
		if (!(q->flags & R_QUAD_HAZE) || !q->image || !vkpt_texture_on_gpu(IMG_ForHandle(q->image)))
			continue;
		vec3_t mid = { 0, 0, 0 };
		for (int k = 0; k < 4; k++)
			VectorAdd(mid, q->corner[k], mid);
		VectorScale(mid, 0.25f, mid);
		picks[num_picks].index = i;
		picks[num_picks].dist2 = DistanceSquared(mid, fd->vieworg);
		num_picks++;
	}
	if (!num_picks)
		return;
	if (num_picks > MAX_HAZE_QUADS)
		qsort(picks, num_picks, sizeof(picks[0]), compare_haze_picks);

	int count = 0;
	for (int p = 0; p < num_picks && count < MAX_HAZE_QUADS; p++)
	{
		const r_quad_t* q = fd->quads + picks[p].index;
		vec3_t o, s, t, n;
		VectorCopy(q->corner[1], o);
		VectorSubtract(q->corner[2], q->corner[1], s);
		VectorSubtract(q->corner[0], q->corner[1], t);
		CrossProduct(s, t, n);
		if (VectorNormalize(n) < 1e-6f)
			continue;
		const float ss = DotProduct(s, s), tt = DotProduct(t, t), st = DotProduct(s, t);
		const float det = ss * tt - st * st;
		if (det <= 1e-8f)
			continue;
		vec3_t dual_s, dual_t;
		for (int k = 0; k < 3; k++)
		{
			dual_s[k] = (s[k] * tt - t[k] * st) / det;
			dual_t[k] = (t[k] * ss - s[k] * st) / det;
		}
		// its corners' own (s, t) (R_QUAD_ST), else the image once across it
		float st_o[2] = { 0, 0 }, st_s[2] = { 1, 0 }, st_t[2] = { 0, 1 };
		if (q->flags & R_QUAD_ST)
		{
			for (int k = 0; k < 2; k++)
			{
				st_o[k] = q->st[1][k];
				st_s[k] = q->st[2][k] - q->st[1][k];
				st_t[k] = q->st[0][k] - q->st[1][k];
			}
		}
		const image_t* normals = IMG_ForHandle(q->image);
		const image_t* mask = q->mask ? IMG_ForHandle(q->mask) : NULL;
		const uint32_t mask_index = mask && vkpt_texture_on_gpu(mask) ? (uint32_t)(mask - r_images) : ~0u;

		float (*v)[4] = ubo->haze_quads + count * HAZE_QUAD_VEC4S;
		VectorCopy(o, v[0]);
		v[0][3] = DotProduct(n, o);
		VectorCopy(n, v[1]);
		v[1][3] = q->haze[2];
		VectorCopy(dual_s, v[2]);
		v[2][3] = q->haze[0];
		VectorCopy(dual_t, v[3]);
		v[3][3] = q->haze[1];
		v[4][0] = st_o[0];
		v[4][1] = st_o[1];
		v[4][2] = st_s[0];
		v[4][3] = st_s[1];
		v[5][0] = st_t[0];
		v[5][1] = st_t[1];
		v[5][2] = haze_uint_bits((uint32_t)(normals - r_images));
		v[5][3] = haze_uint_bits(mask_index);
		count++;
	}
	ubo->haze_count = count;
}

static uint32_t count_quads(void)
{
	const refdef_t* fd = vkpt_refdef.fd;
	if (!fd || !fd->quads || fd->num_quads <= 0)
		return 0;
	uint32_t n = 0;
	for (int i = 0; i < fd->num_quads; i++)
		if (quad_drawable(fd->quads + i))
			n++;
	return n;
}

// the quads into the sprite stream from its start: how many were written
static int write_quad_geometry(vec3_t* vertex_positions, uint32_t* sprite_info, int max_count)
{
	const refdef_t* fd = vkpt_refdef.fd;
	if (!fd || !fd->quads || fd->num_quads <= 0)
		return 0;
	int count = 0;
	for (int i = 0; i < fd->num_quads && count < max_count; i++)
	{
		const r_quad_t* q = fd->quads + i;
		if (!quad_drawable(q))
			continue;
		const image_t* image = IMG_ForHandle(q->image);
		sprite_info[0] = image - r_images;
		memcpy(&sprite_info[1], &q->alpha, sizeof(uint32_t));
		sprite_info[2] = q->rgba ? q->rgba : 0xffffffffu;
		sprite_info[3] = q->blend == DECAL_ADD ? SPRITE_INFO_ADDITIVE :
		                 q->blend == DECAL_BLEND ? 0 : SPRITE_INFO_DARKEN;
		if ((q->flags & R_QUAD_COLOR) && q->blend == DECAL_BLEND)
			sprite_info[3] |= SPRITE_INFO_COLOR;
		if ((q->flags & R_QUAD_FILTER) && q->blend == DECAL_DARKEN)
			sprite_info[3] |= SPRITE_INFO_FILTER | ((q->flags & R_QUAD_STAIN) ? SPRITE_INFO_STAIN : 0);
		/* an effect picture's (EFFECT MATERIALS): added as Doom 3 added it, in
		   the display's values (pt_d3_glow); the alpha slot its brightness,
		   its tint folded into the colour - scaled to its brightest channel,
		   and that channel into the brightness */
		const pbr_material_t* fx = q->blend == DECAL_ADD ? quad_effect_material(q) : NULL;
		if (fx)
		{
			const float top = max(fx->tint[0], max(fx->tint[1], fx->tint[2]));
			const float bright = fx->emissive_factor * (top > 0.f ? top : 0.f);
			const uint32_t rgba = q->rgba ? q->rgba : 0xffffffffu;
			uint32_t packed = rgba & 0xffu;
			for (int c = 0; c < 3; c++)
			{
				const float vc = (float)((rgba >> (24 - 8 * c)) & 0xffu) / 255.f;
				const float t = top > 0.f ? fx->tint[c] / top : 0.f;
				const int b = (int)(vc * t * 255.f + 0.5f);
				packed |= (uint32_t)max(0, min(b, 255)) << (24 - 8 * c);
			}
			sprite_info[2] = packed;
			memcpy(&sprite_info[1], &bright, sizeof(uint32_t));
			sprite_info[3] = SPRITE_INFO_GLOW;
		}
		// a Doom 3 muzzle flash's frame of its strip, a turned plasma bolt
		// (r_quad_t st): each corner's (s, t) as two 16-bit fixed-point halves
		if (q->flags & R_QUAD_ST)
		{
			sprite_info[3] |= SPRITE_INFO_UV | ((q->flags & R_QUAD_CLAMP) ? SPRITE_INFO_UV_CLAMP : 0);
			for (int k = 0; k < 4; k++)
			{
				int s = (int)floorf(q->st[k][0] * SPRITE_UV_SCALE + 0.5f);
				int t = (int)floorf(q->st[k][1] * SPRITE_UV_SCALE + 0.5f);
				s = max(-32768, min(32767, s));
				t = max(-32768, min(32767, t));
				sprite_info[4 + k] = ((uint32_t)(uint16_t)(int16_t)t << 16) | (uint32_t)(uint16_t)(int16_t)s;
			}
		}
		for (int k = 0; k < 4; k++)
			VectorCopy(q->corner[k], vertex_positions[k]);
		vertex_positions += 4;
		sprite_info += TR_SPRITE_INFO_SIZE / sizeof(uint32_t);
		count++;
	}
	return count;
}

static void write_sprite_geometry(const float* view_matrix, const entity_t* entities, int entity_num)
{
	if (transparency.sprite_num == 0)
		return;

	const vec3_t view_x = { view_matrix[0], view_matrix[4], view_matrix[8] };
	const vec3_t view_y = { view_matrix[1], view_matrix[5], view_matrix[9] };
	const vec3_t world_y = { 0.f, 0.f, 1.f };

	// TODO: remove vkpt_refdef.fd, it's better to calculate it from the view matrix
	const vec3_t view_origin = { vkpt_refdef.fd->vieworg[0], vkpt_refdef.fd->vieworg[1], vkpt_refdef.fd->vieworg[2] };

	const size_t particle_vertex_data_size = transparency.particle_num * 4 * TR_POSITION_SIZE;
	const size_t sprite_vertex_offset = transparency.vertex_position_host_offset + particle_vertex_data_size;

	// TODO: use better alignment?
	vec3_t* vertex_positions = (vec3_t*)(transparency.host_buffer_shadow + sprite_vertex_offset);
	uint32_t* sprite_info = (uint32_t*)(transparency.host_buffer_shadow + transparency.sprite_info_host_offset);

	// the refdef's quads first (count_quads counted them into sprite_num)
	int sprite_count = write_quad_geometry(vertex_positions, sprite_info, (int)transparency.sprite_num);
	vertex_positions += sprite_count * 4;
	sprite_info += sprite_count * (TR_SPRITE_INFO_SIZE / sizeof(uint32_t));
	if (sprite_count >= (int)transparency.sprite_num)
		return;
	for (int i = 0; i < entity_num; i++)
	{
		const entity_t *e = entities + i;

		// rerelease misc_flare: no model at all, the entity carries the image
		// handle in frame, the world-space size in scale and the tint in rgba.
		// It always faces the camera unless RF_FLARE_LOCK_ANGLE says otherwise.
		if (e->flags & RF_FLARE)
		{
			image_t *flare_image = IMG_ForHandle(e->frame);

			if (!flare_image)
				continue;

			// RF_DECAL (refresh.h): a mark lying on a surface - the quad in
			// the plane whose normal is the angles' forward, turned by roll,
			// `scale` units from its middle to each side
			if (e->flags & RF_DECAL)
			{
				vec3_t normal, dec_x, dec_y, neg_x, neg_y;
				const float dec_half = max(0.5f, e->scale);

				AngleVectors(e->angles, normal, dec_x, dec_y);
				VectorScale(dec_x, dec_half, dec_x);
				VectorScale(dec_y, dec_half, dec_y);
				VectorScale(dec_x, -1.f, neg_x);
				VectorScale(dec_y, -1.f, neg_y);

				sprite_info[0] = flare_image - r_images;
				memcpy(&sprite_info[1], &e->alpha, sizeof(uint32_t));
				sprite_info[2] = e->rgba.u32 ? e->rgba.u32 : 0xffffffffu;
				sprite_info[3] = e->skinnum == DECAL_ADD ? SPRITE_INFO_ADDITIVE :
				                 e->skinnum == DECAL_BLEND ? 0 : SPRITE_INFO_DARKEN;

				VectorAdd3(e->origin, neg_y, neg_x, vertex_positions[0]);
				VectorAdd3(e->origin, dec_y, neg_x, vertex_positions[1]);
				VectorAdd3(e->origin, dec_y, dec_x, vertex_positions[2]);
				VectorAdd3(e->origin, neg_y, dec_x, vertex_positions[3]);

				vertex_positions += 4;
				sprite_info += TR_SPRITE_INFO_SIZE / sizeof(uint32_t);

				if (++sprite_count >= TR_SPRITE_MAX_NUM)
					return;

				continue;
			}

			float half = max(1.f, e->scale) * FLARE_BASE_SIZE;

			sprite_info[0] = flare_image - r_images;
			memcpy(&sprite_info[1], &e->alpha, sizeof(uint32_t));
			sprite_info[2] = e->rgba.u32;
			sprite_info[3] = SPRITE_INFO_ADDITIVE;

			vec3_t flare_x, flare_y;

			VectorCopy(view_x, flare_x);

			// LOCK_ANGLE keeps the quad's vertical axis in world Z so the
			// corona never rolls with the camera - the same thing the ordinary
			// sprite path does for a "vertical" sp2. 179 of the 186 flares in
			// the rerelease maps set it.
			if (e->flags & RF_FLARE_LOCK_ANGLE)
				VectorCopy(world_y, flare_y);
			else
				VectorCopy(view_y, flare_y);

			// angles[ROLL]: the quad turned in its own plane, in degrees - the bot
			// match's Quake III plasma ball spins as its shader's "tcMod rotate 931"
			// spins it (client q3weapons.c). Everything else that draws a flare
			// leaves it 0 (entities.c clears it for misc_flare).
			if (e->angles[ROLL] != 0.0f)
			{
				const float turn = DEG2RAD(e->angles[ROLL]);
				const float c = cosf(turn), s = sinf(turn);
				vec3_t turned_x, turned_y;

				for (int k = 0; k < 3; k++)
				{
					turned_x[k] = c * flare_x[k] + s * flare_y[k];
					turned_y[k] = c * flare_y[k] - s * flare_x[k];
				}
				VectorCopy(turned_x, flare_x);
				VectorCopy(turned_y, flare_y);
			}

			VectorScale(flare_x, half, flare_x);
			VectorScale(flare_y, half, flare_y);

			vec3_t neg_x, neg_y;
			VectorScale(flare_x, -1.f, neg_x);
			VectorScale(flare_y, -1.f, neg_y);

			VectorAdd3(e->origin, neg_y, neg_x, vertex_positions[0]);
			VectorAdd3(e->origin, flare_y, neg_x, vertex_positions[1]);
			VectorAdd3(e->origin, flare_y, flare_x, vertex_positions[2]);
			VectorAdd3(e->origin, neg_y, flare_x, vertex_positions[3]);

			vertex_positions += 4;
			sprite_info += TR_SPRITE_INFO_SIZE / sizeof(uint32_t);

			if (++sprite_count >= TR_SPRITE_MAX_NUM)
				return;

			continue;
		}

		if (e->model & 0x80000000)
			continue;

		const model_t* model = MOD_ForHandle(e->model);
		if (!model || model->type != MOD_SPRITE)
			continue;

		mspriteframe_t *frame = &model->spriteframes[(unsigned)e->frame % model->numframes];
		image_t *image = frame->image;

		sprite_info[0] = image - r_images;
		memcpy(&sprite_info[1], &e->alpha, sizeof(uint32_t));
		sprite_info[2] = 0xffffffff;
		sprite_info[3] = 0;

		// set up the quad - reference code is in function GL_DrawSpriteModel

		vec3_t up, down, left, right;
		vec3_t sprite_origin;
		VectorCopy(e->origin, sprite_origin);

		if (model->sprite_oriented)
		{
			// Quake's SPR_ORIENTED: the billboard's right and up are the
			// entity's own, so it lies flat on the wall it was put against
			// (hipnotic's bullet holes) - lifted a little off it, toward the
			// eye, so the wall cannot hide it
			vec3_t fwd, rt, upv, to_camera;
			AngleVectors(e->angles, fwd, rt, upv);

			VectorScale(rt, frame->origin_x, left);
			VectorScale(rt, frame->origin_x - frame->width, right);
			VectorScale(upv, -frame->origin_y, down);
			VectorScale(upv, frame->height - frame->origin_y, up);

			VectorSubtract(view_origin, e->origin, to_camera);
			VectorMA(sprite_origin, DotProduct(fwd, to_camera) >= 0 ? 0.5f : -0.5f, fwd, sprite_origin);
		}
		else if (cvar_pt_projection->integer != PROJECTION_RECTILINEAR)
		{
			// make the sprite always face the camera and always vertical in the curved projection modes

			vec3_t to_camera;
			VectorSubtract(view_origin, e->origin, to_camera);
			
			vec3_t cyl_x;
			CrossProduct(world_y, to_camera, cyl_x);
			VectorNormalize(cyl_x);

			VectorScale(cyl_x, frame->origin_x, left);
			VectorScale(cyl_x, frame->origin_x - frame->width, right);

			VectorScale(world_y, -frame->origin_y, down);
			VectorScale(world_y, frame->height - frame->origin_y, up);
		}
		else
		{
			VectorScale(view_x, frame->origin_x, left);
			VectorScale(view_x, frame->origin_x - frame->width, right);

			if (model->sprite_vertical)
			{
				VectorScale(world_y, -frame->origin_y, down);
				VectorScale(world_y, frame->height - frame->origin_y, up);
			}
			else
			{
				VectorScale(view_y, -frame->origin_y, down);
				VectorScale(view_y, frame->height - frame->origin_y, up);
			}
		}

		// [rerelease] entity scale (0 = unset = 1): the bot match's Quake
		// III BFG ball is Quake II's at half the size
		if (e->scale > 0 && e->scale != 1.0f) {
			VectorScale(up, e->scale, up);
			VectorScale(down, e->scale, down);
			VectorScale(left, e->scale, left);
			VectorScale(right, e->scale, right);
		}

		VectorAdd3(sprite_origin, down, left, vertex_positions[0]);
		VectorAdd3(sprite_origin, up, left, vertex_positions[1]);
		VectorAdd3(sprite_origin, up, right, vertex_positions[2]);
		VectorAdd3(sprite_origin, down, right, vertex_positions[3]);

		vertex_positions += 4;
		sprite_info += TR_SPRITE_INFO_SIZE / sizeof(uint32_t);

		if (++sprite_count >= TR_SPRITE_MAX_NUM)
			return;
	}
}

static void upload_geometry(VkCommandBuffer command_buffer)
{
	transparency.sprite_vertex_device_offset = transparency.particle_num * 4 * TR_POSITION_SIZE;

    const size_t host_buffer_offset = transparency.host_frame_index * transparency.host_frame_size;

	assert(transparency.current_upload_size > 0);
	memcpy(transparency.mapped_host_buffer + host_buffer_offset, transparency.host_buffer_shadow, transparency.current_upload_size);
	transparency.current_upload_size = 0;

	const VkBufferCopy vertices = {
		.srcOffset = host_buffer_offset + transparency.vertex_position_host_offset,
		.dstOffset = 0,
		.size = (transparency.particle_num + transparency.sprite_num) * 4 * TR_POSITION_SIZE
	};

	const VkBufferCopy beam_aabbs = {
		.srcOffset = host_buffer_offset + transparency.beam_aabb_host_offset,
		.dstOffset = 0,
		.size = transparency.beam_num * TR_BEAM_AABB_SIZE
	};

	const VkBufferCopy particle_colors = {
		.srcOffset = host_buffer_offset + transparency.particle_color_host_offset,
		.dstOffset = 0,
		.size = transparency.particle_num * TR_PARTICLE_DATA_SIZE
	};

	const VkBufferCopy beam_colors = {
		.srcOffset = host_buffer_offset + transparency.beam_color_host_offset,
		.dstOffset = 0,
		.size = transparency.beam_num * TR_COLOR_SIZE
	};

	const VkBufferCopy sprite_infos = {
		.srcOffset = host_buffer_offset + transparency.sprite_info_host_offset,
		.dstOffset = 0,
		.size = transparency.sprite_num * TR_SPRITE_INFO_SIZE
	};

	const VkBufferCopy beam_intersect = {
		.srcOffset = host_buffer_offset + transparency.beam_intersect_host_offset,
		.dstOffset = 0,
		.size = transparency.beam_num * TR_BEAM_INTERSECT_SIZE
	};

	if (vertices.size)
		vkCmdCopyBuffer(command_buffer, transparency.host_buffer, transparency.vertex_buffer.buffer,
			1, &vertices);
	
	if (beam_aabbs.size)
		vkCmdCopyBuffer(command_buffer, transparency.host_buffer, transparency.beam_aabb_buffer.buffer,
			1, &beam_aabbs);

	if (particle_colors.size)
		vkCmdCopyBuffer(command_buffer, transparency.host_buffer, transparency.particle_color_buffer.buffer,
			1, &particle_colors);

	if (beam_colors.size)
		vkCmdCopyBuffer(command_buffer, transparency.host_buffer, transparency.beam_color_buffer.buffer,
			1, &beam_colors);

	if (sprite_infos.size)
		vkCmdCopyBuffer(command_buffer, transparency.host_buffer, transparency.sprite_info_buffer.buffer,
			1, &sprite_infos);

	if (beam_intersect.size)
		vkCmdCopyBuffer(command_buffer, transparency.host_buffer, transparency.beam_intersect_buffer.buffer,
			1, &beam_intersect);

	for (size_t i = 0; i < LENGTH(transparency.transfer_barriers); i++)
	{
		transparency.transfer_barriers[i].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
		transparency.transfer_barriers[i].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		transparency.transfer_barriers[i].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
		transparency.transfer_barriers[i].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		transparency.transfer_barriers[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		transparency.transfer_barriers[i].offset = 0;
	}

	transparency.transfer_barriers[0].buffer = transparency.vertex_buffer.buffer;
	transparency.transfer_barriers[0].size = vertices.size;
	transparency.transfer_barriers[1].buffer = transparency.particle_color_buffer.buffer;
	transparency.transfer_barriers[1].size = particle_colors.size;
	transparency.transfer_barriers[2].buffer = transparency.beam_color_buffer.buffer;
	transparency.transfer_barriers[2].size = beam_colors.size;
	transparency.transfer_barriers[3].buffer = transparency.sprite_info_buffer.buffer;
	transparency.transfer_barriers[3].size = sprite_infos.size;
	transparency.transfer_barriers[4].buffer = transparency.beam_aabb_buffer.buffer;
	transparency.transfer_barriers[4].size = beam_aabbs.size;
	transparency.transfer_barriers[5].buffer = transparency.beam_intersect_buffer.buffer;
	transparency.transfer_barriers[5].size = beam_intersect.size;

	/* AND NOW ACTUALLY SUBMIT THEM.

	   THIS ARRAY WAS FILLED IN AND THROWN AWAY. Every field above was computed
	   correctly, every frame, and no vkCmdPipelineBarrier anywhere in the
	   engine ever consumed it - `transfer_barriers` appeared nowhere else in
	   the tree. Upstream emitted it in update_particle_blas() (315a7b78); that
	   function is gone from this fork and the barrier went with it, leaving the
	   copies above completely unordered against the acceleration-structure
	   build that reads them.

	   The window is real and it is in the SAME command buffer: main.c calls
	   update_transparency(trace_cmd_buf) and then, thirty lines later,
	   vkpt_pt_create_all_dynamic(trace_cmd_buf), which builds the particle,
	   beam and sprite BLASes over exactly these buffers. Synchronisation
	   validation names both accesses:

	     vkCmdBuildAccelerationStructuresKHR(): READ_AFTER_WRITE hazard detected.
	     ... reads vertex data, which was previously written by vkCmdCopyBuffer.
	     ... a read (VK_ACCESS_2_SHADER_READ_BIT) at
	     VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR does not
	     conflict with a prior write (VK_ACCESS_2_TRANSFER_WRITE_BIT) at
	     VK_PIPELINE_STAGE_2_COPY_BIT.

	   WHY THIS IS A CRASH AND NOT A GLITCH. A BLAS built from vertex or AABB
	   data that has not landed is a MALFORMED acceleration structure, and
	   traversing one is undefined. robustBufferAccess does not help: it clamps
	   out-of-range reads of a bound buffer, and says nothing about a structure
	   whose internal nodes were built from garbage. That is one of the three
	   categories named in the note on vkpt_report_device_lost, and it is the
	   kind of fault that surfaces as a wild READ_INVALID in whatever pass
	   happens to traverse next rather than at the build itself.

	   THE DESTINATION STAGE IS THE BUILD, NOT TRANSFER. Upstream's barrier was
	   TRANSFER -> TRANSFER, which does not cover the build's read either; it
	   merely happened to be a heavier hammer than none. An AS build reads its
	   input geometry as an ordinary SHADER_READ at
	   ACCELERATION_STRUCTURE_BUILD, which is the same distinction spelled out
	   at the buf_world barrier in vertex_buffer.c. The shader stages stay in
	   the mask because the path tracer reads these same buffers directly when
	   it shades what it hit, and RAY_TRACING_SHADER_BIT_KHR is invalid on a
	   ray-query device - the rule ACCEL_STRUCT_READ_STAGES follows in
	   path_tracer.c and blood.c.

	   A ZERO-SIZE BUFFER BARRIER IS INVALID, so the degenerate ones are skipped
	   rather than emitted - the point of 315a7b78, kept here. Note the array is
	   six long and upstream's stack copy was four; sizing it from the source
	   array is what stops a quiet overrun the day a seventh buffer is added. */
	{
		VkBufferMemoryBarrier barriers[LENGTH(transparency.transfer_barriers)];
		uint32_t barrier_count = 0;

		for (size_t i = 0; i < LENGTH(transparency.transfer_barriers); i++)
		{
			if (!transparency.transfer_barriers[i].size)
				continue;

			barriers[barrier_count] = transparency.transfer_barriers[i];
			barrier_count++;
		}

		if (barrier_count)
		{
			const VkPipelineStageFlags shader_read_stages = qvk.use_ray_query
				? (VkPipelineStageFlags)VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
				: (VkPipelineStageFlags)(VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR
				                       | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

			vkCmdPipelineBarrier(command_buffer,
				VK_PIPELINE_STAGE_TRANSFER_BIT,
				VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | shader_read_stages,
				0, 0, NULL, barrier_count, barriers, 0, NULL);
		}
	}
}


static void create_buffers(void)
{
	const VkBufferCreateInfo host_buffer_info = {
		.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
		.size = transparency.host_buffered_frame_num * transparency.host_frame_size,
		.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT
	};

	_VK(vkCreateBuffer(qvk.device, &host_buffer_info, NULL, &transparency.host_buffer));

	buffer_create(
		&transparency.vertex_buffer, 
		TR_VERTEX_MAX_NUM * sizeof(vec3_t),
		VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
		VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

	buffer_create(
		&transparency.beam_aabb_buffer,
		TR_BEAM_MAX_NUM * sizeof(VkAabbPositionsKHR),
		VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, 
		VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

	buffer_create(
		&transparency.index_buffer,
		TR_INDEX_MAX_NUM * sizeof(uint16_t),
		VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
		VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

	buffer_create(
		&transparency.particle_color_buffer,
		TR_PARTICLE_MAX_NUM * TR_PARTICLE_DATA_SIZE,
		VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
		VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

	buffer_create(
		&transparency.beam_color_buffer,
		TR_BEAM_MAX_NUM * TR_COLOR_SIZE,
		VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
		VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

	buffer_create(
		&transparency.sprite_info_buffer,
		TR_SPRITE_MAX_NUM * TR_SPRITE_INFO_SIZE,
		VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
		VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

	buffer_create(
		&transparency.beam_intersect_buffer,
		TR_BEAM_MAX_NUM * TR_BEAM_INTERSECT_SIZE,
		VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
		VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
}

static bool allocate_and_bind_memory_to_buffers(void)
{
	VkMemoryRequirements host_buffer_requirements;
	vkGetBufferMemoryRequirements(qvk.device, transparency.host_buffer, &host_buffer_requirements);

	const VkMemoryPropertyFlags host_flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

	const uint32_t host_memory_type = get_memory_type(host_buffer_requirements.memoryTypeBits, host_flags);

	const VkMemoryAllocateInfo host_memory_allocate_info = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
		.allocationSize = host_buffer_requirements.size,
		.memoryTypeIndex = host_memory_type
	};

	_VK(vkAllocateMemory(qvk.device, &host_memory_allocate_info, NULL, &transparency.host_buffer_memory));

	VkBindBufferMemoryInfo bindings[1] = { 0 };

	bindings[0].sType = VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_INFO;
	bindings[0].buffer = transparency.host_buffer;
	bindings[0].memory = transparency.host_buffer_memory;
	bindings[0].memoryOffset = 0;

	_VK(vkBindBufferMemory2(qvk.device, LENGTH(bindings), bindings));

	const size_t host_buffer_size = transparency.host_buffered_frame_num * transparency.host_frame_size;

	_VK(vkMapMemory(qvk.device, transparency.host_buffer_memory, 0, host_buffer_size, 0,
		(void**)&transparency.mapped_host_buffer));

	vkpt_transparency_cpu_init();
	
	return true;
}

static void create_buffer_views(void)
{
	const VkBufferViewCreateInfo particle_color_view_info = {
		.sType = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO,
		.buffer = transparency.particle_color_buffer.buffer,
		.format = VK_FORMAT_R32G32B32A32_SFLOAT,
		.range = TR_PARTICLE_MAX_NUM * TR_PARTICLE_DATA_SIZE
	};

	const VkBufferViewCreateInfo beam_color_view_info = {
		.sType = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO,
		.buffer = transparency.beam_color_buffer.buffer,
		.format = VK_FORMAT_R32G32B32A32_SFLOAT,
		.range = TR_BEAM_MAX_NUM * TR_COLOR_SIZE
	};

	const VkBufferViewCreateInfo sprite_info_view_info = {
		.sType = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO,
		.buffer = transparency.sprite_info_buffer.buffer,
		.format = VK_FORMAT_R32G32B32A32_UINT,
		.range = TR_SPRITE_MAX_NUM * TR_SPRITE_INFO_SIZE
	};

	const VkBufferViewCreateInfo beam_intersect_view_info = {
		.sType = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO,
		.buffer = transparency.beam_intersect_buffer.buffer,
		.format = VK_FORMAT_R32G32B32A32_UINT,
		.range = TR_BEAM_MAX_NUM * TR_BEAM_INTERSECT_SIZE
	};

	_VK(vkCreateBufferView(qvk.device, &particle_color_view_info, NULL,
		&transparency.particle_color_buffer_view));

	_VK(vkCreateBufferView(qvk.device, &beam_color_view_info, NULL,
		&transparency.beam_color_buffer_view));

	_VK(vkCreateBufferView(qvk.device, &sprite_info_view_info, NULL,
		&transparency.sprite_info_buffer_view));

	_VK(vkCreateBufferView(qvk.device, &beam_intersect_view_info, NULL,
		&transparency.beam_intersect_buffer_view));
}

static void fill_index_buffer(void)
{
	uint16_t* indices = (uint16_t*)transparency.host_buffer_shadow;
	vkpt_transparency_fill_indices(indices);

	memcpy(transparency.mapped_host_buffer, transparency.host_buffer_shadow, sizeof(uint16_t) * TR_INDEX_MAX_NUM);

	VkCommandBuffer cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_transfer);

	const VkBufferMemoryBarrier pre_barrier = {
		.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
		.srcAccessMask = 0,
		.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
		.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
		.buffer = transparency.index_buffer.buffer,
		.size = VK_WHOLE_SIZE
	};

	vkCmdPipelineBarrier(cmd_buf, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
		0, 0, NULL, 1, &pre_barrier, 0, NULL);

	const VkBufferCopy region = {
		.size = TR_INDEX_MAX_NUM * sizeof(uint16_t)
	};

	vkCmdCopyBuffer(cmd_buf, transparency.host_buffer, transparency.index_buffer.buffer, 1, &region);

	const VkBufferMemoryBarrier post_barrier = {
		.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
		.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT,
		.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
		.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
		.buffer = transparency.index_buffer.buffer,
		.size = VK_WHOLE_SIZE
	};

	vkCmdPipelineBarrier(cmd_buf, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
		0, 0, NULL, 1, &post_barrier, 0, NULL);

	vkpt_submit_command_buffer_simple(cmd_buf, qvk.queue_transfer, true);
	vkpt_wait_idle(qvk.queue_transfer, &qvk.cmd_buffers_transfer);
}
