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

#include "vkpt.h"

#include "shader/vertex_buffer.h"
#include "material.h"
#include "fog.h"
#include "q3stages.h"
#include "jobs.h"
#include "common/cpuprof.h"

#include <assert.h>
#include <float.h>
#include "conversion.h"


static VkDescriptorPool desc_pool_vertex_buffer;
static VkPipeline       pipeline_instance_geometry;
static VkPipeline       pipeline_animate_materials;
static VkPipeline       pipeline_sharc_resolve;
static VkPipeline       pipeline_caustic_resolve;
static VkPipeline       pipeline_blood_move;
static VkPipelineLayout pipeline_layout_instance_geometry;

model_vbo_t model_vertex_data[MAX_RMODELS];
static BufferResource_t null_buffer;

// Cvar that controls the initial animated primitive buffer size at startup.
// The buffer can grow later if necessary, but that causes stutter.
static cvar_t* cvar_pt_primbuf = NULL;

// 0 ignores every material's albedo_strength, so the whole scene bounces at
// pt_bounce_albedo_power - an A/B switch for the per-material values, not a
// setting. Read where the material table is written, so it takes effect on the
// next frame with no shader or UBO involvement.
static cvar_t* cvar_pt_bounce_albedo_material = NULL;

/*
THE PER-LIGHT VOLUMETRIC SCALE DEFAULTS - one per class of light source.

RTX Remix gives every light a volumetricRadianceScale (default 1.0) so an artist
can say "this fixture makes a lot of fog, that one makes none" without touching
its surface lighting.  Nothing in Quake II's data carries such a number, so a
light that has not been given one explicitly falls back to the default for its
CLASS, and these are the four classes this port actually has.  Enumerated once
here because the classes are not obvious from the light buffer:

  emissive   every triangle of a BSP or model face whose material is is_light -
             which, with cl_dynamic_lights 0, is nearly all of a map's lighting.
             Overridable per material with `volumetric_scale` in a .mat file.
             LAVA is the exception: it has its own knob, pt_fog_lava_scale.
  sky        the sky brushes.  copy_light marks these by storing the colour
             NEGATIVE, and the fog counts them through its own sky term with its
             own visibility trace, so the default here is 0 - see the "fog in the
             sky" note in fog_medium.glsl before raising it.
  dynamic    DYNLIGHT_SPHERE / DYNLIGHT_SPOT, i.e. every dlight_t: weapon fire
             and muzzle flashes (V_AddLight, always on), misc_flare, target_light,
             the flashlight, the rerelease dynamic_light entities (which
             cl_dynamic_lights gates) and the lights placed with `light place`.
             Individually overridable - see lightedit.c and dynamiclights.c.
  model      DYNLIGHT_POLYGON lights that are not world geometry: emissive
             surfaces on md2/md5 models, and the beam/laser cylinder lights.

emissive, dynamic and model are three of the five fog knobs on the fog menu, and
mapfog.c registers them ARCHIVE with these same defaults - keep the two in step.
sky stays a plain cvar at 0: the sky reaches the fog through its own term.
*/
static cvar_t* cvar_pt_fog_scale_emissive = NULL;
static cvar_t* cvar_pt_fog_scale_sky      = NULL;
static cvar_t* cvar_pt_fog_scale_dynamic  = NULL;
static cvar_t* cvar_pt_fog_scale_model    = NULL;
static cvar_t* cvar_pt_fog_lava_scale     = NULL;

// A Quake III map whose own lights should fog everywhere at their class default,
// as on a Quake II map, rather than only inside its fog brushes. Per map:
// "mapcvar pt_fog_q3_map_lights 1" in baseq3/maps/<map>.cfg.
static cvar_t* cvar_pt_fog_q3_map_lights  = NULL;

// Resolve a light's volumetric scale: an explicit value wins, otherwise the
// material's, otherwise the class default.  Called once per light per frame.
static float
resolve_volumetric_scale(const light_poly_t* light)
{
	// set explicitly on this light - `light place ... <volscale>`, a
	// dynamic_light entity key, or anything else that filled it in
	if (light->volumetric_scale >= 0.f)
		return light->volumetric_scale;

	// the sky's contribution is accounted for by the fog's own sky term
	if (light->color[0] < 0.f)
		return cvar_pt_fog_scale_sky ? cvar_pt_fog_scale_sky->value : 0.f;

	// a material may name one for every surface that uses that texture
	if (light->material && light->material->volumetric_scale >= 0.f)
		return light->material->volumetric_scale;

	if (light->type == DYNLIGHT_SPHERE || light->type == DYNLIGHT_SPOT)
		return cvar_pt_fog_scale_dynamic ? cvar_pt_fog_scale_dynamic->value : 1.f;

	return vkpt_class_volumetric_scale(light->material, NULL);
}

/* The CLASS DEFAULT for a light polygon made by a surface with this material
   (NULL = one with none): what resolve_volumetric_scale gives such a light when
   neither it nor its material states a volumetric_scale. Split out so `mat print`
   shows the same number the fog uses (Matt, 2026-12-01: "(class default)" with no
   number). `knob`, when given, names the cvar it comes from. */
float vkpt_class_volumetric_scale(const pbr_material_t *material, const char **knob)
{
	/* A QUAKE III MAP'S OWN LIGHTS MAKE NO FOG OF THEIR OWN ACCORD - Matt's call.
	   On those maps the fog is where the mapper put fog brushes, the sun and the
	   sky's, and whatever light has been given a volumetric_scale on purpose
	   (per light, or per material above). So a map light left at its class
	   default fogs only INSIDE the map's fog brushes, which it has to light or
	   they would be black. The NEGATIVE value says exactly that to the shader:
	   fog_light_vol_scale (fog_medium.glsl) uses -value inside a fog brush and 0
	   everywhere else. Model lights and dlights keep their defaults. */
	float sign = (vkpt_fog_world_is_q3() && material
	              && !(cvar_pt_fog_q3_map_lights && cvar_pt_fog_q3_map_lights->integer)) ? -1.f : 1.f;

	// lava has its own knob (pt_fog_lava gives the fog its lava lights). It is
	// x10 so the menu's 1..10 covers the useful range: a lava pool's emission
	// is dim next to a fixture's, and the right amount measured ~50 by eye.
	if (material && MAT_IsKind(material->flags, MATERIAL_KIND_LAVA))
	{
		if (knob) *knob = "10 x pt_fog_lava_scale";
		return sign * 10.f * (cvar_pt_fog_lava_scale ? cvar_pt_fog_lava_scale->value : 5.f);
	}

	if (material)
	{
		if (knob) *knob = "pt_fog_scale_emissive";
		return sign * (cvar_pt_fog_scale_emissive ? cvar_pt_fog_scale_emissive->value : 1.f);
	}

	if (knob) *knob = "pt_fog_scale_model";
	return cvar_pt_fog_scale_model ? cvar_pt_fog_scale_model->value : 1.f;
}

float vkpt_light_volumetric_scale(const light_poly_t *light)
{
	return resolve_volumetric_scale(light);
}

static uint32_t current_primbuf_size = 0;

// Clamps and default setting for the animated primitive buffer size
#define PRIMBUF_SIZE_MIN (1 << 16)
#define PRIMBUF_SIZE_MAX (1 << 26)
#define PRIMBUF_SIZE_DEFAULT (1 << 20)

// Per Vulkan spec, acceleration structure offset must be a multiple of 256
// https://www.khronos.org/registry/vulkan/specs/1.2-extensions/man/html/VkAccelerationStructureCreateInfoKHR.html
#define ACCEL_STRUCT_ALIGNMENT 256

void vkpt_init_model_geometry(model_geometry_t* info, uint32_t max_geometries)
{
	assert(info->geometry_storage == NULL); // avoid double allocation

	if (max_geometries == 0)
		return;

	size_t size_geometries = max_geometries * sizeof(VkAccelerationStructureGeometryKHR);
	size_t size_build_ranges = max_geometries * sizeof(VkAccelerationStructureBuildRangeInfoKHR);
	size_t size_prims = max_geometries * sizeof(uint32_t);

	info->geometry_storage = Z_Mallocz(size_geometries + size_build_ranges + size_prims * 2);

	info->geometries = (VkAccelerationStructureGeometryKHR*)info->geometry_storage;
	info->build_ranges = (VkAccelerationStructureBuildRangeInfoKHR*)(info->geometry_storage + size_geometries);
	info->prim_counts = (uint32_t*)(info->geometry_storage + size_geometries + size_build_ranges);
	info->prim_offsets = (uint32_t*)(info->geometry_storage + size_geometries + size_build_ranges + size_prims);

	info->max_geometries = max_geometries;
}

void vkpt_destroy_model_geometry(model_geometry_t* info)
{
	if (!info->geometry_storage)
		return;

	Z_Free(info->geometry_storage);
	info->geometry_storage = NULL;
	info->geometries = NULL;
	info->build_ranges = NULL;
	info->prim_counts = NULL;
	info->prim_offsets = NULL;

	if (info->accel)
	{
		qvkDestroyAccelerationStructureKHR(qvk.device, info->accel, NULL);
		info->accel = NULL;
	}
	// vkpt_model_geometry_has_blas reads it (and the D3D12 backend sets only it)
	info->blas_device_address = 0;
}

void vkpt_append_model_geometry(model_geometry_t* info, uint32_t num_prims, uint32_t prim_offset, const char* model_name)
{
	if (num_prims == 0)
		return;

	if (info->num_geometries >= info->max_geometries)
	{
		Com_WPrintf("Model '%s' exceeds the maximum supported number of meshes (%d)\n", model_name, info->max_geometries);
		return;
	}

	VkAccelerationStructureGeometryKHR geometry = {
		.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
			.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR,
			.geometry = {
				.triangles = {
					.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR,
					.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT,
					.vertexStride = sizeof(vec3),
					.maxVertex = num_prims * 3,
					.indexType = VK_INDEX_TYPE_NONE_KHR
				}
		}
	};

	VkAccelerationStructureBuildRangeInfoKHR build_range = {
		.primitiveCount = num_prims
	};

	uint32_t geom_index = info->num_geometries;

	info->geometries[geom_index] = geometry;
	info->build_ranges[geom_index] = build_range;
	info->prim_counts[geom_index] = num_prims;
	info->prim_offsets[geom_index] = prim_offset;

	++info->num_geometries;
}

static void suballocate_model_blas_memory(model_geometry_t* info, size_t* vbo_size, const char* model_name)
{
	VkAccelerationStructureBuildSizesInfoKHR build_sizes = {
		.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR,
	};

	info->build_sizes = build_sizes;

	if (info->num_geometries == 0)
		return;

	VkAccelerationStructureBuildGeometryInfoKHR blasBuildinfo = {
		.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
		.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
		.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR,
		.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
		.geometryCount = info->num_geometries,
		.pGeometries = info->geometries
	};

	qvkGetAccelerationStructureBuildSizesKHR(qvk.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
		&blasBuildinfo, info->prim_counts, &info->build_sizes);

	if (info->build_sizes.buildScratchSize > buf_accel_scratch.size)
	{
		Com_WPrintf("Model '%s' requires %lu bytes scratch buffer to build its BLAS, while only %zu are available.\n",
			model_name, info->build_sizes.buildScratchSize, buf_accel_scratch.size);

		info->num_geometries = 0;
	}
	else
	{
		*vbo_size = align(*vbo_size, ACCEL_STRUCT_ALIGNMENT);

		info->blas_data_offset = *vbo_size;
		*vbo_size += info->build_sizes.accelerationStructureSize;
	}
}

static void create_model_blas(model_geometry_t* info, VkBuffer buffer, const char* name)
{
	if (info->num_geometries == 0)
		return;

	VkAccelerationStructureCreateInfoKHR blasCreateInfo = {
		.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR,
		.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
		.buffer = buffer,
		.offset = info->blas_data_offset,
		.size = info->build_sizes.accelerationStructureSize,
	};

	_VK(qvkCreateAccelerationStructureKHR(qvk.device, &blasCreateInfo, NULL, &info->accel));
	
	VkAccelerationStructureDeviceAddressInfoKHR  as_device_address_info = {
		.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR,
		.accelerationStructure = info->accel
	};

	info->blas_device_address = qvkGetAccelerationStructureDeviceAddressKHR(qvk.device, &as_device_address_info);
	// a partitioned TLAS keeps its instances' bounds: a new BLAS, maybe at an old address
	ptlas_static_changed();

	if (name)
		ATTACH_LABEL_VARIABLE_NAME(info->accel, ACCELERATION_STRUCTURE_KHR, name);
}

static void build_model_blas(VkCommandBuffer cmd_buf, model_geometry_t* info, size_t first_vertex_offset, const BufferResource_t* buffer)
{
	if (!info->accel)
		return;

	assert(buffer->address);

	uint32_t total_prims = 0;

	for (uint32_t index = 0; index < info->num_geometries; index++)
	{
		VkAccelerationStructureGeometryKHR* geometry = info->geometries + index;

		geometry->geometry.triangles.vertexData.deviceAddress = buffer->address
			+ info->prim_offsets[index] * sizeof(prim_positions_t) + first_vertex_offset;

		total_prims += info->prim_counts[index];
	}

	VkAccelerationStructureBuildGeometryInfoKHR blasBuildinfo = {
		.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
		.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
		.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR,
		.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
		.geometryCount = info->num_geometries,
		.pGeometries = info->geometries,
		.dstAccelerationStructure = info->accel,
		.scratchData = {
			.deviceAddress = buf_accel_scratch.address
		}
	};

	const VkAccelerationStructureBuildRangeInfoKHR* pBlasBuildRange = info->build_ranges;

	qvkCmdBuildAccelerationStructuresKHR(cmd_buf, 1, &blasBuildinfo, &pBlasBuildRange);

	VkMemoryBarrier barrier = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
		.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR
					   | VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR,
		.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR
					   | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR
	};

	/* Same invalid-stage bug as MEM_BARRIER_BUILD_ACCEL in path_tracer.c - see the
	   long note there. On a ray QUERY device VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR
	   is not a legal stage, and the consumers are compute shaders.

	   AND THE SAME SCRATCH HAZARD, which is what actually bites here. This
	   function is called in a row - five times for the BSP geometries, then once
	   per model - and every one of those builds draws scratch from the shared
	   allocation. A barrier that only publishes the finished structure to READERS
	   does not order the NEXT BUILD's scratch writes against this one's, so
	   consecutive calls corrupt each other's intermediate nodes. Validation
	   reports it at map load, once per build:

	     vkCmdBuildAccelerationStructuresKHR(): WRITE_AFTER_WRITE hazard detected.
	     ... writes to scratch buffer ..., previously written by another
	     vkCmdBuildAccelerationStructuresKHR command.

	   Widening the destination to the BUILD stage and the WRITE access is what
	   closes it. Keep this in step with MEM_BARRIER_BUILD_ACCEL - they are the
	   same barrier written out twice, and fixing only one leaves the load path
	   or the frame path broken depending on which was missed. */
	vkCmdPipelineBarrier(cmd_buf, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
		(qvk.use_ray_query
			? (VkPipelineStageFlags)VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
			: (VkPipelineStageFlags)(VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR
			                       | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT))
		| VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1,
		&barrier, 0, 0, 0, 0);
}

/* The world's instance masks, flags and SBT offsets, per geometry: what the
   TLAS instances of the static world and of each brush model carry. API-free
   (the flag bits are the same in DXR), so the D3D12 backend sets them too. */
void vkpt_bsp_mesh_set_instance_flags(bsp_mesh_t* bsp_mesh)
{
	bsp_mesh->geom_opaque.instance_mask = AS_FLAG_OPAQUE;
	bsp_mesh->geom_opaque.instance_flags = VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR;
	bsp_mesh->geom_opaque.sbt_offset = SBTO_OPAQUE;

	bsp_mesh->geom_transparent.instance_mask = AS_FLAG_TRANSPARENT;
	bsp_mesh->geom_transparent.instance_flags = VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR;
	bsp_mesh->geom_transparent.sbt_offset = SBTO_OPAQUE;
	/* holding masked glass (bsp_mesh.c filter_static_masked): every hit asks
	   pt_logic_masked, which takes any hit on a face with no mask - so only a
	   map with such a face pays the candidate tests on its water and glass */
	if (bsp_mesh->transparent_masked)
	{
		bsp_mesh->geom_transparent.instance_flags = VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR;
		bsp_mesh->geom_transparent.sbt_offset = SBTO_MASKED;
	}

	bsp_mesh->geom_masked.instance_mask = AS_FLAG_OPAQUE;
	bsp_mesh->geom_masked.instance_flags = VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR | VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
	bsp_mesh->geom_masked.sbt_offset = SBTO_MASKED;

	bsp_mesh->geom_sky.instance_mask = AS_FLAG_SKY;
	bsp_mesh->geom_sky.instance_flags = VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR;
	bsp_mesh->geom_sky.sbt_offset = SBTO_OPAQUE;

	bsp_mesh->geom_custom_sky.instance_mask = AS_FLAG_CUSTOM_SKY;
	bsp_mesh->geom_custom_sky.instance_flags = VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR;
	bsp_mesh->geom_custom_sky.sbt_offset = SBTO_OPAQUE;

	for (int i = 0; i < bsp_mesh->num_models; i++)
	{
		bsp_model_t* model = bsp_mesh->models + i;

		model->geometry.instance_mask = model->transparent ? bsp_mesh->geom_transparent.instance_mask : bsp_mesh->geom_opaque.instance_mask;
		// not geom_transparent's flags: those are the masked hit's when the world
		// holds masked glass, and this geometry keeps SBTO_OPAQUE unless masked
		model->geometry.instance_flags = model->masked ? bsp_mesh->geom_masked.instance_flags : model->transparent ? VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR : bsp_mesh->geom_opaque.instance_flags;
		model->geometry.sbt_offset = model->masked ? bsp_mesh->geom_masked.sbt_offset : bsp_mesh->geom_opaque.sbt_offset;
	}
}

// THE LIGHT STATISTICS' LAYOUT, at vkpt_light_buffers_create
static uint32_t light_stats_header_words;	// this map's; the per-frame clear starts after it
static void light_stats_load(VkCommandBuffer cmd_buf, const bsp_mesh_t *bsp_mesh);

