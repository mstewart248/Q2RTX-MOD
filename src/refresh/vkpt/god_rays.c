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

#include "shared/shared.h"
#include "vkpt.h"
#include "vk_util.h"
#include "system/system.h"
#include "shader/froxel_shared.h"

// The froxel grid's size: what its volumes were last MADE with, which is what the
// dispatches, the UBO (froxel_grid_x/y/z) and the D3D12 backend all read through
// FROXEL_GRID_X/Y/Z. The settings (pt_fog_froxel_grid, pt_fog_froxel_slices) only
// reach it through froxel_wanted_grid, at the moment the volumes are (re)made.
int vkpt_froxel_grid[3] = { FROXEL_GRID_DEFAULT_X, FROXEL_GRID_DEFAULT_Y, FROXEL_GRID_DEFAULT_Z };

static cvar_t *cvar_pt_fog_froxel_grid;
static cvar_t *cvar_pt_fog_froxel_slices;

static const uint32_t THREAD_GROUP_SIZE = 16;
static const uint32_t FILTER_THREAD_GROUP_SIZE = 16;

/*
===============================================================================

THE FROXEL VOLUMES live here rather than in a subsystem of their own, because
the grid IS this pass's cheap implementation: it needs the same shadow map and
the same TLAS binding, and god_rays_filter.comp is what consumes the result.
Giving it a parallel descriptor set, pool and pipeline layout would duplicate
all of that for nothing.

Two SCATTER volumes, ping-ponged by frame index. Frame i writes volume[i] and
SAMPLES volume[1-i] as its history, so the temporal blend needs no copy at all -
which is the whole reason there are two rather than a volume plus a copy step.
MAX_FRAMES_IN_FLIGHT is 2, so the parity works out exactly.

One INTEGRATED volume: it is written and consumed inside a single frame and is
never read across one, so it does not need doubling.

The volumes are view-frustum aligned and a fixed cell count, so unlike almost
everything else in this renderer they do NOT depend on the render resolution and
survive a vid_restart untouched.

===============================================================================
*/
typedef struct {
	VkImage image;
	VkImageView view;
	VkDeviceMemory memory;
} froxel_volume_t;

struct
{
	VkPipeline pipelines[7];
	VkPipelineLayout pipeline_layout;
	VkDescriptorSetLayout descriptor_set_layout;

	VkDescriptorPool descriptor_pool;
	// one per frame in flight: the TLAS handle is double-buffered, so the set
	// that names it has to be too. The froxel ping-pong rides the same index.
	VkDescriptorSet descriptor_set[MAX_FRAMES_IN_FLIGHT];

	VkImageView shadow_image_view;
	VkSampler shadow_sampler;

	froxel_volume_t froxel_scatter[MAX_FRAMES_IN_FLIGHT];
	/* PER FRAME IN FLIGHT, and it was a SINGLE volume until 2026-09-12.

	   The integrate pass WRITES this and god_rays_filter READS it, every frame,
	   whatever pt_fog_froxel_history is set to. The barriers inside
	   vkpt_record_froxel_command_buffer order those two correctly WITHIN a frame
	   - which is why synchronization validation is clean - but they say nothing
	   across frames, and MAX_FRAMES_IN_FLIGHT is 2. With one shared volume,
	   frame N+1's integrate pass could overwrite it while frame N's filter was
	   still sampling it, so the filter read a half-integrated volume and the
	   grid's whole contribution vanished for that frame.

	   That matches the measured fault exactly: GRID ONLY (the per-pixel march
	   never touches this volume and measured flat at 1.1% in the same run),
	   survives pt_fog_froxel_history 0, intermittent, and an all-or-nothing loss
	   rather than a dimming. froxel_scatter was already per-frame and
	   froxel_reservoir already [2]; this one was the odd one out. */
	froxel_volume_t froxel_integrated[MAX_FRAMES_IN_FLIGHT];

	/* THE RESERVOIR PAIR - ReSTIR's working set, and there have to be two.

	   froxel_reservoir.comp writes [0]; froxel_spatial.comp reads every
	   neighbour out of [0] while writing its own answer to [1]; the scatter pass
	   then reads [1]. Doing the middle step in place is a data race whose result
	   depends on dispatch order - some of a cell's neighbours would already have
	   been overwritten with THEIR combined value, so the reuse would compound
	   across the grid in whatever order the hardware happened to schedule.

	   Unlike the scatter pair these are NOT ping-ponged by frame: nothing here
	   crosses a frame boundary, so both are written and consumed inside one. */
	froxel_volume_t froxel_reservoir[2];

	/* pt_fog_froxel_sky_history: the sky (and grid-sun) part of each scatter cell, on
	   its own ping-pong like froxel_scatter. Binding 8 is this frame's, 9 the previous
	   frame's, sampled with the same reprojection as the main history so that
	   total - sky stays the local-light part. */
	froxel_volume_t froxel_sky[MAX_FRAMES_IN_FLIGHT];

	/* pt_fog_sky_exposure: the world-space sky-exposure volume (R32UI packed,
	   SKY_EXPOSURE_DIM_*; layout in sky_exposure_bake.comp), created with the
	   froxel volumes - binding 10 - and the bake's solid mask, one bit per voxel,
	   binding 11. The mask is host-visible and written at map load, so it is
	   created at init, independent of the grid. */
	froxel_volume_t sky_exposure;
	BufferResource_t sky_exposure_mask;

	VkSampler froxel_sampler;
	bool froxel_initialized;

	cvar_t* intensity;
	cvar_t* eccentricity;
	cvar_t* enable;
} god_rays;

// read by profiler.c to decide whether to show the fog rows; defined by main.c's
// UBO cvar list
extern cvar_t* cvar_pt_fog_froxel;

// Gates the two extra dispatches on the C side. The shaders read the same cvar
// out of the UBO; this copy exists so the passes can be skipped entirely rather
// than dispatched to do nothing.
static cvar_t* cvar_pt_fog_restir = NULL;

// UBO cvars (global_ubo.h), registered in main.c
extern cvar_t* cvar_pt_fog_sky_exposure;
extern cvar_t* cvar_pt_fog_sky_exposure_rays;

// voxels baked per frame; the bake is spread over frames so loading a map does
// not cost one long GPU stall
static cvar_t* cvar_pt_fog_sky_exposure_bake = NULL;
// pt_fog_sky_exposure_log: print "sky exposure: baked ..." per finished bake
static cvar_t* cvar_pt_fog_sky_exposure_log = NULL;

/* THE SKY-EXPOSURE BAKE'S STATE. See sky_exposure_bake.comp for what it computes.

   begin_map sets the grid up and restarts the bake; each frame's froxel shading
   pass bakes the next `pt_fog_sky_exposure_bake` voxels; prepare_ubo tells the
   shaders the volume may be read only once the last batch was recorded more than
   MAX_FRAMES_IN_FLIGHT frames ago, so no frame reads it while the GPU may still
   be writing it - on either queue. */
static struct {
	bool     have_map;
	vec3_t   origin;
	float    voxel;
	int      dims[3];
	uint32_t total;       // voxels in the used box
	uint32_t next;        // first voxel the next batch bakes
	int      rays;        // pt_fog_sky_exposure_rays this bake was started with
	uint32_t frame;       // prepare_ubo calls, i.e. frames
	uint32_t done_frame;  // frame the last batch was recorded in
	uint32_t start_frame; // frame the first batch was recorded in
	bool     started;
	bool     reported;
	bool     wanted;      // pt_fog_sky_exposure as resolved for this frame's sky
	bool     readable;    // a bake of this map has finished: read it while another runs
	// THE ARCHITECTURE SETTLES: the marked Doom 3 models as last seen, whether
	// they have moved since the last bake, and for how many frames they have
	// stood still since
	uint32_t arch_signature;
	bool     arch_moved;
	int      arch_still;
	bool     arch_rebake; // this bake is for them (its report says so)
} sky_exposure;

enum {
	GOD_RAYS_PIPELINE_TRACE = 0,
	GOD_RAYS_PIPELINE_FILTER,
	GOD_RAYS_PIPELINE_FROXEL_SCATTER,
	GOD_RAYS_PIPELINE_FROXEL_INTEGRATE,
	GOD_RAYS_PIPELINE_FROXEL_RESERVOIR,
	GOD_RAYS_PIPELINE_FROXEL_SPATIAL,
	GOD_RAYS_PIPELINE_SKY_EXPOSURE_BAKE,
};

// Smallest voxel edge, so a small map does not get a needlessly fine grid.
#define SKY_EXPOSURE_MIN_VOXEL 8.f

static void create_froxel_volumes(bool grid_only);
static void destroy_froxel_volumes(bool grid_only);

static void create_image_views(void);
static void create_pipeline_layout(void);
static void create_pipelines(void);
static void create_descriptor_set(void);
static void update_descriptor_set(void);

extern cvar_t *physical_sky_space;

/* The cvars the frame's CPU half reads (vkpt_god_rays_prepare_ubo,
   vkpt_god_rays_enabled, vkpt_froxel_ensure). Also called from
   vkpt_init_frontend: the D3D12 renderer runs that half without
   vkpt_initialize_god_rays, and a cold vid_rtx 3 start read gr_intensity
   through a NULL pointer. vkpt_initialize_god_rays calls it again, after the
   memset that clears god_rays' copies. */
void vkpt_god_rays_init_cvars(void)
{
	// On by default. This said "0" long after the UBO_CVAR_DO default became 1.0;
	// the UBO list registers first in vkpt_init_frontend, so 1 was always the real
	// default and this "0" never took effect. Matched 2026-11-20.
	cvar_pt_fog_froxel = Cvar_Get("pt_fog_froxel", "1", CVAR_ARCHIVE);

	// Must match the UBO_CVAR_DO default in global_ubo.h - the shaders read that
	// copy, this one only decides whether to dispatch the two extra passes.
	cvar_pt_fog_restir = Cvar_Get("pt_fog_restir", "1", CVAR_ARCHIVE);

	god_rays.intensity = Cvar_Get("gr_intensity", "2.0", 0);
	god_rays.eccentricity = Cvar_Get("gr_eccentricity", "0.75", 0);
	god_rays.enable = Cvar_Get("gr_enable", "1", 0);

	cvar_pt_fog_sky_exposure_bake = Cvar_Get("pt_fog_sky_exposure_bake", "16384", 0);
	// 1 = report each finished bake in the console (Matt, 2026-12-18: the Doom 3
	// architecture rebakes printed one line each, over and over in a cinematic)
	cvar_pt_fog_sky_exposure_log = Cvar_Get("pt_fog_sky_exposure_log", "0", 0);

	/* THE FROXEL GRID'S SIZE (fog menu "fog grid detail" / "fog grid depth"). Live:
	   vkpt_froxel_ensure remakes the volumes the next frame. See froxel_shared.h
	   for which axis does what - in short, the slices are the NOISE axis (more
	   independent samples along every view ray) and the grid is the DETAIL axis
	   (smaller cells: tighter glow round a fixture, sharper shaft edges, finer
	   but not less noise). Cost and VRAM scale with the cell count. */
	cvar_pt_fog_froxel_grid = Cvar_Get("pt_fog_froxel_grid", "1", CVAR_ARCHIVE);
	cvar_pt_fog_froxel_slices = Cvar_Get("pt_fog_froxel_slices", va("%d", FROXEL_GRID_DEFAULT_Z), CVAR_ARCHIVE);
}

// The size pt_fog_froxel_grid (x and y, scaling the defaults) and
// pt_fog_froxel_slices (z) ask for, clamped to what froxel_shared.h allows.
static void froxel_wanted_grid(int out[3])
{
	float s = cvar_pt_fog_froxel_grid ? cvar_pt_fog_froxel_grid->value : 1.f;
	if (!(s >= FROXEL_GRID_MIN_SCALE))   // also catches NaN
		s = FROXEL_GRID_MIN_SCALE;
	if (s > FROXEL_GRID_MAX_SCALE)
		s = FROXEL_GRID_MAX_SCALE;

	int z = cvar_pt_fog_froxel_slices ? cvar_pt_fog_froxel_slices->integer : FROXEL_GRID_DEFAULT_Z;
	if (z < FROXEL_GRID_MIN_Z)
		z = FROXEL_GRID_MIN_Z;
	if (z > FROXEL_GRID_MAX_Z)
		z = FROXEL_GRID_MAX_Z;

	out[0] = (int)(FROXEL_GRID_DEFAULT_X * s + 0.5f);
	out[1] = (int)(FROXEL_GRID_DEFAULT_Y * s + 0.5f);
	out[2] = z;
}

VkResult vkpt_initialize_god_rays(void)
{
	memset(&god_rays, 0, sizeof(god_rays));

	VkPhysicalDeviceProperties properties;
	vkGetPhysicalDeviceProperties(qvk.physical_device, &properties);

	vkpt_god_rays_init_cvars();

	// 250 KB, host-visible: begin_map writes the solid mask straight into it.
	// A renderer restart re-registers the map, which refills it.
	memset(&sky_exposure, 0, sizeof(sky_exposure));
	_VK(buffer_create(&god_rays.sky_exposure_mask, SKY_EXPOSURE_MASK_WORDS * sizeof(uint32_t),
		VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT));

	// Created once here rather than in create_image_views(), which runs on every
	// swapchain recreate and leaked a sampler each time.
	VkSamplerReductionModeCreateInfo redutcion_create_info = {
		.sType = VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO,
		.reductionMode = VK_SAMPLER_REDUCTION_MODE_MIN
	};

	const VkSamplerCreateInfo sampler_create_info = {
		.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
		.pNext = &redutcion_create_info,
		.magFilter = VK_FILTER_LINEAR,
		.minFilter = VK_FILTER_LINEAR,
		.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
		.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
		.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
		.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
		.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE
	};

	_VK(vkCreateSampler(qvk.device, &sampler_create_info, NULL, &god_rays.shadow_sampler));

	return VK_SUCCESS;
}

VkResult vkpt_destroy_god_rays(void)
{
	destroy_froxel_volumes(false);

	buffer_destroy(&god_rays.sky_exposure_mask);
	sky_exposure.have_map = false;

	vkDestroySampler(qvk.device, god_rays.shadow_sampler, NULL);
	vkDestroyDescriptorPool(qvk.device, god_rays.descriptor_pool, NULL);

	return VK_SUCCESS;
}

VkResult vkpt_god_rays_create_pipelines(void)
{
	create_pipeline_layout();
	create_pipelines();
	create_descriptor_set();

	// The froxel volumes are NOT created here.  They used to be, and that cost
	// every player ~21 MB of VRAM whether or not any fog was being rendered -
	// including with cl_fog 0 and pt_fog_froxel 0, which is why toggling cl_fog
	// appeared to change nothing.  On a card already tight with DLSS frame
	// generation that was enough to run out.  They are allocated on the first
	// frame the grid is actually wanted instead; see vkpt_froxel_ensure().

	// this is a noop outside a shader reload
	update_descriptor_set();

	return VK_SUCCESS;
}

VkResult vkpt_god_rays_destroy_pipelines(void)
{
	for (size_t i = 0; i < LENGTH(god_rays.pipelines); i++) {
		if (god_rays.pipelines[i]) {
			vkDestroyPipeline(qvk.device, god_rays.pipelines[i], NULL);
			god_rays.pipelines[i] = NULL;
		}
	}

	if (god_rays.pipeline_layout) {
		vkDestroyPipelineLayout(qvk.device, god_rays.pipeline_layout, NULL);
		god_rays.pipeline_layout = NULL;
	}
	
	if (god_rays.descriptor_set_layout) {
		vkDestroyDescriptorSetLayout(qvk.device, god_rays.descriptor_set_layout, NULL);
		god_rays.descriptor_set_layout = NULL;
	}

	// create_descriptor_set() allocates a fresh pool on every RELOAD_SHADER
	// init, so without this the old one leaked on each shader reload and each
	// renderer restart - and this pass gets several of those, see the spurious
	// re-init noted in the vsync work. Safe here: vkpt_destroy_all() idles the
	// device before calling us. NULLed so the destroy in vkpt_destroy_god_rays
	// (the DEFAULT group, which also runs on full shutdown) is a no-op.
	if (god_rays.descriptor_pool) {
		vkDestroyDescriptorPool(qvk.device, god_rays.descriptor_pool, NULL);
		god_rays.descriptor_pool = NULL;
		memset(god_rays.descriptor_set, 0, sizeof(god_rays.descriptor_set));
	}

	return VK_SUCCESS;
}

VkResult
vkpt_god_rays_update_images(void)
{
	create_image_views();
	update_descriptor_set();
	return VK_SUCCESS;
}

VkResult
vkpt_god_rays_noop(void)
{
	return VK_SUCCESS;
}

/* THE ACCESS MASKS MUST NAME READS, AND THE OLD ONES NAMED ONLY WRITES.
   IMAGE_BARRIER already passes ALL_COMMANDS for both STAGE masks, so the
   EXECUTION dependency was never the problem - the god-rays dispatch genuinely
   could not start before the primary-ray pass finished. What was missing is the
   MEMORY dependency: srcAccessMask SHADER_WRITE makes the previous pass's
   writes AVAILABLE, but a dstAccessMask of SHADER_WRITE only makes them
   visible to later WRITES. Every image this macro guards is then READ by the
   next shader, and those reads were never covered - so they may be served from
   a stale per-SM cache.

   All three are read downstream:
     PT_GODRAYS_THROUGHPUT_DIST          read by god_rays.comp
     ASVGF_COLOR (GODRAYS_INTERMEDIATE)  written here, read by the filter
     PT_TRANSPARENT                      read and written by the filter

   The first is why this is a WHOLE-FOG fault and not a per-light or sky-only
   one: .w is the march DISTANCE and .xyz the throughput, so both bound every
   term - sun, sky, placed, emissive and model lights alike. A stale read of a
   short distance removes all of it at once, which is exactly 'the whole fog
   system fades in and out'. Being a cache-visibility race it is also
   intermittent, sensitive to WHERE you stand (occupancy and cache residency
   follow the scene), and only CORRELATED with low framerates, not caused by
   them.

   The froxel passes below already do this correctly with a VkMemoryBarrier
   (SHADER_WRITE -> SHADER_READ). This macro is the ORIGINAL god-rays code and
   predates them, which is why the fault is as old as the fog itself.

   READ is named on BOTH sides: dst so the next shader's reads see the writes,
   src so a pass that WRITES an image an earlier pass READ is ordered too
   (write-after-read). */
#define BARRIER_COMPUTE(cmd_buf, img) \
	do { \
		VkImageSubresourceRange subresource_range = { \
			.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT, \
			.baseMipLevel   = 0, \
			.levelCount     = 1, \
			.baseArrayLayer = 0, \
			.layerCount     = 1 \
		}; \
		IMAGE_BARRIER(cmd_buf, \
				.image            = img, \
				.subresourceRange = subresource_range, \
				.srcAccessMask    = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT, \
				.dstAccessMask    = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, \
				.oldLayout        = VK_IMAGE_LAYOUT_GENERAL, \
				.newLayout        = VK_IMAGE_LAYOUT_GENERAL, \
		); \
	} while(0)

/* Writes this frame's TLAS into god_rays.descriptor_set[current frame]. Must run
   after vkpt_pt_create_toplevel and before anything binds that set this frame:
   the god rays march, the froxel passes (possibly on the compute queue) and the
   filter. */