VkResult
vkpt_vertex_buffer_upload_bsp_mesh(bsp_mesh_t* bsp_mesh)
{
	assert(bsp_mesh);

	vkpt_device_wait_idle();

	// Destroy the world buffer from the previous map.
	buffer_destroy(&qvk.buf_world);
	size_t vbo_size = bsp_mesh->num_primitives * sizeof(VboPrimitive);
	bsp_mesh->vertex_data_offset = vbo_size;
	vbo_size += bsp_mesh->num_primitives * sizeof(prim_positions_t);
	size_t staging_size = vbo_size;

	suballocate_model_blas_memory(&bsp_mesh->geom_opaque,      &vbo_size, "bsp:opaque");
	suballocate_model_blas_memory(&bsp_mesh->geom_transparent, &vbo_size, "bsp:transparent");
	suballocate_model_blas_memory(&bsp_mesh->geom_masked,      &vbo_size, "bsp:masked");
	suballocate_model_blas_memory(&bsp_mesh->geom_sky,         &vbo_size, "bsp:sky");
	suballocate_model_blas_memory(&bsp_mesh->geom_custom_sky,  &vbo_size, "bsp:custom_sky");

	char name[MAX_QPATH];

	for (int i = 0; i < bsp_mesh->num_models; i++)
	{
		bsp_model_t* model = bsp_mesh->models + i;

		Q_snprintf(name, sizeof(name), "bsp:models[%d]", i);
		
		suballocate_model_blas_memory(&model->geometry, &vbo_size, name);
	}
	
	VkResult res = buffer_create(&qvk.buf_world, vbo_size,
		VK_BUFFER_USAGE_TRANSFER_DST_BIT |
		VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
		VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
		VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
		VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
		VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
		VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	
	if (res != VK_SUCCESS) return res;

	ATTACH_LABEL_VARIABLE(qvk.buf_world.buffer, BUFFER);
	ATTACH_LABEL_VARIABLE(qvk.buf_world.memory, DEVICE_MEMORY);

	BufferResource_t staging_buffer;

	res = buffer_create(&staging_buffer, staging_size,
		VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
		VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

	if (res != VK_SUCCESS) return res;

	create_model_blas(&bsp_mesh->geom_opaque,      qvk.buf_world.buffer, "bsp:opaque");
	create_model_blas(&bsp_mesh->geom_transparent, qvk.buf_world.buffer, "bsp:transparent");
	create_model_blas(&bsp_mesh->geom_masked,      qvk.buf_world.buffer, "bsp:masked");
	create_model_blas(&bsp_mesh->geom_sky,         qvk.buf_world.buffer, "bsp:sky");
	create_model_blas(&bsp_mesh->geom_custom_sky,  qvk.buf_world.buffer, "bsp:custom_sky");

	for (int i = 0; i < bsp_mesh->num_models; i++)
	{
		bsp_model_t* model = bsp_mesh->models + i;

		Q_snprintf(name, sizeof(name), "bsp:models[%d]", i);

		create_model_blas(&model->geometry, qvk.buf_world.buffer, name);
	}

	uint8_t* staging_data = buffer_map(&staging_buffer);
	memcpy(staging_data, bsp_mesh->primitives, bsp_mesh->num_primitives * sizeof(VboPrimitive));

	prim_positions_t* positions = (prim_positions_t*)(staging_data + bsp_mesh->vertex_data_offset);  // NOLINT(clang-diagnostic-cast-align)
	for (uint32_t prim = 0; prim < bsp_mesh->num_primitives; ++prim)
	{
		VectorCopy(bsp_mesh->primitives[prim].pos0, positions[prim][0]);
		VectorCopy(bsp_mesh->primitives[prim].pos1, positions[prim][1]);
		VectorCopy(bsp_mesh->primitives[prim].pos2, positions[prim][2]);
	}

	buffer_unmap(&staging_buffer);
	
	VkCommandBuffer cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_graphics);

	VkBufferCopy copyRegion = {
		.size = staging_buffer.size,
	};
	vkCmdCopyBuffer(cmd_buf, staging_buffer.buffer, qvk.buf_world.buffer, 1, &copyRegion);
	
	/* AN ACCELERATION STRUCTURE BUILD READS ITS VERTEX AND INDEX DATA AS
	   SHADER_READ, NOT AS ACCELERATION_STRUCTURE_READ.

	   ACCELERATION_STRUCTURE_READ covers reading the STRUCTURE; the geometry it is
	   built FROM is an ordinary shader read at the build stage. With only the
	   former, the copy above is not ordered against the build that consumes it,
	   and validation reports it every time:

	     vkCmdBuildAccelerationStructuresKHR(): READ_AFTER_WRITE hazard detected.
	     ... reads vertex data VkBuffer [qvk.buf_world.buffer], which was
	     previously written by vkCmdCopyBuffer ... it must allow
	     VK_ACCESS_2_SHADER_READ_BIT accesses at
	     VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR

	   Same family as the invalid dstStageMask fixed in path_tracer.c: a barrier
	   that looks present and does not cover the access it was written for. */
	BUFFER_BARRIER(cmd_buf,
		.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR
		               | VK_ACCESS_SHADER_READ_BIT,
		.buffer = qvk.buf_world.buffer,
		.offset = 0,
		.size = VK_WHOLE_SIZE,
		);

	build_model_blas(cmd_buf, &bsp_mesh->geom_opaque,      bsp_mesh->vertex_data_offset, &qvk.buf_world);
	build_model_blas(cmd_buf, &bsp_mesh->geom_transparent, bsp_mesh->vertex_data_offset, &qvk.buf_world);
	build_model_blas(cmd_buf, &bsp_mesh->geom_masked,      bsp_mesh->vertex_data_offset, &qvk.buf_world);
	build_model_blas(cmd_buf, &bsp_mesh->geom_sky,         bsp_mesh->vertex_data_offset, &qvk.buf_world);
	build_model_blas(cmd_buf, &bsp_mesh->geom_custom_sky,  bsp_mesh->vertex_data_offset, &qvk.buf_world);

	for (int i = 0; i < bsp_mesh->num_models; i++)
		build_model_blas(cmd_buf, &bsp_mesh->models[i].geometry, bsp_mesh->vertex_data_offset, &qvk.buf_world);

	vkpt_bsp_mesh_set_instance_flags(bsp_mesh);

	light_stats_load(cmd_buf, bsp_mesh);

	vkpt_submit_command_buffer(cmd_buf, qvk.queue_graphics, (1 << qvk.device_count) - 1, 0, NULL, NULL, NULL, 0, NULL, NULL, NULL);

	vkpt_device_wait_idle();

	buffer_destroy(&staging_buffer);


	VkDescriptorBufferInfo buf_info = {
		.buffer = qvk.buf_world.buffer,
		.offset = 0,
		.range = bsp_mesh->num_primitives * sizeof(VboPrimitive),
	};

	VkWriteDescriptorSet output_buf_write = {
		.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		.dstSet = qvk.desc_set_vertex_buffer,
		.dstBinding = PRIMITIVE_BUFFER_BINDING_IDX,
		.dstArrayElement = VERTEX_BUFFER_WORLD,
		.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		.descriptorCount = 1,
		.pBufferInfo = &buf_info,
	};

	vkUpdateDescriptorSets(qvk.device, 1, &output_buf_write, 0, NULL);


	return VK_SUCCESS;
}

void vkpt_vertex_buffer_cleanup_bsp_mesh(bsp_mesh_t* bsp_mesh)
{
	vkpt_destroy_model_geometry(&bsp_mesh->geom_opaque);
	vkpt_destroy_model_geometry(&bsp_mesh->geom_transparent);
	vkpt_destroy_model_geometry(&bsp_mesh->geom_masked);
	vkpt_destroy_model_geometry(&bsp_mesh->geom_sky);
	vkpt_destroy_model_geometry(&bsp_mesh->geom_custom_sky);
	
	for (int i = 0; i < bsp_mesh->num_models; i++)
	{
		bsp_model_t* model = bsp_mesh->models + i;

		vkpt_destroy_model_geometry(&model->geometry);
	}
}

/*
=================
barrier_before_shared_upload

PER-FRAME STAGING BUFFER, SINGLE SHARED DESTINATION.

Both of the uploads below follow the same shape: the staging buffer is indexed
by current_frame_index, but the destination is one buffer that every frame
overwrites. MAX_FRAMES_IN_FLIGHT is 2, so frame N+1 reaches the copy while frame
N's trace submission is still reading the same bytes. The frame fence only
proves the frame TWO back has finished, and the transfer submission waits on no
semaphore of its own, so nothing ordered the write against either the previous
write or the previous frame's reads. Validation reports the write-vs-write half
across submissions:

  vkQueueSubmit(): WRITE_AFTER_WRITE hazard detected.
  vkCmdCopyBuffer[PROFILER_UPLOAD_LIGHTS] ... writes to VkBuffer ..., which was
  previously written by another vkCmdCopyBuffer[PROFILER_UPLOAD_LIGHTS] command.

The read-vs-write half is the one that shows. For the light buffer that is every
light sample in the path tracer AND in the fog, so a frame can shade half
against the lights it was built with and half against the next frame's. For the
IQM matrices it is worse than cosmetic: they are consumed by
vkpt_instance_geometry, which writes the instanced position buffer that the
dynamic BLASes are then built over, so a torn matrix buffer becomes wrong vertex
positions inside an acceleration structure.

A barrier is sufficient rather than a semaphore because the engine picks a
transfer queue in the GRAPHICS family whenever it can (see the queue selection
in main.c) and a pipeline barrier orders against all prior commands on the same
queue, earlier submissions included. When the families genuinely differ the
reader stages are dropped: naming a graphics or compute stage in a command
buffer on a transfer-only queue is illegal, and that case has the semaphore it
already has.
=================
*/
static void
barrier_before_shared_upload(VkCommandBuffer cmd_buf, VkBuffer buffer, VkDeviceSize size)
{
	const bool transfer_is_graphics = (qvk.queue_idx_transfer == qvk.queue_idx_graphics);

	const VkPipelineStageFlags reader_stages = !transfer_is_graphics ? 0
		: (qvk.use_ray_query
			? (VkPipelineStageFlags)VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
			: (VkPipelineStageFlags)(VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR
			                       | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT));

	VkBufferMemoryBarrier before_copy = {
		.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
		.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT
		               | (transfer_is_graphics ? VK_ACCESS_SHADER_READ_BIT : 0),
		.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
		.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
		.buffer = buffer,
		.offset = 0,
		.size = size,
	};

	vkCmdPipelineBarrier(cmd_buf,
		VK_PIPELINE_STAGE_TRANSFER_BIT | reader_stages,
		VK_PIPELINE_STAGE_TRANSFER_BIT,
		0, 0, NULL, 1, &before_copy, 0, NULL);
}

/*
=================
WHAT THE LIGHT AND IQM UPLOADS COPY - pt_upload_ranges, default 1 (0 = whole
buffers, exactly as before).

Both used to copy their entire staging buffer every frame: sizeof(LightBuffer) is
~16 MB, 12.8 MB of it light_list_lights, plus 1.5 MB of IqmMatrixBuffer - all on
the transfer queue at PCIe speed (the 0.64-0.75 ms "upload lights" row) to move
what is usually a fraction of that.

The two big list arrays and the IQM matrices are now copied only as far as the
CPU has EVER written into EITHER staging buffer since they were created - a
high-water mark, deliberately not this frame's count. That is what makes this
exact rather than "enough for what the shaders should read". The staging buffers
alternate, so the bytes past this frame's used range are whatever an older frame
left in staging[cur], and the whole-buffer copy put exactly those on the device.
Copying up to the high-water mark from the same staging buffer puts the same
bytes there, so after every upload the device holds what the old full copy left
in every byte any CPU code ever wrote. Past the mark neither staging buffer has
been written at all, by this code or the old - and the first upload after the
buffers are created is still a full copy, so the device holds a staging buffer's
initial contents there rather than its own.

Everything else in LightBuffer - the material table, the Quake III programs,
both offset tables, the styles and the three cluster masks - is still copied
whole. light_polys is not a prefix - the fog-only lights sit at its top - so it
goes as two marks (2026-11-30, MAX_LIGHT_POLYS 8192 -> 32768 for GitHub #35):
from the bottom up to the most world and model lights ever written, and from
the lowest fog-only light ever written to the top. Between the two nothing was
written since the marks were reset, by the same argument as the lists. A third
region when the two do not meet.

THE MARKS START OVER WITH EVERY MAP (11-22, vkpt_begin_registration). They were
kept from renderer start, so one map with big lists - a Quake 1 or III map, a
rerelease map lit everywhere - left every later map copying that many bytes a
frame, over PCIe from D3D12's upload heap, in the profiler's "frame setup"
(UPLOAD_LIGHTS). The reset makes the next upload whole, as at creation, so the
argument above still holds from there; and the lists are written again every
frame, so no shader reads past this map's counts in any case.

barrier_before_shared_upload still names the whole buffer; it orders against the
previous frame's copy and reads, and a superset range is always correct.
=================
*/
static cvar_t* cvar_pt_upload_ranges = NULL;

static struct {
	uint32_t light_list_hw;      // light_list_lights entries ever written to a light staging buffer
	uint32_t fog_list_hw;        // fog_light_list_lights entries, likewise
	uint32_t light_poly_hw;      // light_polys from 0 up (world + model lights), likewise
	uint32_t fog_poly_low;       // the lowest fog-only light written (they fill down from the top)
	uint32_t iqm_hw;             // IQM matrices ever staged - main.c reports these
	bool     iqm_tracked;        // main.c has reported its IQM staging writes since creation
	bool     light_full_pending; // first upload after the buffers were (re)created
	bool     iqm_full_pending;
	uint32_t device_lists;       // the kept lists' build the device's light_list_lights holds, 0 = not known
} upload_ranges;

static void lcache_invalidate(void);
static uint32_t lcache_staged_build(void);

/* THE KEPT LISTS AND THIS FRAME'S (pt_light_list_split, main.c; Matt, 2026-12-12,
   mg3/map5: frame set-up past 20 ms in spikes, "I don't understand why the
   uploading of the lights is such a bottle neck and why it needs to be done on
   every frame", then "is there a way to only load the lights that a play has the
   possibility of seeing?"). The kept lists (THE LIGHT LISTS ARE KEPT) held every
   model light, and a model light that changed cluster - a muzzle flash, a rocket,
   a monster with a glowing part, one more light coming or going - built them all
   again: on map5 6.5 million entries, 12-15 ms, uploaded whole, 3 to 5 frames of
   every 64. The PVS does not cut it: two hops of it keep 96% of map5's entries
   (scratchpad pvshops.py).

   So the model lights come in two parts. main.c puts first the ones that stay
   put - its fixtures (torches, braziers, brush models' glows, placed lights) that
   have not changed cluster for pt_light_list_split_hold seconds - and those go in
   the kept lists, built again only when THEY change. The rest - flashes,
   projectiles, monsters, a lift's lamp while it rides - get small lists of their
   own every frame, built here (dlist_frame), past the kept lists and copied up
   every frame (vkpt_light_upload_regions' 4th region), cluster c's at
   light_list_dyn_offsets[c] .. [c + 1]. The shaders read a cluster's kept part
   and then this frame's as one list (vertex_buffer.h cluster_list), and every
   kept light's index is below every one of this frame's, so the one list is the
   one it was: the same lights in the same order - the same odds for each, the
   fog's searches and the light statistics' places as before. The light pins
   (pt_light_pin) are made every frame from the kept lights' best of each
   cluster (found with the kept lists) and this frame's lights.
   main.c says how many are kept (vkpt_light_lists_split); -1 = no split, the
   lists as before, and light_list_dyn_offsets all 0. */
#define DLIST_RESERVE (1 << 20)     // at most this much of the kept lists' room kept for this frame's
static int dlist_kept = -1;

void vkpt_light_lists_split(int kept)
{
	dlist_kept = kept;
}

static struct {
	// this frame's runs: consecutive lights in one cluster, of one kind (lcache's rules)
	int*      run_first;
	int*      run_count;        // 0 = left out (no room)
	int*      run_cluster;
	uint8_t*  run_poly;
	float*    run_box;
	int*      run_reached;
	int       runs_allocated;
	int*      dest_runs;        // the runs each cluster sees, cluster by cluster
	size_t    dest_runs_allocated;
	int*      dest_start;       // num_clusters + 1
	int*      dest_fill;
	int*      counts;           // each cluster's entries
	int       clusters_allocated;

	bool      on;               // this frame's lists are split
	uint32_t  base, end;        // this frame's in light_list_lights: the pin table, then the lists
	uint32_t  pin_base;
	int       pin_slots;        // 0 = no table
	int       lights;           // this frame's lights
} dlist;

static void reset_upload_ranges(void)
{
	memset(&upload_ranges, 0, sizeof(upload_ranges));
	upload_ranges.fog_poly_low = MAX_LIGHT_POLYS;   // none
	upload_ranges.light_full_pending = true;
	upload_ranges.iqm_full_pending = true;
	// new staging buffers or a new map: the kept light lists are void (THE LIGHT LISTS ARE KEPT)
	lcache_invalidate();
}

static inline bool upload_ranges_enabled(void)
{
	return !cvar_pt_upload_ranges || cvar_pt_upload_ranges->integer != 0;
}

void vkpt_upload_ranges_reset(void)
{
	reset_upload_ranges();
}

/* A new map (vkpt_begin_registration): the marks start over and the next uploads
   are whole, as for new buffers - but iqm_tracked stays. It says main.c reports its
   IQM writes at all, not that this map has any skeletal model; cleared, a map with
   none would copy the whole IqmMatrixBuffer every frame until one appeared. */
void vkpt_upload_ranges_new_map(void)
{
	const bool iqm_tracked = upload_ranges.iqm_tracked;
	reset_upload_ranges();
	upload_ranges.iqm_tracked = iqm_tracked;
}

/* THE LISTS ONLY WHEN THEY CHANGED (2026-11-26, Team Arena's demos with the
   profiler on). light_list_lights went up to the mark every frame, unchanged or
   not: 1.5 million entries on mpteam1, 6 MB a frame read from D3D12's upload heap
   over PCIe, ~0.2 of the 0.29 ms UPLOAD_LIGHTS. The device's light buffer is one
   buffer, and the kept lists (THE LIGHT LISTS ARE KEPT) say which build each frame
   slot's staging holds. When this slot holds the current build and the device
   already took that build from a slot that held it, the device's lists are that
   build entry for entry, so they are not copied. Past the build's last entry the
   device may then keep an older build's leftovers, where the old copy would have
   put this slot's: below the mark but past light_list_offsets[num_clusters], which
   no shader reads. Any other writer of the lists (the menu's, pt_light_list_cache
   0) leaves its slot holding no build (lcache_slot_dirty), and they are copied. */
uint32_t
vkpt_light_upload_regions(uint64_t offsets[VKPT_LIGHT_UPLOAD_REGIONS], uint64_t sizes[VKPT_LIGHT_UPLOAD_REGIONS])
{
	const uint32_t staged = lcache_staged_build();

	if (upload_ranges.light_full_pending || !upload_ranges_enabled())
	{
		offsets[0] = 0;
		sizes[0] = sizeof(LightBuffer);
		upload_ranges.light_full_pending = false;
		upload_ranges.device_lists = staged;
		return 1;
	}

	const bool lists_held = staged != 0 && upload_ranges.device_lists == staged;
	upload_ranges.device_lists = staged;

	// material table, light_polys, light_list_offsets, light_list_lights up to the mark
	// (unless the device holds them already)
	const uint64_t head_end = offsetof(LightBuffer, light_list_lights)
		+ (lists_held ? 0 : (uint64_t)upload_ranges.light_list_hw * sizeof(uint32_t));

	// light_polys: the world and model lights from the bottom, the fog-only ones
	// at the top; nothing written between them
	const uint64_t poly_start = offsetof(LightBuffer, light_polys);
	const uint64_t poly_size = sizeof(((LightBuffer *)0)->light_polys) / MAX_LIGHT_POLYS;
	const uint64_t low_end = poly_start + (uint64_t)min(upload_ranges.light_poly_hw, (uint32_t)MAX_LIGHT_POLYS) * poly_size;
	const uint64_t high_start = poly_start + (uint64_t)min(upload_ranges.fog_poly_low, (uint32_t)MAX_LIGHT_POLYS) * poly_size;

	// light_styles, the three masks, fog_light_list_offsets, fog_light_list_lights up to the mark
	const uint64_t tail_start = offsetof(LightBuffer, light_styles);
	const uint64_t tail_end = offsetof(LightBuffer, fog_light_list_lights)
		+ (uint64_t)upload_ranges.fog_list_hw * sizeof(uint32_t);

	uint32_t n = 0;
	if (low_end >= high_start)
	{
		offsets[n] = 0;
		sizes[n++] = head_end;
	}
	else
	{
		offsets[n] = 0;
		sizes[n++] = low_end;
		offsets[n] = high_start;
		sizes[n++] = head_end - high_start;
	}
	offsets[n] = tail_start;
	sizes[n++] = tail_end - tail_start;

	// this frame's part of the lists (THE KEPT LISTS AND THIS FRAME'S), past what
	// the head copied
	if (dlist.on)
	{
		uint32_t from = dlist.base;
		if (!lists_held)
			from = max(from, min(upload_ranges.light_list_hw, (uint32_t)MAX_LIGHT_LIST_NODES));
		if (dlist.end > from)
		{
			offsets[n] = offsetof(LightBuffer, light_list_lights) + (uint64_t)from * sizeof(uint32_t);
			sizes[n++] = (uint64_t)(dlist.end - from) * sizeof(uint32_t);
		}
	}
	return n;
}

/* main.c writes the IQM staging buffer, so it has to say how far. Called right
   after that memcpy with the number of matrices it copied. Until the first call
   the upload stays a full copy, so a main.c without the call is merely slow. */
void
vkpt_iqm_matrix_buffer_staged(uint32_t num_matrices)
{
	upload_ranges.iqm_hw = max(upload_ranges.iqm_hw, min(num_matrices, (uint32_t)MAX_IQM_MATRICES));
	upload_ranges.iqm_tracked = true;
}

VkResult
vkpt_light_buffer_upload_staging(VkCommandBuffer cmd_buf)
{
	BufferResource_t* staging = qvk.buf_light_staging + qvk.current_frame_index;

	assert(!staging->is_mapped);

	barrier_before_shared_upload(cmd_buf, qvk.buf_light.buffer, sizeof(LightBuffer));

	uint64_t offsets[VKPT_LIGHT_UPLOAD_REGIONS], sizes[VKPT_LIGHT_UPLOAD_REGIONS];
	const uint32_t num_regions = vkpt_light_upload_regions(offsets, sizes);
	VkBufferCopy regions[VKPT_LIGHT_UPLOAD_REGIONS];
	for (uint32_t i = 0; i < num_regions; i++)
		regions[i] = (VkBufferCopy){ offsets[i], offsets[i], sizes[i] };

	vkCmdCopyBuffer(cmd_buf, staging->buffer, qvk.buf_light.buffer, num_regions, regions);

	// this frame's counts start from zero; the header (THE LIGHT STATISTICS' LAYOUT) stays
	int buffer_idx = qvk.frame_counter % 3;
	const VkDeviceSize stats_header_bytes = (VkDeviceSize)light_stats_header_words * sizeof(uint32_t);
	if (qvk.buf_light_stats[buffer_idx].buffer && qvk.buf_light_stats[buffer_idx].size > stats_header_bytes)
	{
		vkCmdFillBuffer(cmd_buf, qvk.buf_light_stats[buffer_idx].buffer, stats_header_bytes,
		                qvk.buf_light_stats[buffer_idx].size - stats_header_bytes, 0);
	}

	return VK_SUCCESS;
}

// Up to the high-water mark - see WHAT THE LIGHT AND IQM UPLOADS COPY. Zero
// when no skeletal model has been staged yet, and then there is nothing the
// device does not already hold. Both backends' uploads.
uint64_t
vkpt_iqm_upload_size(void)
{
	if (upload_ranges.iqm_full_pending || !upload_ranges.iqm_tracked || !upload_ranges_enabled())
	{
		upload_ranges.iqm_full_pending = false;
		return sizeof(IqmMatrixBuffer);
	}

	return (uint64_t)upload_ranges.iqm_hw * (sizeof(IqmMatrixBuffer) / MAX_IQM_MATRICES);
}

VkResult
vkpt_iqm_matrix_buffer_upload_staging(VkCommandBuffer cmd_buf)
{
	BufferResource_t* staging = qvk.buf_iqm_matrices_staging + qvk.current_frame_index;

	assert(!staging->is_mapped);

	/* Same per-frame-staging / shared-destination race as the light buffer, and
	   with a sharper consequence - see barrier_before_shared_upload. */
	barrier_before_shared_upload(cmd_buf, qvk.buf_iqm_matrices.buffer, sizeof(IqmMatrixBuffer));

	VkBufferCopy copyRegion = {
		.size = vkpt_iqm_upload_size(),
	};

	if (copyRegion.size)
		vkCmdCopyBuffer(cmd_buf, staging->buffer, qvk.buf_iqm_matrices.buffer, 1, &copyRegion);

	return VK_SUCCESS;
}

static int local_light_counts[MAX_MAP_LEAFS];
static int cluster_light_counts[MAX_MAP_LEAFS];
static int light_list_tails[MAX_MAP_LEAFS];

/* Model lights that would not fit the light lists are left out: said once,
   and again only after the lists have fitted since (it was every frame). */
static bool light_list_overflow_said;

static void light_list_fit(uint32_t required)
{
	if (required <= MAX_LIGHT_LIST_NODES)
	{
		light_list_overflow_said = false;
		return;
	}
	if (!light_list_overflow_said)
		Com_WPrintf("Insufficient light interaction buffer size (%u needed, %d held): the model lights "
		            "are left out. Increase MAX_LIGHT_LIST_NODES.\n", required, MAX_LIGHT_LIST_NODES);
	light_list_overflow_said = true;
}
static int max_model_lights;

void vkpt_light_buffer_reset_counts()
{
	max_model_lights = 0;
}

/* MODEL LIGHTS PAST THE LISTS' ROOM: THE NEAREST KEPT (pt_light_list_trim, live).
   Every model light goes into the list of every cluster that sees its own - no
   facing test, no distance - and a Quake 1 map's clusters are runs of up to ten
   of its leaves (bsp_q1.c Q1_MAX_CLUSTERS), each seeing whatever any of them sees:
   a quarter of Call of the Machine's map5 from most places. Its 156 wall torches
   are 86 glowing triangles each (flame.mdl under quake1.mat's painted glow), and
   from 43% of the places a player can stand, the flames the server sends needed
   more entries than the lists hold - map5 up to 15.3 million of 8.4, map6 10.5;
   map7 7.5 before its monsters' and items' glows; map8 and the boss map 2.3 and
   4.7 (counted offline from the maps). Past the room, inject_model_lights and the
   kept lists left out EVERY model light, so the flashlight, the flares and 'mat
   author''s light went dark along with the torches: GitHub #42, Alfmaron
   2026-12-09, "On map5 Requiem Flashlight doesn't work. Also don't work on 6,7.
   Works on 8 and boss. Also doesn't work: mat author light on."
   Now, past the room, the model lights go in until it is full: the sphere and spot
   lights first (the flashlight, flares, muzzle flashes, placed lights), then the
   rest nearest the eye first; the farthest are left out. While it trims, the kept
   lists are built again when the eye changes cluster. Room is kept for the light
   pins. pt_light_list_trim 0: every model light left out, as before. */
static cvar_t* cvar_pt_light_list_trim;

/* MODEL LIGHTS PAST THE LISTS' ROOM: FIRST, ONLY AS FAR AS THEY REACH
   (pt_light_list_reach, world units, live; 0 = off). The trim above kept the
   lists FULL - 8.37 million entries on map5 - and kept the nearest to the eye,
   so they were built again at every cluster the eye walked into, and every
   build wrote all of them and staged them into each frame slot again. Matt's
   profile on map5, 2026-12-10: "light lists" 12.45 ms this frame (5.03 avg),
   built 23 of the last 64 frames, in 30 ms CPU spikes. Now, past the room, a
   glowing model triangle (DYNLIGHT_POLYGON: a torch's flame, a beam, a quad)
   goes only into the clusters of its PVS whose box comes within this many
   units of it. A flame's light at 1024 units is 1/100th of what it is at 100,
   under a map's own lights. Counted offline (scratchpad reach/reach_e.py, the
   torches the server sends from each spot): map5's worst spot 15.3 million
   entries -> 6.2 million at 1024, map6 10.5 -> 4.5; none over the room, so no
   trim and nothing that hangs on where the eye is. The sphere and spot lights
   - the flashlight, flares, muzzle flashes, placed lights - and the stained
   glass windows keep their whole PVS, and a cluster with no faces (no box)
   gets every light it saw before. Only past the room: a map whose lights fit
   is listed exactly as before. Still over with the reach: the trim, on what
   is left. */
static cvar_t* cvar_pt_light_list_reach;

static int reach_units(void)
{
	const int r = cvar_pt_light_list_reach ? cvar_pt_light_list_reach->integer : 1024;
	return r > 0 ? r : 0;
}

static struct {
	const bsp_t* bsp;           // the map pvs_size is for
	unsigned     checksum;
	int          nc;
	int*         pvs_size;      // each cluster's PVS, in clusters; -1 = not counted yet
	int          pvs_allocated;
	uint8_t*     keep;          // each model light: 1 = in the lists
	int*         order;
	float*       key;           // what order sorts by
	int          allocated;
	bool         said;
} trim;

static int trim_mode(void)
{
	return cvar_pt_light_list_trim ? cvar_pt_light_list_trim->integer : 1;
}

static int trim_pvs_size(bsp_t* bsp, int nc, int c)
{
	if (trim.bsp != bsp || trim.checksum != bsp->checksum || trim.nc != nc)
	{
		if (nc > trim.pvs_allocated)
		{
			trim.pvs_allocated = nc;
			trim.pvs_size = Z_Realloc(trim.pvs_size, sizeof(int) * nc);
		}
		for (int i = 0; i < nc; i++)
			trim.pvs_size[i] = -1;
		trim.bsp = bsp;
		trim.checksum = bsp->checksum;
		trim.nc = nc;
	}
	if (trim.pvs_size[c] < 0)
	{
		const byte* mask = BSP_GetPvs(bsp, c);
		int n = 0;
		for (int j = 0; mask && j < bsp->visrowsize; j++)
		{
			if (!mask[j])
				continue;
			for (int k = 0; k < 8; k++)
				if ((mask[j] & (1 << k)) && j * 8 + k < nc)
					n++;
		}
		trim.pvs_size[c] = n;
	}
	return trim.pvs_size[c];
}

static int trim_compare(const void* a, const void* b)
{
	const int ia = *(const int*)a, ib = *(const int*)b;
	const float ka = trim.key[ia], kb = trim.key[ib];
	return ka < kb ? -1 : ka > kb ? 1 : ia - ib;
}

// the eye's cluster, which a trimmed build depends on; -1 when not known
static int trim_eye_cluster(bsp_t* bsp)
{
	if (!bsp || !bsp->nodes || !vkpt_refdef.fd)
		return -1;
	const mleaf_t* leaf = BSP_PointLeaf(bsp->nodes, vkpt_refdef.fd->vieworg);
	return leaf ? leaf->cluster : -1;
}

// Which model lights go in the lists (keep[n] = 1), given (room) entries for all of
// them; NULL when they all fit, or with pt_light_list_trim 0. (cost): each light's
// entries, when not its whole PVS (THEN ONLY AS FAR AS THEY REACH); NULL = its PVS.
static const uint8_t*
trim_model_lights(bsp_t* bsp, int nc, uint32_t room, int num_model_lights, const light_poly_t* lights,
                  const int* cost_of)
{
	if (!trim_mode() || !bsp || num_model_lights <= 0 || nc <= 0)
		return NULL;

#define TRIM_COST(n) (cost_of ? (uint64_t)max(cost_of[n], 0) : (uint64_t)trim_pvs_size(bsp, nc, lights[n].cluster))
	uint64_t need = 0;
	for (int n = 0; n < num_model_lights; n++)
	{
		const int c = lights[n].cluster;
		if (c >= 0 && c < nc)
			need += TRIM_COST(n);
	}
	if (need <= room)
	{
		trim.said = false;
		return NULL;
	}

	if (num_model_lights > trim.allocated)
	{
		trim.allocated = max(num_model_lights, trim.allocated * 2);
		trim.keep = Z_Realloc(trim.keep, trim.allocated);
		trim.order = Z_Realloc(trim.order, sizeof(int) * trim.allocated);
		trim.key = Z_Realloc(trim.key, sizeof(float) * trim.allocated);
	}

	// the sphere and spot lights first (key below 0), nearest first; then the rest
	vec3_t eye = { 0.f, 0.f, 0.f };
	if (vkpt_refdef.fd)
		VectorCopy(vkpt_refdef.fd->vieworg, eye);
	int m = 0;
	for (int n = 0; n < num_model_lights; n++)
	{
		trim.keep[n] = 0;
		const int c = lights[n].cluster;
		if (c < 0 || c >= nc)
			continue;
		vec3_t d;
		VectorSubtract(lights[n].positions, eye, d);
		const float d2 = DotProduct(d, d);
		const bool placed = lights[n].type == DYNLIGHT_SPHERE || lights[n].type == DYNLIGHT_SPOT;
		trim.key[n] = placed ? -1.f / (1.f + d2) : d2;
		trim.order[m++] = n;
	}
	qsort(trim.order, m, sizeof(int), trim_compare);

	uint64_t used = 0;
	int kept = 0;
	for (int i = 0; i < m; i++)
	{
		const int n = trim.order[i];
		const uint64_t cost = TRIM_COST(n);
		if (used + cost > room)
			continue;
		used += cost;
		trim.keep[n] = 1;
		kept++;
	}

	if (!trim.said)
		Com_WPrintf("The model lights need %llu light list entries and %u are left: the %d farthest of %d "
		            "model lights are left out (pt_light_list_trim).\n",
		            (unsigned long long)need, room, m - kept, m);
	trim.said = true;
	return trim.keep;
#undef TRIM_COST
}

// Both list builders return how many light_list_lights entries they wrote, for
// the upload's high-water mark.
static uint32_t copy_bsp_lights(bsp_mesh_t* bsp_mesh, LightBuffer *lbo)
{
	// Copy the BSP light lists verbatim
	memcpy(lbo->light_list_lights, bsp_mesh->cluster_lights, sizeof(uint32_t) * bsp_mesh->cluster_light_offsets[bsp_mesh->num_clusters]);
	memcpy(lbo->light_list_offsets, bsp_mesh->cluster_light_offsets, sizeof(uint32_t) * (bsp_mesh->num_clusters + 1));
	// Store the light counts in the light counts history entry for the current frame
	uint *sample_light_counts = (uint *)vkpt_prep_backend->map_staging(VKPT_STAGING_LIGHT_COUNTS);
	for (int c = 0; c < bsp_mesh->num_clusters; c++)
	{
		sample_light_counts[c] = bsp_mesh->cluster_light_offsets[c + 1] - bsp_mesh->cluster_light_offsets[c];
	}
	vkpt_prep_backend->unmap_staging(VKPT_STAGING_LIGHT_COUNTS);

	return bsp_mesh->cluster_light_offsets[bsp_mesh->num_clusters];
}

static uint32_t
inject_model_lights(bsp_mesh_t* bsp_mesh, bsp_t* bsp, int num_model_lights, light_poly_t* transformed_model_lights, int model_light_offset, LightBuffer *lbo)
{
	uint32_t *dst_list_offsets = lbo->light_list_offsets;
	uint32_t *dst_lists = lbo->light_list_lights;

	memset(local_light_counts, 0, bsp_mesh->num_clusters * sizeof(int));
	memset(cluster_light_counts, 0, bsp_mesh->num_clusters * sizeof(int));

	// past the lists' room, the nearest (MODEL LIGHTS PAST THE LISTS' ROOM)
	const uint32_t static_entries = (uint32_t)bsp_mesh->cluster_light_offsets[bsp_mesh->num_clusters];
	const uint8_t* keep = trim_model_lights(bsp, bsp_mesh->num_clusters,
	                                        static_entries < MAX_LIGHT_LIST_NODES ? MAX_LIGHT_LIST_NODES - static_entries : 0,
	                                        num_model_lights, transformed_model_lights, NULL);

	// Count the number of model lights per cluster

	for (int nlight = 0; nlight < num_model_lights; nlight++)
	{
		if (keep && !keep[nlight])
			continue;
		local_light_counts[transformed_model_lights[nlight].cluster]++;
	}

	// Count the number of model lights visible from each cluster, using the PVS

	for (int c = 0; c < bsp_mesh->num_clusters; c++)
	{
		if (local_light_counts[c])
		{
			const byte* mask = BSP_GetPvs(bsp, c);

			for (int j = 0; j < bsp->visrowsize; j++) {
				if (mask[j]) {
					for (int k = 0; k < 8; ++k) {
						if (mask[j] & (1 << k))
							cluster_light_counts[j * 8 + k] += local_light_counts[c];
					}
				}
			}
		}
	}

	// Count the total required list size

	int required_size = bsp_mesh->cluster_light_offsets[bsp_mesh->num_clusters];
	for (int c = 0; c < bsp_mesh->num_clusters; c++)
	{
		required_size += cluster_light_counts[c];
	}

	// See if we have enough room in the interaction buffer

	light_list_fit((uint32_t)required_size);
	if (required_size > MAX_LIGHT_LIST_NODES)
	{
		// Copy the BSP light lists verbatim
		return copy_bsp_lights(bsp_mesh, lbo);
	}
	
	// Store the light counts in the light counts history entry for the current frame
	uint *sample_light_counts = (uint *)vkpt_prep_backend->map_staging(VKPT_STAGING_LIGHT_COUNTS);

	// Copy the static light lists, and make room in these lists to inject the model lights

	int tail = 0;
	for (int c = 0; c < bsp_mesh->num_clusters; c++)
	{
		int original_size = bsp_mesh->cluster_light_offsets[c + 1] - bsp_mesh->cluster_light_offsets[c];

		dst_list_offsets[c] = tail;
		memcpy(dst_lists + tail, bsp_mesh->cluster_lights + bsp_mesh->cluster_light_offsets[c], sizeof(uint32_t) * original_size);
		tail += original_size;
		
		assert(tail + cluster_light_counts[c] < MAX_LIGHT_LIST_NODES);
		
		light_list_tails[c] = tail;
		tail += cluster_light_counts[c];

		sample_light_counts[c] = original_size + cluster_light_counts[c];
	}
	dst_list_offsets[bsp_mesh->num_clusters] = tail;

	vkpt_prep_backend->unmap_staging(VKPT_STAGING_LIGHT_COUNTS);

	// Write the model light indices into the light lists

	for (int nlight = 0; nlight < num_model_lights; nlight++)
	{
		if (keep && !keep[nlight])
			continue;
		const byte* mask = BSP_GetPvs(bsp, transformed_model_lights[nlight].cluster);

		for (int j = 0; j < bsp->visrowsize; j++) {
			if (mask[j]) {
				for (int k = 0; k < 8; ++k) {
					if (mask[j] & (1 << k))
					{
						int other_cluster = j * 8 + k;
						int list_index = light_list_tails[other_cluster]++;
						// assert we're not writing into the space reserved for following cluster
						assert(list_index < dst_list_offsets[other_cluster + 1]);
						dst_lists[list_index] = model_light_offset + nlight;
					}
				}
			}
		}
	}

#if defined(USE_DEBUG)
	// Verify tight packing
	for (int c = 0; c < bsp_mesh->num_clusters; c++)
	{
		int list_start = dst_list_offsets[c];
		int list_end = dst_list_offsets[c + 1];
		int original_size = bsp_mesh->cluster_light_offsets[c + 1] - bsp_mesh->cluster_light_offsets[c];
		assert(list_end - list_start == original_size + cluster_light_counts[c]);
	}
#endif

	// Every entry below the last offset is written, either from a static list or
	// by the injection loop, and none above it.
	return (uint32_t)tail;
}

/* THE LIGHT LISTS ARE KEPT (issue #31, 2026-11-24). Matt's q3dm0 profile, with the
   lights row split: "light lists" 2.9-3.3 ms of its 3.4, the Quake III glows 0.2.
   Every frame inject_model_lights wrote every cluster's whole list - 1.35 million
   entries on q3dm0: the static lists copied, then 910 model lights scattered into
   every cluster that sees them - straight into the light staging. That is an
   upload heap on D3D12 and host-visible memory on Vulkan, write-combined, where
   scattered writes are at their slowest. And nearly always the same numbers as
   the frame before: the lists depend on the map and on which cluster each model
   light is in, nothing else.

   Now they are built in ordinary memory, and again only when those clusters
   change (or the map, or the staging buffers - reset_upload_ranges). Each
   cluster's list is written start to end, its model lights taken in runs of
   consecutive lights in one cluster, so the entries come out exactly as
   inject_model_lights wrote them. A frame slot's staging is written only when it
   does not already hold this build, in two sequential copies. The light counts
   history still gets its entry every frame. pt_light_list_cache 0 = the old way. */
#define LCACHE_SLOTS 4

static cvar_t* cvar_pt_light_list_cache;

/* LIGHT PINS (pt_light_pin; the samplers' side is light_lists.h's PINNED LIGHTS).
   A placed light is one entry in a list that, in a Doom 3 room, holds ~2,000 glow
   polys, and each draw looks at one stratum of the list: 8 entries (16 in
   ReSTIR). So the lamp is a candidate in ~1 draw in 250 and comes back 250x as
   bright when it is - Matt, 2026-12-01: placed lights "look really noisy and
   unstable", more so than the emissives (a glow is many entries, in many strata).
   Each cluster names up to pt_light_pin (LIGHT_PIN_MAX) of the sphere and spot
   lights in its list - the light editor's, Doom 3's bound lights, muzzle flashes,
   Flow's - and both samplers take those as candidates every draw. Picked by their
   light at the cluster: luminance x radius^2 / (distance to the cluster's box^2 +
   radius^2). The table sits after the lists in light_list_lights, slots entries a
   cluster, ~0u = none; the UBO's light_pin_base / light_pin_slots say where
   (vkpt_light_pins). Built with the kept lists, so a pin is always an entry of
   its own cluster's list. A list of 8 or fewer has none: the samplers already
   take the whole of it. 0 = off, the old sampling exactly. */
static cvar_t* cvar_pt_light_pin;

static int light_pins_wanted(void)
{
	int k = cvar_pt_light_pin ? cvar_pt_light_pin->integer : 0;
	return k < 0 ? 0 : (k > LIGHT_PIN_MAX ? LIGHT_PIN_MAX : k);
}

// whether this frame's lists came from the kept build, which is what has pins
static bool lcache_staged_this_frame;

static struct {
	int*      lists;            // light_list_lights as built
	size_t    lists_allocated;
	int*      offsets;          // light_list_offsets, num_clusters + 1
	int*      counts;           // each cluster's entries, for the light counts history
	int       clusters_allocated;
	uint32_t  tail;             // entries in `lists`

	// what it was built from
	bool      built;
	bool      injected;         // the model-light path (max_model_lights > 0)
	const int* static_lists;    // bsp_mesh cluster_lights
	uint32_t  static_total;
	int       num_clusters;
	int       model_light_offset;
	int*      key_clusters;     // each model light's cluster
	int       key_count, key_allocated;
	// MODEL LIGHTS PAST THE LISTS' ROOM: the pt_light_list_trim it was built with,
	// and the eye's cluster when it trimmed (-1: it did not)
	int       trim_mode;
	int       trim_cluster;
	// THEN ONLY AS FAR AS THEY REACH: the pt_light_list_reach it was built with
	int       reach;
	bool      reach_said;

	uint32_t  generation;                   // bumped by every build, never 0
	uint32_t  slot_generation[LCACHE_SLOTS]; // the build each frame slot's staging holds; 0 = not known

	// the build's runs: consecutive model lights in one cluster
	int*      run_first;
	int*      run_count;
	int*      run_cluster;
	uint8_t*  run_poly;         // its lights are glowing triangles (the reach applies)
	float*    run_box;          // their corners' box: mins, maxs (6 a run)
	int*      run_reached;      // clusters it lights under the reach
	int*      light_run;        // each model light's run, -1 = none
	int*      light_cost;       // each model light's entries under the reach (the trim's cost)
	int       runs_allocated;
	int*      dest_runs;        // the runs each cluster sees, cluster by cluster, in order
	size_t    dest_runs_allocated;

	// LIGHT PINS: what pt_light_pin was, and the table (in `lists`, after the lists)
	int       pin_want;
	int       pin_slots;        // per cluster; 0 = no table
	uint32_t  pin_base;
	int       pinned_clusters;  // clusters with at least one

	// THE KEPT LISTS AND THIS FRAME'S: built for a split (lists hold only the kept
	// model lights, no pin table); then each cluster's best pin_want of the kept
	// sphere and spot lights, best first (-1 = none), and their scores, for this
	// frame's pins (dlist_pins) - every cluster, long list or short
	bool      split;
	int*      pin_cand;
	float*    pin_cand_score;
	size_t    pin_cand_allocated;

	uint64_t  built_history, staged_history;    // a bit a frame, newest lowest (the profiler's counts)
} lcache;

static int lcache_dest_start[MAX_LIGHT_LISTS + 1];
static int lcache_dest_fill[MAX_LIGHT_LISTS];

// LIGHT PINS for the UBO (main.c, after vkpt_light_buffer_upload_to_staging):
// where this frame's table starts in light_list_lights, and its slots a cluster;
// 0 slots = none (pins off, or this frame's lists did not come from the kept build)
static void dlist_pins_ubo(int* base, int* slots);

void vkpt_light_pins(int* base, int* slots)
{
	*base = 0;
	*slots = 0;
	if (lcache_staged_this_frame && lcache.built && lcache.split)
		dlist_pins_ubo(base, slots);    // this frame's table (THE KEPT LISTS AND THIS FRAME'S)
	else if (lcache_staged_this_frame && lcache.built && lcache.pin_slots > 0)
	{
		*base = (int)lcache.pin_base;
		*slots = lcache.pin_slots;
	}
}

// Claude 2026-12-01: how many lights a cluster's list holds, as the cache last
// built it - for pt_flow_env_debug (flow.c). -1 when not known.
int vkpt_light_list_size(int cluster)
{
	if (!lcache.built || cluster < 0 || cluster >= lcache.num_clusters || !lcache.counts)
		return -1;
	return lcache.counts[cluster];
}

static void lcache_invalidate(void)
{
	lcache.built = false;
	memset(lcache.slot_generation, 0, sizeof(lcache.slot_generation));
}

// this frame's slot's staging was written some other way: it holds no build
static void lcache_slot_dirty(void)
{
	const int slot = qvk.current_frame_index;
	if (slot >= 0 && slot < LCACHE_SLOTS)
		lcache.slot_generation[slot] = 0;
}

static bool lcache_on(void)
{
	return !cvar_pt_light_list_cache || cvar_pt_light_list_cache->integer != 0;
}

// the build this frame's slot's staging holds, if it is the current one; else 0
// (THE LISTS ONLY WHEN THEY CHANGED)
static uint32_t lcache_staged_build(void)
{
	const int slot = qvk.current_frame_index;
	if (!lcache.built || slot < 0 || slot >= LCACHE_SLOTS || !lcache_on())
		return 0;
	return lcache.slot_generation[slot] == lcache.generation ? lcache.generation : 0;
}

static int popcount64(uint64_t v)
{
	int n = 0;
	for (; v; v &= v - 1)
		n++;
	return n;
}

static void* lcache_grow(void* p, size_t* allocated, size_t needed, size_t elem)
{
	if (needed <= *allocated)
		return p;
	size_t n = max(*allocated * 2, needed);
	n = max(n, (size_t)1024);
	*allocated = n;
	return Z_Realloc(p, n * elem);
}

// whether the kept lists are this frame's
static bool
lcache_current(const bsp_mesh_t* bsp_mesh, bsp_t* bsp, int num_model_lights, const light_poly_t* lights,
               int model_light_offset, bool inject, bool split)
{
	const int nc = bsp_mesh->num_clusters;
	if (!lcache.built || lcache.injected != inject || lcache.num_clusters != nc || lcache.split != split ||
		lcache.static_lists != bsp_mesh->cluster_lights ||
		lcache.static_total != (uint32_t)bsp_mesh->cluster_light_offsets[nc] ||
		lcache.model_light_offset != model_light_offset ||
		lcache.pin_want != light_pins_wanted() ||
		lcache.trim_mode != trim_mode() ||
		lcache.reach != reach_units())
		return false;
	if (!inject)
		return true;
	// trimmed: the nearest lights, as seen from the cluster the eye was in
	if (lcache.trim_cluster >= 0 && trim_eye_cluster(bsp) != lcache.trim_cluster)
		return false;
	if (lcache.key_count != num_model_lights)
		return false;
	for (int n = 0; n < num_model_lights; n++)
		if (lcache.key_clusters[n] != lights[n].cluster)
			return false;
	return true;
}

// LIGHT PINS: how much a sphere or spot light lights a cluster, roughly - its
// power over the squared distance to the cluster's box (0 inside it), softened by
// its own size so the lights inside a cluster still rank by power
static float
light_pin_score(const light_poly_t* l, const aabb_t* box)
{
	const float lum = fabsf(0.2126f * l->color[0] + 0.7152f * l->color[1] + 0.0722f * l->color[2]);
	const float r = max(l->positions[3], 1.f);
	float d2 = 0.f;
	if (box && box->mins[0] <= box->maxs[0])
	{
		for (int k = 0; k < 3; k++)
		{
			const float d = max(max(box->mins[k] - l->positions[k], l->positions[k] - box->maxs[k]), 0.f);
			d2 += d * d;
		}
	}
	else
		d2 = 1e8f;
	return lum * r * r / (d2 + r * r);
}

// LIGHT PINS: each cluster's table at out_base[cluster * slots], from the model
// part of its own list (after the static entries); how many clusters got one.
// score_base: the pins' scores there too (NULL: not kept); short: a list of 8 or
// fewer gets none (the split's candidates are found for every list - this frame's
// part may make it long)
static int
lcache_build_pins(const bsp_mesh_t* bsp_mesh, int num_model_lights, const light_poly_t* lights,
                  int model_light_offset, int slots, int* out_base, float* score_base, bool skip_short)
{
	const int nc = bsp_mesh->num_clusters;
	int pinned = 0;
	for (int c = 0; c < nc; c++)
	{
		int* out = out_base + (size_t)c * slots;
		float best[LIGHT_PIN_MAX];
		int n_best = 0;
		for (int k = 0; k < slots; k++)
			out[k] = -1;    // ~0u

		const int start = lcache.offsets[c];
		const int end = lcache.offsets[c + 1];
		// a list the samplers take whole (light_lists.h MAX_BRUTEFORCE_SAMPLING) needs none
		if (skip_short && end - start <= 8)
			continue;

		const aabb_t* box = bsp_mesh->cluster_aabbs ? bsp_mesh->cluster_aabbs + c : NULL;
		/* The model part of the list is the cluster's runs, in order, each its
		   lights one after another (lcache_build) - so walked run by run, and a
		   run of glowing triangles, none of which is a sphere or a spot, skipped
		   whole. It walked every entry, reading each light: on mg3/map2 (12-10)
		   4.66M entries, ~4 ms of the 8.5 ms rebuild; offline the same pins in
		   0.07 ms. */
		for (int i = lcache_dest_start[c]; i < lcache_dest_start[c + 1]; i++)
		{
			const int r = lcache.dest_runs[i];
			if (lcache.run_poly[r])
				continue;
			for (int n = lcache.run_first[r]; n < lcache.run_first[r] + lcache.run_count[r]; n++)
			{
				if (n < 0 || n >= num_model_lights)
					continue;
				const light_poly_t* l = lights + n;
				if (l->type != DYNLIGHT_SPHERE && l->type != DYNLIGHT_SPOT)
					continue;
				const float score = light_pin_score(l, box);
				if (!(score > 0.f))
					continue;
				int pos = n_best;
				while (pos > 0 && best[pos - 1] < score)
					pos--;
				if (pos >= slots)
					continue;
				for (int k = (n_best < slots ? n_best : slots - 1); k > pos; k--)
				{
					best[k] = best[k - 1];
					out[k] = out[k - 1];
				}
				best[pos] = score;
				out[pos] = model_light_offset + n;
				if (n_best < slots)
					n_best++;
			}
		}
		if (score_base)
			for (int k = 0; k < slots; k++)
				score_base[(size_t)c * slots + k] = k < n_best ? best[k] : 0.f;
		if (n_best > 0)
			pinned++;
	}
	return pinned;
}

/* The runs: consecutive model lights in one cluster and of one kind - glowing
   triangles (the reach applies) or not - and kept (keep NULL: all). A light that
   follows a left-out one starts a run of its own. Each run's box is its
   triangles' corners: a part of a run has a box inside the whole run's, so it
   reaches no cluster the whole did not (the trim's cost is never too low). */
static int
lcache_make_runs(int nc, int num_model_lights, const light_poly_t* lights, const uint8_t* keep)
{
	int num_runs = 0;
	for (int n = 0; n < num_model_lights; n++)
	{
		lcache.light_run[n] = -1;
		const int c = lights[n].cluster;
		if (c < 0 || c >= nc)
			continue;   // main.c drops these; never in a list
		if (keep && !keep[n])
			continue;
		const uint8_t poly = lights[n].type == DYNLIGHT_POLYGON;
		const int last = num_runs - 1;
		if (num_runs == 0 || lcache.run_cluster[last] != c || lcache.run_poly[last] != poly ||
			lcache.run_first[last] + lcache.run_count[last] != n)
		{
			lcache.run_first[num_runs] = n;
			lcache.run_count[num_runs] = 0;
			lcache.run_cluster[num_runs] = c;
			lcache.run_poly[num_runs] = poly;
			float* rb = lcache.run_box + (size_t)num_runs * 6;
			rb[0] = rb[1] = rb[2] = FLT_MAX;
			rb[3] = rb[4] = rb[5] = -FLT_MAX;
			num_runs++;
		}
		const int r = num_runs - 1;
		lcache.run_count[r]++;
		lcache.light_run[n] = r;
		if (poly)
		{
			float* rb = lcache.run_box + (size_t)r * 6;
			for (int v = 0; v < 9; v++)
			{
				const float x = lights[n].positions[v];
				rb[v % 3] = min(rb[v % 3], x);
				rb[3 + v % 3] = max(rb[3 + v % 3], x);
			}
		}
	}
	return num_runs;
}

// whether run r's lights go into cluster c's list, under the reach (reach2:
// squared units; 0 = not cut, every cluster of the run's PVS)
static inline bool
run_box_reaches(const bsp_mesh_t* bsp_mesh, bool poly, const float* rb, int c, float reach2)
{
	if (reach2 <= 0.f || !poly || !bsp_mesh->cluster_aabbs)
		return true;
	const aabb_t* box = bsp_mesh->cluster_aabbs + c;
	if (box->mins[0] > box->maxs[0])
		return true;    // no faces, no box: as it was
	float d2 = 0.f;
	for (int k = 0; k < 3; k++)
	{
		const float gap = max(max(box->mins[k] - rb[3 + k], rb[k] - box->maxs[k]), 0.f);
		d2 += gap * gap;
	}
	return d2 <= reach2;
}

static inline bool
lcache_run_reaches(const bsp_mesh_t* bsp_mesh, int r, int c, float reach2)
{
	return run_box_reaches(bsp_mesh, lcache.run_poly[r] != 0, lcache.run_box + (size_t)r * 6, c, reach2);
}

static void
lcache_build(const bsp_mesh_t* bsp_mesh, bsp_t* bsp, int num_model_lights, const light_poly_t* lights,
             int model_light_offset, bool inject, bool split)
{
	const int nc = bsp_mesh->num_clusters;
	const int* soff = bsp_mesh->cluster_light_offsets;
	const uint32_t static_total = (uint32_t)soff[nc];

	if (nc + 1 > lcache.clusters_allocated)
	{
		lcache.clusters_allocated = nc + 1;
		lcache.offsets = Z_Realloc(lcache.offsets, sizeof(int) * (nc + 1));
		lcache.counts = Z_Realloc(lcache.counts, sizeof(int) * (nc + 1));
	}

	// the key
	if (inject)
	{
		if (num_model_lights > lcache.key_allocated)
		{
			lcache.key_allocated = max(num_model_lights, lcache.key_allocated * 2);
			lcache.key_clusters = Z_Realloc(lcache.key_clusters, sizeof(int) * lcache.key_allocated);
		}
		for (int n = 0; n < num_model_lights; n++)
			lcache.key_clusters[n] = lights[n].cluster;
	}
	lcache.key_count = inject ? num_model_lights : 0;
	lcache.injected = inject;
	lcache.static_lists = bsp_mesh->cluster_lights;
	lcache.static_total = static_total;
	lcache.num_clusters = nc;
	lcache.model_light_offset = model_light_offset;
	lcache.split = split;

	// past the lists' room (MODEL LIGHTS PAST THE LISTS' ROOM), with room left
	// for the light pins: first only as far as they reach, then the nearest
	const uint32_t reserved = static_total + (uint32_t)light_pins_wanted() * (uint32_t)nc;
	uint32_t room = reserved < MAX_LIGHT_LIST_NODES ? MAX_LIGHT_LIST_NODES - reserved : 0;
	// split: an eighth of it (at most 1M entries) left for this frame's part, so a
	// map whose kept lights fill the array still has its monsters' and flashes'
	if (split)
		room -= min(room / 8, (uint32_t)DLIST_RESERVE);
	const uint8_t* keep = NULL;
	float reach2 = 0.f;
	lcache.trim_mode = trim_mode();
	lcache.reach = reach_units();

	// the runs, and how many entries and runs each cluster gets
	memset(cluster_light_counts, 0, nc * sizeof(int));
	memset(lcache_dest_fill, 0, nc * sizeof(int));
	int num_runs = 0;
	size_t total_dest_runs = 0;
	if (inject && num_model_lights > 0)
	{
		if (num_model_lights > lcache.runs_allocated)
		{
			lcache.runs_allocated = max(num_model_lights, lcache.runs_allocated * 2);
			lcache.run_first = Z_Realloc(lcache.run_first, sizeof(int) * lcache.runs_allocated);
			lcache.run_count = Z_Realloc(lcache.run_count, sizeof(int) * lcache.runs_allocated);
			lcache.run_cluster = Z_Realloc(lcache.run_cluster, sizeof(int) * lcache.runs_allocated);
			lcache.run_poly = Z_Realloc(lcache.run_poly, lcache.runs_allocated);
			lcache.run_box = Z_Realloc(lcache.run_box, sizeof(float) * 6 * lcache.runs_allocated);
			lcache.run_reached = Z_Realloc(lcache.run_reached, sizeof(int) * lcache.runs_allocated);
			lcache.light_run = Z_Realloc(lcache.light_run, sizeof(int) * lcache.runs_allocated);
			lcache.light_cost = Z_Realloc(lcache.light_cost, sizeof(int) * lcache.runs_allocated);
		}

		num_runs = lcache_make_runs(nc, num_model_lights, lights, NULL);

		// what every light's whole PVS takes
		uint64_t need = 0;
		for (int r = 0; r < num_runs; r++)
			need += (uint64_t)lcache.run_count[r] * (uint64_t)trim_pvs_size(bsp, nc, lcache.run_cluster[r]);

		if (need > room && lcache.reach > 0)
		{
			// THEN ONLY AS FAR AS THEY REACH
			reach2 = (float)lcache.reach * (float)lcache.reach;
			uint64_t need_reach = 0;
			for (int r = 0; r < num_runs; r++)
			{
				int reached = 0;
				const byte* mask = BSP_GetPvs(bsp, lcache.run_cluster[r]);
				for (int j = 0; j < bsp->visrowsize; j++)
				{
					if (!mask[j])
						continue;
					for (int k = 0; k < 8; k++)
					{
						const int c = j * 8 + k;
						if ((mask[j] & (1 << k)) && c < nc && lcache_run_reaches(bsp_mesh, r, c, reach2))
							reached++;
					}
				}
				lcache.run_reached[r] = reached;
				need_reach += (uint64_t)lcache.run_count[r] * (uint64_t)reached;
			}
			if (!lcache.reach_said)
				Com_WPrintf("The model lights need %llu light list entries and %u are left: the glowing model "
				            "triangles go only into the clusters within %d units of them, %llu entries "
				            "(pt_light_list_reach).\n",
				            (unsigned long long)need, room, lcache.reach, (unsigned long long)need_reach);
			lcache.reach_said = true;

			if (need_reach > room)
			{
				for (int n = 0; n < num_model_lights; n++)
					lcache.light_cost[n] = lcache.light_run[n] >= 0 ? lcache.run_reached[lcache.light_run[n]] : 0;
				keep = trim_model_lights(bsp, nc, room, num_model_lights, lights, lcache.light_cost);
			}
		}
		else if (need > room)
			keep = trim_model_lights(bsp, nc, room, num_model_lights, lights, NULL);
		else
			lcache.reach_said = trim.said = false;  // fits: say it again if it stops fitting
		if (keep)
			num_runs = lcache_make_runs(nc, num_model_lights, lights, keep);

		for (int r = 0; r < num_runs; r++)
		{
			const byte* mask = BSP_GetPvs(bsp, lcache.run_cluster[r]);
			for (int j = 0; j < bsp->visrowsize; j++)
			{
				if (!mask[j])
					continue;
				for (int k = 0; k < 8; k++)
				{
					const int c = j * 8 + k;
					if ((mask[j] & (1 << k)) && c < nc && lcache_run_reaches(bsp_mesh, r, c, reach2))
					{
						cluster_light_counts[c] += lcache.run_count[r];
						lcache_dest_fill[c]++;
						total_dest_runs++;
					}
				}
			}
		}
	}
	lcache.trim_cluster = keep ? trim_eye_cluster(bsp) : -1;

	uint32_t required = static_total;
	for (int c = 0; c < nc; c++)
		required += (uint32_t)cluster_light_counts[c];
	light_list_fit(required);
	if (required > MAX_LIGHT_LIST_NODES)
	{
		// the static lists alone, as inject_model_lights falls back to
		memset(cluster_light_counts, 0, nc * sizeof(int));
		memset(lcache_dest_fill, 0, nc * sizeof(int));
		num_runs = 0;
		total_dest_runs = 0;
		required = static_total;
	}

	// each cluster's runs, in run order
	lcache_dest_start[0] = 0;
	for (int c = 0; c < nc; c++)
		lcache_dest_start[c + 1] = lcache_dest_start[c] + lcache_dest_fill[c];
	if (total_dest_runs > 0)
	{
		lcache.dest_runs = lcache_grow(lcache.dest_runs, &lcache.dest_runs_allocated, total_dest_runs, sizeof(int));
		memcpy(lcache_dest_fill, lcache_dest_start, nc * sizeof(int));
		for (int r = 0; r < num_runs; r++)
		{
			const byte* mask = BSP_GetPvs(bsp, lcache.run_cluster[r]);
			for (int j = 0; j < bsp->visrowsize; j++)
			{
				if (!mask[j])
					continue;
				for (int k = 0; k < 8; k++)
				{
					const int c = j * 8 + k;
					if ((mask[j] & (1 << k)) && c < nc && lcache_run_reaches(bsp_mesh, r, c, reach2))
						lcache.dest_runs[lcache_dest_fill[c]++] = r;
				}
			}
		}
	}

	// the lists, cluster by cluster
	size_t la = lcache.lists_allocated;
	lcache.lists = lcache_grow(lcache.lists, &la, max((size_t)required, (size_t)1), sizeof(int));
	lcache.lists_allocated = la;
	uint32_t tail = 0;
	for (int c = 0; c < nc; c++)
	{
		const int original_size = soff[c + 1] - soff[c];
		lcache.offsets[c] = (int)tail;
		memcpy(lcache.lists + tail, bsp_mesh->cluster_lights + soff[c], sizeof(int) * original_size);
		tail += (uint32_t)original_size;
		for (int i = lcache_dest_start[c]; i < lcache_dest_start[c + 1]; i++)
		{
			const int r = lcache.dest_runs[i];
			const int first = model_light_offset + lcache.run_first[r];
			const int count = lcache.run_count[r];
			for (int n = 0; n < count; n++)
				lcache.lists[tail++] = first + n;
		}
		lcache.counts[c] = original_size + cluster_light_counts[c];
	}
	lcache.offsets[nc] = (int)tail;
	assert(tail == required);

	// LIGHT PINS, after the lists (dropped when the node array has no room for them)
	lcache.pin_want = light_pins_wanted();
	lcache.pin_slots = 0;
	lcache.pin_base = tail;
	lcache.pinned_clusters = 0;
	const int slots = lcache.pin_want;
	if (split)
	{
		// the kept lights' best of each cluster: this frame's table is made from
		// them and this frame's lights (dlist_pins); none in the kept lists
		if (slots > 0)
		{
			const size_t need = (size_t)nc * slots;
			size_t pa = lcache.pin_cand_allocated;
			lcache.pin_cand = lcache_grow(lcache.pin_cand, &pa, need, sizeof(int));
			pa = lcache.pin_cand_allocated;
			lcache.pin_cand_score = lcache_grow(lcache.pin_cand_score, &pa, need, sizeof(float));
			lcache.pin_cand_allocated = pa;
			if (inject && num_model_lights > 0)
				lcache_build_pins(bsp_mesh, num_model_lights, lights, model_light_offset, slots,
				                  lcache.pin_cand, lcache.pin_cand_score, false);
			else
				for (size_t k = 0; k < need; k++)
					lcache.pin_cand[k] = -1;
		}
	}
	else if (slots > 0 && inject && num_model_lights > 0 &&
		(size_t)tail + (size_t)nc * slots <= MAX_LIGHT_LIST_NODES)
	{
		la = lcache.lists_allocated;
		lcache.lists = lcache_grow(lcache.lists, &la, (size_t)tail + (size_t)nc * slots, sizeof(int));
		lcache.lists_allocated = la;
		lcache.pinned_clusters = lcache_build_pins(bsp_mesh, num_model_lights, lights, model_light_offset, slots,
		                                           lcache.lists + tail, NULL, true);
		if (lcache.pinned_clusters > 0)
		{
			lcache.pin_slots = slots;
			tail += (uint32_t)nc * (uint32_t)slots;
		}
	}
	lcache.tail = tail;

	if (++lcache.generation == 0)
		lcache.generation = 1;
	lcache.built = true;
}

// the light lists into this frame's staging, from the kept build; returns the entries
static uint32_t
lcache_lists(const bsp_mesh_t* bsp_mesh, bsp_t* bsp, int num_model_lights, const light_poly_t* lights,
             int model_light_offset, bool inject, bool split, LightBuffer* lbo)
{
	const int nc = bsp_mesh->num_clusters;
	const bool build = !lcache_current(bsp_mesh, bsp, num_model_lights, lights, model_light_offset, inject, split);
	if (build)
	{
		CPUPROF_DETAIL_BEGIN(LIST_BUILD);
		lcache_build(bsp_mesh, bsp, num_model_lights, lights, model_light_offset, inject, split);
		CPUPROF_DETAIL_END(LIST_BUILD);
	}

	// the light counts history takes an entry every frame
	uint* sample_light_counts = (uint*)vkpt_prep_backend->map_staging(VKPT_STAGING_LIGHT_COUNTS);
	if (sample_light_counts)
		memcpy(sample_light_counts, lcache.counts, sizeof(uint) * nc);
	vkpt_prep_backend->unmap_staging(VKPT_STAGING_LIGHT_COUNTS);

	const int slot = qvk.current_frame_index;
	const bool known = slot >= 0 && slot < LCACHE_SLOTS;
	const bool stage = !known || lcache.slot_generation[slot] != lcache.generation;
	if (stage)
	{
		memcpy(lbo->light_list_offsets, lcache.offsets, sizeof(uint32_t) * (nc + 1));
		memcpy(lbo->light_list_lights, lcache.lists, sizeof(uint32_t) * lcache.tail);
		if (known)
			lcache.slot_generation[slot] = lcache.generation;
	}

	lcache.built_history = (lcache.built_history << 1) | (build ? 1 : 0);
	lcache.staged_history = (lcache.staged_history << 1) | (stage ? 1 : 0);
	return lcache.tail;
}

/* THE KEPT LISTS AND THIS FRAME'S: this frame's runs (lcache_make_runs' rules,
   over model lights first .. first + count) */
static int
dlist_make_runs(int nc, int first, int count, const light_poly_t* lights)
{
	if (count > dlist.runs_allocated)
	{
		dlist.runs_allocated = max(count, dlist.runs_allocated * 2);
		dlist.run_first = Z_Realloc(dlist.run_first, sizeof(int) * dlist.runs_allocated);
		dlist.run_count = Z_Realloc(dlist.run_count, sizeof(int) * dlist.runs_allocated);
		dlist.run_cluster = Z_Realloc(dlist.run_cluster, sizeof(int) * dlist.runs_allocated);
		dlist.run_poly = Z_Realloc(dlist.run_poly, dlist.runs_allocated);
		dlist.run_box = Z_Realloc(dlist.run_box, sizeof(float) * 6 * dlist.runs_allocated);
		dlist.run_reached = Z_Realloc(dlist.run_reached, sizeof(int) * dlist.runs_allocated);
	}

	int num_runs = 0;
	for (int n = first; n < first + count; n++)
	{
		const int c = lights[n].cluster;
		if (c < 0 || c >= nc)
			continue;   // main.c drops these; never in a list
		const uint8_t poly = lights[n].type == DYNLIGHT_POLYGON;
		const int last = num_runs - 1;
		if (num_runs == 0 || dlist.run_cluster[last] != c || dlist.run_poly[last] != poly ||
			dlist.run_first[last] + dlist.run_count[last] != n)
		{
			dlist.run_first[num_runs] = n;
			dlist.run_count[num_runs] = 0;
			dlist.run_cluster[num_runs] = c;
			dlist.run_poly[num_runs] = poly;
			float* rb = dlist.run_box + (size_t)num_runs * 6;
			rb[0] = rb[1] = rb[2] = FLT_MAX;
			rb[3] = rb[4] = rb[5] = -FLT_MAX;
			num_runs++;
		}
		const int r = num_runs - 1;
		dlist.run_count[r]++;
		if (poly)
		{
			float* rb = dlist.run_box + (size_t)r * 6;
			for (int v = 0; v < 9; v++)
			{
				const float x = lights[n].positions[v];
				rb[v % 3] = min(rb[v % 3], x);
				rb[3 + v % 3] = max(rb[3 + v % 3], x);
			}
		}
	}
	return num_runs;
}

// the clusters of run r's PVS it reaches; visit(c) for each, or only counted
#define DLIST_FOR_REACHED(bsp_mesh, bsp, nc, r, reach2, visit) \
	do { \
		const byte* mask_ = BSP_GetPvs((bsp), dlist.run_cluster[r]); \
		const float* rb_ = dlist.run_box + (size_t)(r) * 6; \
		for (int j_ = 0; j_ < (bsp)->visrowsize; j_++) \
		{ \
			if (!mask_[j_]) \
				continue; \
			for (int k_ = 0; k_ < 8; k_++) \
			{ \
				const int c = j_ * 8 + k_; \
				if ((mask_[j_] & (1 << k_)) && c < (nc) && \
					run_box_reaches((bsp_mesh), dlist.run_poly[r] != 0, rb_, c, (reach2))) \
				{ visit; } \
			} \
		} \
	} while (0)

/* This frame's light pins, at table[cluster * slots]: the kept lights' best of
   each cluster (lcache.pin_cand, as the build scored them), then this frame's
   sphere and spot lights in the cluster's part, in list order - the table one
   walk of the whole list in index order would make. A list of 8 or fewer, both
   parts, has none (lcache_build_pins). How many clusters got one. */
static int
dlist_pins(const bsp_mesh_t* bsp_mesh, const light_poly_t* lights, int model_light_offset, int slots, uint32_t* table)
{
	const int nc = bsp_mesh->num_clusters;
	int pinned = 0;
	for (int c = 0; c < nc; c++)
	{
		int out[LIGHT_PIN_MAX];
		float best[LIGHT_PIN_MAX];
		int n_best = 0;

		const int kept_len = lcache.offsets[c + 1] - lcache.offsets[c];
		if (kept_len + dlist.counts[c] > 8)
		{
			for (int k = 0; k < slots && lcache.pin_cand[(size_t)c * slots + k] >= 0; k++)
			{
				out[n_best] = lcache.pin_cand[(size_t)c * slots + k];
				best[n_best] = lcache.pin_cand_score[(size_t)c * slots + k];
				n_best++;
			}

			const aabb_t* box = bsp_mesh->cluster_aabbs ? bsp_mesh->cluster_aabbs + c : NULL;
			for (int i = dlist.dest_start[c]; i < dlist.dest_start[c + 1]; i++)
			{
				const int r = dlist.dest_runs[i];
				if (dlist.run_poly[r])
					continue;
				for (int n = dlist.run_first[r]; n < dlist.run_first[r] + dlist.run_count[r]; n++)
				{
					const light_poly_t* l = lights + n;
					if (l->type != DYNLIGHT_SPHERE && l->type != DYNLIGHT_SPOT)
						continue;
					const float score = light_pin_score(l, box);
					if (!(score > 0.f))
						continue;
					int pos = n_best;
					while (pos > 0 && best[pos - 1] < score)
						pos--;
					if (pos >= slots)
						continue;
					for (int k = (n_best < slots ? n_best : slots - 1); k > pos; k--)
					{
						best[k] = best[k - 1];
						out[k] = out[k - 1];
					}
					best[pos] = score;
					out[pos] = model_light_offset + n;
					if (n_best < slots)
						n_best++;
				}
			}
		}

		for (int k = 0; k < slots; k++)
			table[(size_t)c * slots + k] = k < n_best ? (uint32_t)out[k] : ~0u;
		if (n_best > 0)
			pinned++;
	}
	return pinned;
}

static void dlist_pins_ubo(int* base, int* slots)
{
	if (dlist.on && dlist.pin_slots > 0)
	{
		*base = (int)dlist.pin_base;
		*slots = dlist.pin_slots;
	}
}

/* This frame's part of every cluster's list: model lights first .. first + count,
   into this frame's staging past the kept lists (lcache.tail) - the pin table,
   then the lists - and light_list_dyn_offsets. Called after lcache_lists. */
static void
dlist_frame(const bsp_mesh_t* bsp_mesh, bsp_t* bsp, int first, int count, const light_poly_t* lights,
            int model_light_offset, LightBuffer* lbo)
{
	const int nc = bsp_mesh->num_clusters;
	if (nc + 1 > dlist.clusters_allocated)
	{
		dlist.clusters_allocated = nc + 1;
		dlist.dest_start = Z_Realloc(dlist.dest_start, sizeof(int) * (nc + 1));
		dlist.dest_fill = Z_Realloc(dlist.dest_fill, sizeof(int) * (nc + 1));
		dlist.counts = Z_Realloc(dlist.counts, sizeof(int) * (nc + 1));
	}
	memset(dlist.counts, 0, sizeof(int) * nc);
	memset(dlist.dest_fill, 0, sizeof(int) * nc);

	const int slots = (lcache.pin_cand && lcache.pin_want > 0) ? lcache.pin_want : 0;
	uint32_t at = lcache.tail;
	const uint32_t pins_size = (uint32_t)nc * (uint32_t)slots;
	const uint32_t room = (uint64_t)at + pins_size < MAX_LIGHT_LIST_NODES ? MAX_LIGHT_LIST_NODES - at - pins_size : 0;

	dlist.on = true;
	dlist.base = at;
	dlist.end = at;
	dlist.pin_base = at;
	dlist.pin_slots = 0;
	dlist.lights = max(count, 0);

	const int num_runs = count > 0 ? dlist_make_runs(nc, first, count, lights) : 0;

	// their whole PVS; past the room only as far as they reach (the kept lists'
	// rule), and then a run that does not fit is left out
	float reach2 = 0.f;
	if (num_runs > 0)
	{
		uint64_t need = 0;
		for (int r = 0; r < num_runs; r++)
			need += (uint64_t)dlist.run_count[r] * (uint64_t)trim_pvs_size(bsp, nc, dlist.run_cluster[r]);
		if (need > room && reach_units() > 0)
			reach2 = (float)reach_units() * (float)reach_units();
	}
	uint64_t total = 0;
	size_t total_dest = 0;
	for (int r = 0; r < num_runs; r++)
	{
		int reached = 0;
		DLIST_FOR_REACHED(bsp_mesh, bsp, nc, r, reach2, reached++);
		if (total + (uint64_t)dlist.run_count[r] * (uint64_t)reached > room)
		{
			dlist.run_count[r] = 0;
			continue;
		}
		total += (uint64_t)dlist.run_count[r] * (uint64_t)reached;
		total_dest += (size_t)reached;
		const int run_count = dlist.run_count[r];
		DLIST_FOR_REACHED(bsp_mesh, bsp, nc, r, reach2, { dlist.counts[c] += run_count; dlist.dest_fill[c]++; });
	}

	dlist.dest_start[0] = 0;
	for (int c = 0; c < nc; c++)
		dlist.dest_start[c + 1] = dlist.dest_start[c] + dlist.dest_fill[c];
	if (total_dest > 0)
	{
		dlist.dest_runs = lcache_grow(dlist.dest_runs, &dlist.dest_runs_allocated, total_dest, sizeof(int));
		memcpy(dlist.dest_fill, dlist.dest_start, sizeof(int) * nc);
		for (int r = 0; r < num_runs; r++)
		{
			if (dlist.run_count[r] == 0)
				continue;
			DLIST_FOR_REACHED(bsp_mesh, bsp, nc, r, reach2, dlist.dest_runs[dlist.dest_fill[c]++] = r);
		}
	}

	// the pin table
	if (slots > 0 && pins_size > 0 && (uint64_t)at + pins_size <= MAX_LIGHT_LIST_NODES)
	{
		if (dlist_pins(bsp_mesh, lights, model_light_offset, slots, lbo->light_list_lights + at) > 0)
		{
			dlist.pin_slots = slots;
			at += pins_size;
		}
	}

	// the lists
	uint32_t* out = lbo->light_list_lights;
	for (int c = 0; c < nc; c++)
	{
		lbo->light_list_dyn_offsets[c] = at;
		for (int i = dlist.dest_start[c]; i < dlist.dest_start[c + 1]; i++)
		{
			const int r = dlist.dest_runs[i];
			const uint32_t idx = (uint32_t)(model_light_offset + dlist.run_first[r]);
			for (int n = 0; n < dlist.run_count[r]; n++)
				out[at++] = idx + (uint32_t)n;
		}
	}
	lbo->light_list_dyn_offsets[nc] = at;
	dlist.end = at;
}

// the shader clock this frame's lights are worked out at (Quake III programs)
static float light_time;

/* A Quake III program's glow (light_poly_t q3_glow): its colour now, from the
   program - NULL while its images are not in memory, when `color` stands in.
   A still program's is worked out once and kept on the light. `mat_scale` is
   the material's emissive_factor x light_factor, which scales the program's
   own glow; its stage<N>_emissive_factor stages' glow takes light_factor only
   (q3stages.h STAGE SETTINGS). */
// the frame number of the glow pass below (light_poly_t q3_glow_frame); never 0
static uint32_t glow_frame;

// this frame's tallies for the profiler's lights counts (cpuprof.h, issue #31); main thread only
static uint32_t glow_inline_count, glow_samples_count, glow_runs_count;

// whether `light` shines with a Quake III program's glow (q3_glow_color)
static inline bool
light_has_q3_glow(const light_poly_t* light)
{
	// the material first: q3_glow is only set on lights whose material has a program
	return light->material && light->material->q3_program && light->q3_glow &&
		light->type == DYNLIGHT_POLYGON && light->color[0] >= 0.f;
}

static const float*
q3_glow_color(light_poly_t* light, float mat_scale, vec3_t out)
{
	if (!light->material || !light->material->q3_program || !light->q3_glow || light->type != DYNLIGHT_POLYGON)
		return NULL;

	const float stage_scale = light->material->light_factor;
	const uint32_t key = vkpt_q3_program_key(light->material);
	const bool this_frame = light->q3_glow_frame == glow_frame;
	if (this_frame && light->q3_glow_rgb[0] < 0.f)
		return NULL;    // the glow pass found its images not in memory yet
	if (this_frame || (key && light->q3_glow_key == key))
	{
		VectorScale(light->q3_glow_rgb, mat_scale, out);
		VectorMA(out, stage_scale, light->q3_glow_stages_rgb, out);
		VectorScale(out, light->emissive_factor, out);
		return out;
	}

	// a light the pass did not cover: worked out here, as it always was
	glow_inline_count++;
	vec3_t rgb, stages;
	const int result = vkpt_q3_light_glow(light->material, light->q3_uv, light->q3_samples, light_time, rgb, stages);
	if (result == 0)
		return NULL;
	if (result == 2)
	{
		light->q3_glow_key = key;
		VectorCopy(rgb, light->q3_glow_rgb);
		VectorCopy(stages, light->q3_glow_stages_rgb);
	}

	VectorScale(rgb, mat_scale, out);
	VectorMA(out, stage_scale, stages, out);
	VectorScale(out, light->emissive_factor, out);
	return out;
}

/* LIVE LIGHTS (client/doom3.c refdef_t.d3_lights): Doom 3's lights as the game
   has them, this frame's and the last's (the previous light style's place in a
   light poly, for the temporal passes), for the fixtures' light polys
   (copy_light) and their faces' glow (LightBuffer.d3_lights). */
#if MAX_D3_LIGHTS < BSP_D3_MAX_LIVE_LIGHTS
#error "LightBuffer.d3_lights is shorter than the faces can name"
#endif
static float d3_levels[2][MAX_D3_LIGHTS * 3];
static int d3_levels_count[2];
static int d3_levels_now;

static void
d3_levels_frame(LightBuffer *lbo)
{
	d3_levels_now ^= 1;
	float *now = d3_levels[d3_levels_now];
	const refdef_t *fd = vkpt_refdef.fd;
	const int n = (fd && fd->d3_lights) ? max(0, min(fd->num_d3_lights, MAX_D3_LIGHTS)) : 0;
	if (n > 0)
		memcpy(now, fd->d3_lights, sizeof(float) * 3 * n);
	d3_levels_count[d3_levels_now] = n;
	for (int i = 0; i < MAX_D3_LIGHTS; i++)
	{
		float *out = lbo->d3_lights[i];
		if (i < n)
		{
			out[0] = now[i * 3 + 0];
			out[1] = now[i * 3 + 1];
			out[2] = now[i * 3 + 2];
		}
		else
			out[0] = out[1] = out[2] = 1.f;
		out[3] = 0.f;
	}
}

/* SPECTRUM LIGHTS' REACH (client doom3.c, refdef_t.d3_spectrum_lights): each
   light that shows a spectrum's glows - where it is, how far it reaches, how lit
   against its spectrum - under the light style those glows wear (bsp_d3.c
   spectrum_style), for vertex_buffer.h d3_spectrum_reach. None: every glow as its
   style says. */
static void
d3_spectrum_frame(LightBuffer *lbo, const bsp_t *bsp)
{
	const refdef_t *fd = vkpt_refdef.fd;
	uint32_t n = 0;
	if (bsp && bsp->d3 && fd && fd->d3_spectrum_lights)
	{
		for (int i = 0; i < fd->num_d3_spectrum_lights && n < MAX_D3_SPECTRUM_LIGHTS; i++)
		{
			const float *l = fd->d3_spectrum_lights + i * 8;
			int style = -1;
			for (int s = 0; s < bsp->numd3styles; s++)
				if (bsp->d3styles[s].spectrum == (int)l[3])
				{
					style = bsp->d3styles[s].style;
					break;
				}
			if (style <= 0)
				continue;   // the map has no glow of that spectrum
			float *o = lbo->d3_spectrum_lights[n * 2];
			float *r = lbo->d3_spectrum_lights[n * 2 + 1];
			VectorCopy(l, o);
			o[3] = (float)style;
			VectorCopy(l + 4, r);
			r[3] = l[7];
			n++;
		}
	}
	lbo->d3_spectrum_header[0] = n;
	lbo->d3_spectrum_header[1] = lbo->d3_spectrum_header[2] = lbo->d3_spectrum_header[3] = 0;
}

// light (bsp_t.d3lights index) now: how lit (scaled into *level) and in what hue,
// and last frame's level (*prev)
static void
d3_light_now(int light, vec3_t hue, float *level, float *prev)
{
	VectorSet(hue, 1.f, 1.f, 1.f);
	if (light < 0)
		return;
	const int now = d3_levels_now;
	if (light < d3_levels_count[now])
	{
		const float *rgb = d3_levels[now] + light * 3;
		const float peak = max(rgb[0], max(rgb[1], rgb[2]));
		if (peak > 0.f)
			VectorScale(rgb, 1.f / peak, hue);
		*level *= max(0.f, peak);
	}
	if (light < d3_levels_count[now ^ 1])
	{
		const float *rgb = d3_levels[now ^ 1] + light * 3;
		*prev *= max(0.f, max(rgb[0], max(rgb[1], rgb[2])));
	}
}

/* `out` is the frame's staging - an upload heap on D3D12 (and host-visible memory
   on Vulkan): write-combined, so every read from it is an uncached trip across
   the bus. The light is put together in vblight here, read back as it pleases
   (the per-texel block and the stained glass fill below read its colour), and
   written out once, whole and in order. On mg3/map2 (12-10, 17,281 lights) the
   in-place writes and read-backs were the profiler's 4 ms "light copy" every
   frame; offline on write-combined memory 4.8-5.4 ms against 0.16. */
static inline void
copy_light(light_poly_t* light, float* out, const float* sky_radiance)
{
	float vblight[LIGHT_POLY_VEC4S * 4];
	float style_scale = 1.f;
	float prev_style = 1.f;
	const int q2_style = LIGHT_POLY_STYLE(light->style);
	if (q2_style != 0 && q2_style < MAX_LIGHTSTYLES && vkpt_refdef.fd->lightstyles)
	{
		style_scale = vkpt_refdef.fd->lightstyles[q2_style].white;
		style_scale = max(0.f, min(2.f, style_scale));

		prev_style = vkpt_refdef.prev_lightstyles[q2_style].white;
		prev_style = max(0.f, min(2.f, prev_style));
	}
	// a Doom 3 light's fixture: as its light is lit now (LIVE LIGHTS)
	vec3_t d3_hue = { 1.f, 1.f, 1.f };
	if (LIGHT_POLY_D3LIGHT(light->style) > 0)
		d3_light_now(LIGHT_POLY_D3LIGHT(light->style) - 1, d3_hue, &style_scale, &prev_style);
	// a Doom 3 screen made a light: its picture now (material.c SCREENS AS LIGHTS)
	if (light->material && light->material->d3_gui_slot1 > 0)
	{
		const float* mean = vkpt_d3_gui_light(light->material->d3_gui_slot1 - 1);
		d3_hue[0] *= mean[0];
		d3_hue[1] *= mean[1];
		d3_hue[2] *= mean[2];
	}

	// light_factor: the light cast only - the surface is drawn with emissive_factor alone
	float mat_scale = light->material ? light->material->emissive_factor * light->material->light_factor : 1.f;

	VectorCopy(light->positions + 0, vblight + 0);
	VectorCopy(light->positions + 3, vblight + 4);
	VectorCopy(light->positions + 6, vblight + 8);

	if (light->color[0] < 0.f)
	{
		vblight[3] = -sky_radiance[0] * 0.5f;
		vblight[7] = -sky_radiance[1] * 0.5f;
		vblight[11] = -sky_radiance[2] * 0.5f;
	}
	else
	{
		vec3_t glow;
		const float* color = q3_glow_color(light, mat_scale, glow);
		float scale = mat_scale;
		if (color)
			scale = 1.f;    // scaled in q3_glow_color
		else
			color = light->color;
		vblight[3] = color[0] * scale * d3_hue[0];
		vblight[7] = color[1] * scale * d3_hue[1];
		vblight[11] = color[2] * scale * d3_hue[2];
	}

	vblight[12] = style_scale;
	vblight[13] = prev_style;
	vblight[14] = light->type;
	// Only the dynamic spot lights fill spot_emission_profile in; every other
	// light type reaches here without it set.
	vblight[15] = (light->type == DYNLIGHT_SPOT) ? (float)light->spot_emission_profile : 0.f;

	// The fifth vec4: x the volumetric scale; yzw a window light's tile
	// offsets and plane distance (light_poly_t.window).
	vblight[16] = resolve_volumetric_scale(light);
	// a sphere or spot light the player carries (add_dlights: window[0] from
	// dlight_t.carried) - read by light_shadow_mask in the shaders
	vblight[17] = (light->type == DYNLIGHT_SPHERE || light->type == DYNLIGHT_SPOT) ? light->window[0] : 0.f;
	vblight[18] = 0.f;
	vblight[19] = 0.f;

	// A stained glass tile's light (DYNLIGHT_WINDOW, stained_glass.h): the
	// material index rides in the spot profile's slot, twice over plus the
	// normal's flip (bsp_mesh.c keeps that in spot_emission_profile), so the
	// shader can read the light's height, distance, size and the glass's texture
	if (light->type == DYNLIGHT_WINDOW)
	{
		const int index = light->material ? (int)(light->material - r_materials) : 0;
		vblight[15] = (float)(index * 2 + (light->spot_emission_profile & 1));
		vblight[17] = light->window[0];
		vblight[18] = light->window[1];
		vblight[19] = light->window[2];
	}
	// ... and its soft fill, the share the glass spreads (stained_scatter),
	// read here so the console's changes to it show at once
	else if (light->material && light->material->stained_glass && light->color[0] >= 0.f)
	{
		const float s = light->material->stained_scatter;
		vblight[3] *= s;
		vblight[7] *= s;
		vblight[11] *= s;
	}

	/* PER-TEXEL LIGHT (pt_light_texel; shader light_lists.h light_texel_color).
	   The sixth vec4 and the seventh's xy: the texture coordinate at each corner.
	   The seventh's zw: what turns a texel of the emissive map into this light's
	   radiance - the colour above over the mean texel it was made from
	   (light_poly_t texel_mean), per channel, as halves - and in w's top half the
	   map's texture index; 0 = none, the light shines its one colour. So the
	   light's power is what it was; only where on the triangle it comes from
	   changes, and the colour above still decides how often it is picked.
	   Nothing for a light whose material draws another map now than the one the
	   mean is of (an entity's swapped skin), the sky, a Quake III program, stained
	   glass or a Doom 3 screen. */
	memset(vblight + 20, 0, sizeof(float) * 8);
	const image_t *texel_image = light->material ? light->material->image_emissive : NULL;
	if (light->type == DYNLIGHT_POLYGON && texel_image && light->texel_image == texel_image
	    && light->color[0] >= 0.f && !light->q3_glow && !light->material->q3_program
	    && !light->material->stained_glass && light->material->d3_gui_slot1 <= 0)
	{
		float k[3];
		for (int c = 0; c < 3; c++)
		{
			const float mean = light->texel_mean[c];
			k[c] = mean > 1e-6f ? vblight[3 + c * 4] / mean : 0.f;
			k[c] = (k[c] > 0.f) ? min(k[c], 65000.f) : 0.f;   // a half's range; NaN -> 0
		}
		const uint32_t index = (uint32_t)(texel_image - r_images);
		if ((k[0] > 0.f || k[1] > 0.f || k[2] > 0.f) && index > 0 && index < 0x10000)
		{
			memcpy(vblight + 20, light->q3_uv, sizeof(float) * 6);
			const uint32_t z = (uint32_t)floatToHalf(k[0]) | ((uint32_t)floatToHalf(k[1]) << 16);
			const uint32_t w = (uint32_t)floatToHalf(k[2]) | (index << 16);
			memcpy(vblight + 26, &z, sizeof(z));
			memcpy(vblight + 27, &w, sizeof(w));
		}
	}

	memcpy(out, vblight, sizeof(vblight));
}

/* THE GLOW PASS (issue #31, 2026-11-24). copy_light worked every moving Quake III
   glow out on the main thread, light by light: on q3dm0, some 3,300 triangles of
   moving glow at up to 16 samples each through every stage, every frame, where
   q3dm1 has about 150 - the map ran CPU-bound at half q3dm1's frame rate. Now the
   lights whose glow has to be worked out this frame are gathered first, their
   programs set up for the frame's clock here on the main thread
   (vkpt_q3_light_glow_prepare), and the glows evaluated across the renderer's
   workers (jobs.c), each light's into its own light_poly_t (q3_glow_frame).
   copy_light then only reads them. Same numbers as before; pt_cpu_threads 1 runs
   the pass on the main thread alone, for the A/B. */
#define GLOW_JOB_LIGHTS 32

static light_poly_t** glow_list;
static int glow_list_count, glow_list_allocated;

static void
glow_gather(light_poly_t* lights, int count, const pbr_material_t** last_mat, bool* last_ready)
{
	for (int i = 0; i < count; i++)
	{
		light_poly_t* light = lights + i;
		if (!light_has_q3_glow(light))
			continue;
		const uint32_t key = vkpt_q3_program_key(light->material);
		if (key && light->q3_glow_key == key)
			continue;   // a still glow, worked out once and kept

		// lights come in runs of one material (a surface's triangles)
		if (light->material != *last_mat)
		{
			*last_mat = light->material;
			*last_ready = vkpt_q3_light_glow_prepare(light->material, light_time);
			glow_runs_count++;
		}
		if (!*last_ready)
		{
			// its images are not in memory yet: `color` stands in (copy_light)
			light->q3_glow_rgb[0] = -1.f;
			light->q3_glow_frame = glow_frame;
			continue;
		}

		if (glow_list_count == glow_list_allocated)
		{
			glow_list_allocated = max(1024, glow_list_allocated * 2);
			glow_list = Z_Realloc(glow_list, sizeof(*glow_list) * glow_list_allocated);
		}
		glow_list[glow_list_count++] = light;
		glow_samples_count += (uint32_t)light->q3_samples * light->q3_samples;
	}
}

static void
glow_job(void* ctx, int index)
{
	(void)ctx;
	const int end = min(glow_list_count, (index + 1) * GLOW_JOB_LIGHTS);
	for (int i = index * GLOW_JOB_LIGHTS; i < end; i++)
	{
		light_poly_t* light = glow_list[i];
		vec3_t rgb, stages;
		const int result = vkpt_q3_light_glow_prepared(light->material, light->q3_uv, light->q3_samples, light_time,
		                                               rgb, stages);
		/* 0: the set-up went stale after the gather (a light image was made
		   again for another program) - left for copy_light, which works it out
		   on the main thread as it always did */
		if (result == 0)
			continue;
		VectorCopy(rgb, light->q3_glow_rgb);
		VectorCopy(stages, light->q3_glow_stages_rgb);
		if (result == 2)
			light->q3_glow_key = vkpt_q3_program_key(light->material);
		light->q3_glow_frame = glow_frame;
	}
}

static void
glow_run(void)
{
	CPUPROF_COUNT_SET(GLOW_EVALS, glow_list_count);
	if (glow_list_count > 0)
		vkpt_parallel_for((glow_list_count + GLOW_JOB_LIGHTS - 1) / GLOW_JOB_LIGHTS, glow_job, NULL);
	glow_list_count = 0;
}

extern char cluster_debug_mask[VIS_MAX_BYTES];

bool vkpt_q3_materials_in_use;
// ... and stained glass (main.c, the fog's spec_q3: vkpt_spec_q3_fog)
bool vkpt_q3_stained_in_use;
// the first material that set vkpt_q3_materials_in_use, -1 none (main.c names it)
int vkpt_q3_materials_first = -1;
// a registered material would need the code, drawn or not (main.c readies the
// pipelines for it ahead - MODEL SKINS COUNT WHEN DRAWN, below)
bool vkpt_q3_materials_registered;
// any registered material is a Doom 3 multiply or glow decal (material.c): main.c
// turns primary_rays' decal walk off without one (pt_d3_decal_multiply in the UBO)
bool vkpt_d3_decals_in_use;

/* LAYER2D_ONLY: the materials only the 2D layer draws (R_RegisterModel2D, models.c -
   the Quake III HUD's 3D icons), which must not turn the Quake III code on. A
   material any other model shares is not one of them. Worked out again when a
   registration moves (registration_sequence, r_model_layer_changes). */
static uint8_t layer2d_only[MAX_PBR_MATERIALS];
static int layer2d_sequence = -1, layer2d_changes = -1;

static void layer2d_mark(const model_t *model, uint8_t value)
{
	for (int m = 0; m < model->nummeshes; m++) {
		const maliasmesh_t *mesh = &model->meshes[m];
		for (int s = 0; s < mesh->numskins && s < MAX_ALIAS_SKINS; s++) {
			const pbr_material_t *mat = mesh->materials[s];
			if (mat >= r_materials && mat < r_materials + MAX_PBR_MATERIALS)
				layer2d_only[mat - r_materials] = value;
		}
	}
}

/* MODEL SKINS COUNT WHEN DRAWN (12-03). A Quake III player model registers the
   shader of EVERY skin it has (client q3player.c, Q3P_PatchMD3: "every skin on one
   model"), so Doom's default skin - plain doom.tga - brought phobos's program (a
   scrolling fx layer under the skin) into the material table, and every Quake II map
   ran the path tracer with the Quake III code in, ~1 ms (Matt's base1: 75-80 fps,
   83 at pt_q3_shaders 0), for a skin nobody wore. A material in an alias model's
   skin list now counts once an entity has drawn it (vkpt_material_drawn, from
   compute_mesh_material_flags in main.c) and stays counted until the next map, so a
   bot walking in and out of view cannot switch the pipelines back and forth. A
   Quake III or Doom 3 world keeps the old rule (every registered material counts):
   both bake models into the world, where no entity draws them. */
static uint8_t model_skin[MAX_PBR_MATERIALS];     // in a current alias model's skin list
static uint8_t model_drawn[MAX_PBR_MATERIALS];    // ... drawn by an entity this map
static int model_drawn_sequence = -1;

void vkpt_material_drawn(const pbr_material_t *mat)
{
	if (mat >= r_materials && mat < r_materials + MAX_PBR_MATERIALS)
		model_drawn[mat - r_materials] = 1;
}

static void model_skin_mark(const model_t *model)
{
	for (int m = 0; m < model->nummeshes; m++) {
		const maliasmesh_t *mesh = &model->meshes[m];
		for (int s = 0; s < mesh->numskins && s < MAX_ALIAS_SKINS; s++) {
			const pbr_material_t *mat = mesh->materials[s];
			if (mat >= r_materials && mat < r_materials + MAX_PBR_MATERIALS)
				model_skin[mat - r_materials] = 1;
		}
	}
}

static void layer2d_update(void)
{
	if (model_drawn_sequence != registration_sequence) {
		model_drawn_sequence = registration_sequence;
		memset(model_drawn, 0, sizeof(model_drawn));
	}
	if (layer2d_sequence == registration_sequence && layer2d_changes == r_model_layer_changes)
		return;
	layer2d_sequence = registration_sequence;
	layer2d_changes = r_model_layer_changes;
	memset(layer2d_only, 0, sizeof(layer2d_only));
	memset(model_skin, 0, sizeof(model_skin));

	// the 2D layer's alone this map, then cleared again by every other model
	for (int pass = 0; pass < 2; pass++) {
		for (int i = 0; i < r_numModels; i++) {
			const model_t *model = &r_models[i];
			if (model->type != MOD_ALIAS || !model->meshes)
				continue;
			const bool only2d = model->registration_2d == registration_sequence
				&& model->registration_3d != registration_sequence;
			if (only2d == (pass == 0))
				layer2d_mark(model, pass == 0 ? 1 : 0);
			if (pass == 0 && (model->registration_2d == registration_sequence
				|| model->registration_3d == registration_sequence))
				model_skin_mark(model);
		}
	}
}

/* A material's light_factor in the ten bits the material table has left for it
   (constants.h MATERIAL_W13_LIGHT_FACTOR_SHIFT; the shader's
   material_light_factor reads it back): 0 = exactly 1, so a row nothing
   registered reads the same; 1 = none; else 2^((code - 512) / 32). */
static uint32_t light_factor_code(float light_factor)
{
	if (light_factor == 1.f)
		return 0;
	if (!(light_factor > 0.f))
		return 1;
	const float code = floorf(log2f(light_factor) * 32.f + 512.5f);
	return (uint32_t)max(2.f, min(code, 1023.f));
}

VkResult
vkpt_light_buffer_upload_to_staging(bool render_world, bsp_mesh_t *bsp_mesh, bsp_t* bsp, int num_model_lights, light_poly_t* transformed_model_lights, const float* sky_radiance)
{
	assert(bsp_mesh);

	// this frame's light staging, Vulkan's or D3D12's - see vkpt_prep_backend
	LightBuffer* lbo = (LightBuffer*)vkpt_prep_backend->map_staging(VKPT_STAGING_LIGHTS);
	assert(lbo);

	// Doom 3's lights as the game has them now (LIVE LIGHTS), before copy_light
	d3_levels_frame(lbo);
	d3_spectrum_frame(lbo, render_world ? bsp : NULL);    // and where its spectra show

	// the clock vkpt_q3_upload draws the programs at, below
	light_time = vkpt_refdef.fd ? vkpt_refdef.fd->time : 0.f;
	if (++glow_frame == 0)
		glow_frame = 1;
	// the profiler's "lights" row (cpuprof.h): the lists and the lights, to the materials
	CPUPROF_DETAIL_BEGIN(LIGHTS);
	glow_inline_count = glow_samples_count = glow_runs_count = 0;
	const uint32_t images_before = vkpt_q3_light_images_made();
	CPUPROF_COUNT_SET(GLOW_EVALS, 0);

	// How far into the two list arrays this frame writes - see WHAT THE LIGHT AND
	// IQM UPLOADS COPY.
	uint32_t lists_written = 0;
	lcache_staged_this_frame = false;   // LIGHT PINS: set below when the kept lists are used
	dlist.on = false;                   // THE KEPT LISTS AND THIS FRAME'S: set below when split
	uint32_t fog_lists_written = 0;
	// and of light_polys: from 0 up, and the fog-only lights' first (top) index
	uint32_t polys_written = 0;
	uint32_t fog_polys_from = MAX_LIGHT_POLYS;

	if (render_world)
	{
		assert(bsp_mesh->num_clusters + 1 < MAX_LIGHT_LISTS);
		assert(bsp_mesh->num_cluster_lights < MAX_LIGHT_LIST_NODES);

		int total_lights = bsp_mesh->num_light_polys + num_model_lights;
		static bool warning_printed = false;
		if (total_lights >= MAX_LIGHT_POLYS)
		{
			if (!warning_printed)
			{
				Com_WPrintf("The map has %d light polygons, which is more than the maximum count of %d.\n"
							"Some lights were removed. Increase MAX_LIGHT_POLYS in the source code.\n",
							total_lights, MAX_LIGHT_POLYS);
				warning_printed = true;
			}
		}
		else
		{
			warning_printed = false;
		}

		int model_light_offset = bsp_mesh->num_light_polys;
		max_model_lights = max(max_model_lights, num_model_lights);

		CPUPROF_DETAIL_BEGIN(LIGHT_LISTS);
		if (lcache_on())
		{
			// THE LIGHT LISTS ARE KEPT: built again only when they change - split,
			// only the first dlist_kept model lights, and the rest this frame's
			// (THE KEPT LISTS AND THIS FRAME'S)
			const bool split = dlist_kept >= 0;
			const int kept = split ? min(dlist_kept, num_model_lights) : num_model_lights;
			lists_written = lcache_lists(bsp_mesh, bsp, kept, transformed_model_lights, model_light_offset,
			                             max_model_lights > 0, split, lbo);
			lcache_staged_this_frame = true;
			if (split)
				dlist_frame(bsp_mesh, bsp, kept, num_model_lights - kept, transformed_model_lights,
				            model_light_offset, lbo);
		}
		else if (max_model_lights > 0)
		{
			// If any of the BSP models contain lights, inject these lights right into the visibility lists.
			// The shader doesn't know that these lights are dynamic.

			lists_written = inject_model_lights(bsp_mesh, bsp, num_model_lights, transformed_model_lights, model_light_offset, lbo);
		}
		else
		{
			lists_written = copy_bsp_lights(bsp_mesh, lbo);
		}
		if (!lcache_on())
			lcache_slot_dirty();
		CPUPROF_DETAIL_END(LIGHT_LISTS);

		// the fog-only lights are copied below when the rest leave them room
		const int fog_base = MAX_LIGHT_POLYS - bsp_mesh->num_fog_light_polys;
		const bool fog_lights = bsp_mesh->num_fog_light_polys > 0 && total_lights <= fog_base;

		// this frame's Quake III glows, on the workers (THE GLOW PASS above)
		{
			const pbr_material_t* last_mat = NULL;
			bool last_ready = false;
			CPUPROF_DETAIL_BEGIN(GLOW_SETUP);
			glow_gather(bsp_mesh->light_polys, min(bsp_mesh->num_light_polys, MAX_LIGHT_POLYS), &last_mat, &last_ready);
			glow_gather(transformed_model_lights, max(0, min(num_model_lights, MAX_LIGHT_POLYS - model_light_offset)),
			            &last_mat, &last_ready);
			if (fog_lights)
				glow_gather(bsp_mesh->fog_light_polys, bsp_mesh->num_fog_light_polys, &last_mat, &last_ready);
			CPUPROF_DETAIL_END(GLOW_SETUP);
			CPUPROF_DETAIL_BEGIN(GLOW_EVAL);
			glow_run();
			CPUPROF_DETAIL_END(GLOW_EVAL);
		}

		CPUPROF_DETAIL_BEGIN(LIGHT_COPY);
		for (int nlight = 0; nlight < bsp_mesh->num_light_polys && nlight < MAX_LIGHT_POLYS; nlight++)
		{
			light_poly_t* light = bsp_mesh->light_polys + nlight;
			float* vblight = *(lbo->light_polys + nlight * LIGHT_POLY_VEC4S);
			copy_light(light, vblight, sky_radiance);
		}

		for (int nlight = 0; nlight < num_model_lights && nlight + model_light_offset < MAX_LIGHT_POLYS; nlight++)
		{
			light_poly_t* light = transformed_model_lights + nlight;
			float* vblight = *(lbo->light_polys + (nlight + model_light_offset) * LIGHT_POLY_VEC4S);
			copy_light(light, vblight, sky_radiance);
		}

		// The fog-only lights live at the top of light_polys, and their lists
		// already hold those indices. If the regular lights have grown into
		// that space this frame, the fog goes without them rather than
		// overwriting anything.
		if (fog_lights)
		{
			for (int nlight = 0; nlight < bsp_mesh->num_fog_light_polys; nlight++)
			{
				float* vblight = *(lbo->light_polys + (fog_base + nlight) * LIGHT_POLY_VEC4S);
				copy_light(bsp_mesh->fog_light_polys + nlight, vblight, sky_radiance);
			}
			memcpy(lbo->fog_light_list_offsets, bsp_mesh->fog_cluster_light_offsets, sizeof(uint32_t) * (bsp_mesh->num_clusters + 1));
			memcpy(lbo->fog_light_list_lights, bsp_mesh->fog_cluster_lights, sizeof(uint32_t) * bsp_mesh->num_fog_cluster_lights);
			fog_lists_written = (uint32_t)bsp_mesh->num_fog_cluster_lights;
		}
		else
		{
			memset(lbo->fog_light_list_offsets, 0, sizeof(uint32_t) * (bsp_mesh->num_clusters + 1));
		}
		CPUPROF_DETAIL_END(LIGHT_COPY);

		const int copied_bsp = min(bsp_mesh->num_light_polys, MAX_LIGHT_POLYS);
		const int copied_model = max(0, min(num_model_lights, MAX_LIGHT_POLYS - model_light_offset));
		polys_written = (uint32_t)(copied_bsp + copied_model);
		if (fog_lights)
			fog_polys_from = (uint32_t)fog_base;
		CPUPROF_COUNT_SET(LIGHT_POLYS, copied_bsp + copied_model + (fog_lights ? bsp_mesh->num_fog_light_polys : 0));
		CPUPROF_COUNT_SET(LIGHT_MODEL, copied_model);
	}
	else
	{
		// No world (the player setup menu): one light list, list 0, holding the
		// frame's model lights - the menu's dlights. main.c gives every no-world
		// instance cluster 0 and sets num_static_lights to 0, so they sit at
		// index 0 up. This list used to be left empty, and the menu model was lit
		// by nothing but its own emissives.
		int n = min(num_model_lights, MAX_LIGHT_POLYS);
		{
			const pbr_material_t* last_mat = NULL;
			bool last_ready = false;
			glow_gather(transformed_model_lights, max(n, 0), &last_mat, &last_ready);
			glow_run();
		}
		for (int nlight = 0; nlight < n; nlight++)
		{
			float* vblight = *(lbo->light_polys + nlight * LIGHT_POLY_VEC4S);
			copy_light(transformed_model_lights + nlight, vblight, sky_radiance);
			lbo->light_list_lights[nlight] = nlight;
		}
		lists_written = (uint32_t)max(n, 0);
		polys_written = (uint32_t)max(n, 0);
		lbo->light_list_offsets[0] = 0;
		lbo->light_list_offsets[1] = n;
		lcache_slot_dirty();    // this slot's lists are the menu's now
		lbo->fog_light_list_offsets[0] = 0;
		lbo->fog_light_list_offsets[1] = 0;
		CPUPROF_COUNT_SET(LIGHT_POLYS, max(n, 0));
		CPUPROF_COUNT_SET(LIGHT_MODEL, max(n, 0));
	}

	// no part of this frame's: every cluster's is empty (vertex_buffer.h cluster_list)
	if (!dlist.on)
		memset(lbo->light_list_dyn_offsets, 0, sizeof(lbo->light_list_dyn_offsets));
	CPUPROF_COUNT_SET(LIST_FRAME_LIGHTS, dlist.on ? dlist.lights : 0);
	CPUPROF_COUNT_SET(LIST_FRAME_NODES, dlist.on ? dlist.end - dlist.base : 0);
	CPUPROF_COUNT_SET(LIST_SPLIT, dlist.on ? 1 : 0);

	CPUPROF_COUNT_SET(LIGHT_NODES, lists_written);
	CPUPROF_COUNT_SET(LIST_BUILDS, popcount64(lcache.built_history));
	CPUPROF_COUNT_SET(LIST_STAGED, popcount64(lcache.staged_history));
	CPUPROF_COUNT_SET(GLOW_SAMPLES, glow_samples_count);
	CPUPROF_COUNT_SET(GLOW_INLINE, glow_inline_count);
	CPUPROF_COUNT_SET(GLOW_RUNS, glow_runs_count);
	CPUPROF_COUNT_SET(GLOW_IMAGES, vkpt_q3_light_images_made() - images_before);
	CPUPROF_DETAIL_END(LIGHTS);

	/* effects.c declares this - hence the assert below:
		typedef struct clightstyle_s {
			...
			float   map[MAX_QPATH];
		} clightstyle_t;
	*/

	assert(MAX_LIGHT_STYLES == MAX_QPATH);
	for (int nstyle = 0; nstyle < MAX_LIGHT_STYLES; nstyle++)
	{
		float style_scale = 1.f;
		if (vkpt_refdef.fd->lightstyles)
		{
			style_scale = vkpt_refdef.fd->lightstyles[nstyle].white;
			style_scale = max(0, min(2.f, style_scale));
		}
		lbo->light_styles[nstyle] = style_scale;
	}

	// materials
	//
	// Built in ordinary memory and copied across in one go. `lbo` is mapped
	// host-visible memory - write-combined, uncached - and every `|=` below is a
	// read of it, which stalls on each one; 8192 rows of that every frame. The
	// values are the same expressions in the same order, only the destination
	// moved, so the table that reaches the device is byte-identical.
	static uint32_t material_table[MAX_PBR_MATERIALS * MATERIAL_UINTS];

	// Quake III shader stages for this frame's time (q3stages.c), first: the
	// table below records where each material's program landed. Straight into
	// the mapped staging, each vec4 written once.
	// time_prev: the UBO's, set earlier in vkpt_prepare_frame, so a moving
	// picture's vector runs on the same clock as everything else's
	{
		const float now = vkpt_refdef.fd ? vkpt_refdef.fd->time : 0.f;
		vkpt_q3_upload(lbo->q3_stages, now, vkpt_refdef.fd ? vkpt_refdef.uniform_buffer.time_prev : now);
	}

	// whether any row below uses what spec_q3 0 compiles out (main.c, update_q3_shaders)
	bool q3_materials = false;
	bool q3_registered = false;
	bool q3_stained = false;
	bool d3_decals = false;
	layer2d_update();
	// MODEL SKINS COUNT WHEN DRAWN, above - except on the worlds that bake models in
	const bool skins_when_drawn = !(render_world && (bsp_mesh->q3 || bsp_mesh->d3));

	for (int nmat = 0; nmat < MAX_PBR_MATERIALS; nmat++)
	{
		pbr_material_t const* material = r_materials + nmat;
		bool uses_q3 = false;

		uint32_t* mat_data = material_table + nmat * MATERIAL_UINTS;
		memset(mat_data, 0, sizeof(uint32_t) * MATERIAL_UINTS);

		if (material->registration_sequence == 0)
			continue;

		if (material->image_base) mat_data[0] |= (material->image_base - r_images);
		if (material->image_normals) mat_data[0] |= (material->image_normals - r_images) << 16;
		if (material->image_emissive) mat_data[1] |= (material->image_emissive - r_images);
		if (material->image_mask) mat_data[1] |= (material->image_mask - r_images) << 16;
		if (material->image_roughness) mat_data[6] |= (material->image_roughness - r_images);
		if (material->image_metallic) mat_data[6] |= (material->image_metallic - r_images) << 16;

		mat_data[2] = floatToHalf(material->bump_scale);
		mat_data[2] |= floatToHalf(material->roughness_override) << 16;
		mat_data[3] = floatToHalf(material->metalness_factor);
		mat_data[3] |= floatToHalf(material->emissive_factor) << 16;
		mat_data[4] |= (material->num_frames & 0xffff);
		mat_data[4] |= (material->next_frame & 0xffff) << 16;
		// bit 31 of word 4, above next_frame's 13 bits (MAX_PBR_MATERIALS 8192):
		// roughness_override is the roughness all over (MAT_RoughnessIsWhole)
		if (MAT_RoughnessIsWhole(material))
			mat_data[4] |= 1u << 31;
		mat_data[5] = floatToHalf(material->specular_factor);
		mat_data[5] |= floatToHalf(material->base_factor) << 16;
		// Quake 1's other frame set: its first material + 1 in the low half of
		// word 13, 0 = none (animate_material); bit 16: a picture redrawn in place
		// (live_picture, the DLSS responsivity mask); bit 17: a Doom 3 multiply decal
		// (multiply_decal); bit 18: a Doom 3 material that casts no shadow
		// (no_shadow); the rest of the top half is spare
		if (material->alt_frame > 0)
			mat_data[13] = (uint32_t)material->alt_frame & 0xffffu;
		if (material->live_picture)
			mat_data[13] |= MATERIAL_W13_LIVE_PICTURE;
		if (material->multiply_decal)
			mat_data[13] |= MATERIAL_W13_MULTIPLY_DECAL;
		if (material->multiply_decal || material->decal_glow)
			d3_decals = true;
		// bit 20: ... with a surface of its own (MAT_DecalHasSurface, pt_d3_decal_surface)
		if (material->multiply_decal && MAT_DecalHasSurface(material))
			mat_data[13] |= MATERIAL_W13_DECAL_SURFACE;
		// bit 21: a decal that is only a see-through glow (decal_glow)
		if (material->decal_glow)
			mat_data[13] |= MATERIAL_W13_DECAL_GLOW;
		if (material->no_shadow)
			mat_data[13] |= MATERIAL_W13_NO_SHADOW;
		if (material->d3_colored)
			mat_data[13] |= MATERIAL_W13_D3_COLORED;
		// bits 22-31: light_factor, for a reflection ray that finds the lamp
		// (pt_light_factor_rays); the light polygons have it from copy_light
		mat_data[13] |= light_factor_code(material->light_factor) << MATERIAL_W13_LIGHT_FACTOR_SHIFT;

		// uv_scale as halves in word 14, normal_uv_scale in word 15 (x low, y
		// high) - always written, so a registered row never reads 0
		mat_data[14] = floatToHalf(material->uv_scale[0]) | ((uint32_t)floatToHalf(material->uv_scale[1]) << 16);
		mat_data[15] = floatToHalf(material->normal_uv_scale[0]) | ((uint32_t)floatToHalf(material->normal_uv_scale[1]) << 16);

		// Stored as value+1, so the cleared row of an unregistered material
		// (memset above) reads back as "the material said nothing" rather than
		// as guide field 0. MAT_DLSS_GUIDE_FIELD has already rejected anything
		// outside 0..5, so three bits still covers the range (stored 1..6,
		// with 7 spare).
		if (material->dlss_guide_field >= 0)
			mat_data[7] = (uint32_t)(material->dlss_guide_field + 1) & 7;

		// Height map for parallax occlusion mapping: index in the top half of
		// word 7, displace_in / displace_out as halves in word 8. No map means
		// the shader skips POM entirely.
		if (material->image_height) {
			mat_data[7] |= (uint32_t)(material->image_height - r_images) << 16;
			mat_data[8] = floatToHalf(material->displace_in);
			mat_data[8] |= (uint32_t)floatToHalf(material->displace_out) << 16;
			// displace_clamp in bit 3 of word 7, above the guide field's three
			if (material->displace_clamp)
				mat_data[7] |= 1u << 3;
		}

		// alpha_glass in bit 4 of word 7: glass only where the base texture's
		// alpha is under a half (material.h)
		if (material->alpha_glass) {
			mat_data[7] |= 1u << 4;
			uses_q3 = true;
		}

		// caustic strength in bits 5..15 of word 7, in 1/128ths (0 = off, top
		// 2047/128 = 16 - the parser caps it at 15). GLASS only: no other kind's
		// shadow ray reads it.
		if (material->glass_caustic > 0.f && MAT_IsKind(material->flags, MATERIAL_KIND_GLASS)) {
			uint32_t q = (uint32_t)(material->glass_caustic * 128.f + 0.5f);
			mat_data[7] |= (max(1u, min(q, 2047u)) & 0x7ffu) << 5;
			uses_q3 = true;
		}

		// albedo_strength as a half in the low half of word 9, top half spare.
		// Left at zero when not stated, which the shader reads as "use
		// pt_bounce_albedo_power" - the same as an unregistered material's row.
		// pt_bounce_albedo_material 0 leaves every row at zero.
		if (material->albedo_strength > 0.f && cvar_pt_bounce_albedo_material->integer)
			mat_data[9] = floatToHalf(material->albedo_strength);

		// top half of word 9: the Quake III program's first vec4 + 1, 0 for none
		if (material->q3_program) {
			mat_data[9] |= (vkpt_q3_program_offset(material) & 0xffff) << 16;
			uses_q3 = true;
		}

		// caustic_ripple as a half in the low half of word 10, top half spare.
		// GLASS only, as for caustic above.
		if (material->caustic_ripple > 0.f && MAT_IsKind(material->flags, MATERIAL_KIND_GLASS)) {
			mat_data[10] = floatToHalf(material->caustic_ripple);
			uses_q3 = true;
		}

		// stained glass (material.h): bit 16 of word 10 on, bit 17 a sun, the
		// spread in whole degrees in its top byte; height and distance in word
		// 11, size (degrees) and scatter in word 12. REGULAR only - the kind
		// that draws it opaque. Compiled out with spec_q3 0, like the glass
		// features above (measured 11-21: it spilled indirect lighting's
		// registers, 96 -> 160 B local memory).
		if (material->stained_glass && MAT_IsKind(material->flags, MATERIAL_KIND_REGULAR)) {
			uses_q3 = true;
			if (!layer2d_only[nmat])
				q3_stained = true;
			mat_data[10] |= 1u << 16;
			if (material->stained_light_sun)
				mat_data[10] |= 1u << 17;
			uint32_t spread = (uint32_t)(material->stained_spread + 0.5f);
			mat_data[10] |= max(1u, min(spread, 255u)) << 24;
			mat_data[11] = floatToHalf(material->stained_light_height);
			mat_data[11] |= (uint32_t)floatToHalf(material->stained_light_distance) << 16;
			mat_data[12] = floatToHalf(material->stained_light_size);
			mat_data[12] |= (uint32_t)floatToHalf(material->stained_scatter) << 16;
			// the glass mask's image in the low half of word 10 - caustic_ripple's
			// place, which is GLASS only, so free here. 0 = no mask, all glass.
			if (material->image_stained_mask)
				mat_data[10] |= (uint32_t)(material->image_stained_mask - r_images) & 0xffffu;
		}

		// kind BLOOD (material.h blood_liquid): bit 18 of word 10 on, its
		// roughness as a half in the low half of word 11 - stained glass's words,
		// and a surface is one or the other.
		else if (material->blood_liquid && MAT_IsKind(material->flags, MATERIAL_KIND_REGULAR)) {
			mat_data[10] |= 1u << 18;
			mat_data[11] = floatToHalf(MAT_BloodLiquidRoughness(material));
		}

		// LAYER2D_ONLY: the Quake III HUD's icons keep their rows, but do not turn
		// the Quake III code on (+40 registers in primary rays, 12-03)
		if (uses_q3 && !layer2d_only[nmat]) {
			q3_registered = true;
			if (!skins_when_drawn || !model_skin[nmat] || model_drawn[nmat]) {
				if (!q3_materials)
					vkpt_q3_materials_first = nmat;
				q3_materials = true;
			}
		}
	}

	if (!q3_materials)
		vkpt_q3_materials_first = -1;
	vkpt_q3_materials_in_use = q3_materials;
	vkpt_q3_materials_registered = q3_registered;
	vkpt_q3_stained_in_use = q3_stained;
	vkpt_d3_decals_in_use = d3_decals;

	memcpy(lbo->material_table, material_table, sizeof(lbo->material_table));

	memcpy(lbo->cluster_debug_mask, cluster_debug_mask, MAX_LIGHT_LISTS / 8);
	memcpy(lbo->sky_visibility, bsp_mesh->sky_visibility, MAX_LIGHT_LISTS / 8);
	memcpy(lbo->sky_cluster_mask, bsp_mesh->sky_cluster_mask, MAX_LIGHT_LISTS / 8);

	// pt_caustics 2's (light, caustic glass) pairs - by the light indices written above
	vkpt_caustics_build(lbo, render_world, bsp_mesh, num_model_lights, transformed_model_lights);

	vkpt_prep_backend->unmap_staging(VKPT_STAGING_LIGHTS);
	lbo = NULL;

	upload_ranges.light_list_hw = max(upload_ranges.light_list_hw, min(lists_written, (uint32_t)MAX_LIGHT_LIST_NODES));
	upload_ranges.fog_list_hw = max(upload_ranges.fog_list_hw, min(fog_lists_written, (uint32_t)MAX_FOG_LIGHT_LIST_NODES));
	upload_ranges.light_poly_hw = max(upload_ranges.light_poly_hw, min(polys_written, (uint32_t)MAX_LIGHT_POLYS));
	upload_ranges.fog_poly_low = min(upload_ranges.fog_poly_low, fog_polys_from);

	return VK_SUCCESS;
}

static void write_model_vbo_descriptor(int index, VkBuffer buffer, VkDeviceSize size)
{
	VkDescriptorBufferInfo descriptor_buffer_info = {
		.buffer = buffer,
		.offset = 0,
		.range = size,
	};

	VkWriteDescriptorSet write_descriptor_set = {
		.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		.dstSet = qvk.desc_set_vertex_buffer,
		.dstBinding = 0,
		.dstArrayElement = VERTEX_BUFFER_FIRST_MODEL + index,
		.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		.descriptorCount = 1,
		.pBufferInfo = &descriptor_buffer_info,
	};

	vkUpdateDescriptorSets(qvk.device, 1, &write_descriptor_set, 0, NULL);
}

// the CPU half of destroying a model VBO: no Vulkan object is touched but a
// BLAS handle, which only Vulkan ever sets (vkpt_model_vbo_clear, both backends)
static void clear_model_vbo(model_vbo_t* vbo)
{
	vkpt_destroy_model_geometry(&vbo->geom_opaque);
	vkpt_destroy_model_geometry(&vbo->geom_transparent);
	vkpt_destroy_model_geometry(&vbo->geom_masked);

	memset(vbo, 0, sizeof(model_vbo_t));
}

static void destroy_model_vbo(model_vbo_t* vbo)
{
	// the BLASes first: their memory is the buffer's
	vkpt_destroy_model_geometry(&vbo->geom_opaque);
	vkpt_destroy_model_geometry(&vbo->geom_transparent);
	vkpt_destroy_model_geometry(&vbo->geom_masked);

	buffer_destroy(&vbo->buffer);

	clear_model_vbo(vbo);
}

static void
stage_mesh_primitives(uint8_t* staging_data, int* p_write_ptr, float** p_vertex_write_ptr, const model_t* model, const maliasmesh_t* m)
{
	int write_ptr = *p_write_ptr;
	float* vertex_write_ptr = *p_vertex_write_ptr;

	for (int frame = 0; frame < model->numframes; frame++)
	{
		for (int tri = 0; tri < m->numtris; tri++)
		{
			VboPrimitive* dst = (VboPrimitive*)staging_data + write_ptr;

			int i0 = m->indices[tri * 3 + 0];
			int i1 = m->indices[tri * 3 + 1];
			int i2 = m->indices[tri * 3 + 2];

			i0 += frame * m->numverts;
			i1 += frame * m->numverts;
			i2 += frame * m->numverts;

			VectorCopy(m->positions[i0], dst->pos0);
			VectorCopy(m->positions[i1], dst->pos1);
			VectorCopy(m->positions[i2], dst->pos2);

			if (vertex_write_ptr)
			{
				VectorCopy(m->positions[i0], vertex_write_ptr); vertex_write_ptr += 3;
				VectorCopy(m->positions[i1], vertex_write_ptr); vertex_write_ptr += 3;
				VectorCopy(m->positions[i2], vertex_write_ptr); vertex_write_ptr += 3;
			}

			dst->normals[0] = encode_normal(m->normals[i0]);
			dst->normals[1] = encode_normal(m->normals[i1]);
			dst->normals[2] = encode_normal(m->normals[i2]);
			
			dst->tangents[0] = encode_normal(m->tangents[i0]);
			dst->tangents[1] = encode_normal(m->tangents[i1]);
			dst->tangents[2] = encode_normal(m->tangents[i2]);

			dst->uv0[0] = m->tex_coords[i0][0];
			dst->uv0[1] = m->tex_coords[i0][1];
			dst->uv1[0] = m->tex_coords[i1][0];
			dst->uv1[1] = m->tex_coords[i1][1];
			dst->uv2[0] = m->tex_coords[i2][0];
			dst->uv2[1] = m->tex_coords[i2][1];

			if (m->blend_indices && m->blend_weights)
			{
				dst->custom0[0] = m->blend_indices[i0];
				dst->custom0[1] = m->blend_weights[i0];
				dst->custom1[0] = m->blend_indices[i1];
				dst->custom1[1] = m->blend_weights[i1];
				dst->custom2[0] = m->blend_indices[i2];
				dst->custom2[1] = m->blend_weights[i2];
			}

			dst->emissive_and_alpha = 0x3c003c00; // (1.0f, 1.0f)
			dst->cluster = -1;
			dst->texture_flags = 0; // staging memory is not cleared; models never scroll

			// a Doom 3 eye, laid on per frame (instance_geometry.comp d3_eye)
			if (m->d3_eye)
			{
				if (tri == m->d3_eye_origin_tri || tri == m->d3_eye_focus_tri)
				{
					dst->texture_flags = TEXTURE_FLAG_D3_EYE_MARKER;
					if (tri == m->d3_eye_origin_tri)
					{
						dst->uv0[0] = m->d3_eye_scale[0];
						dst->uv0[1] = m->d3_eye_scale[1];
						// the eye mesh's first triangle (from this one) and count,
						// for the opening's span (pt_d3_eye_keep)
						dst->uv1[0] = (float)-m->d3_eye_origin_tri;
						dst->uv1[1] = (float)m->numtris;
					}
				}
				else
				{
					dst->texture_flags = TEXTURE_FLAG_D3_EYE
						| (((uint32_t)(m->d3_eye_origin_tri - tri) & 0xff) << 8)
						| (((uint32_t)(m->d3_eye_focus_tri - tri) & 0xff) << 16);
				}
			}

			++write_ptr;
		}
	}
	
	*p_write_ptr = write_ptr;
	*p_vertex_write_ptr = vertex_write_ptr;

#if 0
	for (int j = 0; j < num_verts; j++)
		Com_Printf("%f %f %f\n",
			m->positions[j][0],
			m->positions[j][1],
			m->positions[j][2]);

	for (int j = 0; j < m->numtris; j++)
		Com_Printf("%d %d %d\n",
			m->indices[j * 3 + 0],
			m->indices[j * 3 + 1],
			m->indices[j * 3 + 2]);
#endif

#if 0
	char buf[1024];
	snprintf(buf, sizeof buf, "model_%04d.obj", i);
	FILE* f = fopen(buf, "wb+");
	assert(f);
	for (int j = 0; j < m->numverts; j++) {
		fprintf(f, "v %f %f %f\n",
			m->positions[j][0],
			m->positions[j][1],
			m->positions[j][2]);
	}
	for (int j = 0; j < m->numindices / 3; j++) {
		fprintf(f, "f %d %d %d\n",
			m->indices[j * 3 + 0] + 1,
			m->indices[j * 3 + 1] + 1,
			m->indices[j * 3 + 2] + 1);
	}
	fclose(f);
#endif
}

void vkpt_vertex_buffer_invalidate_static_model_vbos(int material_index)
{
	// the D3D12 renderer (vid_rtx 3) waits for its own queue and frees its own
	// model buffers: there is no Vulkan device then
	if (vkpt_prep_backend->wait_idle)
		vkpt_prep_backend->wait_idle();
	else
		vkpt_device_wait_idle();

	pbr_material_t* mat = MAT_ForIndex(material_index);

	for (int i = 0; i < MAX_RMODELS; i++)
	{
		const model_t* model = &r_models[i];
		model_vbo_t* vbo = model_vertex_data + i;

		// Only look at valid static meshes.
		// Animated meshes don't need to be updated when their mateirals change because
		// they don't have prebuilt and pre-categorized BLAS.
		if (model->meshes && vbo->is_static)
		{
			// Look for the material being used in any of the meshes of this model
			bool found = false;
			for (int i_mesh = 0; i_mesh < model->nummeshes; i_mesh++)
			{
				maliasmesh_t* mesh = model->meshes + i_mesh;

				if (mesh->materials[0] == mat)
				{
					found = true;
					break;
				}
			}

			// Invalidate and later re-upload the VBO if the material is used
			if (found)
			{
				if (vkpt_prep_backend->free_model)
					vkpt_prep_backend->free_model(i);
				else
				{
					write_model_vbo_descriptor(i, null_buffer.buffer, null_buffer.size);
					destroy_model_vbo(vbo);
				}
			}
		}
	}
}

/* One model's buffers and BLASes, whatever its materials: a Doom 3 model file
   made again in its own slot with its faces split another way (models.c
   vkpt_d3_models_resplit). Its meshes are new, so what was uploaded is not
   theirs; with the buffers gone the slot reads as VKPT_MODEL_VBO_UPLOAD next
   frame, on either renderer. */
void vkpt_vertex_buffer_invalidate_model_vbo(int index)
{
	if (index < 0 || index >= MAX_RMODELS)
		return;

	if (vkpt_prep_backend->wait_idle)
		vkpt_prep_backend->wait_idle();
	else
		vkpt_device_wait_idle();

	if (vkpt_prep_backend->free_model)
		vkpt_prep_backend->free_model(index);
	else
	{
		write_model_vbo_descriptor(index, null_buffer.buffer, null_buffer.size);
		destroy_model_vbo(model_vertex_data + index);
	}
}

/*
=================
THE MODEL VBOs' CPU HALF, for both backends.

vkpt_vertex_buffer_upload_models below and the D3D12 backend (d3d12/frontend.c)
walk model_vertex_data the same way: vkpt_model_vbo_action says what a slot
needs this frame, vkpt_model_vbo_layout sizes a model's buffer and lists the
geometries a static model's BLASes are built from, vkpt_model_vbo_stage writes
it. The buffers, BLASes and descriptors are each backend's own; `present` says
one exists, which is what prepare_entities asks before instancing a model.
=================
*/
vkpt_model_vbo_action_t vkpt_model_vbo_action(int index)
{
	const model_t* model = &r_models[index];
	const model_vbo_t* vbo = model_vertex_data + index;

	if (!model->meshes)
	{
		// unloaded: destroy the VBO; or the model does not exist
		return vbo->present ? VKPT_MODEL_VBO_FREE : VKPT_MODEL_VBO_KEEP;
	}

	if (model->registration_sequence <= vbo->registration_sequence && vbo->present)
	{
		// VBO is valid, nothing to do
		return VKPT_MODEL_VBO_KEEP;
	}

	// Destroy the old buffers if they exist, then upload. A slot is reused when
	// a model is unloaded and another one loaded in its place on a map change.
	return VKPT_MODEL_VBO_UPLOAD;
}

void vkpt_model_vbo_clear(int index)
{
	clear_model_vbo(model_vertex_data + index);
}

size_t vkpt_model_vbo_layout(int index)
{
	const model_t* model = &r_models[index];
	model_vbo_t* vbo = model_vertex_data + index;

	assert(model->numframes > 0);

	bool model_is_static = model->numframes == 1 && (!model->iqmData || !model->iqmData->blend_indices);
	vbo->is_static = model_is_static;
	vbo->total_tris = 0;

	if (model_is_static)
	{
		// Count the geometries of all supported kinds

		uint32_t geom_count_opaque = 0;
		uint32_t geom_count_transparent = 0;
		uint32_t geom_count_masked = 0;

		for (int nmesh = 0; nmesh < model->nummeshes; nmesh++)
		{
			maliasmesh_t* m = model->meshes + nmesh;

			if (MAT_IsTransparent(m->materials[0]->flags))
			{
				++geom_count_transparent;
			}
			else if (MAT_IsMasked(m->materials[0]->flags))
			{
				++geom_count_masked;
			}
			else
			{
				++geom_count_opaque;
			}
		}

		vkpt_init_model_geometry(&vbo->geom_opaque, geom_count_opaque);
		vkpt_init_model_geometry(&vbo->geom_transparent, geom_count_transparent);
		vkpt_init_model_geometry(&vbo->geom_masked, geom_count_masked);
	}

	// Count the triangles and create the geometry descriptors for static geometries.
	// *Note*: the descriptor creation depends on the running value of vbo->total_tris.
	for (int nmesh = 0; nmesh < model->nummeshes; nmesh++)
	{
		maliasmesh_t* m = model->meshes + nmesh;

		if (model_is_static)
		{
			if (MAT_IsTransparent(m->materials[0]->flags))
			{
				vkpt_append_model_geometry(&vbo->geom_transparent, m->numtris, vbo->total_tris, model->name);
			}
			else if (MAT_IsMasked(m->materials[0]->flags))
			{
				vkpt_append_model_geometry(&vbo->geom_masked, m->numtris, vbo->total_tris, model->name);
			}
			else
			{
				vkpt_append_model_geometry(&vbo->geom_opaque, m->numtris, vbo->total_tris, model->name);
			}
		}

		vbo->total_tris += m->numtris * model->numframes;
	}

	vbo->vertex_data_offset = 0;

	size_t size = vbo->total_tris * sizeof(VboPrimitive);

	if (model_is_static)
	{
		vbo->vertex_data_offset = size;
		size += vbo->total_tris * sizeof(vec3) * 3;
	}

	return size;
}

void vkpt_model_vbo_stage(int index, uint8_t* staging_data, size_t size)
{
	model_t* model = &r_models[index];
	const model_vbo_t* vbo = model_vertex_data + index;

	memset(staging_data, 0, size);
	int write_ptr = 0;
	float* vertex_write_ptr = vbo->is_static ? (float*)(staging_data + vbo->vertex_data_offset) : NULL;

	for (int nmesh = 0; nmesh < model->nummeshes; nmesh++)
	{
		maliasmesh_t* m = model->meshes + nmesh;

		m->tri_offset = write_ptr;

		stage_mesh_primitives(staging_data, &write_ptr, &vertex_write_ptr, model, m);
	}
}

void vkpt_model_vbo_mark_uploaded(int index, bool present)
{
	model_vertex_data[index].registration_sequence = r_models[index].registration_sequence;
	model_vertex_data[index].present = present;
}

// How a static model's BLASes are instanced (vkpt_pt_instance_model_blas reads it):
// API-free, as vkpt_bsp_mesh_set_instance_flags is for the world's
void vkpt_model_vbo_set_instance_flags(int index)
{
	model_vbo_t* vbo = model_vertex_data + index;

	vbo->geom_opaque.instance_mask = AS_FLAG_OPAQUE;
	vbo->geom_opaque.instance_flags = VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR;
	vbo->geom_opaque.sbt_offset = SBTO_OPAQUE;

	/* Two-sided, as the dynamic see-through BLAS is (path_tracer.c
	   vkpt_pt_append_dynamic_instances). A one-frame model takes this static
	   BLAS, and a pane in it was drawn from the front only: mc_underground's
	   wall cabinets (wallcabinetdoor.lwo, two triangles of twoSided
	   outdoor_glass1) showed no glass from the room (Matt, 2026-11-29, "missing
	   glass here too"). A closed mesh seen from outside is hit on a front face
	   either way. */
	vbo->geom_transparent.instance_mask = AS_FLAG_TRANSPARENT;
	vbo->geom_transparent.instance_flags = VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR | VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
	vbo->geom_transparent.sbt_offset = SBTO_OPAQUE;

	vbo->geom_masked.instance_mask = AS_FLAG_OPAQUE;
	vbo->geom_masked.instance_flags = VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR | VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
	vbo->geom_masked.sbt_offset = SBTO_MASKED;
}

VkResult
vkpt_vertex_buffer_upload_models()
{
	bool any_models_to_upload = false;

	for (int i = 0; i < MAX_RMODELS; i++)
	{
		const model_t* model = &r_models[i];
		model_vbo_t* vbo = model_vertex_data + i;

		switch (vkpt_model_vbo_action(i))
		{
		case VKPT_MODEL_VBO_KEEP:
			continue;
		case VKPT_MODEL_VBO_FREE:
			// model unloaded, destroy the VBO
			write_model_vbo_descriptor(i, null_buffer.buffer, null_buffer.size);
			destroy_model_vbo(vbo);
			//Com_Printf("Unloaded model[%d]\n", i);
			continue;
		case VKPT_MODEL_VBO_UPLOAD:
			break;
		}

		destroy_model_vbo(vbo);

		const size_t staging_size = vkpt_model_vbo_layout(i);
		size_t vbo_size = staging_size;
		const bool model_is_static = vbo->is_static;

		if (model_is_static)
		{
			suballocate_model_blas_memory(&vbo->geom_opaque, &vbo_size, model->name);
			suballocate_model_blas_memory(&vbo->geom_masked, &vbo_size, model->name);
			suballocate_model_blas_memory(&vbo->geom_transparent, &vbo_size, model->name);
		}

		const VkBufferUsageFlags accel_usage =
			VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
			VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
			VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;

		buffer_create(&vbo->buffer, vbo_size,
			VK_BUFFER_USAGE_TRANSFER_DST_BIT |
			VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
			VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
			(model_is_static ? accel_usage : 0),
			VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

		buffer_create(&vbo->staging_buffer, staging_size,
			VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
			VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
			VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

		ATTACH_LABEL_VARIABLE_NAME(vbo->buffer.buffer, BUFFER, model->name);
		ATTACH_LABEL_VARIABLE_NAME(vbo->buffer.memory, DEVICE_MEMORY, model->name);

		if (model_is_static)
		{
			char name[MAX_QPATH + 16];

			Q_snprintf(name, sizeof(name), "%s:opaque", model->name);
			create_model_blas(&vbo->geom_opaque, vbo->buffer.buffer, name);

			Q_snprintf(name, sizeof(name), "%s:masked", model->name);
			create_model_blas(&vbo->geom_masked, vbo->buffer.buffer, name);

			Q_snprintf(name, sizeof(name), "%s:transparent", model->name);
			create_model_blas(&vbo->geom_transparent, vbo->buffer.buffer, name);
		}

		uint8_t* staging_data = buffer_map(&vbo->staging_buffer);
		vkpt_model_vbo_stage(i, staging_data, vbo->staging_buffer.size);
		buffer_unmap(&vbo->staging_buffer);

		vkpt_model_vbo_mark_uploaded(i, vbo->buffer.buffer != VK_NULL_HANDLE);
		any_models_to_upload = true;
	}

	if (any_models_to_upload)
	{
		VkCommandBuffer cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_graphics);

		for (int i = 0; i < MAX_RMODELS; i++)
		{
			model_vbo_t* vbo = model_vertex_data + i;

			if (vbo->staging_buffer.buffer)
			{
				VkBufferCopy copyRegion = {
					.size = vbo->staging_buffer.size
				};

				vkCmdCopyBuffer(cmd_buf, vbo->staging_buffer.buffer, vbo->buffer.buffer, 1, &copyRegion);

				/* THE BARRIER IS UNCONDITIONAL NOW, AND IT USED TO BE INSIDE
				   `if (vbo->is_static)`.

				   The three build_model_blas calls below are NOT conditional, so a
				   non-static model went straight from the vkCmdCopyBuffer above
				   into an acceleration structure build with no synchronisation of
				   any kind between them. Validation reports exactly that:

				     vkCmdBuildAccelerationStructuresKHR(): READ_AFTER_WRITE hazard
				     ... reads vertex data ... previously written by vkCmdCopyBuffer

				   `is_static` is a statement about how often the geometry changes,
				   which has no bearing on whether this frame's copy has landed
				   before this frame's build reads it - if anything the dynamic case
				   needs it MORE, because it is the one that copies every frame.

				   SHADER_READ is in the mask because an AS build reads its input
				   geometry as an ordinary shader read at the build stage;
				   ACCELERATION_STRUCTURE_READ covers reading the STRUCTURE, not the
				   vertices it is built from. */
				BUFFER_BARRIER(cmd_buf,
					.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
					.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR | VK_ACCESS_SHADER_READ_BIT,
					.buffer = vbo->buffer.buffer,
					.offset = 0,
					.size = VK_WHOLE_SIZE);

				build_model_blas(cmd_buf, &vbo->geom_opaque, vbo->vertex_data_offset, &vbo->buffer);
				build_model_blas(cmd_buf, &vbo->geom_transparent, vbo->vertex_data_offset, &vbo->buffer);
				build_model_blas(cmd_buf, &vbo->geom_masked, vbo->vertex_data_offset, &vbo->buffer);

				vkpt_model_vbo_set_instance_flags(i);

			}
		}

		vkpt_submit_command_buffer_simple(cmd_buf, qvk.queue_graphics, true);
		vkpt_queue_wait_idle(qvk.queue_graphics);

		for (int i = 0; i < MAX_RMODELS; i++)
		{
			model_vbo_t* vbo = model_vertex_data + i;

			if (vbo->staging_buffer.buffer)
			{
				buffer_destroy(&vbo->staging_buffer);

				// Just uploaded - create the descriptor, but after vkQueueWaitIdle:
				// otherwise, the descriptor set might be still in use by in-flight shaders.
				write_model_vbo_descriptor(i, vbo->buffer.buffer, vbo->buffer.size);
			}
		}
		// a map load's models: their buffers, BLASes and the wait for both
		Com_LoadMark("model upload");
	}

	return VK_SUCCESS;
}

// Bumped every time the instanced buffers are recreated. ensure_primbuf_size
// DESTROYS and recreates them without preserving a byte, so anything that caches
// what it has already uploaded into them has to notice - see vkpt_blood_update.
static uint32_t primbuf_generation = 0;

uint32_t vkpt_primbuf_generation(void)
{
	return primbuf_generation;
}

void vkpt_primbuf_new_generation(void)
{
	primbuf_generation++;
}

uint32_t vkpt_primbuf_size(void)
{
	return (uint32_t)Cvar_ClampInteger(cvar_pt_primbuf, PRIMBUF_SIZE_MIN, PRIMBUF_SIZE_MAX);
}

void vkpt_primbuf_grow(uint32_t prim_count)
{
	prim_count = (uint32_t)align(prim_count, PRIMBUF_SIZE_MIN);
	Cvar_SetInteger(cvar_pt_primbuf, (int)prim_count, FROM_CODE);

	Com_DPrintf("Resizing the animation buffers to fit all meshes. Set pt_primbuf to at least %d to avoid this.\n", prim_count);
}

void create_primbuf(void)
{
	int primbuf_size = (int)vkpt_primbuf_size();

	vkpt_primbuf_new_generation();

	buffer_create(&qvk.buf_primitive_instanced, sizeof(VboPrimitive) * primbuf_size,
		VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
		VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

	buffer_create(&qvk.buf_positions_instanced, sizeof(prim_positions_t) * primbuf_size,
		VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
		VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

	VkDescriptorBufferInfo buf_info = { 0 };

	VkWriteDescriptorSet output_buf_write = {
		.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		.dstSet = qvk.desc_set_vertex_buffer,
		.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		.descriptorCount = 1,
		.pBufferInfo = &buf_info,
	};
	
	output_buf_write.dstBinding = PRIMITIVE_BUFFER_BINDING_IDX;
	output_buf_write.dstArrayElement = VERTEX_BUFFER_INSTANCED;
	buf_info.buffer = qvk.buf_primitive_instanced.buffer;
	buf_info.range = qvk.buf_primitive_instanced.size;
	vkUpdateDescriptorSets(qvk.device, 1, &output_buf_write, 0, NULL);

	output_buf_write.dstBinding = POSITION_BUFFER_BINDING_IDX;
	output_buf_write.dstArrayElement = 0;
	buf_info.buffer = qvk.buf_positions_instanced.buffer;
	buf_info.range = qvk.buf_positions_instanced.size;
	vkUpdateDescriptorSets(qvk.device, 1, &output_buf_write, 0, NULL);

	current_primbuf_size = primbuf_size;
}

void destroy_primbuf(void)
{
	buffer_destroy(&qvk.buf_primitive_instanced);
	buffer_destroy(&qvk.buf_positions_instanced);
}

void vkpt_vertex_buffer_ensure_primbuf_size(uint32_t prim_count)
{
	if (prim_count <= current_primbuf_size)
		return;
	
	vkpt_device_wait_idle();

	destroy_primbuf();

	vkpt_primbuf_grow(prim_count);

	create_primbuf();
}

// vkpt_init_frontend: the light upload reads these in the frame's CPU half
void
vkpt_vertex_buffer_init_cvars(void)
{
	// the instanced buffers' size (vkpt_primbuf_size), for both backends
	char primbuf_initial_value[16];
	Q_snprintf(primbuf_initial_value, sizeof(primbuf_initial_value), "%d", PRIMBUF_SIZE_DEFAULT);
	cvar_pt_primbuf = Cvar_Get("pt_primbuf", primbuf_initial_value, CVAR_ARCHIVE);

	// not archived: a comparison switch should come back on by itself
	cvar_pt_bounce_albedo_material = Cvar_Get("pt_bounce_albedo_material", "1", 0);

	// A/B for the ranged light/IQM uploads (and the instance buffer's, which
	// uniform_buffer.c fetches under the same name).
	cvar_pt_upload_ranges = Cvar_Get("pt_upload_ranges", "1", 0);

	// see the block comment on these at the top of the file
	// defaults must match mapfog.c's (CL_InitMapFog)
	cvar_pt_fog_scale_emissive = Cvar_Get("pt_fog_scale_emissive", "0.2", 0);
	cvar_pt_fog_scale_sky      = Cvar_Get("pt_fog_scale_sky",      "0.0", 0);
	cvar_pt_fog_scale_dynamic  = Cvar_Get("pt_fog_scale_dynamic",  "0.2", 0);
	cvar_pt_fog_scale_model    = Cvar_Get("pt_fog_scale_model",    "0.2", 0);
	cvar_pt_fog_lava_scale     = Cvar_Get("pt_fog_lava_scale",     "1.0", 0);
	cvar_pt_fog_q3_map_lights  = Cvar_Get("pt_fog_q3_map_lights",  "0", 0);
	// THE LIGHT LISTS ARE KEPT; 0 = written whole every frame, as before (issue #31)
	cvar_pt_light_list_cache   = Cvar_Get("pt_light_list_cache",   "1", 0);
	cvar_pt_light_pin          = Cvar_Get("pt_light_pin",          "4", 0);   // LIGHT PINS
	// MODEL LIGHTS PAST THE LISTS' ROOM; 0 = all left out, as before (GitHub #42)
	cvar_pt_light_list_trim    = Cvar_Get("pt_light_list_trim",    "1", 0);
	cvar_pt_light_list_reach   = Cvar_Get("pt_light_list_reach",   "1024", 0);
}

VkResult
vkpt_vertex_buffer_create()
{
	vkpt_vertex_buffer_init_cvars();    // pt_primbuf among them
	// New staging buffers below, so the high-water marks start over and the
	// first upload is whole.
	reset_upload_ranges();

	VkDescriptorSetLayoutBinding vbo_layout_bindings[] = {
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.descriptorCount = VERTEX_BUFFER_FIRST_MODEL + MAX_RMODELS,
			.binding = PRIMITIVE_BUFFER_BINDING_IDX,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.descriptorCount = 1,
			.binding = POSITION_BUFFER_BINDING_IDX,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.descriptorCount = 1,
			.binding = LIGHT_BUFFER_BINDING_IDX,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.descriptorCount = LIGHT_COUNT_HISTORY,
			.binding = LIGHT_COUNTS_HISTORY_BUFFER_BINDING_IDX,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.descriptorCount = 1,
			.binding = IQM_MATRIX_BUFFER_BINDING_IDX,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.descriptorCount = 1,
			.binding = READBACK_BUFFER_BINDING_IDX,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.descriptorCount = 1,
			.binding = TONE_MAPPING_BUFFER_BINDING_IDX,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.descriptorCount = 1,
			.binding = SUN_COLOR_BUFFER_BINDING_IDX,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
			.descriptorCount = 1,
			.binding = SUN_COLOR_UBO_BINDING_IDX,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.descriptorCount = 3,
			.binding = LIGHT_STATS_BUFFER_BINDING_IDX,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.descriptorCount = 1,
			.binding = SHARC_KEY_BUFFER_BINDING_IDX,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.descriptorCount = 1,
			.binding = SHARC_ACCUM_BUFFER_BINDING_IDX,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.descriptorCount = 1,
			.binding = SHARC_RESOLVED_BUFFER_BINDING_IDX,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.descriptorCount = 1,
			.binding = CAUSTIC_KEY_BUFFER_BINDING_IDX,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.descriptorCount = 1,
			.binding = CAUSTIC_ACCUM_BUFFER_BINDING_IDX,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.descriptorCount = 1,
			.binding = CAUSTIC_RESOLVED_BUFFER_BINDING_IDX,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.descriptorCount = 1,
			.binding = BLOOD_MOVE_BUFFER_BINDING_IDX,
			.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.descriptorCount = 1,
			.binding = BLOOD_SKIN_BUFFER_BINDING_IDX,
			.stageFlags = VK_SHADER_STAGE_ALL,
		}
	};

	VkDescriptorSetLayoutCreateInfo layout_info = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
		.bindingCount = LENGTH(vbo_layout_bindings),
		.pBindings = vbo_layout_bindings,
	};

	_VK(vkCreateDescriptorSetLayout(qvk.device, &layout_info, NULL, &qvk.desc_set_layout_vertex_buffer));
	
	buffer_create(&qvk.buf_light, sizeof(LightBuffer),
		VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
		VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

	for (int frame = 0; frame < MAX_FRAMES_IN_FLIGHT; frame++)
	{
		buffer_create(qvk.buf_light_staging + frame, sizeof(LightBuffer),
			VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
			VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	}

	buffer_create(&qvk.buf_readback, sizeof(ReadbackBuffer),
		VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
		VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

	buffer_create(&qvk.buf_iqm_matrices, sizeof(IqmMatrixBuffer),
		VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
		VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

	for (int frame = 0; frame < MAX_FRAMES_IN_FLIGHT; frame++)
	{
		buffer_create(qvk.buf_iqm_matrices_staging + frame, sizeof(IqmMatrixBuffer),
			VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
			VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	}

	qvk.iqm_matrices_shadow = Z_Mallocz(sizeof(IqmMatrixBuffer));
	qvk.iqm_matrices_prev = Z_Mallocz(sizeof(IqmMatrixBuffer));

	buffer_create(&qvk.buf_tonemap, sizeof(ToneMappingBuffer),
		VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
		VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

	buffer_create(&qvk.buf_sun_color, sizeof(SunColorBuffer),
		VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
		VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

	for (int frame = 0; frame < MAX_FRAMES_IN_FLIGHT; frame++)
	{
		buffer_create(qvk.buf_readback_staging + frame, sizeof(ReadbackBuffer),
			VK_BUFFER_USAGE_TRANSFER_DST_BIT,
			VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	}

	buffer_create(&null_buffer, 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

	// Radiance cache (pt_sharc), ~68 MB. Zeroed by vkpt_sharc_clear before first use.
	buffer_create(&qvk.buf_sharc_keys, sizeof(uint32_t) * SHARC_CAPACITY,
		VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
		VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	buffer_create(&qvk.buf_sharc_accum, sizeof(uint32_t) * SHARC_ACCUM_UINTS * SHARC_CAPACITY,
		VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
		VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	buffer_create(&qvk.buf_sharc_resolved, sizeof(float) * 4 * SHARC_RESOLVED_VEC4S * SHARC_CAPACITY,
		VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
		VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

	// Photon-traced caustics' grid (pt_caustics 2), 36 MB. Zeroed by vkpt_caustics_clear before first use.
	buffer_create(&qvk.buf_caustic_keys, sizeof(uint32_t) * CAUSTIC_CAPACITY,
		VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
		VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	buffer_create(&qvk.buf_caustic_accum, sizeof(uint32_t) * CAUSTIC_ACCUM_UINTS * CAUSTIC_CAPACITY,
		VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
		VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	buffer_create(&qvk.buf_caustic_resolved, sizeof(float) * 4 * CAUSTIC_RESOLVED_VEC4S * CAUSTIC_CAPACITY,
		VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
		VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

	// blood.c's moved droplets (pt_blood_gpu_move), 256 KB
	buffer_create(&qvk.buf_blood_moves, sizeof(BloodMove) * MAX_BLOOD_SPHERES,
		VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
		VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

	// cl_blood_skin's masks (blood_skin.c), 8 MB; sent again from the CPU pool
	buffer_create(&qvk.buf_blood_skin, BLOOD_SKIN_POOL_BYTES,
		VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
		VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	vkpt_blood_skin_device_reset();

	VkDescriptorPoolSize pool_sizes[] = {
		{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, LENGTH(vbo_layout_bindings) + MAX_RMODELS + 128 },
		{ VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1 },
	};

	VkDescriptorPoolCreateInfo pool_info = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
		.poolSizeCount = LENGTH(pool_sizes),
		.pPoolSizes = pool_sizes,
		.maxSets = 2,
	};

	_VK(vkCreateDescriptorPool(qvk.device, &pool_info, NULL, &desc_pool_vertex_buffer));

	VkDescriptorSetAllocateInfo descriptor_set_alloc_info = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
		.descriptorPool = desc_pool_vertex_buffer,
		.descriptorSetCount = 1,
		.pSetLayouts = &qvk.desc_set_layout_vertex_buffer,
	};

	_VK(vkAllocateDescriptorSets(qvk.device, &descriptor_set_alloc_info, &qvk.desc_set_vertex_buffer));

	VkDescriptorBufferInfo buf_info = {
		.buffer = null_buffer.buffer,
		.offset = 0,
		.range  = null_buffer.size,
	};

	VkWriteDescriptorSet output_buf_write = {
		.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		.dstSet          = qvk.desc_set_vertex_buffer,
		.dstBinding      = PRIMITIVE_BUFFER_BINDING_IDX,
		.dstArrayElement = VERTEX_BUFFER_WORLD,
		.descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		.descriptorCount = 1,
		.pBufferInfo = &buf_info,
	};

	vkUpdateDescriptorSets(qvk.device, 1, &output_buf_write, 0, NULL);
	
	output_buf_write.dstBinding = LIGHT_BUFFER_BINDING_IDX;
	output_buf_write.dstArrayElement = 0;
	buf_info.buffer = qvk.buf_light.buffer;
	buf_info.range = sizeof(LightBuffer);
	vkUpdateDescriptorSets(qvk.device, 1, &output_buf_write, 0, NULL);

	output_buf_write.dstBinding = IQM_MATRIX_BUFFER_BINDING_IDX;
	buf_info.buffer = qvk.buf_iqm_matrices.buffer;
	buf_info.range = sizeof(IqmMatrixBuffer);
	vkUpdateDescriptorSets(qvk.device, 1, &output_buf_write, 0, NULL);

	output_buf_write.dstBinding = READBACK_BUFFER_BINDING_IDX;
	buf_info.buffer = qvk.buf_readback.buffer;
	buf_info.range = sizeof(ReadbackBuffer);
	vkUpdateDescriptorSets(qvk.device, 1, &output_buf_write, 0, NULL);

	output_buf_write.dstBinding = TONE_MAPPING_BUFFER_BINDING_IDX;
	buf_info.buffer = qvk.buf_tonemap.buffer;
	buf_info.range = sizeof(ToneMappingBuffer);
	vkUpdateDescriptorSets(qvk.device, 1, &output_buf_write, 0, NULL);

	output_buf_write.dstBinding = SUN_COLOR_BUFFER_BINDING_IDX;
	buf_info.buffer = qvk.buf_sun_color.buffer;
	buf_info.range = sizeof(SunColorBuffer);
	vkUpdateDescriptorSets(qvk.device, 1, &output_buf_write, 0, NULL);

	output_buf_write.dstBinding = SUN_COLOR_UBO_BINDING_IDX;
	output_buf_write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	buf_info.buffer = qvk.buf_sun_color.buffer;
	buf_info.range = sizeof(SunColorBuffer);
	vkUpdateDescriptorSets(qvk.device, 1, &output_buf_write, 0, NULL);

	output_buf_write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	output_buf_write.dstBinding = SHARC_KEY_BUFFER_BINDING_IDX;
	buf_info.buffer = qvk.buf_sharc_keys.buffer;
	buf_info.range = qvk.buf_sharc_keys.size;
	vkUpdateDescriptorSets(qvk.device, 1, &output_buf_write, 0, NULL);

	output_buf_write.dstBinding = SHARC_ACCUM_BUFFER_BINDING_IDX;
	buf_info.buffer = qvk.buf_sharc_accum.buffer;
	buf_info.range = qvk.buf_sharc_accum.size;
	vkUpdateDescriptorSets(qvk.device, 1, &output_buf_write, 0, NULL);

	output_buf_write.dstBinding = SHARC_RESOLVED_BUFFER_BINDING_IDX;
	buf_info.buffer = qvk.buf_sharc_resolved.buffer;
	buf_info.range = qvk.buf_sharc_resolved.size;
	vkUpdateDescriptorSets(qvk.device, 1, &output_buf_write, 0, NULL);

	output_buf_write.dstBinding = CAUSTIC_KEY_BUFFER_BINDING_IDX;
	buf_info.buffer = qvk.buf_caustic_keys.buffer;
	buf_info.range = qvk.buf_caustic_keys.size;
	vkUpdateDescriptorSets(qvk.device, 1, &output_buf_write, 0, NULL);

	output_buf_write.dstBinding = CAUSTIC_ACCUM_BUFFER_BINDING_IDX;
	buf_info.buffer = qvk.buf_caustic_accum.buffer;
	buf_info.range = qvk.buf_caustic_accum.size;
	vkUpdateDescriptorSets(qvk.device, 1, &output_buf_write, 0, NULL);

	output_buf_write.dstBinding = CAUSTIC_RESOLVED_BUFFER_BINDING_IDX;
	buf_info.buffer = qvk.buf_caustic_resolved.buffer;
	buf_info.range = qvk.buf_caustic_resolved.size;
	vkUpdateDescriptorSets(qvk.device, 1, &output_buf_write, 0, NULL);

	output_buf_write.dstBinding = BLOOD_MOVE_BUFFER_BINDING_IDX;
	buf_info.buffer = qvk.buf_blood_moves.buffer;
	buf_info.range = qvk.buf_blood_moves.size;
	vkUpdateDescriptorSets(qvk.device, 1, &output_buf_write, 0, NULL);

	output_buf_write.dstBinding = BLOOD_SKIN_BUFFER_BINDING_IDX;
	buf_info.buffer = qvk.buf_blood_skin.buffer;
	buf_info.range = qvk.buf_blood_skin.size;
	vkUpdateDescriptorSets(qvk.device, 1, &output_buf_write, 0, NULL);

	create_primbuf();
	
	memset(model_vertex_data, 0, sizeof(model_vertex_data));

	for (int i = 0; i < MAX_RMODELS; i++)
	{
		write_model_vbo_descriptor(i, null_buffer.buffer, null_buffer.size);
	}

	return VK_SUCCESS;
}

VkResult
vkpt_readback(ReadbackBuffer* dst)
{
	void* mapped = vkpt_prep_backend->map_staging(VKPT_STAGING_READBACK);

	if (mapped == NULL)
		return VK_ERROR_MEMORY_MAP_FAILED;

	memcpy(dst, mapped, sizeof(ReadbackBuffer));

	vkpt_prep_backend->unmap_staging(VKPT_STAGING_READBACK);

	return VK_SUCCESS;
}

VkResult
vkpt_vertex_buffer_destroy()
{
	vkDestroyDescriptorPool(qvk.device, desc_pool_vertex_buffer, NULL);
	vkDestroyDescriptorSetLayout(qvk.device, qvk.desc_set_layout_vertex_buffer, NULL);
	desc_pool_vertex_buffer = VK_NULL_HANDLE;
	qvk.desc_set_layout_vertex_buffer = VK_NULL_HANDLE;

	destroy_primbuf();

	for (int model = 0; model < MAX_RMODELS; model++)
	{
		destroy_model_vbo(&model_vertex_data[model]);
	}

	buffer_destroy(&null_buffer);

	buffer_destroy(&qvk.buf_world);
	buffer_destroy(&qvk.buf_light);
	buffer_destroy(&qvk.buf_iqm_matrices);
	buffer_destroy(&qvk.buf_readback);
	for (int frame = 0; frame < MAX_FRAMES_IN_FLIGHT; frame++)
	{
		buffer_destroy(qvk.buf_light_staging + frame);
		buffer_destroy(qvk.buf_iqm_matrices_staging + frame);
		buffer_destroy(qvk.buf_readback_staging + frame);
	}

	buffer_destroy(&qvk.buf_tonemap);
	buffer_destroy(&qvk.buf_sun_color);

	buffer_destroy(&qvk.buf_sharc_keys);
	buffer_destroy(&qvk.buf_sharc_accum);
	buffer_destroy(&qvk.buf_sharc_resolved);
	buffer_destroy(&qvk.buf_caustic_keys);
	buffer_destroy(&qvk.buf_caustic_accum);
	buffer_destroy(&qvk.buf_caustic_resolved);
	buffer_destroy(&qvk.buf_blood_moves);
	buffer_destroy(&qvk.buf_blood_skin);
	vkpt_blood_skin_destroy_vk();

	Z_Free(qvk.iqm_matrices_shadow);
	Z_Free(qvk.iqm_matrices_prev);
	qvk.iqm_matrices_shadow = NULL;
	qvk.iqm_matrices_prev = NULL;

	return VK_SUCCESS;
}

/* THE LIGHT STATISTICS' LAYOUT (2026-11-26) - shader/light_lists.h's THE LIGHT
   STATISTICS, ONE SLOT PER LIST ENTRY says why. They were 2 uints (got through,
   shadowed) per surface orientation (6) per light per cluster: on Team Arena's
   mpteam1, 864 MB a buffer, one of them zeroed every frame. Now one such slot per
   entry of the static cluster light lists (72 MB there), behind a header that
   says where each cluster's slots start (shader/constants.h). D3D12's frontend.c
   sizes and fills its buffers with these too. */
static int
light_stats_clusters(const bsp_mesh_t *bsp_mesh)
{
	return bsp_mesh->cluster_light_offsets ? max(bsp_mesh->num_clusters, 0) : 0;
}

uint64_t
vkpt_light_stats_words(const bsp_mesh_t *bsp_mesh, uint32_t *header_words)
{
	const int clusters = light_stats_clusters(bsp_mesh);
	const uint32_t header = LIGHT_STATS_HEADER_WORDS(clusters);
	const uint64_t slots = clusters ? (uint64_t)max(bsp_mesh->cluster_light_offsets[clusters], 0) : 0;
	if (header_words)
		*header_words = header;
	return header + slots * LIGHT_STATS_WORDS_PER_SLOT;
}

void
vkpt_light_stats_header(const bsp_mesh_t *bsp_mesh, uint32_t *header)
{
	uint32_t words;
	vkpt_light_stats_words(bsp_mesh, &words);
	memset(header, 0, words * sizeof(uint32_t));
	const int clusters = light_stats_clusters(bsp_mesh);
	header[LIGHT_STATS_HDR_CLUSTERS] = (uint32_t)clusters;
	for (int c = 0; clusters && c <= clusters; c++)
		header[LIGHT_STATS_HDR_FIRST + c] = words + (uint32_t)bsp_mesh->cluster_light_offsets[c] * LIGHT_STATS_WORDS_PER_SLOT;
}

// at map load (vkpt_vertex_buffer_upload_bsp_mesh): the counts zeroed, the header written
static void
light_stats_load(VkCommandBuffer cmd_buf, const bsp_mesh_t *bsp_mesh)
{
	if (!qvk.buf_light_stats[0].buffer)
		return;
	uint32_t words;
	vkpt_light_stats_words(bsp_mesh, &words);
	uint32_t *header = Z_Malloc(words * sizeof(uint32_t));
	vkpt_light_stats_header(bsp_mesh, header);
	const VkDeviceSize header_bytes = (VkDeviceSize)words * sizeof(uint32_t);
	for (int i = 0; i < NUM_LIGHT_STATS_BUFFERS; i++)
	{
		const BufferResource_t *b = qvk.buf_light_stats + i;
		if (b->size > header_bytes)
			vkCmdFillBuffer(cmd_buf, b->buffer, header_bytes, b->size - header_bytes, 0);
		// vkCmdUpdateBuffer takes at most 65536 bytes a call
		for (VkDeviceSize at = 0; at < header_bytes && at < b->size; at += 65536)
			vkCmdUpdateBuffer(cmd_buf, b->buffer, at, min(header_bytes - at, (VkDeviceSize)65536),
			                  (const byte *)header + at);
	}
	Z_Free(header);
}

VkResult vkpt_light_buffers_create(bsp_mesh_t *bsp_mesh)
{
	vkpt_light_buffers_destroy();

	uint64_t num_stats = vkpt_light_stats_words(bsp_mesh, &light_stats_header_words);

	for (int frame = 0; frame < NUM_LIGHT_STATS_BUFFERS; frame++)
	{
		buffer_create(qvk.buf_light_stats + frame, sizeof(uint32_t) * num_stats,
			VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
			VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	}

	assert(NUM_LIGHT_STATS_BUFFERS == 3);

	VkDescriptorBufferInfo light_stats_buf_info[] = { {
			.buffer = qvk.buf_light_stats[0].buffer,
			.offset = 0,
			.range = qvk.buf_light_stats[0].size,
		}, {
			.buffer = qvk.buf_light_stats[1].buffer,
			.offset = 0,
			.range = qvk.buf_light_stats[1].size,
		}, {
			.buffer = qvk.buf_light_stats[2].buffer,
			.offset = 0,
			.range = qvk.buf_light_stats[2].size,
		} };

	VkWriteDescriptorSet output_buf_write = {
		.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		.dstSet = qvk.desc_set_vertex_buffer,
		.dstBinding = LIGHT_STATS_BUFFER_BINDING_IDX,
		.dstArrayElement = 0,
		.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		.descriptorCount = LENGTH(light_stats_buf_info),
		.pBufferInfo = light_stats_buf_info,
	};

	vkUpdateDescriptorSets(qvk.device, 1, &output_buf_write, 0, NULL);

	// Set up buffers for light counts history
	VkDescriptorBufferInfo light_counts_buf_info[LIGHT_COUNT_HISTORY];
	for (int h = 0; h < LIGHT_COUNT_HISTORY; h++)
	{
		buffer_create(qvk.buf_light_counts_history + h, sizeof(uint32_t) * bsp_mesh->num_clusters,
			VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
			VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

		light_counts_buf_info[h].buffer = qvk.buf_light_counts_history[h].buffer;
		light_counts_buf_info[h].offset = 0;
		light_counts_buf_info[h].range = qvk.buf_light_counts_history[h].size;
	}

	output_buf_write.dstBinding = LIGHT_COUNTS_HISTORY_BUFFER_BINDING_IDX;
	output_buf_write.descriptorCount = LENGTH(light_counts_buf_info);
	output_buf_write.pBufferInfo = light_counts_buf_info;

	vkUpdateDescriptorSets(qvk.device, 1, &output_buf_write, 0, NULL);

	return VK_SUCCESS;
}

VkResult vkpt_light_buffers_destroy()
{
	for (int frame = 0; frame < NUM_LIGHT_STATS_BUFFERS; frame++)
	{
		buffer_destroy(qvk.buf_light_stats + frame);
	}

	for (int h = 0; h < LIGHT_COUNT_HISTORY; h++)
	{
		buffer_destroy(qvk.buf_light_counts_history + h);
	}

	return VK_SUCCESS;
}

VkResult
vkpt_vertex_buffer_create_pipelines()
{
	assert(!pipeline_instance_geometry);
	assert(!pipeline_animate_materials);
	assert(!pipeline_layout_instance_geometry);

	assert(qvk.desc_set_layout_ubo);
	assert(qvk.desc_set_layout_vertex_buffer);

	VkDescriptorSetLayout desc_set_layouts[] = {
		qvk.desc_set_layout_ubo,
		qvk.desc_set_layout_vertex_buffer
	};

	CREATE_PIPELINE_LAYOUT(qvk.device, &pipeline_layout_instance_geometry,
		.setLayoutCount = LENGTH(desc_set_layouts),
		.pSetLayouts = desc_set_layouts,
		);

	VkComputePipelineCreateInfo compute_pipeline_info[] = {
		{
			.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
			.stage = SHADER_STAGE(QVK_MOD_INSTANCE_GEOMETRY_COMP, VK_SHADER_STAGE_COMPUTE_BIT),
			.layout = pipeline_layout_instance_geometry
		},
		{
			.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
			.stage = SHADER_STAGE(QVK_MOD_ANIMATE_MATERIALS_COMP, VK_SHADER_STAGE_COMPUTE_BIT),
			.layout = pipeline_layout_instance_geometry
		},
		{
			.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
			.stage = SHADER_STAGE(QVK_MOD_SHARC_RESOLVE_COMP, VK_SHADER_STAGE_COMPUTE_BIT),
			.layout = pipeline_layout_instance_geometry
		},
		{
			.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
			.stage = SHADER_STAGE(QVK_MOD_BLOOD_MOVE_COMP, VK_SHADER_STAGE_COMPUTE_BIT),
			.layout = pipeline_layout_instance_geometry
		},
		{
			.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
			.stage = SHADER_STAGE(QVK_MOD_CAUSTIC_RESOLVE_COMP, VK_SHADER_STAGE_COMPUTE_BIT),
			.layout = pipeline_layout_instance_geometry
		},
	};

	VkPipeline pipelines[5];
	_VK(vkCreateComputePipelines(qvk.device, 0, LENGTH(compute_pipeline_info), compute_pipeline_info, 0, pipelines));

	pipeline_instance_geometry = pipelines[0];
	pipeline_animate_materials = pipelines[1];
	pipeline_sharc_resolve = pipelines[2];
	pipeline_blood_move = pipelines[3];
	pipeline_caustic_resolve = pipelines[4];

	return VK_SUCCESS;
}

VkResult
vkpt_vertex_buffer_destroy_pipelines()
{
	assert(pipeline_instance_geometry);
	assert(pipeline_animate_materials);
	assert(pipeline_layout_instance_geometry);

	vkDestroyPipeline(qvk.device, pipeline_instance_geometry, NULL);
	vkDestroyPipeline(qvk.device, pipeline_animate_materials, NULL);
	vkDestroyPipeline(qvk.device, pipeline_sharc_resolve, NULL);
	vkDestroyPipeline(qvk.device, pipeline_blood_move, NULL);
	vkDestroyPipeline(qvk.device, pipeline_caustic_resolve, NULL);
	vkDestroyPipelineLayout(qvk.device, pipeline_layout_instance_geometry, NULL);

	pipeline_instance_geometry = VK_NULL_HANDLE;
	pipeline_animate_materials = VK_NULL_HANDLE;
	pipeline_sharc_resolve = VK_NULL_HANDLE;
	pipeline_blood_move = VK_NULL_HANDLE;
	pipeline_caustic_resolve = VK_NULL_HANDLE;
	pipeline_layout_instance_geometry = VK_NULL_HANDLE;

	return VK_SUCCESS;
}

VkResult
vkpt_instance_geometry(VkCommandBuffer cmd_buf, uint32_t num_instances, bool update_world_animations)
{
	VkDescriptorSet desc_sets[] = {
		qvk.desc_set_ubo,
		qvk.desc_set_vertex_buffer
	};
	vkCmdBindPipeline(cmd_buf, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_instance_geometry);
	vkCmdBindDescriptorSets(cmd_buf, VK_PIPELINE_BIND_POINT_COMPUTE,
		pipeline_layout_instance_geometry, 0, LENGTH(desc_sets), desc_sets, 0, 0);

	vkCmdDispatch(cmd_buf, num_instances, 1, 1);

	if (update_world_animations)
	{
		vkCmdBindPipeline(cmd_buf, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_animate_materials);

		const bsp_mesh_t* wm = &vkpt_refdef.bsp_mesh_world;
		uint32_t num_static_primitives = 0;
		if (wm->geom_opaque.prim_counts)      num_static_primitives += wm->geom_opaque.prim_counts[0];
		if (wm->geom_transparent.prim_counts) num_static_primitives += wm->geom_transparent.prim_counts[0];
		if (wm->geom_masked.prim_counts)      num_static_primitives += wm->geom_masked.prim_counts[0];

		if (num_static_primitives != 0)
		{
			uint num_groups = (num_static_primitives + 255) / 256;
			vkCmdDispatch(cmd_buf, num_groups, 1, 1);
		}
	}

	VkBufferMemoryBarrier barrier = {
		.sType               = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
		.srcAccessMask       = VK_ACCESS_SHADER_WRITE_BIT,
		.dstAccessMask       = VK_ACCESS_SHADER_READ_BIT,
		.buffer              = qvk.buf_primitive_instanced.buffer,
		.size                = qvk.buf_primitive_instanced.size,
		.srcQueueFamilyIndex = qvk.queue_idx_graphics,
		.dstQueueFamilyIndex = qvk.queue_idx_graphics
	};

	vkCmdPipelineBarrier(
		cmd_buf,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		0,
		0, NULL,
		1, &barrier,
		0, NULL);

	return VK_SUCCESS;
}

// blood.c's moved droplets, a workgroup each (blood_move.comp). The caller has the
// records copied and visible, and puts the barrier after it.
void
vkpt_blood_move_dispatch(VkCommandBuffer cmd_buf, uint32_t num_moves)
{
	if (!num_moves)
		return;

	VkDescriptorSet desc_sets[] = {
		qvk.desc_set_ubo,
		qvk.desc_set_vertex_buffer
	};
	vkCmdBindPipeline(cmd_buf, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_blood_move);
	vkCmdBindDescriptorSets(cmd_buf, VK_PIPELINE_BIND_POINT_COMPUTE,
		pipeline_layout_instance_geometry, 0, LENGTH(desc_sets), desc_sets, 0, 0);

	vkCmdDispatch(cmd_buf, num_moves, 1, 1);
}

/* Radiance cache (pt_sharc, shader/sharc.h): zero every entry. Needed before the
   first use, on a map change (the old map's keys would light the new one) and when
   the cache is switched back on (its entries are from whenever it was last on). */
void
vkpt_sharc_clear(VkCommandBuffer cmd_buf)
{
	vkCmdFillBuffer(cmd_buf, qvk.buf_sharc_keys.buffer, 0, VK_WHOLE_SIZE, 0);
	vkCmdFillBuffer(cmd_buf, qvk.buf_sharc_accum.buffer, 0, VK_WHOLE_SIZE, 0);
	vkCmdFillBuffer(cmd_buf, qvk.buf_sharc_resolved.buffer, 0, VK_WHOLE_SIZE, 0);

	VkMemoryBarrier barrier = {
		.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
		.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
	};

	// ALL_COMMANDS like BUFFER_BARRIER: the ray tracing stage bit is invalid on ray query devices
	vkCmdPipelineBarrier(cmd_buf,
		VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
		VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
		0, 1, &barrier, 0, NULL, 0, NULL);
}

// Folds this frame's cache samples into the resolved entries - see sharc_resolve.comp.
void
vkpt_sharc_resolve(VkCommandBuffer cmd_buf)
{
	VkDescriptorSet desc_sets[] = {
		qvk.desc_set_ubo,
		qvk.desc_set_vertex_buffer
	};
	vkCmdBindPipeline(cmd_buf, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_sharc_resolve);
	vkCmdBindDescriptorSets(cmd_buf, VK_PIPELINE_BIND_POINT_COMPUTE,
		pipeline_layout_instance_geometry, 0, LENGTH(desc_sets), desc_sets, 0, 0);

	vkCmdDispatch(cmd_buf, SHARC_CAPACITY / 256, 1, 1);
}

/* Photon-traced caustics' grid (pt_caustics 2, shader/caustics.h): zero every cell.
   First use, a new map, or back on after being off - the same reasons as SHaRC's. */
void
vkpt_caustics_clear(VkCommandBuffer cmd_buf)
{
	vkCmdFillBuffer(cmd_buf, qvk.buf_caustic_keys.buffer, 0, VK_WHOLE_SIZE, 0);
	vkCmdFillBuffer(cmd_buf, qvk.buf_caustic_accum.buffer, 0, VK_WHOLE_SIZE, 0);
	vkCmdFillBuffer(cmd_buf, qvk.buf_caustic_resolved.buffer, 0, VK_WHOLE_SIZE, 0);

	VkMemoryBarrier barrier = {
		.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
		.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
	};

	vkCmdPipelineBarrier(cmd_buf,
		VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
		VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
		0, 1, &barrier, 0, NULL, 0, NULL);
}

// Folds this frame's photons into each cell's running mean - see caustic_resolve.comp.
void
vkpt_caustics_resolve(VkCommandBuffer cmd_buf)
{
	VkDescriptorSet desc_sets[] = {
		qvk.desc_set_ubo,
		qvk.desc_set_vertex_buffer
	};
	vkCmdBindPipeline(cmd_buf, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_caustic_resolve);
	vkCmdBindDescriptorSets(cmd_buf, VK_PIPELINE_BIND_POINT_COMPUTE,
		pipeline_layout_instance_geometry, 0, LENGTH(desc_sets), desc_sets, 0, 0);

	vkCmdDispatch(cmd_buf, CAUSTIC_CAPACITY / 256, 1, 1);
}

/*
=================
model_vbo_index

r_models has MAX_RMODELS slots and model_vertex_data had MAX_MODELS - a
quarter as many since MAX_RMODELS grew for Doom 3 (11-28: its doors, bodies
and heads were the ones past 512, not drawn). They now match; the bound
stays. Before it, nothing enforced the difference here:
both accessors below indexed model_vertex_data with (model - r_models), which
for a model in the upper half is a READ PAST THE END of the array, and the
garbage it returns is then handed to the GPU as a descriptor index.

vkpt_vertex_buffer_upload_models() walked only the lower part too, so a
model up there had no vertex buffer at all and genuinely could not be drawn. -1
says exactly that, and the caller turns it into "not drawn, and here is which
model" - which is what the old code should have done instead of reading out of
bounds and hoping.
=================
*/
static int model_vbo_index(const model_t* model)
{
	ptrdiff_t index;

	if (!model)
		return -1;

	index = model - r_models;
	if (index < 0 || index >= MAX_RMODELS)
		return -1;

	return (int)index;
}

bool vkpt_model_is_static(const model_t* model)
{
	int index = model_vbo_index(model);

	if (index < 0)
		return false;

	return model_vertex_data[index].is_static;
}

const model_vbo_t* vkpt_get_model_vbo(const model_t* model)
{
	int model_index = model_vbo_index(model);

	if (model_index < 0)
		return NULL;
	
	return &model_vertex_data[model_index];
}

// vim: shiftwidth=4 noexpandtab tabstop=4 cindent