void vkpt_god_rays_update_tlas_descriptor(void)
{
	// Point this frame's set at this frame's TLAS. Writing set[idx] here is safe
	// because the frame fence guarantees the previous use of THAT set has
	// completed - the sets are per frame in flight for exactly this reason.
	{
		// the classic TLAS's handle or (pt_ptlas) the partitioned one's address
		vkpt_tlas_write_t tlas_write;
		const void *tlas_next = vkpt_pt_geometry_tlas_write(qvk.current_frame_index, &tlas_write);
		const VkAccelerationStructureKHR tlas = tlas_write.handle;

		/* TEMPORARY, pt_fog_log 1. The `if` below is the never-excluded
		   candidate for the fog fade: on a frame where the handle is null the
		   descriptor SILENTLY KEEPS whatever TLAS was written the last time
		   this frame index was used, and the fog's ray queries then trace a
		   stale structure. getSkyVisibility is measured to return ~0 across the
		   whole grid on collapsed frames, which is exactly what a wrong TLAS
		   would do - it kills the sky term and every light's shadow test at
		   once. Print the handle per frame and correlate. */
		if (Cvar_Get("pt_fog_log", "0", 0)->integer)
			if (Cvar_Get("pt_fog_log", "0", 0)->integer == 1)
			Com_Printf("FOGTLAS idx=%d handle=%llu null=%d\n",
				qvk.current_frame_index, (unsigned long long)(uintptr_t)tlas,
				tlas == VK_NULL_HANDLE);

		/* ALWAYS WRITE THE DESCRIPTOR. THE "ONLY WHEN THE HANDLE CHANGES" GUARD
		   THAT USED TO BE HERE CAUSED TWO GPU CRASHES (2026-09-15).

		   The guard was `static VkAccelerationStructureKHR last_written[]` plus
		   `if (last_written[idx] != tlas)`, on the reasoning that FOGTLAS logging
		   showed the handle stable for 1460 frames, so the write was redundant.
		   The handle IS stable - while you stay on one map.

		   A VULKAN HANDLE IS NOT AN IDENTITY. `build_tlas` (path_tracer.c) calls
		   `destroy_accel_struct(as)` and then `qvkCreateAccelerationStructureKHR`
		   every time the instance count stops matching, which on a map change is
		   guaranteed. Destroying an object and immediately creating another of
		   the same type very often returns THE SAME HANDLE VALUE - the driver is
		   free to recycle it, and does. When that happened the guard compared
		   equal, skipped the update, and left this descriptor set pointing at the
		   acceleration structure that had just been freed. The fog's ray queries
		   then traversed freed memory.

		   That is the third of the three categories named in the note on
		   vkpt_report_device_lost - "descriptors that point at freed memory" -
		   and it is the one robustBufferAccess cannot help with. Both device-lost
		   records we have land in the froxel fog path IMMEDIATELY after a map
		   change (fogtmp/crash_20260915_0818.log, base1->base2;
		   fogtmp/crash2_baseq2_1047.log, 35 log lines after "loading xswamp"),
		   with IP_FAULT plus a wild READ_INVALID. This pass is the only consumer
		   of this descriptor set that traces anything.

		   Writing every frame is safe for exactly the reason given just above:
		   the sets are per frame in flight and the frame fence guarantees the
		   previous use of set[idx] has completed. It costs one
		   vkUpdateDescriptorSets per frame, which is nothing next to the pass it
		   sets up - and unlike the guard it cannot go stale, because it does not
		   try to infer identity from a handle value at all.

		   If a cheap guard is ever wanted back, compare something that actually
		   identifies the structure - a generation counter bumped by build_tlas
		   when it recreates - never the handle.

		   ONCE PER FRAME, RIGHT AFTER THE TLAS BUILD, AND THAT IS LOAD-BEARING.
		   Updating a descriptor set that is bound in a recording or pending
		   command buffer invalidates that command buffer (no UPDATE_AFTER_BIND).
		   This used to be done while recording god rays pass 0, which was the
		   first bind of the set in the frame - until pt_async_compute recorded
		   AND SUBMITTED the froxel passes, which bind this set and trace this
		   TLAS, before pass 0 was recorded. The fog then traced the previous
		   TLAS, and after a map change that one is freed: device lost at the
		   first level load (2026-09-27). Called from main.c right after
		   vkpt_pt_create_toplevel, it precedes every bind on every queue. */
		if (tlas_next)
		{
			VkWriteDescriptorSet as_write = {
				.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
				.pNext = tlas_next,
				.dstSet = god_rays.descriptor_set[qvk.current_frame_index],
				.dstBinding = 1,
				.descriptorCount = 1,
				.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR
			};
			vkUpdateDescriptorSets(qvk.device, 1, &as_write, 0, NULL);
		}
	}

}

void vkpt_record_god_rays_trace_command_buffer(VkCommandBuffer command_buffer, int pass, bool full_res)
{
	BARRIER_COMPUTE(command_buffer, qvk.images[VKPT_IMG_PT_GODRAYS_THROUGHPUT_DIST]);
	BARRIER_COMPUTE(command_buffer, qvk.images[VKPT_IMG_ASVGF_COLOR]);

	vkCmdBindPipeline(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE, god_rays.pipelines[0]);

	VkDescriptorSet desc_sets[] = {
		god_rays.descriptor_set[qvk.current_frame_index],
		qvk.desc_set_vertex_buffer,
		qvk.desc_set_ubo,
		qvk_get_current_desc_set_textures(),
	};

	vkCmdBindDescriptorSets(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE, god_rays.pipeline_layout, 0, LENGTH(desc_sets),
		desc_sets, 0, NULL);

	vkCmdPushConstants(command_buffer, god_rays.pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(int), &pass);

	// One thread per 2x2 block normally. In photo mode (full_res, the shader's
	// fog_accum_march) every pixel marches its own ray, so cover all of them.
	uint32_t group_size = full_res ? THREAD_GROUP_SIZE : THREAD_GROUP_SIZE * 2;
	uint32_t group_num_x = (qvk.gpu_slice_width + (group_size - 1)) / group_size;
	uint32_t group_num_y = (qvk.extent_render.height + (group_size - 1)) / group_size;

	vkCmdDispatch(command_buffer, group_num_x, group_num_y, 1);

	BARRIER_COMPUTE(command_buffer, qvk.images[VKPT_IMG_PT_GODRAYS_THROUGHPUT_DIST]);
	BARRIER_COMPUTE(command_buffer, qvk.images[VKPT_IMG_ASVGF_COLOR]);
}

/*
=================
vkpt_record_froxel_command_buffer

The two grid passes.  Runs BEFORE the god rays trace, because
god_rays_filter.comp reads the integrated volume this produces.

Barriers: the scatter pass writes volume[current] and reads volume[other], and
the integrate pass reads what scatter just wrote, so there is one full
shader-write to shader-read barrier between them.  The read of the OTHER volume
needs no barrier of its own - the frame fence already separates this frame from
the one that wrote it, which is the same argument that makes the per-frame
descriptor sets safe.
=================
*/
/* HOW MANY TIMES THE SCATTER/INTEGRATE DISPATCHES HAVE BEEN RECORDED.

   Incremented on the CPU, next to the vkCmdDispatch calls, and printed as a
   delta beside the GPU counters in FOGGRID. It exists to settle a question no
   GPU-side probe can answer about itself: whether a frame with no counter
   movement is a frame where the pass DID NOT RUN, or one where it ran and its
   writes did not reach the readback.

   Worth having because the captured runs (fogtmp/run1-3.log) show the whole
   ReadbackBuffer frozen - the FOGCELL frame tag reads 706 on all 732 logged
   frames, with every float bit-identical - while FOGLOG shows the gate open
   (enable=1 mode=3) and the camera stationary the entire time. Every reading
   taken by differencing counters across those frames is therefore measuring
   nothing, and this says which half of the apparatus stopped. */
uint32_t vkpt_froxel_dispatch_count = 0;

/* Both halves bind for themselves: under pt_async_compute they are recorded into
   two different command buffers on the compute queue. */
static void froxel_bind_descriptors(VkCommandBuffer command_buffer)
{
	VkDescriptorSet desc_sets[] = {
		god_rays.descriptor_set[qvk.current_frame_index],
		qvk.desc_set_vertex_buffer,
		qvk.desc_set_ubo,
		qvk_get_current_desc_set_textures(),
	};

	vkCmdBindDescriptorSets(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
		god_rays.pipeline_layout, 0, LENGTH(desc_sets), desc_sets, 0, NULL);

	int pass = 0;
	vkCmdPushConstants(command_buffer, god_rays.pipeline_layout,
		VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(int), &pass);
}

void vkpt_record_froxel_command_buffer(VkCommandBuffer command_buffer)
{
	vkpt_record_froxel_light_selection(command_buffer);
	vkpt_record_froxel_shading(command_buffer);
}

/* THE FIRST HALF: the cross-frame barrier and the ReSTIR light selection.

   Reads only the uniform buffer, the light buffer and blue noise - nothing this
   frame traces - so under pt_async_compute it starts as soon as the uniform
   buffer copy has landed and runs alongside the BVH build and primary rays.

   The cross-frame barrier stays here, at the head of the froxel work, and is
   still sufficient on the compute queue: every froxel pass of every frame is on
   that one queue, so it orders them all, exactly as it did on the graphics queue.
   The one graphics-queue reader, the god rays filter, reads froxel_integrated[i]
   of its own frame only, which the next frame does not write. */
void vkpt_record_froxel_light_selection(VkCommandBuffer command_buffer)
{
	froxel_bind_descriptors(command_buffer);

	/* ORDER THIS FRAME'S HISTORY READ AFTER THE PREVIOUS FRAME'S SCATTER WRITE.

	   The scatter pass samples TEX_FROXEL_HISTORY = froxel_scatter[(i+1) % 2],
	   which is precisely the volume the ADJACENT frame writes as
	   IMG_FROXEL_SCATTER = froxel_scatter[i]. Every barrier in this function is
	   INTRA-frame (reservoir -> spatial -> scatter -> integrate -> filter), the
	   submission carrying this pass waits on no semaphore, and the frame fence
	   only proves the frame TWO back has finished. So frame N's history read and
	   frame N-1's scatter write are unordered, and they overlap more the further
	   the CPU runs ahead.

	   That matches the evidence: everything that suppresses the fade adds
	   synchronisation or reduces CPU run-ahead (r_maxfps, the validation layer,
	   NSight's injection - the last at full GPU speed), while nothing in the
	   fog's logic touches it.

	   A pipeline barrier orders against ALL prior commands on the queue,
	   including earlier submissions, so one barrier here closes it. Costs one
	   barrier per frame - check the measured fps has not moved, because a slower
	   frame rate suppresses the fade on its own and would fake a fix.

	   pt_fog_xframe_barrier 0 disables it for A/B. */
	if (Cvar_Get("pt_fog_xframe_barrier", "1", 0)->integer)
	{
		/* BOTH DIRECTIONS. THIS USED TO BE WRITE -> READ ONLY, WHICH IS THE
		   OPPOSITE OF THE HAZARD IT WAS WRITTEN FOR.

		   The volumes alternate by frame index:

		     frame N   writes froxel_scatter[N%2],     reads [(N+1)%2] as history
		     frame N+1 writes froxel_scatter[(N+1)%2], reads [N%2]     as history

		   so frame N+1 WRITES the volume frame N is still READING. That is a
		   WRITE-AFTER-READ, and ordering it needs src = SHADER_READ,
		   dst = SHADER_WRITE. The original named src = SHADER_WRITE,
		   dst = SHADER_READ - a read-after-write - which is a real dependency
		   but not this one, and it is why turning the cvar on and off measured
		   nothing.

		   Naming all four combinations costs nothing here (one barrier per
		   frame, no cache flush implied for the WAR half) and covers RAW, WAR
		   and WAW between adjacent frames' froxel work. */
		VkMemoryBarrier xframe = {
			.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
			.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
			.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT
		};
		vkCmdPipelineBarrier(command_buffer,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
			0, 1, &xframe, 0, NULL, 0, NULL);
	}

	uint32_t group_num_x = (FROXEL_GRID_X + FROXEL_GROUP_X - 1) / FROXEL_GROUP_X;
	uint32_t group_num_y = (FROXEL_GRID_Y + FROXEL_GROUP_Y - 1) / FROXEL_GROUP_Y;

	VkMemoryBarrier mem_barrier = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
		.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_SHADER_READ_BIT
	};

	/* --- ReSTIR, when it is on: choose the light before shading it ---

	   Two dispatches, neither of which traces a ray. The first draws each cell's
	   RIS candidates; the second lets a cell borrow which light its neighbours
	   drew. Both must complete for the whole grid before the next one starts -
	   spatial reuse reads cells other threads wrote - which is what the barriers
	   between them are for, and why this could not simply be more code inside
	   the scatter pass.

	   Skipped entirely at pt_fog_restir 0, and then the scatter pass takes its
	   own candidates exactly as it always has. The volumes still exist (the
	   descriptor has to be valid) but nothing reads or writes them. */
	if (cvar_pt_fog_restir && cvar_pt_fog_restir->integer)
	{
		BEGIN_PERF_MARKER(command_buffer, PROFILER_FOG_FROXEL_RESERVOIR);

		vkCmdBindPipeline(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
			god_rays.pipelines[GOD_RAYS_PIPELINE_FROXEL_RESERVOIR]);

		// one thread per cell, like scatter - see the note there
		vkCmdDispatch(command_buffer, group_num_x, group_num_y, FROXEL_GRID_Z);

		END_PERF_MARKER(command_buffer, PROFILER_FOG_FROXEL_RESERVOIR);

		vkCmdPipelineBarrier(command_buffer,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
			0, 1, &mem_barrier, 0, NULL, 0, NULL);

		BEGIN_PERF_MARKER(command_buffer, PROFILER_FOG_FROXEL_SPATIAL);

		vkCmdBindPipeline(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
			god_rays.pipelines[GOD_RAYS_PIPELINE_FROXEL_SPATIAL]);

		// one thread per cell, like scatter - see the note there
		vkCmdDispatch(command_buffer, group_num_x, group_num_y, FROXEL_GRID_Z);

		END_PERF_MARKER(command_buffer, PROFILER_FOG_FROXEL_SPATIAL);

		vkCmdPipelineBarrier(command_buffer,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
			0, 1, &mem_barrier, 0, NULL, 0, NULL);
	}
}

/* One batch of the sky-exposure bake (pt_fog_sky_exposure). Recorded here, at the
   head of the froxel shading half, because that is the first point in the frame
   on either queue where this frame's TLAS is certain to be built. The shaders
   do not read the volume until prepare_ubo says the bake is complete, so this
   frame's scatter pass is not waiting on it; the barrier is for whatever reads
   it next on this queue. */
/* The bake's bookkeeping, for whichever renderer records it: the next batch of
   voxels, or false when none is due this frame. Taking a batch counts it as
   recorded - the D3D12 renderer restarts the bake (vkpt_sky_exposure_restart)
   when a frame it took one for is not drawn after all. */
bool vkpt_sky_exposure_next_batch(uint32_t* first, uint32_t* count)
{
	if (!sky_exposure.have_map || sky_exposure.next >= sky_exposure.total)
		return false;

	if (!sky_exposure.wanted)
		return false;

	uint32_t n = (uint32_t)max(1024, cvar_pt_fog_sky_exposure_bake->integer);
	n = min(n, sky_exposure.total - sky_exposure.next);

	*first = sky_exposure.next;
	*count = n;

	if (!sky_exposure.started)
	{
		sky_exposure.started = true;
		sky_exposure.start_frame = sky_exposure.frame;
	}

	sky_exposure.next += n;
	if (sky_exposure.next >= sky_exposure.total)
		sky_exposure.done_frame = sky_exposure.frame;

	return true;
}

static void record_sky_exposure_bake(VkCommandBuffer command_buffer)
{
	uint32_t first, count;
	if (!vkpt_sky_exposure_next_batch(&first, &count))
		return;

	vkCmdBindPipeline(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
		god_rays.pipelines[GOD_RAYS_PIPELINE_SKY_EXPOSURE_BAKE]);

	vkCmdPushConstants(command_buffer, god_rays.pipeline_layout,
		VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(uint32_t), &first);

	vkCmdDispatch(command_buffer, (count + SKY_EXPOSURE_BAKE_GROUP - 1) / SKY_EXPOSURE_BAKE_GROUP, 1, 1);

	VkMemoryBarrier mem_barrier = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
		.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT
	};
	vkCmdPipelineBarrier(command_buffer,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		0, 1, &mem_barrier, 0, NULL, 0, NULL);

	// the froxel passes after this read the push constant as pass 0
	int pass = 0;
	vkCmdPushConstants(command_buffer, god_rays.pipeline_layout,
		VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(int), &pass);
}

static void restart_sky_exposure_bake(void)
{
	sky_exposure.next = 0;
	sky_exposure.started = false;
	sky_exposure.reported = false;
	sky_exposure.rays = cvar_pt_fog_sky_exposure_rays ? (int)cvar_pt_fog_sky_exposure_rays->value : 0;
}

void vkpt_sky_exposure_restart(void)
{
	restart_sky_exposure_bake();
}

/* THE ARCHITECTURE SETTLES (pt_fog_sky_exposure_arch; Matt, 2026-12-17,
   mars_city1's hangar). The bake counts the Doom 3 models the client marks
   (entity_t.d3_sky_bake) as they stood when it ran. When they move - the
   hangar's doors opening for the shuttle and shutting behind it - it bakes
   again once they have stood still SKY_EXPOSURE_ARCH_SETTLE frames, so it bakes
   the place as it is now rather than every step of the way. The fog reads the
   old bake while the new one runs (sky_exposure.readable). (signature) is
   main.c sky_bake_signature's, every frame: 0 = none marked, or the cvar off -
   turning it on or off is a move like any other. */
#define SKY_EXPOSURE_ARCH_SETTLE    30

void vkpt_sky_exposure_architecture(uint32_t signature)
{
	if (signature != sky_exposure.arch_signature)
	{
		sky_exposure.arch_signature = signature;
		sky_exposure.arch_moved = true;
		sky_exposure.arch_still = 0;
		return;
	}
	if (!sky_exposure.arch_moved || ++sky_exposure.arch_still < SKY_EXPOSURE_ARCH_SETTLE)
		return;
	sky_exposure.arch_moved = false;
	if (sky_exposure.have_map)
	{
		restart_sky_exposure_bake();
		sky_exposure.arch_rebake = true;
	}
}

/*
=================
vkpt_sky_exposure_fit_map

Fits the sky-exposure grid to the new map and marks which voxels are solid, in
`bits` (SKY_EXPOSURE_MASK_WORDS words): Vulkan's host-visible mask through
vkpt_sky_exposure_begin_map, the D3D12 renderer's copy for its own buffer
(frontend.c's load_world). False when the map gets no grid.

THE VOXEL IS CUBIC and sized so the whole of the world's bounds fit in
SKY_EXPOSURE_DIM_*, centred on them; only that used box is baked and read. At the
default 160x160x80 a 4096-unit map gets 25.6-unit voxels.

THE SOLID MASK is a BSP point test per voxel centre, on the CPU. A centre inside
a brush, or in the void outside the hull, cannot be baked honestly: from inside a
brush every ray starts on a face, and from the void a ray can pass through a sky
brush's missing outer side and hit its sky face from behind, which reads as sky.
Those voxels are stored as invalid so the shaders' normalised lookup leaves them
out entirely - which is also what keeps the void's false sky out of rooms whose
walls are the hull. Q2's compiler fills everything outside the map as solid, so
CONTENTS_SOLID covers both.

Runs after vkpt_device_wait_idle in R_BeginRegistration_RTX, so the previous
map's bake cannot be reading the mask while it is rewritten.
=================
*/
bool vkpt_sky_exposure_fit_map(bsp_t* bsp, const aabb_t* world_aabb, uint32_t* bits)
{
	sky_exposure.have_map = false;
	sky_exposure.total = 0;
	restart_sky_exposure_bake();
	// a new map: nothing of its baked yet, and its architecture not yet seen
	sky_exposure.readable = false;
	sky_exposure.arch_signature = 0;
	sky_exposure.arch_moved = false;
	sky_exposure.arch_still = 0;
	sky_exposure.arch_rebake = false;

	if (!bsp || !bsp->nodes || !world_aabb || !bits)
		return false;

	vec3_t size;
	VectorSubtract(world_aabb->maxs, world_aabb->mins, size);
	if (size[0] <= 0.f || size[1] <= 0.f || size[2] <= 0.f)
		return false;

	const int alloc[3] = { SKY_EXPOSURE_DIM_X, SKY_EXPOSURE_DIM_Y, SKY_EXPOSURE_DIM_Z };

	float voxel = SKY_EXPOSURE_MIN_VOXEL;
	for (int a = 0; a < 3; a++)
		voxel = max(voxel, size[a] / (float)alloc[a]);

	for (int a = 0; a < 3; a++)
	{
		sky_exposure.dims[a] = (int)ceilf(size[a] / voxel);
		sky_exposure.dims[a] = max(1, min(sky_exposure.dims[a], alloc[a]));
		sky_exposure.origin[a] = world_aabb->mins[a] - 0.5f * ((float)sky_exposure.dims[a] * voxel - size[a]);
	}
	sky_exposure.voxel = voxel;
	sky_exposure.total = (uint32_t)(sky_exposure.dims[0] * sky_exposure.dims[1] * sky_exposure.dims[2]);

	memset(bits, 0, SKY_EXPOSURE_MASK_WORDS * sizeof(uint32_t));

	unsigned start_ms = Sys_Milliseconds();
	uint32_t solid = 0;
	uint32_t index = 0;
	for (int z = 0; z < sky_exposure.dims[2]; z++)
	{
		for (int y = 0; y < sky_exposure.dims[1]; y++)
		{
			for (int x = 0; x < sky_exposure.dims[0]; x++, index++)
			{
				vec3_t p = {
					sky_exposure.origin[0] + ((float)x + 0.5f) * voxel,
					sky_exposure.origin[1] + ((float)y + 0.5f) * voxel,
					sky_exposure.origin[2] + ((float)z + 0.5f) * voxel
				};

				const mleaf_t* leaf = BSP_PointLeaf(bsp->nodes, p);
				if (!leaf || (leaf->contents & CONTENTS_SOLID))
				{
					bits[index >> 5] |= 1u << (index & 31u);
					solid++;
				}
			}
		}
	}

	sky_exposure.have_map = true;

	Com_Printf("sky exposure: %dx%dx%d voxels of %.1f units, %.0f%% open (mask %u ms)\n",
		sky_exposure.dims[0], sky_exposure.dims[1], sky_exposure.dims[2], voxel,
		100.0 * (double)(sky_exposure.total - solid) / (double)sky_exposure.total,
		Sys_Milliseconds() - start_ms);
	return true;
}

/* Runs after vkpt_device_wait_idle in R_BeginRegistration_RTX, so the previous
   map's bake cannot be reading the mask while it is rewritten. */
void vkpt_sky_exposure_begin_map(bsp_t* bsp, const aabb_t* world_aabb)
{
	uint32_t* bits = god_rays.sky_exposure_mask.buffer ? buffer_map(&god_rays.sky_exposure_mask) : NULL;
	vkpt_sky_exposure_fit_map(bsp, world_aabb, bits);
	if (bits)
		buffer_unmap(&god_rays.sky_exposure_mask);
}

/* THE SECOND HALF: scatter and integrate. Scatter traces shadow rays against this
   frame's TLAS, samples this frame's shadow map and places its probes with
   PT_PRIMARY_DIST, so under pt_async_compute it waits for primary rays. */
void vkpt_record_froxel_shading(VkCommandBuffer command_buffer)
{
	vkpt_froxel_dispatch_count++;

	froxel_bind_descriptors(command_buffer);

	record_sky_exposure_bake(command_buffer);

	uint32_t group_num_x = (FROXEL_GRID_X + FROXEL_GROUP_X - 1) / FROXEL_GROUP_X;
	uint32_t group_num_y = (FROXEL_GRID_Y + FROXEL_GROUP_Y - 1) / FROXEL_GROUP_Y;

	VkMemoryBarrier mem_barrier = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
		.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_SHADER_READ_BIT
	};

	/* --- scatter: ONE THREAD PER CELL, z from the dispatch's third dimension ---

	   This was one thread per column walking all FROXEL_GRID_Z slices in a loop,
	   and under GPU load that loop stopped doing its work past the first slice:
	   pt_fog_log's FOGGRID read n=14080 (one slice, 160x88) with branch=0 in
	   every bad-state capture on mgu2m2, and the full 1802240 in the good one.
	   The other 127 slices kept stale contents, so the fog froze in screen space
	   and "stopped taking samples". The 2026-09-18 FROXEL_NO_GATE fix removed
	   one branch of that loop without explaining why it was skipped; this
	   removes the loop. Scatter, reservoir and spatial have no dependence
	   between slices, so nothing is lost - integrate, which is a real
	   front-to-back sum, keeps its column loop. */
	BEGIN_PERF_MARKER(command_buffer, PROFILER_FOG_FROXEL_SCATTER);

	vkCmdBindPipeline(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
		god_rays.pipelines[GOD_RAYS_PIPELINE_FROXEL_SCATTER]);

	vkCmdDispatch(command_buffer, group_num_x, group_num_y, FROXEL_GRID_Z);

	END_PERF_MARKER(command_buffer, PROFILER_FOG_FROXEL_SCATTER);

	// the integrate pass reads every cell the scatter pass just wrote
	vkCmdPipelineBarrier(command_buffer,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		0, 1, &mem_barrier, 0, NULL, 0, NULL);

	// --- integrate: the prefix sum along z ---
	BEGIN_PERF_MARKER(command_buffer, PROFILER_FOG_FROXEL_INTEGRATE);

	vkCmdBindPipeline(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
		god_rays.pipelines[GOD_RAYS_PIPELINE_FROXEL_INTEGRATE]);

	group_num_x = (FROXEL_GRID_X + FROXEL_INT_GROUP_X - 1) / FROXEL_INT_GROUP_X;
	group_num_y = (FROXEL_GRID_Y + FROXEL_INT_GROUP_Y - 1) / FROXEL_INT_GROUP_Y;

	vkCmdDispatch(command_buffer, group_num_x, group_num_y, 1);

	END_PERF_MARKER(command_buffer, PROFILER_FOG_FROXEL_INTEGRATE);

	// and the filter reads the integrated volume
	vkCmdPipelineBarrier(command_buffer,
		VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		0, 1, &mem_barrier, 0, NULL, 0, NULL);
}

/*
=================
vkpt_froxel_enabled

The grid only replaces the march for the MAP FOG (cl_fog 2).  The classic
campaign's sun shafts stay on god_rays.comp: they are a different effect with a
different failure mode - a shaft is a thin high-contrast feature that a 160x88
grid would visibly soften, where fog is exactly the low-frequency thing a grid
suits.
=================
*/
bool vkpt_froxel_enabled(void)
{
	if (!cvar_pt_fog_froxel || !cvar_pt_fog_froxel->integer)
		return false;

	if (!god_rays.froxel_initialized)
		return false;

	mapfog_params_t mf;
	return CL_GetMapFog(&mf) && mf.mode >= 2;
}

void vkpt_record_god_rays_filter_command_buffer(VkCommandBuffer command_buffer)
{
	BARRIER_COMPUTE(command_buffer, qvk.images[VKPT_IMG_PT_TRANSPARENT]);

	vkCmdBindPipeline(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE, god_rays.pipelines[1]);

	VkDescriptorSet desc_sets[] = {
		god_rays.descriptor_set[qvk.current_frame_index],
		qvk.desc_set_vertex_buffer,
		qvk.desc_set_ubo,
		qvk_get_current_desc_set_textures(),
	};

	vkCmdBindDescriptorSets(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE, god_rays.pipeline_layout, 0, LENGTH(desc_sets),
		desc_sets, 0, NULL);

	int pass = 0;
	vkCmdPushConstants(command_buffer, god_rays.pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(int), &pass);

	uint32_t group_size = FILTER_THREAD_GROUP_SIZE;
	uint32_t group_num_x = (qvk.gpu_slice_width + (group_size - 1)) / group_size;
	uint32_t group_num_y = (qvk.extent_render.height + (group_size - 1)) / group_size;

	vkCmdDispatch(command_buffer, group_num_x, group_num_y, 1);

	BARRIER_COMPUTE(command_buffer, qvk.images[VKPT_IMG_PT_TRANSPARENT]);
}

void vkpt_god_rays_prepare_ubo(
	QVKUniformBuffer_t * ubo,
	const aabb_t* world_aabb,
	const float* proj,
	const float* view, 
	const float* shadowmap_viewproj,
	float shadowmap_depth_scale)
{
	VectorAdd(world_aabb->mins, world_aabb->maxs, ubo->world_center);
	VectorScale(ubo->world_center, 0.5f, ubo->world_center);
	VectorSubtract(world_aabb->maxs, world_aabb->mins, ubo->world_size);
	VectorScale(ubo->world_size, 0.5f, ubo->world_half_size_inv);
	ubo->world_half_size_inv[0] = 1.f / ubo->world_half_size_inv[0];
	ubo->world_half_size_inv[1] = 1.f / ubo->world_half_size_inv[1];
	ubo->world_half_size_inv[2] = 1.f / ubo->world_half_size_inv[2];
	ubo->shadow_map_depth_scale = shadowmap_depth_scale;

	ubo->god_rays_intensity = max(0.f, god_rays.intensity->value);
	ubo->god_rays_eccentricity = god_rays.eccentricity->value;

	// allocate the froxel volumes if this is the first frame that wants them
	// (or remake them at a new pt_fog_froxel_grid / pt_fog_froxel_slices size)
	vkpt_froxel_ensure();

	// After the ensure, so the shaders index the volumes this frame binds
	ubo->froxel_grid_x = FROXEL_GRID_X;
	ubo->froxel_grid_y = FROXEL_GRID_Y;
	ubo->froxel_grid_z = FROXEL_GRID_Z;
	ubo->froxel_grid_pad = 0;

	// pt_fog_sky_exposure. 2, the default, means "only under the physical sky":
	// with a map's own skybox the rerelease maps' heavy fog went dark under every
	// overhang. vkpt_physical_sky_update_ubo has set environment_type by now, so
	// resolve it to 0 or 1 here and the shaders never see the 2. A map that never
	// shows the physical sky never bakes; switching to it starts the bake.
	if (ubo->pt_fog_sky_exposure >= 2.f)
		ubo->pt_fog_sky_exposure = (ubo->environment_type == ENVIRONMENT_DYNAMIC) ? 1.f : 0.f;
	// and for a Doom 3 map's haze colour (pt_fog_d3_sky_tint, main.c leaves it
	// above 0 only there): red where it sees the sky, white inside
	sky_exposure.wanted = ubo->pt_fog_sky_exposure > 0.f || ubo->pt_fog_d3_sky_tint > 0.f;

	// A changed direction count rebakes.
	sky_exposure.frame++;
	if (sky_exposure.have_map && cvar_pt_fog_sky_exposure_rays
		&& (int)cvar_pt_fog_sky_exposure_rays->value != sky_exposure.rays)
		restart_sky_exposure_bake();

	const bool finished = sky_exposure.have_map && god_rays.froxel_initialized
	          && sky_exposure.next >= sky_exposure.total
	          && sky_exposure.frame - sky_exposure.done_frame > MAX_FRAMES_IN_FLIGHT;

	/* A BAKE OVER A FINISHED ONE (THE ARCHITECTURE SETTLES, a changed ray count,
	   D3D12's dropped batch) is read while it runs: each voxel is whole, the old
	   bake's or the new one's. Only a map's first waits for its last batch. */
	if (!sky_exposure.have_map || !god_rays.froxel_initialized)
		sky_exposure.readable = false;
	else if (finished)
		sky_exposure.readable = true;
	const bool baked = finished || sky_exposure.readable;

	if (finished && !sky_exposure.reported)
	{
		sky_exposure.reported = true;
		if (cvar_pt_fog_sky_exposure_log && cvar_pt_fog_sky_exposure_log->integer)
			Com_Printf("sky exposure: baked %u voxels at %d rays in %u frames%s\n",
				sky_exposure.total, sky_exposure.rays,
				sky_exposure.done_frame - sky_exposure.start_frame + 1,
				sky_exposure.arch_rebake ? " (again: Doom 3 architecture moved)" : "");
		sky_exposure.arch_rebake = false;
	}

	VectorCopy(sky_exposure.origin, ubo->sky_exposure_origin);
	ubo->sky_exposure_voxel = sky_exposure.voxel;
	ubo->sky_exposure_dim_x = sky_exposure.dims[0];
	ubo->sky_exposure_dim_y = sky_exposure.dims[1];
	ubo->sky_exposure_dim_z = sky_exposure.dims[2];
	ubo->sky_exposure_ready = baked ? 1 : 0;

	// Shadow parameters
	memcpy(ubo->shadow_map_VP, shadowmap_viewproj, 16 * sizeof(float));
}

static void create_image_views(void)
{
	god_rays.shadow_image_view = vkpt_shadow_map_get_view();
}

static void create_pipeline_layout(void)
{
	VkDescriptorSetLayoutBinding bindings[12] = { 0 };
	bindings[0].binding = 0;
	bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	bindings[0].descriptorCount = 1;
	bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

	// The opaque-geometry TLAS, so the volumetric fog can trace real
	// sky-visibility rays. It gets its own binding here, with a COMPUTE stage
	// flag, rather than borrowing the path tracer's ray tracing descriptor set -
	// that one declares raygen/any-hit stages unless qvk.use_ray_query is set,
	// which would be invalid to bind to a compute pipeline.
	bindings[1].binding = 1;
	bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
	bindings[1].descriptorCount = 1;
	bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

	// The froxel grid. 2 is written by the scatter pass and read by integrate;
	// 3 is the PREVIOUS frame's scatter volume, sampled for the temporal blend;
	// 4 is the integrated result, written by integrate and sampled by the
	// filter. All three are on this set because every froxel shader also needs
	// the shadow map and the TLAS above.
	bindings[2].binding = 2;
	bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	bindings[2].descriptorCount = 1;
	bindings[2].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

	bindings[3].binding = 3;
	bindings[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	bindings[3].descriptorCount = 1;
	bindings[3].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

	bindings[4].binding = 4;
	bindings[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	bindings[4].descriptorCount = 1;
	bindings[4].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

	// The SAME integrated volume again, as a sampled image this time, so the
	// filter can fetch it trilinearly. A storage image can only be read
	// unfiltered, and reading it that way is visible: the grid is 160x88, so a
	// nearest fetch spreads one cell over a ~12x12 block of screen pixels and
	// the fog comes out in lumps. Interpolating between cells is what makes a
	// grid this coarse read as smooth fog rather than as a grid.
	bindings[5].binding = 5;
	bindings[5].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	bindings[5].descriptorCount = 1;
	bindings[5].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

	/* The ReSTIR reservoir pair. 6 is what froxel_reservoir.comp writes and
	   froxel_spatial.comp reads its neighbours from; 7 is what the spatial pass
	   writes and froxel_scatter.comp shades from.

	   Plain storage images, no sampler, because every access is a point load of
	   one cell. Interpolating a reservoir would be meaningless - .x is a light
	   INDEX, and the average of light 12 and light 46 is light 29. */
	bindings[6].binding = 6;
	bindings[6].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	bindings[6].descriptorCount = 1;
	bindings[6].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

	bindings[7].binding = 7;
	bindings[7].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	bindings[7].descriptorCount = 1;
	bindings[7].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

	// The sky-part history pair (pt_fog_froxel_sky_history): 8 written, 9 sampled.
	bindings[8].binding = 8;
	bindings[8].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	bindings[8].descriptorCount = 1;
	bindings[8].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

	bindings[9].binding = 9;
	bindings[9].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	bindings[9].descriptorCount = 1;
	bindings[9].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

	// pt_fog_sky_exposure: 10 the volume, written by the bake and read by every
	// fog shader through getSkyVisibility - a storage image, because it is
	// packed R32UI and the lookup does its own wall-aware 8-tap blend; 11 the
	// bake's solid mask.
	bindings[10].binding = 10;
	bindings[10].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	bindings[10].descriptorCount = 1;
	bindings[10].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

	bindings[11].binding = 11;
	bindings[11].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	bindings[11].descriptorCount = 1;
	bindings[11].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

	const VkDescriptorSetLayoutCreateInfo set_layout_create_info = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
		.bindingCount = LENGTH(bindings),
		.pBindings = bindings
	};

	_VK(vkCreateDescriptorSetLayout(qvk.device, &set_layout_create_info, NULL,
		&god_rays.descriptor_set_layout));


	VkDescriptorSetLayout desc_set_layouts[] = {
		god_rays.descriptor_set_layout,
		qvk.desc_set_layout_vertex_buffer,
		qvk.desc_set_layout_ubo,
		qvk.desc_set_layout_textures
	};

	VkPushConstantRange push_constant_range = {
		.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
		.offset = 0,
		.size = sizeof(int),
	};

	const VkPipelineLayoutCreateInfo layout_create_info = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
		.pSetLayouts = desc_set_layouts,
		.setLayoutCount = LENGTH(desc_set_layouts),
		.pushConstantRangeCount = 1,
		.pPushConstantRanges = &push_constant_range
	};

	_VK(vkCreatePipelineLayout(qvk.device, &layout_create_info, NULL,
		&god_rays.pipeline_layout));
}

static void create_pipelines(void)
{
	// spec_q3 (global_ubo.h): the fog brushes and the map's own sun compiled out
	// on a map without them - the fog's own value, vkpt_spec_q3_fog (main.c,
	// update_q3_shaders). The integrate and the sky exposure bake have no Quake III code.
	const VkSpecializationInfo *spec_q3 = vkpt_spec_q3_fog_info();

	const VkPipelineShaderStageCreateInfo shader = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
		.stage = VK_SHADER_STAGE_COMPUTE_BIT,
		.module = qvk.shader_modules[QVK_MOD_GOD_RAYS_COMP],
		.pName = "main",
		.pSpecializationInfo = spec_q3,
	};

	const VkPipelineShaderStageCreateInfo filter_shader = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
		.stage = VK_SHADER_STAGE_COMPUTE_BIT,
		.module = qvk.shader_modules[QVK_MOD_GOD_RAYS_FILTER_COMP],
		.pName = "main",
		.pSpecializationInfo = spec_q3,
	};

	const VkPipelineShaderStageCreateInfo froxel_scatter_shader = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
		.stage = VK_SHADER_STAGE_COMPUTE_BIT,
		.module = qvk.shader_modules[QVK_MOD_FROXEL_SCATTER_COMP],
		.pName = "main",
		.pSpecializationInfo = spec_q3,
	};

	const VkPipelineShaderStageCreateInfo froxel_integrate_shader = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
		.stage = VK_SHADER_STAGE_COMPUTE_BIT,
		.module = qvk.shader_modules[QVK_MOD_FROXEL_INTEGRATE_COMP],
		.pName = "main"
	};

	const VkPipelineShaderStageCreateInfo froxel_reservoir_shader = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
		.stage = VK_SHADER_STAGE_COMPUTE_BIT,
		.module = qvk.shader_modules[QVK_MOD_FROXEL_RESERVOIR_COMP],
		.pName = "main",
		.pSpecializationInfo = spec_q3,
	};

	const VkPipelineShaderStageCreateInfo froxel_spatial_shader = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
		.stage = VK_SHADER_STAGE_COMPUTE_BIT,
		.module = qvk.shader_modules[QVK_MOD_FROXEL_SPATIAL_COMP],
		.pName = "main",
		.pSpecializationInfo = spec_q3,
	};

	const VkPipelineShaderStageCreateInfo sky_exposure_bake_shader = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
		.stage = VK_SHADER_STAGE_COMPUTE_BIT,
		.module = qvk.shader_modules[QVK_MOD_SKY_EXPOSURE_BAKE_COMP],
		.pName = "main"
	};

	const VkComputePipelineCreateInfo pipeline_create_infos[7] = {
		{
			.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
			.stage = shader,
			.layout = god_rays.pipeline_layout
		},
		{
			.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
			.stage = filter_shader,
			.layout = god_rays.pipeline_layout
		},
		{
			.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
			.stage = froxel_scatter_shader,
			.layout = god_rays.pipeline_layout
		},
		{
			.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
			.stage = froxel_integrate_shader,
			.layout = god_rays.pipeline_layout
		},
		// The two ReSTIR passes. Order here must match the GOD_RAYS_PIPELINE_*
		// enum, which appends them after the four that already existed so no
		// index moves.
		{
			.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
			.stage = froxel_reservoir_shader,
			.layout = god_rays.pipeline_layout
		},
		{
			.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
			.stage = froxel_spatial_shader,
			.layout = god_rays.pipeline_layout
		},
		{
			.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
			.stage = sky_exposure_bake_shader,
			.layout = god_rays.pipeline_layout
		},
	};

	_VK(vkCreateComputePipelines(qvk.device, VK_NULL_HANDLE, LENGTH(pipeline_create_infos), pipeline_create_infos,
		NULL, god_rays.pipelines));
}

static void create_descriptor_set(void)
{
	const VkDescriptorPoolSize pool_sizes[] = {
		// samplers per set: the shadow map, the froxel history, the integrated
		// volume the filter reads, the sky-part history
		{ VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, MAX_FRAMES_IN_FLIGHT * 4 },
		{ VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, MAX_FRAMES_IN_FLIGHT },
		// the scatter volume this frame writes, the integrated volume, the
		// two ReSTIR reservoirs, the sky part, the sky exposure volume
		{ VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, MAX_FRAMES_IN_FLIGHT * 6 },
		// the sky exposure bake's solid mask
		{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, MAX_FRAMES_IN_FLIGHT }
	};

	const VkDescriptorPoolCreateInfo pool_create_info = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
		.maxSets = MAX_FRAMES_IN_FLIGHT,
		.poolSizeCount = LENGTH(pool_sizes),
		.pPoolSizes = pool_sizes
	};

	_VK(vkCreateDescriptorPool(qvk.device, &pool_create_info, NULL, &god_rays.descriptor_pool));

	VkDescriptorSetLayout layouts[MAX_FRAMES_IN_FLIGHT];
	for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
		layouts[i] = god_rays.descriptor_set_layout;

	const VkDescriptorSetAllocateInfo allocate_info = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
		.descriptorPool = god_rays.descriptor_pool,
		.descriptorSetCount = MAX_FRAMES_IN_FLIGHT,
		.pSetLayouts = layouts
	};

	_VK(vkAllocateDescriptorSets(qvk.device, &allocate_info, god_rays.descriptor_set));
}


static void update_descriptor_set(void)
{
	// if we end up here during init before we've called create_image_views(), punt --- we will be called again later
	if (god_rays.shadow_image_view == NULL)
		return;

	VkDescriptorImageInfo image_info = {
		.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
		.imageView = god_rays.shadow_image_view,
		.sampler = god_rays.shadow_sampler
	};
	
	for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
	{
		VkWriteDescriptorSet writes[12] = {
			{
				.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
				.dstSet = god_rays.descriptor_set[i],
				.descriptorCount = 1,
				.dstBinding = 0,
				.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
				.pImageInfo = &image_info
			}
		};
		uint32_t num_writes = 1;

		// The sky exposure mask exists from init, grid or no grid.
		VkDescriptorBufferInfo sky_exposure_mask_info = {
			.buffer = god_rays.sky_exposure_mask.buffer,
			.offset = 0,
			.range = VK_WHOLE_SIZE
		};
		if (god_rays.sky_exposure_mask.buffer)
		{
			writes[num_writes++] = (VkWriteDescriptorSet) {
				.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
				.dstSet = god_rays.descriptor_set[i],
				.descriptorCount = 1,
				.dstBinding = 11,
				.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
				.pBufferInfo = &sky_exposure_mask_info
			};
		}
		VkDescriptorImageInfo sky_exposure_info;

		// THE PING-PONG. Set i writes scatter volume i and SAMPLES volume 1-i
		// as its history, so the temporal blend costs no copy at all - which is
		// the whole reason there are two volumes rather than one plus a copy.
		// MAX_FRAMES_IN_FLIGHT is 2, so the parity works out exactly.
		VkDescriptorImageInfo froxel_write_info;
		VkDescriptorImageInfo froxel_history_info;
		VkDescriptorImageInfo froxel_integrated_info;
		VkDescriptorImageInfo froxel_sampled_info;
		VkDescriptorImageInfo froxel_reservoir_info[2];
		VkDescriptorImageInfo froxel_sky_write_info;
		VkDescriptorImageInfo froxel_sky_history_info;

		if (god_rays.froxel_initialized)
		{
			froxel_write_info = (VkDescriptorImageInfo) {
				.imageLayout = VK_IMAGE_LAYOUT_GENERAL,
				.imageView = god_rays.froxel_scatter[i].view
			};
			froxel_history_info = (VkDescriptorImageInfo) {
				.imageLayout = VK_IMAGE_LAYOUT_GENERAL,
				.imageView = god_rays.froxel_scatter[(i + 1) % MAX_FRAMES_IN_FLIGHT].view,
				.sampler = god_rays.froxel_sampler
			};
			froxel_integrated_info = (VkDescriptorImageInfo) {
				.imageLayout = VK_IMAGE_LAYOUT_GENERAL,
				.imageView = god_rays.froxel_integrated[i].view
			};
			froxel_sampled_info = (VkDescriptorImageInfo) {
				.imageLayout = VK_IMAGE_LAYOUT_GENERAL,
				.imageView = god_rays.froxel_integrated[i].view,
				.sampler = god_rays.froxel_sampler
			};

			writes[num_writes++] = (VkWriteDescriptorSet) {
				.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
				.dstSet = god_rays.descriptor_set[i],
				.descriptorCount = 1,
				.dstBinding = 2,
				.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
				.pImageInfo = &froxel_write_info
			};
			writes[num_writes++] = (VkWriteDescriptorSet) {
				.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
				.dstSet = god_rays.descriptor_set[i],
				.descriptorCount = 1,
				.dstBinding = 3,
				.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
				.pImageInfo = &froxel_history_info
			};
			writes[num_writes++] = (VkWriteDescriptorSet) {
				.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
				.dstSet = god_rays.descriptor_set[i],
				.descriptorCount = 1,
				.dstBinding = 4,
				.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
				.pImageInfo = &froxel_integrated_info
			};
			writes[num_writes++] = (VkWriteDescriptorSet) {
				.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
				.dstSet = god_rays.descriptor_set[i],
				.descriptorCount = 1,
				.dstBinding = 5,
				.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
				.pImageInfo = &froxel_sampled_info
			};

			/* The reservoirs are written UNCONDITIONALLY, not only when ReSTIR
			   is switched on, and that is a Vulkan requirement rather than
			   tidiness: froxel_scatter.comp declares binding 7 and references it
			   inside a branch, and a descriptor that a shader statically uses
			   must be valid even when the branch is never taken. Leaving them
			   unwritten is undefined behaviour that happens to work until a
			   driver decides otherwise. So the volumes are created with the rest
			   of the grid and these two writes always happen; pt_fog_restir only
			   decides whether the passes that fill them are dispatched. */
			for (int r = 0; r < 2; r++)
			{
				froxel_reservoir_info[r] = (VkDescriptorImageInfo) {
					.imageLayout = VK_IMAGE_LAYOUT_GENERAL,
					.imageView = god_rays.froxel_reservoir[r].view
				};

				writes[num_writes++] = (VkWriteDescriptorSet) {
					.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
					.dstSet = god_rays.descriptor_set[i],
					.descriptorCount = 1,
					.dstBinding = 6 + r,
					.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
					.pImageInfo = &froxel_reservoir_info[r]
				};
			}

			// Unconditional for the same reason as the reservoirs: the scatter
			// shader statically uses both bindings.
			froxel_sky_write_info = (VkDescriptorImageInfo) {
				.imageLayout = VK_IMAGE_LAYOUT_GENERAL,
				.imageView = god_rays.froxel_sky[i].view
			};
			froxel_sky_history_info = (VkDescriptorImageInfo) {
				.imageLayout = VK_IMAGE_LAYOUT_GENERAL,
				.imageView = god_rays.froxel_sky[(i + 1) % MAX_FRAMES_IN_FLIGHT].view,
				.sampler = god_rays.froxel_sampler
			};
			writes[num_writes++] = (VkWriteDescriptorSet) {
				.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
				.dstSet = god_rays.descriptor_set[i],
				.descriptorCount = 1,
				.dstBinding = 8,
				.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
				.pImageInfo = &froxel_sky_write_info
			};
			writes[num_writes++] = (VkWriteDescriptorSet) {
				.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
				.dstSet = god_rays.descriptor_set[i],
				.descriptorCount = 1,
				.dstBinding = 9,
				.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
				.pImageInfo = &froxel_sky_history_info
			};

			// The sky exposure volume: one image, the same in both sets - it is
			// per map, not per frame.
			sky_exposure_info = (VkDescriptorImageInfo) {
				.imageLayout = VK_IMAGE_LAYOUT_GENERAL,
				.imageView = god_rays.sky_exposure.view
			};
			writes[num_writes++] = (VkWriteDescriptorSet) {
				.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
				.dstSet = god_rays.descriptor_set[i],
				.descriptorCount = 1,
				.dstBinding = 10,
				.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
				.pImageInfo = &sky_exposure_info
			};
		}

		vkUpdateDescriptorSets(qvk.device, num_writes, writes, 0, NULL);
	}
}

/*
=================
create_froxel_volumes

The three 3D images the grid lives in.  Unlike everything in qvk.images these
are NOT tied to the render resolution - a froxel is addressed in NDC - so they
are created once and a vid_restart leaves them alone.

They stay in VK_IMAGE_LAYOUT_GENERAL for their whole life.  A storage image
that is also sampled has to be in GENERAL for the store, and bouncing to
SHADER_READ_ONLY_OPTIMAL and back between the two uses would buy nothing here.

grid_only: a RESIZE (pt_fog_froxel_grid / pt_fog_froxel_slices) - the grid's
volumes only, at vkpt_froxel_grid, which the caller has already set. The sky
exposure volume is world space, not a froxel grid, so it and its bake stay, and
so does the sampler.
=================
*/
static void create_froxel_volumes(bool grid_only)
{
	if (god_rays.froxel_initialized && !grid_only)
		return;

	if (!grid_only)
		froxel_wanted_grid(vkpt_froxel_grid);

	enum { MAX_FROXEL_VOLUMES = MAX_FRAMES_IN_FLIGHT * 3 + 2 + 1 };

	VkImage* image_slots[MAX_FROXEL_VOLUMES];
	VkImageView* views[MAX_FROXEL_VOLUMES];
	VkDeviceMemory* memories[MAX_FROXEL_VOLUMES];
	VkFormat formats[MAX_FROXEL_VOLUMES];
	VkExtent3D extents[MAX_FROXEL_VOLUMES];
	int num_volumes = 0;
	VkDeviceSize total_bytes = 0;

	for (int i = 0; i < MAX_FROXEL_VOLUMES; i++)
		extents[i] = (VkExtent3D) { FROXEL_GRID_X, FROXEL_GRID_Y, FROXEL_GRID_Z };

	for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
	{
		image_slots[num_volumes] = &god_rays.froxel_scatter[i].image;
		views[num_volumes] = &god_rays.froxel_scatter[i].view;
		memories[num_volumes] = &god_rays.froxel_scatter[i].memory;
		formats[num_volumes] = VK_FORMAT_R16G16B16A16_SFLOAT;
		num_volumes++;
	}
	for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
	{
		image_slots[num_volumes] = &god_rays.froxel_integrated[i].image;
		views[num_volumes] = &god_rays.froxel_integrated[i].view;
		memories[num_volumes] = &god_rays.froxel_integrated[i].memory;
		formats[num_volumes] = VK_FORMAT_R16G16B16A16_SFLOAT;
		num_volumes++;
	}

	/* THE RESERVOIRS ARE RGBA32F, AND HALVING THAT WOULD BREAK THEM.

	   .x holds a light INDEX and fp16 represents integers exactly only to 2048;
	   a map with more lights than that in one cluster list would start choosing
	   the wrong light, silently and only on that map. .y holds the RIS weight W,
	   whose entire job is to be large exactly when the target function was
	   small, so it has the widest dynamic range of anything in the grid.

	   The scatter volume gets away with fp16 only because FROXEL_STORAGE_SCALE
	   was added to drag it out of the subnormals after that cost a long hunt;
	   there is no equivalent trick available here, because the four channels do
	   not share a scale. */
	for (int r = 0; r < 2; r++)
	{
		image_slots[num_volumes] = &god_rays.froxel_reservoir[r].image;
		views[num_volumes] = &god_rays.froxel_reservoir[r].view;
		memories[num_volumes] = &god_rays.froxel_reservoir[r].memory;
		formats[num_volumes] = VK_FORMAT_R32G32B32A32_SFLOAT;
		num_volumes++;
	}

	// Same format and scale as froxel_scatter: the sky part is a slice of it.
	for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
	{
		image_slots[num_volumes] = &god_rays.froxel_sky[i].image;
		views[num_volumes] = &god_rays.froxel_sky[i].view;
		memories[num_volumes] = &god_rays.froxel_sky[i].memory;
		formats[num_volumes] = VK_FORMAT_R16G16B16A16_SFLOAT;
		num_volumes++;
	}

	// pt_fog_sky_exposure: world space, not a froxel grid - its own size. Cleared
	// to zero with the rest, which the shaders never read: sky_exposure_ready
	// stays 0 until a bake has finished. Kept through a resize.
	if (!grid_only)
	{
		image_slots[num_volumes] = &god_rays.sky_exposure.image;
		views[num_volumes] = &god_rays.sky_exposure.view;
		memories[num_volumes] = &god_rays.sky_exposure.memory;
		formats[num_volumes] = VK_FORMAT_R32_UINT;
		extents[num_volumes] = (VkExtent3D) { SKY_EXPOSURE_DIM_X, SKY_EXPOSURE_DIM_Y, SKY_EXPOSURE_DIM_Z };
		num_volumes++;
	}

	for (int i = 0; i < num_volumes; i++)
	{
		VkImageCreateInfo img_info = {
			.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
			.imageType = VK_IMAGE_TYPE_3D,
			.format = formats[i],
			.extent = extents[i],
			.mipLevels = 1,
			.arrayLayers = 1,
			.samples = VK_SAMPLE_COUNT_1_BIT,
			.tiling = VK_IMAGE_TILING_OPTIMAL,
			.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
			       | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
			.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
			.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED
		};
		// written on the compute queue under pt_async_compute, the integrated
		// volume read by the god rays filter on the graphics queue
		vkpt_image_sharing_graphics_compute(&img_info);

		_VK(vkCreateImage(qvk.device, &img_info, NULL, image_slots[i]));

		VkMemoryRequirements mem_req;
		vkGetImageMemoryRequirements(qvk.device, *image_slots[i], &mem_req);

		VkMemoryAllocateInfo mem_alloc_info = {
			.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
			.allocationSize = mem_req.size,
			.memoryTypeIndex = get_memory_type(mem_req.memoryTypeBits,
				VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
		};

		_VK(vkAllocateMemory(qvk.device, &mem_alloc_info, NULL, memories[i]));
		_VK(vkBindImageMemory(qvk.device, *image_slots[i], *memories[i], 0));

		total_bytes += mem_alloc_info.allocationSize;

		VkImageViewCreateInfo view_info = {
			.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
			.image = *image_slots[i],
			.viewType = VK_IMAGE_VIEW_TYPE_3D,
			.format = formats[i],
			.subresourceRange = {
				.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
				.baseMipLevel = 0,
				.levelCount = 1,
				.baseArrayLayer = 0,
				.layerCount = 1
			}
		};

		_VK(vkCreateImageView(qvk.device, &view_info, NULL, views[i]));
	}

	// LINEAR, because the reprojected history lookup lands between cells and
	// nearest would quantise the temporal blend straight back into a grid.
	// CLAMP_TO_BORDER with a transparent-black border so a sample that walks off
	// the volume reads as "no history" rather than as a smeared edge cell - the
	// shader's own frustum test should catch that first, but the border is what
	// makes a miss harmless when it does not.
	const VkSamplerCreateInfo sampler_create_info = {
		.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
		.magFilter = VK_FILTER_LINEAR,
		.minFilter = VK_FILTER_LINEAR,
		.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
		.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
		.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
		.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
		.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK
	};
	if (!grid_only)
		_VK(vkCreateSampler(qvk.device, &sampler_create_info, NULL, &god_rays.froxel_sampler));

	// Move all three out of UNDEFINED and zero them, once.  The first frame's
	// history read happens before anything has written that volume, and a
	// storage image read in UNDEFINED is invalid - not merely undefined content.
	VkCommandBuffer cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_graphics);

	for (int i = 0; i < num_volumes; i++)
	{
		VkImageSubresourceRange subresource_range = {
			.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
			.baseMipLevel = 0,
			.levelCount = 1,
			.baseArrayLayer = 0,
			.layerCount = 1
		};

		IMAGE_BARRIER(cmd_buf,
			.image = *image_slots[i],
			.subresourceRange = subresource_range,
			.srcAccessMask = 0,
			.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
			.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
			.newLayout = VK_IMAGE_LAYOUT_GENERAL
		);

		VkClearColorValue clear = { .float32 = { 0, 0, 0, 0 } };
		vkCmdClearColorImage(cmd_buf, *image_slots[i], VK_IMAGE_LAYOUT_GENERAL,
			&clear, 1, &subresource_range);
	}

	vkpt_submit_command_buffer_simple(cmd_buf, qvk.queue_graphics, true);
	vkpt_wait_idle(qvk.queue_graphics, &qvk.cmd_buffers_graphics);

	// Say what this cost.  A 3D image in OPTIMAL tiling is padded, so print what
	// the driver actually charged rather than what the maths predicts. The two
	// RGBA32F reservoirs are the larger half of this now - they are allocated
	// whether or not pt_fog_restir is on, because the scatter pass names one of
	// them in a descriptor either way.
	Com_Printf("froxel grid: %d volumes of %dx%dx%d, %.1f MB of VRAM\n",
		num_volumes, FROXEL_GRID_X, FROXEL_GRID_Y, FROXEL_GRID_Z,
		(double)total_bytes / (1024.0 * 1024.0));

	god_rays.froxel_initialized = true;
}

/*
=================
vkpt_froxel_ensure

Called once per frame from vkpt_god_rays_prepare_ubo, which runs BEFORE any
command buffer is opened - create_froxel_volumes submits and then idles the
graphics queue, so it cannot be called from inside a recording block.

Allocation is deferred to the first frame the grid is genuinely wanted.  With
pt_fog_froxel at its default of 0 the volumes are never created at all and the
feature costs nothing but code.

Freeing again when the grid is switched back OFF is deliberately NOT done here:
the descriptor sets name these views, and rewriting a set that a frame in flight
may still be reading means idling the device mid-frame.  So the memory is held
until the renderer is torn down.  Turning the grid on is a one-way decision for
the session; turning it off stops the passes running but does not give the VRAM
back until a vid_restart.

A SIZE CHANGE (pt_fog_froxel_grid / pt_fog_froxel_slices) is the one exception,
and it pays exactly that price on purpose: the device is idled once, the grid's
volumes are remade at the new size and the sets rewritten. A menu step is a
one-frame hitch, and the fog fades back in over its history (the new volumes
start at zero).
=================
*/
static void froxel_resize_if_changed(void)
{
	int want[3];
	froxel_wanted_grid(want);
	if (!memcmp(want, vkpt_froxel_grid, sizeof(want)))
		return;

	memcpy(vkpt_froxel_grid, want, sizeof(want));

	// D3D12: its create remakes the grid itself when the size it was made with
	// differs from vkpt_froxel_grid. A failure (out of VRAM) leaves the grid off
	// until the renderer restarts, as a failed first create does.
	if (!qvk.device)
	{
		if (!vkpt_prep_backend->create_froxel_volumes || !vkpt_prep_backend->create_froxel_volumes())
			god_rays.froxel_initialized = false;
		return;
	}

	// the sets name the old views, and a frame in flight - on either queue under
	// pt_async_compute - may still be reading them
	vkDeviceWaitIdle(qvk.device);
	destroy_froxel_volumes(true);
	create_froxel_volumes(true);
	update_descriptor_set();
}

void vkpt_froxel_ensure(void)
{
	if (god_rays.froxel_initialized)
	{
		froxel_resize_if_changed();
		return;
	}

	if (!cvar_pt_fog_froxel || !cvar_pt_fog_froxel->integer)
		return;

	mapfog_params_t mf;
	if (!CL_GetMapFog(&mf) || mf.mode < 2)
		return;

	// vid_rtx 3 runs the frame's CPU half with no Vulkan device: the volumes are
	// the D3D12 renderer's, made through its backend (which remembers a failure)
	if (!qvk.device)
	{
		froxel_wanted_grid(vkpt_froxel_grid);
		if (vkpt_prep_backend->create_froxel_volumes && vkpt_prep_backend->create_froxel_volumes())
			god_rays.froxel_initialized = true;
		return;
	}

	create_froxel_volumes(false);

	// the sets were written without bindings 2-5; they exist now
	update_descriptor_set();
}

// grid_only: the resize's half - the grid's volumes, not the sky exposure volume,
// its bake or the sampler, and the grid stays "initialized" (it is remade at once)
static void destroy_froxel_volumes(bool grid_only)
{
	if (!god_rays.froxel_initialized)
		return;

	for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
	{
		vkDestroyImageView(qvk.device, god_rays.froxel_scatter[i].view, NULL);
		vkDestroyImage(qvk.device, god_rays.froxel_scatter[i].image, NULL);
		vkFreeMemory(qvk.device, god_rays.froxel_scatter[i].memory, NULL);
	}

	for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
	{
		vkDestroyImageView(qvk.device, god_rays.froxel_integrated[i].view, NULL);
		vkDestroyImage(qvk.device, god_rays.froxel_integrated[i].image, NULL);
		vkFreeMemory(qvk.device, god_rays.froxel_integrated[i].memory, NULL);
	}

	for (int r = 0; r < 2; r++)
	{
		vkDestroyImageView(qvk.device, god_rays.froxel_reservoir[r].view, NULL);
		vkDestroyImage(qvk.device, god_rays.froxel_reservoir[r].image, NULL);
		vkFreeMemory(qvk.device, god_rays.froxel_reservoir[r].memory, NULL);
	}

	for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
	{
		vkDestroyImageView(qvk.device, god_rays.froxel_sky[i].view, NULL);
		vkDestroyImage(qvk.device, god_rays.froxel_sky[i].image, NULL);
		vkFreeMemory(qvk.device, god_rays.froxel_sky[i].memory, NULL);
	}

	memset(god_rays.froxel_scatter, 0, sizeof(god_rays.froxel_scatter));
	memset(god_rays.froxel_integrated, 0, sizeof(god_rays.froxel_integrated));
	memset(god_rays.froxel_reservoir, 0, sizeof(god_rays.froxel_reservoir));
	memset(god_rays.froxel_sky, 0, sizeof(god_rays.froxel_sky));

	if (grid_only)
		return;

	vkDestroyImageView(qvk.device, god_rays.sky_exposure.view, NULL);
	vkDestroyImage(qvk.device, god_rays.sky_exposure.image, NULL);
	vkFreeMemory(qvk.device, god_rays.sky_exposure.memory, NULL);

	vkDestroySampler(qvk.device, god_rays.froxel_sampler, NULL);

	memset(&god_rays.sky_exposure, 0, sizeof(god_rays.sky_exposure));
	god_rays.froxel_sampler = VK_NULL_HANDLE;
	god_rays.froxel_initialized = false;
}

/* The D3D12 renderer's start and end: no volumes of its own yet (the next
   vkpt_froxel_ensure asks its backend again) and no bake. Vulkan's init and
   destroy do this for themselves. */
void vkpt_god_rays_cpu_reset(void)
{
	god_rays.froxel_initialized = false;
	memset(&sky_exposure, 0, sizeof(sky_exposure));
}

// pt_fog_restir: the froxel grid's light selection runs ahead of its scatter pass
bool vkpt_froxel_restir_enabled(void)
{
	return cvar_pt_fog_restir && cvar_pt_fog_restir->integer;
}

bool vkpt_god_rays_enabled(const sun_light_t* sun_light)
{
	if (physical_sky_space->integer)
		return false;   // looks wrong in space - the rays appear outside the station too

	// cl_fog 2: the volumetric is lit by the map's own local lights, so it has to
	// run with no sun at all. NONE of the rerelease maps have a sun - their own
	// skyboxes contain none and sky_use_map_skybox is on by default - so gating
	// this pass on sun_light->visible made the fog dead code on every one of them.
	{
		mapfog_params_t mf;
		if (CL_GetMapFog(&mf) && mf.mode >= 2)
			return true;
	}

	return god_rays.enable->integer
		&& god_rays.intensity->value > 0.f
		&& sun_light->visible;
}
