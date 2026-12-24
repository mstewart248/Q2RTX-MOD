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

#include "shared/shared.h"
#include "common/bsp.h"
#include "common/cmd.h"
#include "common/common.h"
#include "common/cvar.h"
#include "common/files.h"
#include "common/math.h"
#include "client/video.h"
#include "client/client.h"
#include "refresh/refresh.h"
#include "refresh/images.h"
#include "refresh/models.h"
#include "format/iqm.h"	// IQM_MAX_JOINTS: a skeletal model's light polys, see skinned_model_lights
#include "system/hunk.h"
#include "common/cpuprof.h"	// CPUPROF_WAITED: the profiler's CPU frame time
#include "common/q3shader.h"	// a Quake III map's sky, see q3_sky_faces
#include "common/d3material.h"	// a Doom 3 map's sky, see d3_sky_faces
#include "vkpt.h"
#include "jobs.h"	// vkpt_parallel_threads: the CPU workers started at map load
#include "material.h"
#include "fog.h"
#include "q3stages.h"	// a Quake III sky's moving clouds and sun
#include "q3deform.h"	// Quake III surfaces that move, drawn as models
#include "cameras.h"
#include "physical_sky.h"
#include "conversion.h"
#include "../../client/client.h"

#ifdef _WIN32
// VK_EXT_full_screen_exclusive is Win32-only, so its declarations live in
// vulkan_win32.h, which needs windows.h. Kept local to this file - vkpt.h must not drag
// windows.h through the whole renderer. NOMINMAX matters: shared.h has its own min/max.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan_win32.h>
#include <SDL_syswm.h>

static PFN_vkAcquireFullScreenExclusiveModeEXT qvkAcquireFullScreenExclusiveModeEXT = NULL;

// The monitor exclusive fullscreen should take over, via the SDL window's HWND.
static HMONITOR vkpt_get_window_monitor(void)
{
	SDL_SysWMinfo wm_info;
	SDL_VERSION(&wm_info.version);
	if (!qvk.window || !SDL_GetWindowWMInfo(qvk.window, &wm_info))
		return NULL;
	if (wm_info.subsystem != SDL_SYSWM_WINDOWS)
		return NULL;
	return MonitorFromWindow(wm_info.info.win.window, MONITOR_DEFAULTTONEAREST);
}

/* The GDI display name ("\\.\DISPLAY1" and friends) of the monitor the window is on.
   FGPresent_VBlankStart() needs it to open the adapter for the scanout clock.

   This replaced a DwmGetCompositionTimingInfo version. DWM's composition clock is only
   the display's clock while DWM is the one flipping: with exclusive fullscreen acquired
   the compositor is bypassed and those timestamps describe nothing the screen is doing,
   which is how snapping to them cost 4 fps in fullscreen. The adapter's own vblank event
   is valid either way. */
bool vkpt_get_window_gdi_device(char *out, size_t out_size)
{
	HMONITOR mon = vkpt_get_window_monitor();
	if (!mon)
		return false;

	MONITORINFOEXA mi;
	memset(&mi, 0, sizeof(mi));
	mi.cbSize = sizeof(mi);
	if (!GetMonitorInfoA(mon, (MONITORINFO *)&mi))
		return false;

	Q_strlcpy(out, mi.szDevice, out_size);
	return out[0] != 0;
}
#endif
#include "../../client/ui/ui.h"
#include "server/server.h"

#include "shader/vertex_buffer.h"
#include "shader/flow.h"
#include "DLSS.h"
#include "DLSSNR.h"
#include "fg_present.h"
#include "reflex.h"
#include <vulkan/vulkan.h>
#include <SDL.h>
#include <SDL_vulkan.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

cvar_t *cvar_profiler = NULL;
cvar_t *cvar_profiler_samples = NULL;
cvar_t *cvar_profiler_scale = NULL;
cvar_t *cvar_hdr = NULL;
/* vid_hdr_format: which swapchain HDR goes out through (hdr10_present.c). 0 scRGB
   when the driver offers it, else HDR10; 1 scRGB only; 2 HDR10 first. Live. */
static cvar_t *cvar_hdr_format = NULL;
// vid_hdr_format as it was when the current swapchain was made, -1 for SDR
static int swapchain_hdr_format = -1;
cvar_t *cvar_vsync = NULL;
cvar_t *cvar_swapchain_images = NULL;
cvar_t *cvar_vsync_mailbox = NULL;
cvar_t *cvar_present_stats = NULL;
cvar_t *cvar_fullscreen_exclusive = NULL;
cvar_t *cvar_pt_caustics = NULL;
cvar_t *cvar_pt_enable_nodraw = NULL;
cvar_t *cvar_pt_enable_surface_lights = NULL;
cvar_t *cvar_pt_enable_surface_lights_warp = NULL;
cvar_t* cvar_pt_surface_lights_fake_emissive_algo = NULL;
cvar_t* cvar_pt_surface_lights_threshold = NULL;
cvar_t* cvar_pt_bsp_radiance_scale = NULL;
cvar_t *cvar_pt_light_full_panels = NULL;
cvar_t *cvar_pt_light_style_reach = NULL;
cvar_t *cvar_pt_bsp_sky_lights = NULL;
cvar_t *cvar_pt_q1_sky_lights = NULL;
cvar_t *cvar_pt_d3_sky_lights = NULL;
cvar_t *cvar_pt_q1_sky_brightness = NULL;
cvar_t *cvar_pt_q1_sky_light = NULL;
cvar_t *cvar_pt_q1_sky_fog = NULL;
// a Quake 1 map's pt_water_density, times this (prepare_ubo)
cvar_t *cvar_pt_q1_water_density = NULL;
static cvar_t *sky_q1_active;
// a Quake 1 sky's brightness (q1_sky_faces); 0 = the sky is not a Quake 1 one
static float q1_sky_scale;

// The Quake 1 sky is the one being SHOWN: the map's is one (q1_sky_faces) and
// sky type "rerelease" lets a map's own sky through
// (vkpt_physical_sky_uses_skybox). Any other sky type renders the Q2RTX sky it
// names, lighting the map through the same sky faces, and none of the
// pt_q1_sky_* settings apply.
static bool q1_sky_shown(void)
{
	return q1_sky_scale > 0.f && vkpt_physical_sky_uses_skybox();
}

// pt_q1_sky_light, never quite 0: the cloud height carries it and its sign
// says "Quake 1"
static float q1_sky_light(void)
{
	return max(cvar_pt_q1_sky_light->value, 1e-4f);
}

static cvar_t *cvar_pt_q1_sky_light_rgb[3];

// pt_q1_sky_light_r/g/b, the colour of the light a shown Quake 1 sky casts; white otherwise
static void q1_sky_light_tint(vec3_t out)
{
	for (int i = 0; i < 3; i++)
		out[i] = q1_sky_shown() ? max(cvar_pt_q1_sky_light_rgb[i]->value, 0.f) : 1.f;
}

static cvar_t *cvar_pt_q1_skyfog;

/* A shown Quake 1 sky's FOG, as its rerelease draws it (QuakeSpasm r_skyfog):
   the sky as drawn goes worldspawn "_skyfog" (mapfog.c fog_sky_factor) of the
   way to the map fog's colour, times pt_q1_skyfog - while the map fog is on
   (cl_fog) and has a density, QuakeSpasm's Fog_GetDensity() > 0. e1m7: 0.85 of
   the way to (0.58, 0.27, 0.43), its purple. rgb = the colour as authored, in
   the sky texture's own display values; a = the share; all 0 for none. The
   sky's light (env_map) never takes it. Matt, 11-26: "It should be the purple
   sky not the blue sky." */
static void q1_sky_fog(float out[4])
{
	static cvar_t *cl_fog;
	mapfog_kex_t kf;

	Vector4Set(out, 0.f, 0.f, 0.f, 0.f);
	if (!q1_sky_shown() || cvar_pt_q1_skyfog->value <= 0.f)
		return;
	if (!cl_fog)
		cl_fog = Cvar_FindVar("cl_fog");
	if (!cl_fog || !cl_fog->integer)
		return;
	if (!CL_GetMapFogKEX(&kf) || kf.sky_factor <= 0.f || (kf.density <= 0.f && kf.hf_density <= 0.f))
		return;
	Vector4Set(out, kf.color[0], kf.color[1], kf.color[2], min(1.f, kf.sky_factor * cvar_pt_q1_skyfog->value));
}
cvar_t *cvar_pt_fog_lava = NULL;
cvar_t *cvar_pt_accumulation_rendering = NULL;
cvar_t *cvar_pt_accumulation_rendering_framenum = NULL;
cvar_t *cvar_pt_accumulation_stats = NULL;
cvar_t *cvar_pt_accumulation_keep_averaging = NULL;
cvar_t *cvar_pt_accumulation_bypass_dlss = NULL;
cvar_t *cvar_pt_projection = NULL;
cvar_t *cvar_pt_dof = NULL;
cvar_t *cvar_pt_photo_aperture = NULL;
cvar_t *cvar_pt_dlss_indirect_spec = NULL;
cvar_t* cvar_pt_freecam = NULL;
cvar_t *cvar_pt_nearest = NULL;
cvar_t *cvar_pt_bilerp_chars = NULL;
cvar_t *cvar_pt_bilerp_pics = NULL;
cvar_t *cvar_drs_enable = NULL;
cvar_t *cvar_drs_target = NULL;
cvar_t *cvar_drs_minscale = NULL;
cvar_t *cvar_drs_maxscale = NULL;
cvar_t *cvar_drs_adjust_up = NULL;
cvar_t *cvar_drs_adjust_down = NULL;
cvar_t *cvar_drs_gain = NULL;
cvar_t *cvar_drs_last_scale = NULL;
cvar_t *cvar_tm_blend_enable = NULL;
extern cvar_t *scr_viewsize;
extern cvar_t *cvar_bloom_enable;
extern cvar_t* cvar_flt_taa;
static int drs_current_scale = 0;
static int drs_effective_scale = 0;
static bool drs_last_frame_world = false;

// pt_photo_mode_reserve: see render_scale_capacity
static cvar_t *cvar_pt_photo_mode_reserve = NULL;

/* NO ROOM LEFT FOR DLSS (GitHub #53, 12-12). The screen images are made for the
   largest render scale reachable without a settings change (render_scale_capacity):
   DRS's top, or photo mode's 100% under pt_photo_mode_reserve 1 - and split fields
   double that width. At 5120x2160 in Performance that was 10240x2160, 12.3 GB of a
   16 GB RTX 5070 Ti, and Ray Reconstruction's feature could not be made: "feature
   create failed: 0xbad00002", DLSS off, no denoiser. On Vulkan the card's memory is
   a hard limit - NVIDIA's driver refuses vkAllocateMemory at the heap's size (probe,
   12-12: 15.38 of 15.62 GB) where D3D12 pages into system memory, which is why
   vid_rtx 3 worked - and NGX reports its failed allocation as FAIL_PlatformError
   (0xbad00002), with nothing in its logs (same probe: the RR create 2560x1080 ->
   5120x2160 needs 626 MB; with the card full it returns 0xbad00002, and with 3 GB
   given back it succeeds).
     vkpt_vram_drop_headroom() then caps the scale the images are made for, for the
   rest of the session, and DLSS tries again on the next frame: without DRS, down to
   viewsize, with DRS 25 points lower each time, which DRS then cannot exceed.
   Photo mode keeps to the cap as well (drs_photo_mode_scale). 0 = no cap. */
static int vram_scale_cap = 0;
static uint64_t vk_vram_usage(uint64_t *budget);

/* DRS on both renderers (11-06: the D3D12 one through vkpt_drs_update, over its
   own PROFILER_FRAME_TIME). A step changes the render extent and nothing else:
   the images are made for the largest scale it can reach (render_scale_capacity),
   and DLSS evaluates its feature over a sub-rectangle (DLSSFeatureResolution). */
static bool drs_on(void)
{
	return cvar_drs_enable->integer != 0;
}

// The top of DRS's range, under the video memory cap (vram_scale_cap)
static int drs_max_scale(void)
{
	return vram_scale_cap ? min(cvar_drs_maxscale->integer, vram_scale_cap)
	                      : cvar_drs_maxscale->integer;
}

static int drs_photo_mode_scale(void);

cvar_t* cvar_min_driver_version_nvidia = NULL;
cvar_t* cvar_min_driver_version_amd = NULL;
cvar_t *cvar_ray_tracing_api = NULL;
cvar_t *cvar_vk_validation = NULL;
cvar_t *cvar_tm_exposure_speed_bots = NULL;	// prepare_ubo: the eye's speed-up in a Bot Match
static cvar_t *cvar_tm_readback_jump = NULL;	// R_RenderFrame_RTX: a one-frame exposure readback spike
static cvar_t *cvar_d3_eye_adapt = NULL;	// prepare_ubo: how much the eye adapts on Doom 3 maps, 0..1
static cvar_t *cvar_d3_eye_hold = NULL;	// prepare_ubo: seconds a brightening must last before the steady eye follows it

extern uiStatic_t uis;

#ifdef VKPT_DEVICE_GROUPS
cvar_t *cvar_sli = NULL;
#endif

#ifdef VKPT_IMAGE_DUMPS
cvar_t *cvar_dump_image = NULL;
#endif

byte cluster_debug_mask[VIS_MAX_BYTES];
// -1 = the PVS debug overlay is off. It was left at the C default of 0 until the
// first map load reset it, so before any level the overlay was "on" for cluster 0 -
// which the player setup menu gives its models (see fill_model_instance): a red
// 8-unit checkerboard over the model when the menu was opened over the intro.
int cluster_debug_index = -1;

#define UBO_CVAR_DO(name, default_value) cvar_t *cvar_##name;
UBO_CVAR_LIST
#undef UBO_CVAR_DO

static bsp_t *bsp_world_model;

/* A material on a surface of the world - a brush model's too, or an instance
   of it there ("<name>#<hash>"): what a 'mat' edit reloads the map for
   (material.c). One only models wear needs no reload. */
bool vkpt_world_uses_material(const pbr_material_t *mat)
{
	if (!bsp_world_model || !mat)
		return false;
	const char *hash = strchr(mat->name, '#');
	const size_t len = hash ? (size_t)(hash - mat->name) : strlen(mat->name);
	for (int i = 0; i < bsp_world_model->numtexinfo; i++) {
		const pbr_material_t *m = bsp_world_model->texinfo[i].material;
		if (!m)
			continue;
		if (m == mat)
			return true;
		const char *mhash = strchr(m->name, '#');
		const size_t mlen = mhash ? (size_t)(mhash - m->name) : strlen(m->name);
		if (mlen == len && !Q_strncasecmp(m->name, mat->name, len))
			return true;
	}
	return false;
}

/* The world bakes model file (name) where an entity stands (bsp_t.d3filemodels,
   "doom3/models/...lwo"): a split of its faces reaches those faces only when
   the world is built again (SPLIT FACES ON WHAT IS BAKED, bsp_mesh.c). */
bool vkpt_world_bakes_d3_model(const char *name)
{
	if (!bsp_world_model || !bsp_world_model->d3filemodels || !name || !name[0])
		return false;
	for (int i = 0; i < bsp_world_model->numd3filemodels; i++)
		if (!Q_stricmp(bsp_world_model->d3filemodels[i], name))
			return true;
	return false;
}

static bool temporal_frame_valid = false;

// Previous frame's path-tracer field width, for shaders that reproject into last
// frame's field-packed images.
static uint32_t pt_field_offset_prev = 0;

static int world_anim_frame = 0;
// how many times the world's texture animation has stepped since the map loaded:
// the frame a Quake 1 brush model's textures show (process_bsp_entity)
static int world_anim_steps = 0;

static vec3_t avg_envmap_color = { 0.f };
// From the last readback, for cpu_bench: the sun's colour is integrated from the
// sky on the GPU and only these come back to the CPU.
static float readback_sun_luminance = 0.f;
static float readback_sky_luminance = 0.f;

static image_t *water_normal_texture = NULL;

int num_accumulated_frames = 0;

static bool frame_ready = false;

static float sky_rotation = 0.f;
static int sky_autorotate = 0;
static vec3_t sky_axis = { 0.f };

#define NUM_TAA_SAMPLES 128
static vec2_t taa_samples[NUM_TAA_SAMPLES];

#define VK_NVX_BINARY_IMPORT "VK_NVX_binary_import"
#define VK_NVX_IMAGE_VIEW_HANDLE "VK_NVX_image_view_handle"

typedef enum {
	VKPT_INIT_DEFAULT            = (0),
	VKPT_INIT_SWAPCHAIN_RECREATE = (1 << 1),
	VKPT_INIT_RELOAD_SHADER      = (1 << 2),
} VkptInitFlags_t;

typedef struct VkptInit_s {
	const char *name;
	VkResult (*initialize)(void);
	VkResult (*destroy)(void);
	VkptInitFlags_t flags;
	int is_initialized;
} VkptInit_t;
VkptInit_t vkpt_initialization[] = {
	{ "profiler", vkpt_profiler_initialize,            vkpt_profiler_destroy,                VKPT_INIT_DEFAULT,            0 },
	{ "vbo",      vkpt_vertex_buffer_create,           vkpt_vertex_buffer_destroy,           VKPT_INIT_DEFAULT,            0 },
	{ "ubo",      vkpt_uniform_buffer_create,          vkpt_uniform_buffer_destroy,          VKPT_INIT_DEFAULT,            0 },
	{ "textures", vkpt_textures_initialize,            vkpt_textures_destroy,                VKPT_INIT_DEFAULT,            0 },
	{ "shadowmap", 	vkpt_shadow_map_initialize,        vkpt_shadow_map_destroy,              VKPT_INIT_DEFAULT,            0 },
	{ "shadowmap|", vkpt_shadow_map_create_pipelines,  vkpt_shadow_map_destroy_pipelines,    VKPT_INIT_RELOAD_SHADER ,     0 },
	{ "images",   vkpt_create_images,                  vkpt_destroy_images,                  VKPT_INIT_SWAPCHAIN_RECREATE, 0 },
	{ "draw",     vkpt_draw_initialize,                vkpt_draw_destroy,                    VKPT_INIT_DEFAULT,            0 },
	{ "pt",       vkpt_pt_init,                        vkpt_pt_destroy,                      VKPT_INIT_DEFAULT,            0 },
	{ "pt|",      vkpt_pt_create_pipelines,            vkpt_pt_destroy_pipelines,            VKPT_INIT_RELOAD_SHADER,      0 },
	{ "ptTiles",  vkpt_pt_create_tiles,                vkpt_pt_destroy_tiles,                VKPT_INIT_SWAPCHAIN_RECREATE, 0 },
	{ "draw|",    vkpt_draw_create_pipelines,          vkpt_draw_destroy_pipelines,          VKPT_INIT_SWAPCHAIN_RECREATE
	                                                                                       | VKPT_INIT_RELOAD_SHADER,      0 },
	{ "vbo|",     vkpt_vertex_buffer_create_pipelines, vkpt_vertex_buffer_destroy_pipelines, VKPT_INIT_RELOAD_SHADER,      0 },
	{ "asvgf",    vkpt_asvgf_initialize,               vkpt_asvgf_destroy,                   VKPT_INIT_DEFAULT,            0 },
	{ "asvgf|",   vkpt_asvgf_create_pipelines,         vkpt_asvgf_destroy_pipelines,         VKPT_INIT_RELOAD_SHADER,      0 },
	{ "bloom",    vkpt_bloom_initialize,               vkpt_bloom_destroy,                   VKPT_INIT_DEFAULT,            0 },
	{ "bloom|",   vkpt_bloom_create_pipelines,         vkpt_bloom_destroy_pipelines,         VKPT_INIT_RELOAD_SHADER,      0 },
	{ "mblur",    vkpt_motion_blur_initialize,         vkpt_motion_blur_destroy,             VKPT_INIT_DEFAULT,            0 },
	{ "mblur|",   vkpt_motion_blur_create_pipelines,   vkpt_motion_blur_destroy_pipelines,   VKPT_INIT_RELOAD_SHADER,      0 },
	{ "chroma",   vkpt_chromatic_aberration_initialize, vkpt_chromatic_aberration_destroy,   VKPT_INIT_DEFAULT,            0 },
	{ "chroma|",  vkpt_chromatic_aberration_create_pipelines, vkpt_chromatic_aberration_destroy_pipelines, VKPT_INIT_RELOAD_SHADER, 0 },
	{ "fghdr",    vkpt_dlssg_hdr_initialize,           vkpt_dlssg_hdr_destroy,               VKPT_INIT_DEFAULT,            0 },
	{ "fghdr|",   vkpt_dlssg_hdr_create_pipelines,     vkpt_dlssg_hdr_destroy_pipelines,     VKPT_INIT_RELOAD_SHADER,      0 },
	{ "hdr10",    vkpt_hdr10_initialize,               vkpt_hdr10_destroy,                   VKPT_INIT_DEFAULT,            0 },
	{ "hdr10|",   vkpt_hdr10_create_pipelines,         vkpt_hdr10_destroy_pipelines,         VKPT_INIT_RELOAD_SHADER,      0 },
	{ "dlss5",    vkpt_dlss5_initialize,               vkpt_dlss5_destroy,                   VKPT_INIT_DEFAULT,            0 },
	{ "dlss5|",   vkpt_dlss5_create_pipelines,         vkpt_dlss5_destroy_pipelines,         VKPT_INIT_RELOAD_SHADER,      0 },
	{ "tonemap",  vkpt_tone_mapping_initialize,        vkpt_tone_mapping_destroy,            VKPT_INIT_DEFAULT,            0 },
	{ "tonemap|", vkpt_tone_mapping_create_pipelines,  vkpt_tone_mapping_destroy_pipelines,  VKPT_INIT_RELOAD_SHADER,      0 },

	{ "physicalSky", vkpt_physical_sky_initialize,         vkpt_physical_sky_destroy,            VKPT_INIT_DEFAULT,        0 },
	{ "physicalSky|", vkpt_physical_sky_create_pipelines,  vkpt_physical_sky_destroy_pipelines,  VKPT_INIT_RELOAD_SHADER,  0 },
	{ "godrays",    vkpt_initialize_god_rays,           vkpt_destroy_god_rays,              VKPT_INIT_DEFAULT,             0 },
	{ "godrays|",   vkpt_god_rays_create_pipelines,     vkpt_god_rays_destroy_pipelines,    VKPT_INIT_RELOAD_SHADER,       0 },
	{ "godraysI",   vkpt_god_rays_update_images,        vkpt_god_rays_noop,                 VKPT_INIT_SWAPCHAIN_RECREATE,  0 },
	{ "sound",      vkpt_sound_initialize,              vkpt_sound_destroy,                 VKPT_INIT_DEFAULT,             0 },
	{ "sound|",     vkpt_sound_create_pipelines,        vkpt_sound_destroy_pipelines,       VKPT_INIT_RELOAD_SHADER,       0 },
	{ "flow",       vkpt_flow_initialize,               vkpt_flow_destroy,                  VKPT_INIT_DEFAULT,             0 },
	{ "flow|",      vkpt_flow_create_pipelines,         vkpt_flow_destroy_pipelines,        VKPT_INIT_RELOAD_SHADER,       0 },
};

// spec_q3 (vkpt.h): 0 until a frame has Quake III content - see update_q3_shaders
uint32_t vkpt_spec_q3 = 0;

const VkSpecializationInfo *vkpt_spec_q3_info(void)
{
	static const VkSpecializationMapEntry entry = {
		.constantID = SPEC_Q3_CONSTANT_ID, .offset = 0, .size = sizeof(uint32_t),
	};
	static VkSpecializationInfo info = {
		.mapEntryCount = 1, .pMapEntries = &entry, .dataSize = sizeof(uint32_t),
	};
	info.pData = &vkpt_spec_q3;
	return &info;
}

// the fog's own spec_q3 (vkpt.h): god_rays.c's and flow.c's pipelines read this one
uint32_t vkpt_spec_q3_fog = 0;

const VkSpecializationInfo *vkpt_spec_q3_fog_info(void)
{
	static const VkSpecializationMapEntry entry = {
		.constantID = SPEC_Q3_CONSTANT_ID, .offset = 0, .size = sizeof(uint32_t),
	};
	static VkSpecializationInfo info = {
		.mapEntryCount = 1, .pMapEntries = &entry, .dataSize = sizeof(uint32_t),
	};
	info.pData = &vkpt_spec_q3_fog;
	return &info;
}

VkImage GetDLSSImage();
VkExtent2D GetDLSSExtent();

// Values returned by pick_surface_format_*
typedef struct picked_surface_format_s {
	// Swapchain surface format
	VkSurfaceFormatKHR surface_fmt;
	// Swapchain image view format. This will always be an *_SRGB format, while the surface format may not.
	VkFormat swapchain_view_fmt;
	// HDR10 swapchain: the renderer draws scRGB into images of its own (hdr10_present.c)
	bool hdr10;
} picked_surface_format_t;

void debug_output(const char* format, ...);
static void recreate_swapchain(void);

/* Which optional screen-image groups the CURRENT set of images was allocated for.
   vkpt_create_images() only allocates the groups the configuration uses, so turning
   A-SVGF or photo mode back on has to rebuild them - otherwise the pass that was
   just re-enabled writes into the 1x1 placeholders. ~0u forces the first comparison to
   miss, which is right: nothing is allocated yet. */
static uint32_t screen_image_profile_current = ~0u;
// Why the most recent swapchain (re)create happened, for the Swapchain: log line.
static const char *swapchain_reason = "initial create";

static void scr_viewsize_changed(cvar_t *self)
{
	Cvar_ClampInteger(scr_viewsize, 25, 200);
	Com_Printf("Resolution scale: %d%%\n", scr_viewsize->integer);
}

static void pt_nearest_changed(cvar_t* self)
{
	vkpt_invalidate_texture_descriptors();
}

static void drs_target_changed(cvar_t *self)
{
	Cvar_ClampInteger(self, 30, 240);
}

static void drs_minscale_changed(cvar_t *self)
{
	Cvar_ClampInteger(self, 25, 100);
}

static void drs_maxscale_changed(cvar_t *self)
{
	Cvar_ClampInteger(self, 50, 200);
}

// Switching ReSTIR DI on (the video menu toggle, or the console) also turns on
// one spatial sample.  pt_restir_spatial itself still defaults to 0 at startup.
static void restir_cvar_changed(cvar_t* self)
{
	if (self->integer != 0)
		Cvar_SetByVar(cvar_pt_restir_spatial, "1", FROM_CODE);
}

static void accumulation_cvar_changed(cvar_t* self)
{
	// Reset accumulation rendering on DoF parameter change
	num_accumulated_frames = 0;
}

static inline bool extents_equal(VkExtent2D a, VkExtent2D b)
{
	return a.width == b.width && a.height == b.height;
}

// The render extent at `scale` percent of the output's (the width even)
static VkExtent2D scaled_extent(int scale)
{
	VkExtent2D result;
	result.width = (uint32_t)(qvk.extent_unscaled.width * (float)scale / 100.f);
	result.height = (uint32_t)(qvk.extent_unscaled.height * (float)scale / 100.f);

	result.width = (result.width + 1) & ~1;

	return result;
}

static VkExtent2D get_render_extent(void)
{
	int scale;
	if(drs_effective_scale)
	{
		scale = drs_effective_scale;
	}
	else
	{
		scale = scr_viewsize->integer;
		if(drs_on())
		{
			// Ensure render extent stays below get_screen_image_extent() result
			scale = min(drs_max_scale(), scale);
		}
	}

	return scaled_extent(scale);
}

/* THE RENDER SCALE THE IMAGES ARE MADE FOR (11-06). The render extent moves
   inside images made for the largest scale it reaches without a settings change,
   so a change of scale - a DRS step, or photo mode pinning 100% and letting go -
   remakes nothing: no image (both renderers wait for the GPU to do that, and the
   D3D12 one remade its whole G-buffer at every one) and no DLSS feature
   (DLSSFeatureResolution).
     DRS on:  the top of its range, which photo mode pins as well.
     DRS off: viewsize; and while photo mode is allowed (pt_accumulation_rendering)
              with pt_photo_mode_reserve 1, photo mode's scale too - at least 100%,
              so at 4K with split fields the screen images are 7680 wide all the
              time (7.9 GB of G-buffer instead of 3.9 GB). pt_photo_mode_reserve 0
              (default since 11-13): they are remade on the way into photo mode and
              out, as before.
   Never below the scale in use now. Capped by vram_scale_cap (#53) once DLSS found
   no room left beside them. */
static int render_scale_capacity(void)
{
	int scale;
	if (drs_on())
		scale = max(cvar_drs_minscale->integer, cvar_drs_maxscale->integer);
	else {
		scale = scr_viewsize->integer;
		if (cvar_pt_accumulation_rendering && cvar_pt_accumulation_rendering->integer > 0
		    && (!cvar_pt_photo_mode_reserve || cvar_pt_photo_mode_reserve->integer != 0))
			scale = max(scale, drs_photo_mode_scale());
	}
	/* the cap takes headroom away, never the scale in use: without DRS that is
	   viewsize, which the console can raise past the cap (get_render_extent); with
	   DRS, drs_effective_scale, which drs_process keeps under it */
	if (vram_scale_cap)
		scale = min(scale, max(vram_scale_cap, drs_on() ? 0 : scr_viewsize->integer));
	if (drs_effective_scale)
		scale = max(scale, drs_effective_scale);
	return scale;
}

/* DLSS.c, when a feature could not be made for want of video memory (#53, see
   vram_scale_cap): lowers the scale the screen images are made for, when they hold
   more than the frame needs. True when it did - the images are remade at the next
   frame's start, and the feature is worth trying again then; false when there is
   no headroom left to give back. Not for photo mode, which runs without DLSS. */
bool vkpt_vram_drop_headroom(void)
{
	const int capacity = render_scale_capacity();
	int cap;
	if (drs_on())
		cap = max(cvar_drs_minscale->integer, capacity - 25);
	else
		cap = scr_viewsize->integer;
	if (cap >= capacity)
		return false;

	vram_scale_cap = cap;
	uint64_t budget = 0;
	const uint64_t used = vk_vram_usage(&budget);
	Com_WPrintf("Video memory: %.2f of %.2f GB in use, and the screen images were made for a %d%% "
		"render scale (%s) - no room was left for DLSS. Remaking them for %d%% for the rest of "
		"this session, then trying DLSS again.%s\n",
		used / 1073741824.0, budget / 1073741824.0, capacity,
		drs_on() ? "the top of the dynamic resolution range, drs_maxscale" :
		"photo mode's, pt_photo_mode_reserve 1", cap,
		drs_on() ? " Dynamic resolution and photo mode stay at or below it." :
		" Photo mode renders at it too.");
	return true;
}

/* The largest render extent DLSS evaluates without its feature being remade: the
   top of DRS's range, else viewsize - not photo mode's 100%, as photo mode
   bypasses DLSS (accumulation_bypasses_dlss). DLSSFeatureResolution makes the
   feature for this, or for the frame's own extent where that is larger. */
void vkpt_dlss_input_capacity(int *width, int *height)
{
	const int scale = drs_on() ? max(cvar_drs_minscale->integer, drs_max_scale())
	                           : scr_viewsize->integer;
	const VkExtent2D e = scaled_extent(scale);
	*width = (int)e.width;
	*height = (int)e.height;
}

// Width of one path-tracer field. The two fields are packed side by side into the
// screen images, field 1 starting at this x offset.
//   classic checkerboard:  width/2, each field holds one checkerboard half
//   full-resolution split: width,   each field is a full layer of the whole screen
uint32_t vkpt_pt_field_width(void)
{
	return DLSSSplitFieldsEnabled() ? qvk.extent_render.width : (qvk.extent_render.width / 2);
}

// Total packed width of the path-tracer screen images (both fields).
static uint32_t get_pt_packed_width(void)
{
	return vkpt_pt_field_width() * 2;
}

static VkExtent2D get_screen_image_extent(void)
{
	// the largest render extent (render_scale_capacity), not the one in use
	const VkExtent2D capacity = scaled_extent(render_scale_capacity());
	VkExtent2D result;
	if (drs_on())
	{
		result = capacity;
	}
	else
	{
		result.width = max(capacity.width, qvk.extent_unscaled.width);
		result.height = max(capacity.height, qvk.extent_unscaled.height);
	}

	// With full-resolution fields the screen images must hold two width x height layers
	// side by side. At the usual DLSS scales this is at or below what the images were
	// already allocated at (Performance: 2 * 50% == 100% of the output width). Two of
	// the LARGEST render width: from the current one (until 11-06), every DRS step up
	// past 50% remade the images.
	if (DLSSSplitFieldsEnabled())
		result.width = max(result.width, capacity.width * 2);

	result.width = (result.width + 1) & ~1;

	return result;
}

/* The TAA-sized images (TAA_OUTPUT and DLSS's inputs, IMG_WIDTH_TAA). Under DLSS
   the render extent's - the largest one (render_scale_capacity), which it moves
   inside: until 11-06 the one in use, so a scale change either remade them (D3D12)
   or left them at the size of the last rebuild (Vulkan). Without DLSS, TAA's
   output is the output's size, in images at least as large as the screen images.
   The UBO's taa_image_width/height are these: what the shaders' UVs divide by. */
static VkExtent2D get_taa_image_extent(VkExtent2D screen_images)
{
	if (DLSSEnabled())
		return scaled_extent(render_scale_capacity());

	VkExtent2D result;
	result.width = max(screen_images.width, qvk.extent_unscaled.width);
	result.height = max(screen_images.height, qvk.extent_unscaled.height);
	return result;
}

// Pending DLSS/DLSS-RR history reset. DLSS exposes InReset for scene transitions
// (DLSS-RR guide 3.8); it used to be hard-coded to 0, so a map change, teleport or
// resolution change carried stale history into the new scene. Set on any event that
// invalidates temporal history, consumed once by the next DLSS evaluation.
static bool dlss_reset_history = true;
// The player setup preview has been running DLSS during photo mode - see the DLSS
// arm of R_RenderFrame_RTX.
static bool dlss_photo_preview_running = false;
// Same idea for frame generation: DLSS-G keeps its own history of the previous
// backbuffer, so it needs telling when that history is meaningless.
static bool dlssg_reset_history = true;
// And for DLSS 5 Neural Rendering, which keeps temporal history of its own output.
static bool dlss5_reset_history = true;

/* Smoothed interval between RENDERED frames, in microseconds, with the presentation
   stall already subtracted - i.e. what the GPU can actually do, not the cadence the
   pacer imposed. File scope because the frame-budget decision below needs last frame's
   value before the schedule recomputes it. */
static double fg_render_interval_us = 0.0;

/* The RAW frame interval, stall included - i.e. actual wall-clock time per rendered frame.
   Kept separate from fg_render_interval_us because the two answer different questions and
   conflating them is what left presents 9.9 ms late even after the lead was raised: the
   SLOT wants the stall removed (how fast could we go), the LEAD wants it left in (how long
   until this frame's GPU work is actually finished). The corrected figure is always the
   smaller of the two, so using it for the lead under-anchors the group by exactly the
   stall - and every present in it then falls due before the GPU is done. */
static double fg_frame_interval_us = 0.0;

/* What each swapchain image was last WRITTEN as, recorded at blit time and reported by the
   dump. The index log says the real frame is enqueued against a different image every group,
   and the dump says every image holds generated content; both cannot be true, so stop
   correlating them by hand and have the code state which write happened last. */
#define FG_ROLE_NONE 0
#define FG_ROLE_GEN  1
#define FG_ROLE_REAL 2
static uint8_t fg_image_role[16];
static unsigned int fg_dump_run = 0;

void vkpt_dlss_request_history_reset(void)
{
	dlss_reset_history = true;
	dlssg_reset_history = true;
	dlss5_reset_history = true;
}

// DLSS 5's history reset for this frame (DLSS5Apply's resetHistory), taken once: both
// renderers' evaluations ask
bool vkpt_dlss5_take_history_reset(void)
{
	const bool reset = dlss5_reset_history;
	dlss5_reset_history = false;
	return reset;
}

/* Radiance cache (pt_sharc): zero it before its next use. Set for the first frame,
   a new map, and whenever it has been off (disabled, or photo mode) - entries from
   before that describe lighting that may no longer exist. */
static bool sharc_clear_pending = true;
// pt_caustics 2's grid (caustics.c), the same rule: empty after a map load or a spell off
static bool caustics_clear_pending = true;

/* dlss_reset_history, consumed by the frame that evaluates DLSS (both renderers):
   whether it starts its history afresh.

   The player setup preview opened from PHOTO MODE is the only frame that reaches DLSS
   during the pause: the world frames around it bypass it (accumulation_bypasses_dlss),
   and every one of them asks for a history reset for the first frame after the pause.
   That reset is the world's, not the preview's - taking it restarted RR on every
   preview frame. The preview resets once, on its first frame (what RR holds then is
   the pre-pause world), and leaves the flag standing for the world. */
static bool is_accumulation_rendering_active(void);
bool vkpt_dlss_take_history_reset(bool render_world)
{
	const bool photo_preview = !render_world && is_accumulation_rendering_active();
	bool reset = dlss_reset_history;
	if (photo_preview) {
		reset = !dlss_photo_preview_running;
		dlss_photo_preview_running = true;
	} else {
		dlss_reset_history = false;
		dlss_photo_preview_running = false;
	}
	return reset;
}

/* ...and its frame generation's dlssg_reset_history, as R_EndFrame_RTX consumes it at
   DLSSGApply. */
bool vkpt_dlssg_take_history_reset(void)
{
	const bool reset = dlssg_reset_history;
	dlssg_reset_history = false;
	return reset;
}

void vkpt_reset_accumulation()
{
	num_accumulated_frames = 0;
	vkpt_dlss_request_history_reset();
}

void
vkpt_compute_extents(void)
{
	qvk.extent_render = get_render_extent();
	qvk.extent_screen_images = get_screen_image_extent();
	qvk.gpu_slice_width = (get_pt_packed_width() + qvk.device_count - 1) / qvk.device_count;
	qvk.extent_taa_images = get_taa_image_extent(qvk.extent_screen_images);
}

/* The images the UBO names by index whatever the map: the water normal map
   (water.glsl's get_water_normal). Both backends call it once their texture
   upload works - vkpt_initialize_all here, the D3D12 renderer from
   d3d12_frontend_world_init. Before it, prepare_ubo names image 0. */
void
vkpt_find_permanent_images(void)
{
	water_normal_texture = IMG_Find("textures/water_n.tga", IT_SKIN, IF_PERMANENT);
}

VkResult
vkpt_initialize_all(VkptInitFlags_t init_flags)
{
	vkpt_device_wait_idle();

	vkpt_compute_extents();

	for(int i = 0; i < LENGTH(vkpt_initialization); i++) {
		VkptInit_t *init = vkpt_initialization + i;
		if((init->flags & init_flags) != init_flags)
			continue;
		
		// some entries will respond to multiple events --- do not initialize twice
		if (init->is_initialized)
			continue;

		init->is_initialized = init->initialize
			? (init->initialize() == VK_SUCCESS)
			: 1;
		assert(init->is_initialized);

		if (!init->is_initialized)
		  Com_Error(ERR_FATAL, "Couldn't initialize %s.\n", init->name);
	}

	if ((VKPT_INIT_DEFAULT & init_flags) == init_flags)
	{
		if (!initialize_transparency())
			return VK_RESULT_MAX_ENUM;

		vkpt_blood_initialize();
	}

	vkpt_textures_prefetch();

	vkpt_find_permanent_images();

	//char* vkExtensions = GetDLSSVulkanInstanceExtensions();
	//char* dlssExtensions = GetDLSSVulkanDeviceExtensions();

	return VK_SUCCESS;
}

VkResult
vkpt_destroy_all(VkptInitFlags_t destroy_flags)
{
	vkpt_device_wait_idle();

	for(int i = LENGTH(vkpt_initialization) - 1; i >= 0; i--) {
		VkptInit_t *init = vkpt_initialization + i;
		if((init->flags & destroy_flags) != destroy_flags)
			continue;
		
		// some entries will respond to multiple events --- do not destroy twice
		if (!init->is_initialized)
			continue;

		init->is_initialized = init->destroy
			? !(init->destroy() == VK_SUCCESS)
			: 0;
		assert(!init->is_initialized);
	}

	if ((VKPT_INIT_DEFAULT & destroy_flags) == destroy_flags)
	{
		destroy_transparency();
		vkpt_blood_destroy();
		vkpt_light_buffers_destroy();
	}

	return VK_SUCCESS;
}

void
vkpt_reload_shader(void)
{
	char buf[1024];
#ifdef _WIN32
	FILE *f = _popen("compile_shaders.bat", "r");
#else
	FILE *f = popen("make -j compile_shaders", "r");
#endif
	if(f) {
		while(fgets(buf, sizeof buf, f)) {
			Com_Printf("%s", buf);
		}
#ifdef _WIN32
		_pclose(f);
#else
		pclose(f);
#endif
	}

	vkpt_destroy_shader_modules();
	vkpt_load_shader_modules();

	vkpt_destroy_all(VKPT_INIT_RELOAD_SHADER);
	vkpt_initialize_all(VKPT_INIT_RELOAD_SHADER);
}

static void vkpt_reload_textures(void)
{
	IMG_ReloadAll();
}

//
//
//

vkpt_refdef_t vkpt_refdef = {
	.z_near = 1.0f,
	.z_far  = 4096.0f,
};

QVK_t qvk = {
	.win_width          = 1920,
	.win_height         = 1080,
	.frame_counter      = 0,
};

#define VK_EXTENSION_DO(a) PFN_##a q##a = 0;
LIST_EXTENSIONS_ACCEL_STRUCT
LIST_EXTENSIONS_RAY_PIPELINE
LIST_EXTENSIONS_DEBUG
LIST_EXTENSIONS_INSTANCE
LIST_EXTENSIONS_DEVICE_FAULT
LIST_EXTENSIONS_CHECKPOINTS
LIST_EXTENSIONS_PTLAS
LIST_EXTENSIONS_CLUSTERS
#undef VK_EXTENSION_DO

const char *vk_validation_layers[] = {
	"VK_LAYER_KHRONOS_validation"
};

const char *vk_requested_instance_extensions[] = {
	VK_EXT_DEBUG_UTILS_EXTENSION_NAME,
	VK_EXT_DEBUG_REPORT_EXTENSION_NAME,
	// Required by VK_EXT_full_screen_exclusive.
	VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME,
#ifdef VKPT_DEVICE_GROUPS
	VK_KHR_DEVICE_GROUP_CREATION_EXTENSION_NAME,
#endif
};

// VK_EXT_swapchain_colorspace was found and enabled on the instance (init_vulkan)
static bool inst_swapchain_colorspace = false;

const char *vk_requested_device_extensions_common[] = {
	VK_KHR_SWAPCHAIN_EXTENSION_NAME,
	// DLSS Frame Generation needs vkCmdPushDescriptorSetKHR. Without this the FG
	// snippet logs "Failed to load VK device function: vkCmdPushDescriptorSetKHR"
	// at NGX init, and create/evaluate fail later.
	VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME,
#ifdef VKPT_DEVICE_GROUPS
	VK_KHR_DEVICE_GROUP_EXTENSION_NAME,
	VK_KHR_BIND_MEMORY_2_EXTENSION_NAME,
#endif
};

const char *vk_requested_device_extensions_ray_pipeline[] = {
	VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME,
	VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
	VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME,
	VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
	VK_KHR_SHADER_NON_SEMANTIC_INFO_EXTENSION_NAME,
};

const char* vk_requested_device_extensions_ray_query[] = {
	VK_KHR_RAY_QUERY_EXTENSION_NAME,
	VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
	VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
	VK_KHR_SHADER_NON_SEMANTIC_INFO_EXTENSION_NAME,
};

/* Needed by NGX (DLSS, DLSS-G, DLSS 5). NVIDIA-only, so they are requested only when the
   picked device has them - asking for them unconditionally made vkCreateDevice fail with
   VK_ERROR_EXTENSION_NOT_PRESENT on AMD. See qvk.supports_ngx. */
const char *vk_requested_device_extensions_ngx[] = {
	VK_NVX_BINARY_IMPORT,
	VK_NVX_IMAGE_VIEW_HANDLE
};

const char *vk_requested_device_extensions_debug[] = {
	VK_EXT_DEBUG_MARKER_EXTENSION_NAME,
};

static const VkApplicationInfo vk_app_info = {
	.sType              = VK_STRUCTURE_TYPE_APPLICATION_INFO,
	.pApplicationName   = "quake 2 pathtracing",
	.applicationVersion = VK_MAKE_VERSION(1, 0, 0),
	.pEngineName        = "vkpt",
	.engineVersion      = VK_MAKE_VERSION(1, 0, 0),
	.apiVersion         = VK_API_VERSION_1_2,
};

/* use this to override file names */
static const char *shader_module_file_names[NUM_QVK_SHADER_MODULES];

void
get_vk_extension_list(
		const char *layer,
		uint32_t *num_extensions,
		VkExtensionProperties **ext)
{
	_VK(vkEnumerateInstanceExtensionProperties(layer, num_extensions, NULL));
	*ext = malloc(sizeof(**ext) * *num_extensions);
	_VK(vkEnumerateInstanceExtensionProperties(layer, num_extensions, *ext));
}

void
get_vk_layer_list(
		uint32_t *num_layers,
		VkLayerProperties **ext)
{
	_VK(vkEnumerateInstanceLayerProperties(num_layers, NULL));
	*ext = malloc(sizeof(**ext) * *num_layers);
	_VK(vkEnumerateInstanceLayerProperties(num_layers, *ext));
}

/*
=================
Address binding log

A ring of the most recent memory bind/unbind events reported through
VK_EXT_device_address_binding_report - every buffer, image and driver-internal
allocation, not only the buffers vk_util.c's registry knows about. The first
device loss this was added for faulted in a gap between two model vertex
buffers that no engine buffer had ever occupied; this is what can name it.
=================
*/
typedef struct {
	VkDeviceAddress address;
	VkDeviceSize    size;
	uint64_t        handle;
	uint64_t        frame;
	VkObjectType    object_type;
	bool            unbind;
	bool            internal;       // driver-internal allocation
	char            name[48];
} binding_event_t;

#define MAX_BINDING_EVENTS 16384
static binding_event_t binding_events[MAX_BINDING_EVENTS];
static uint64_t        num_binding_events;

static const char* object_type_name(VkObjectType type)
{
	switch (type)
	{
	case VK_OBJECT_TYPE_BUFFER:                     return "buffer";
	case VK_OBJECT_TYPE_IMAGE:                      return "image";
	case VK_OBJECT_TYPE_DEVICE_MEMORY:              return "device memory";
	case VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_KHR: return "accel struct";
	default:                                        return "object";
	}
}

static void record_address_binding(const VkDebugUtilsMessengerCallbackDataEXT* callback_data)
{
	const VkDeviceAddressBindingCallbackDataEXT* b = NULL;

	for (const VkBaseInStructure* s = callback_data->pNext; s; s = s->pNext)
		if (s->sType == VK_STRUCTURE_TYPE_DEVICE_ADDRESS_BINDING_CALLBACK_DATA_EXT)
			b = (const VkDeviceAddressBindingCallbackDataEXT*)s;
	if (!b)
		return;

	binding_event_t* e = &binding_events[num_binding_events++ % MAX_BINDING_EVENTS];
	memset(e, 0, sizeof(*e));
	e->address = b->baseAddress;
	e->size = b->size;
	e->unbind = b->bindingType == VK_DEVICE_ADDRESS_BINDING_TYPE_UNBIND_EXT;
	e->internal = !!(b->flags & VK_DEVICE_ADDRESS_BINDING_INTERNAL_OBJECT_BIT_EXT);
	e->frame = qvk.frame_counter;
	if (callback_data->objectCount)
	{
		const VkDebugUtilsObjectNameInfoEXT* obj = &callback_data->pObjects[0];
		e->handle = obj->objectHandle;
		e->object_type = obj->objectType;
		if (obj->pObjectName)
			Q_strlcpy(e->name, obj->pObjectName, sizeof(e->name));
	}
}

/* Name every bound range that overlaps [lo, hi), newest first. An UNBIND is as
   interesting as a bind: a write into memory whose owner has just gone away. */
static void report_address_bindings(VkDeviceAddress address, VkDeviceSize precision)
{
	if (!qvk.supports_address_binding_report)
	{
		Com_EPrintf("    (no address binding log: VK_EXT_device_address_binding_report unavailable)" "\n");
		return;
	}

	VkDeviceAddress lo = precision ? (address & ~(precision - 1)) : address;
	VkDeviceAddress hi = lo + (precision ? precision : 1);
	uint64_t first = num_binding_events > MAX_BINDING_EVENTS ? num_binding_events - MAX_BINDING_EVENTS : 0;
	int shown = 0;

	for (uint64_t n = num_binding_events; n-- > first && shown < 12; )
	{
		const binding_event_t* e = &binding_events[n % MAX_BINDING_EVENTS];
		if (e->address >= hi || e->address + e->size <= lo)
			continue;

		Com_EPrintf("    %s %s%s '%s' 0x%llx 0x%016llx..0x%016llx (%llu bytes), offset %+lld, frame %llu" "\n",
			e->unbind ? "UNBOUND" : "bound  ", e->internal ? "driver-internal " : "",
			object_type_name(e->object_type), e->name[0] ? e->name : "unnamed",
			(unsigned long long)e->handle, (unsigned long long)e->address,
			(unsigned long long)(e->address + e->size), (unsigned long long)e->size,
			(long long)(address - e->address), (unsigned long long)e->frame);
		shown++;
	}

	if (!shown)
		Com_EPrintf("    no bind or unbind in the last %llu events touched this address" "\n",
			(unsigned long long)(num_binding_events - first));
}

static VKAPI_ATTR VkBool32 VKAPI_CALL
vk_debug_callback(
		VkDebugUtilsMessageSeverityFlagBitsEXT severity,
		VkDebugUtilsMessageTypeFlagsEXT type,
		const VkDebugUtilsMessengerCallbackDataEXT* callback_data,
		void *user_data)
{
	// address-binding reports are bookkeeping for device-lost reports, not errors
	if (type & VK_DEBUG_UTILS_MESSAGE_TYPE_DEVICE_ADDRESS_BINDING_BIT_EXT)
	{
		record_address_binding(callback_data);
		return VK_FALSE;
	}

	Com_EPrintf("validation layer %i %i: %s\n", (int32_t)type, (int32_t)severity,  callback_data->pMessage);
	debug_output("Vulkan error: %s\n", callback_data->pMessage);

	if (callback_data->cmdBufLabelCount)
	{
		Com_EPrintf("~~~ ");
		for (uint32_t i = 0; i < callback_data->cmdBufLabelCount; ++i)
		{
			const VkDebugUtilsLabelEXT* label = &callback_data->pCmdBufLabels[i];
			Com_EPrintf("%s ~ ", label->pLabelName);
		}
		Com_EPrintf("\n");
	}

	if (callback_data->objectCount)
	{
		for (uint32_t i = 0; i < callback_data->objectCount; ++i)
		{
			const VkDebugUtilsObjectNameInfoEXT* obj = &callback_data->pObjects[i];
			Com_EPrintf("--- %s %i\n", obj->pObjectName, (int32_t)obj->objectType);
		}
	}

	Com_EPrintf("\n");
	return VK_FALSE;
}

VkResult
qvkCreateDebugUtilsMessengerEXT(
		VkInstance instance,
		const VkDebugUtilsMessengerCreateInfoEXT* pCreateInfo,
		const VkAllocationCallbacks* pAllocator,
		VkDebugUtilsMessengerEXT* pCallback)
{
	PFN_vkCreateDebugUtilsMessengerEXT func = (PFN_vkCreateDebugUtilsMessengerEXT)
		vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT");
	if(func)
		return func(instance, pCreateInfo, pAllocator, pCallback);
	return VK_ERROR_EXTENSION_NOT_PRESENT;
}

VkResult
qvkDestroyDebugUtilsMessengerEXT(
		VkInstance instance,
		VkDebugUtilsMessengerEXT callback,
		const VkAllocationCallbacks* pAllocator)
{
	PFN_vkDestroyDebugUtilsMessengerEXT func = (PFN_vkDestroyDebugUtilsMessengerEXT)
		vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT");
	if(func) {
		func(instance, callback, pAllocator);
		return VK_SUCCESS;
	}
	return VK_ERROR_EXTENSION_NOT_PRESENT;
}

static const char *color_space_name(VkColorSpaceKHR cs)
{
	switch (cs) {
	case VK_COLOR_SPACE_SRGB_NONLINEAR_KHR:          return "SRGB_NONLINEAR";
	case VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT:    return "EXTENDED_SRGB_LINEAR (scRGB)";
	case VK_COLOR_SPACE_EXTENDED_SRGB_NONLINEAR_EXT: return "EXTENDED_SRGB_NONLINEAR";
	case VK_COLOR_SPACE_HDR10_ST2084_EXT:            return "HDR10_ST2084";
	case VK_COLOR_SPACE_BT2020_LINEAR_EXT:           return "BT2020_LINEAR";
	case VK_COLOR_SPACE_DISPLAY_P3_NONLINEAR_EXT:    return "DISPLAY_P3_NONLINEAR";
	case VK_COLOR_SPACE_PASS_THROUGH_EXT:            return "PASS_THROUGH";
	default:                                         return NULL;
	}
}

/* Issue #33: "no supported surface format" told us nothing about what the driver DID
   offer, so every report needed a vulkaninfo round trip. Print the list, plus whether
   the colour-space extension was on, which together settle it from one screenshot. */
static void log_surface_formats(const VkSurfaceFormatKHR fmts[], uint32_t num)
{
	Com_Printf("Surface formats the driver offers (%u, VK_EXT_swapchain_colorspace %s):\n",
		num, inst_swapchain_colorspace ? "enabled" : "NOT available");
	for (uint32_t i = 0; i < num; i++) {
		const char *cs = color_space_name(fmts[i].colorSpace);
		if (cs)
			Com_Printf("  %s / %s\n", qvk_format_to_string(fmts[i].format), cs);
		else
			Com_Printf("  %s / color space %d\n", qvk_format_to_string(fmts[i].format), (int)fmts[i].colorSpace);
	}
	Com_Printf("HDR needs R16G16B16A16_SFLOAT / EXTENDED_SRGB_LINEAR (scRGB), or a 10-bit format in HDR10_ST2084"
		"%s. vid_rtx 3 (D3D12) presents HDR through DXGI instead.\n",
		(cvar_hdr_format && cvar_hdr_format->integer == 1) ? " (off: vid_hdr_format 1)" : "");
}

static bool pick_surface_format_scrgb(picked_surface_format_t* picked_fmt, const VkSurfaceFormatKHR avail_surface_formats[], size_t num_avail_surface_formats)
{
	for(int j = 0; j < num_avail_surface_formats; j++) {
		if(avail_surface_formats[j].format == VK_FORMAT_R16G16B16A16_SFLOAT
			&& avail_surface_formats[j].colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT) {
			picked_fmt->surface_fmt = avail_surface_formats[j];
			picked_fmt->swapchain_view_fmt = avail_surface_formats[j].format;
			picked_fmt->hdr10 = false;
			return true;
		}
	}
	return false;
}

/* Issue #33: a driver that stops offering scRGB still offers HDR10, so that is the
   fallback (vid_hdr_format 0). The renderer keeps drawing scRGB either way; under
   HDR10 it draws into FP16 images of its own, which is what the view format and
   qvk.surf_format describe (create_swapchain). */
static bool pick_surface_format_hdr10(picked_surface_format_t* picked_fmt, const VkSurfaceFormatKHR avail_surface_formats[], size_t num_avail_surface_formats)
{
	if (!vkpt_hdr10_pick_format(avail_surface_formats, (uint32_t)num_avail_surface_formats, &picked_fmt->surface_fmt))
		return false;
	picked_fmt->swapchain_view_fmt = VK_FORMAT_R16G16B16A16_SFLOAT;
	picked_fmt->hdr10 = true;
	return true;
}

static bool pick_surface_format_hdr(picked_surface_format_t* picked_fmt, const VkSurfaceFormatKHR avail_surface_formats[], size_t num_avail_surface_formats)
{
	const int mode = cvar_hdr_format ? cvar_hdr_format->integer : 0;

	if (mode == 2)
		return pick_surface_format_hdr10(picked_fmt, avail_surface_formats, num_avail_surface_formats)
		    || pick_surface_format_scrgb(picked_fmt, avail_surface_formats, num_avail_surface_formats);
	if (mode == 1)
		return pick_surface_format_scrgb(picked_fmt, avail_surface_formats, num_avail_surface_formats);
	return pick_surface_format_scrgb(picked_fmt, avail_surface_formats, num_avail_surface_formats)
	    || pick_surface_format_hdr10(picked_fmt, avail_surface_formats, num_avail_surface_formats);
}

static bool pick_surface_format_sdr(picked_surface_format_t* picked_fmt, const VkSurfaceFormatKHR avail_surface_formats[], size_t num_avail_surface_formats)
{
	struct {
		VkFormat format;
		VkFormat swapchain_view_fmt;
	} acceptable_formats[] = {
		{VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB},
		{VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_B8G8R8A8_SRGB},
		{VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB},
		{VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB},
	};

	for(int i = 0; i < LENGTH(acceptable_formats); i++) {
		for(int j = 0; j < num_avail_surface_formats; j++) {
			if(acceptable_formats[i].format == avail_surface_formats[j].format) {
				picked_fmt->surface_fmt = avail_surface_formats[j];
				picked_fmt->swapchain_view_fmt = acceptable_formats[i].swapchain_view_fmt;
				picked_fmt->hdr10 = false;
				return true;
			}
		}
	}
	return false;
}


/* The image count the app is ASKING for, or 0 for "no explicit request, use
   minImageCount + 1". Recorded at create time so the per-frame recreate check can
   compare request against request. Comparing a request against the CLAMPED result
   in qvk.surf_num_images would recreate the swapchain every single frame whenever
   the request cannot be honoured exactly - which the FG floor above makes easy to
   hit, since vid_swapchain_images is pinned to 2 in both q2config.cfg files. */
/* ARE THE GENERATED FRAMES ACTUALLY DIFFERENT IMAGES?

   Every diagnostic up to here answered "which swapchain image reached the display", never
   "is there anything new in it". pt_dlss_fg_debug paints over the content, so it cannot
   tell a working 2x from one presenting the same picture twice - and both look identical
   on a counter. The two symptoms that pacing has never explained, NO TEARING on real
   content and motion pinned to the base rate, are exactly what duplicated frames look
   like: a tear between two identical images is invisible.

   So compare the pixels. A small centre region of VKPT_IMG_DLSS_OUTPUT (the real frame
   DLSS-G is given) and of each DLSS_FG_OUTPUT is copied back and the fraction of differing
   16-bit components reported, with the real-vs-PREVIOUS-real figure alongside as the scale
   of genuine frame-to-frame change.

     gen-vs-real ~= 0%          -> generation is returning a copy. Pacing cannot fix that.
     gen-vs-real  <  real-vs-prev -> plausible: an interpolated frame sits BETWEEN them,
                                     so it should differ from the real frame by less than
                                     a whole frame of motion, and by clearly more than 0.

   Debug path, so it takes the cheap route: idle the device, one throwaway command buffer,
   read back, print. Once a second while pt_dlss_fg_compare is on. */

#define FG_CMP_W 256
#define FG_CMP_H 144
#define FG_CMP_BYTES (FG_CMP_W * FG_CMP_H * 8)   /* rgba16f */

/* THE IMAGE READS, per renderer: RGBA16F texels of a VKPT_IMG_* image's w x h region at
   (x, y), packed into `out`, the GPU idle around it. Vulkan's, or the D3D12 renderer's
   (vkpt_fg_debug_frames). */
static bool fg_vulkan_read(int image, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint16_t *out)
{
	const VkDeviceSize bytes = (VkDeviceSize)w * h * 8;
	BufferResource_t staging;
	if (buffer_create(&staging, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
		!= VK_SUCCESS)
		return false;

	const VkImage img = qvk.images[image];
	vkpt_device_wait_idle();

	VkCommandBuffer cmd = vkpt_begin_command_buffer(&qvk.cmd_buffers_graphics);

	VkImageSubresourceRange range = {
		.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
		.baseMipLevel = 0, .levelCount = 1,
		.baseArrayLayer = 0, .layerCount = 1,
	};

	IMAGE_BARRIER(cmd,
		.image = img, .subresourceRange = range,
		.srcAccessMask = 0, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_GENERAL,
		.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

	VkBufferImageCopy copy = {
		.bufferOffset = 0,
		.bufferRowLength = 0,
		.bufferImageHeight = 0,
		.imageSubresource = {
			.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
			.mipLevel = 0, .baseArrayLayer = 0, .layerCount = 1,
		},
		.imageOffset = { (int32_t)x, (int32_t)y, 0 },
		.imageExtent = { w, h, 1 },
	};
	vkCmdCopyImageToBuffer(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		staging.buffer, 1, &copy);

	IMAGE_BARRIER(cmd,
		.image = img, .subresourceRange = range,
		.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT, .dstAccessMask = 0,
		.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		.newLayout = VK_IMAGE_LAYOUT_GENERAL);

	vkpt_submit_command_buffer_simple(cmd, qvk.queue_graphics, false);
	vkpt_device_wait_idle();

	bool ok = false;
	void *mapped = buffer_map(&staging);
	if (mapped) {
		memcpy(out, mapped, (size_t)bytes);
		buffer_unmap(&staging);
		ok = true;
	}
	buffer_destroy(&staging);
	return ok;
}

static vkpt_fg_read_t fg_read = fg_vulkan_read;

// the middle FG_CMP_W x FG_CMP_H of the output
static bool fg_cmp_read_region(int image, void *out)
{
	VkExtent2D ext = GetDLSSExtent();
	if (ext.width < FG_CMP_W || ext.height < FG_CMP_H)
		return false;
	return fg_read(image, (ext.width - FG_CMP_W) / 2, (ext.height - FG_CMP_H) / 2, FG_CMP_W, FG_CMP_H, out);
}

/* rgba16f -> float. Needed because the first version of this compared RAW BITS, which
   saturated uselessly: every reading came back ~75.00%, i.e. all three colour components
   of every pixel differed and only alpha matched. In a path-traced image essentially no
   pixel is ever bit-identical to another frame, so "do the bits differ" cannot tell a
   real interpolation from a near-copy with denoiser noise on top. Magnitude can. */
static float fg_half_to_float(uint16_t h)
{
	uint32_t sign = (uint32_t)(h >> 15) & 1u;
	uint32_t exp  = (uint32_t)(h >> 10) & 0x1Fu;
	uint32_t mant = (uint32_t)h & 0x3FFu;
	uint32_t bits;

	if (exp == 0) {
		if (mant == 0) {
			bits = sign << 31;
		} else {
			exp = 127 - 15 + 1;
			while (!(mant & 0x400u)) { mant <<= 1; exp--; }
			mant &= 0x3FFu;
			bits = (sign << 31) | (exp << 23) | (mant << 13);
		}
	} else if (exp == 31) {
		bits = (sign << 31) | 0x7F800000u | (mant << 13);
	} else {
		bits = (sign << 31) | ((exp + 127 - 15) << 23) | (mant << 13);
	}

	float out;
	memcpy(&out, &bits, sizeof(out));
	return out;
}

/* Mean pixel VALUE over RGB. The difference alone cannot tell "these images hold
   different content" from "my reader is looking at the wrong memory": a steady gen-vs-real
   difference of 12.5 against a 0.07 frame step is far too large to be interpolation error,
   yet both images go through the same blit to an 8-bit swapchain, where anything near 12
   would clamp to solid white - and the screen is not white. One of those two facts has to
   give, and the means say which. */
static double fg_cmp_mean_value(const uint16_t *a)
{
	const size_t pixels = FG_CMP_W * FG_CMP_H;
	double sum = 0.0;
	size_t counted = 0;

	for (size_t p = 0; p < pixels; p++) {
		for (int ch = 0; ch < 3; ch++) {
			float f = fg_half_to_float(a[p * 4 + ch]);
			if (!isfinite(f))
				continue;
			sum += (double)f;
			counted++;
		}
	}

	return counted ? sum / (double)counted : 0.0;
}

/* Mean absolute difference over the RGB components. Alpha is skipped - it is a constant
   1.0 and including it just dilutes the number by a quarter. */
static double fg_cmp_mean_abs_diff(const uint16_t *a, const uint16_t *b)
{
	const size_t pixels = FG_CMP_W * FG_CMP_H;
	double sum = 0.0;
	size_t counted = 0;

	for (size_t p = 0; p < pixels; p++) {
		for (int ch = 0; ch < 3; ch++) {
			float fa = fg_half_to_float(a[p * 4 + ch]);
			float fb = fg_half_to_float(b[p * 4 + ch]);
			if (!isfinite(fa) || !isfinite(fb))
				continue;
			sum += fabs((double)fa - (double)fb);
			counted++;
		}
	}

	return counted ? sum / (double)counted : 0.0;
}

/* WRITE THE ACTUAL IMAGES OUT. `pt_dlss_fg_dump 1`, one shot.

   Statistics took this as far as they can: with a static camera the generated frame is 26%
   darker than the real one and differs from it by more than its own mean value, which says
   "different content" without saying what. Two PNGs answer in a glance what another metric
   would take another round to argue about.

   Written as linear -> sRGB, matching what the swapchain blit does: the vkCmdBlitImage
   target is a _SRGB format, so the encode happens on write and these float images are
   LINEAR display-referred. A mean of 0.03 linear is about 0.19 sRGB, which is an ordinary
   dark Quake scene rather than the near-black the raw number suggests. */
extern int stbi_write_png(char const *filename, int w, int h, int comp,
                          const void *data, int stride_in_bytes);

static void fg_dump_write_png(const char *name, const uint16_t *src, int w, int h)
{
	byte *rgb = Z_Malloc((size_t)w * h * 3);
	if (!rgb)
		return;

	for (int i = 0; i < w * h; i++) {
		for (int ch = 0; ch < 3; ch++) {
			float v = fg_half_to_float(src[(size_t)i * 4 + ch]);
			if (!isfinite(v) || v < 0.0f) v = 0.0f;
			if (v > 1.0f) v = 1.0f;
			/* sRGB encode, the same curve the _SRGB blit target applies. */
			float e = (v <= 0.0031308f) ? (v * 12.92f)
			                            : (1.055f * powf(v, 1.0f / 2.4f) - 0.055f);
			rgb[(size_t)i * 3 + ch] = (byte)(e * 255.0f + 0.5f);
		}
	}

	if (stbi_write_png(name, w, h, 3, rgb, w * 3))
		Com_Printf("DLSS-G: wrote %s (%dx%d)\n", name, w, h);
	else
		Com_EPrintf("DLSS-G: failed to write %s\n", name);

	Z_Free(rgb);
}

static bool fg_dump_read_full(int image, uint16_t *out, VkExtent2D ext)
{
	return fg_read(image, 0, 0, ext.width, ext.height, out);
}

/* GROUND TRUTH: the swapchain image itself, i.e. exactly what was put on the screen.

   Added because Matt reported that fgdump_real.png does NOT look like the game - the
   generated frame looked closer. That contradicts the assumption the other two dumps rest
   on, namely that VKPT_IMG_DLSS_OUTPUT converted linear->sRGB is what the display shows.
   The swapchain is a _SRGB format so vkCmdBlitImage applies exactly that encode, and the
   two should match. One of those steps is wrong and this says which, without guessing:
   whatever is in here IS what was displayed.

   Read at dump time it holds the PREVIOUS frame's presented content, which is fine - the
   question is what the game looks like, not which frame. Already 8-bit encoded, so it is
   copied straight out with no transfer applied. */
/* EVERY swapchain image, not just the current one.

   The single-image version was NOT ground truth, and reading it as such inverted the
   whole diagnosis: at 2x the generated frame is blitted into the image acquired in
   BeginFrame, so `qvk.current_swap_chain_image_index` at dump time names an image that
   last held a GENERATED frame. It matching the generated dump proved nothing.

   Dumping all of them does answer it, because both kinds are in there: if some look like
   the real frame and some like the generated one, both are reaching the screen. If they
   ALL look generated, real frames are never presented - which is what Matt has said from
   the start. */
static void fg_dump_swapchain_image(uint32_t index)
{
	VkExtent2D ext = qvk.extent_unscaled;
	VkDeviceSize bytes = (VkDeviceSize)ext.width * ext.height * 4;

	BufferResource_t staging;
	if (buffer_create(&staging, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
		!= VK_SUCCESS)
		return;

	VkImage img = qvk.swap_chain_images[index];

	vkpt_device_wait_idle();
	VkCommandBuffer cmd = vkpt_begin_command_buffer(&qvk.cmd_buffers_graphics);

	VkImageSubresourceRange range = {
		.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
		.baseMipLevel = 0, .levelCount = 1,
		.baseArrayLayer = 0, .layerCount = 1,
	};

	IMAGE_BARRIER(cmd,
		.image = img, .subresourceRange = range,
		.srcAccessMask = 0, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
		.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

	VkBufferImageCopy copy = {
		.bufferOffset = 0, .bufferRowLength = 0, .bufferImageHeight = 0,
		.imageSubresource = {
			.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
			.mipLevel = 0, .baseArrayLayer = 0, .layerCount = 1,
		},
		.imageOffset = { 0, 0, 0 },
		.imageExtent = { ext.width, ext.height, 1 },
	};
	vkCmdCopyImageToBuffer(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		staging.buffer, 1, &copy);

	IMAGE_BARRIER(cmd,
		.image = img, .subresourceRange = range,
		.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT, .dstAccessMask = 0,
		.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);

	vkpt_submit_command_buffer_simple(cmd, qvk.queue_graphics, false);
	vkpt_device_wait_idle();

	byte *src = buffer_map(&staging);
	if (src) {
		byte *rgb = Z_Malloc((size_t)ext.width * ext.height * 3);
		if (rgb) {
			bool bgr = (qvk.surf_format.format == VK_FORMAT_B8G8R8A8_SRGB
			         || qvk.surf_format.format == VK_FORMAT_B8G8R8A8_UNORM);
			for (size_t i = 0; i < (size_t)ext.width * ext.height; i++) {
				byte a = src[i * 4 + 0];
				byte b = src[i * 4 + 1];
				byte c = src[i * 4 + 2];
				rgb[i * 3 + 0] = bgr ? c : a;
				rgb[i * 3 + 1] = b;
				rgb[i * 3 + 2] = bgr ? a : c;
			}
			char name[64];
			Q_snprintf(name, sizeof(name), "fgdump%u_swap%u.png", fg_dump_run, index);
			if (stbi_write_png(name, ext.width, ext.height, 3,
					rgb, ext.width * 3))
				Com_Printf("DLSS-G: wrote %s (%dx%d) last written as %s%s", name,
					ext.width, ext.height,
					index >= LENGTH(fg_image_role) ? "?" :
					fg_image_role[index] == FG_ROLE_GEN ? "GENERATED" :
					fg_image_role[index] == FG_ROLE_REAL ? "REAL" : "never",
					index == qvk.current_swap_chain_image_index ? " [current]\n" : "\n");
			Z_Free(rgb);
		}
		buffer_unmap(&staging);
	}

	buffer_destroy(&staging);
}

/* THE MOTION VECTORS DLSS-G IS HANDED, as a PNG plus numbers. `pt_dlss_fg_dump 2`.

   Written for the start-of-motion glitch: standing still, then moving, some objects hold
   their old position in the generated frame and pop into place on the real one. That is
   what a motion vector field that is zero (or a frame stale) on the FIRST moving frame
   would do, and it would be invisible in steady motion, where last frame's field is
   nearly this frame's. The dump runs before this frame's DLSS-G submit but after the TAA
   pass that writes VKPT_IMG_PT_DLSS_MOTION, so this is the field the current frame's
   Evaluate is about to read.

   Greyscale is |mv| in render pixels, 8 px = white. The console line gives the mean and
   max, and how many pixels are exactly zero - a stale field shows up there first. */
static void fg_dump_motion(void)
{
	VkExtent2D ext = qvk.extent_taa_output;
	uint16_t *mv = Z_Malloc((size_t)ext.width * ext.height * 8);
	byte *rgb = Z_Malloc((size_t)ext.width * ext.height * 3);
	if (!mv || !rgb) {
		Z_Free(mv);
		Z_Free(rgb);
		return;
	}

	if (fg_dump_read_full(VKPT_IMG_PT_DLSS_MOTION, mv, ext)) {
		double sum = 0.0, sumx = 0.0, sumy = 0.0;
		float maxmag = 0.0f;
		size_t zeros = 0, nonfinite = 0;
		const size_t n = (size_t)ext.width * ext.height;
		for (size_t i = 0; i < n; i++) {
			float x = fg_half_to_float(mv[i * 4 + 0]) * (float)ext.width;
			float y = fg_half_to_float(mv[i * 4 + 1]) * (float)ext.height;
			byte g = 0;
			if (!isfinite(x) || !isfinite(y)) {
				nonfinite++;
				g = 255;
			} else {
				float m = sqrtf(x * x + y * y);
				if (m == 0.0f) zeros++;
				sum += m; sumx += x; sumy += y;
				if (m > maxmag) maxmag = m;
				g = (byte)min(255.0f, m * (255.0f / 8.0f) + 0.5f);
			}
			rgb[i * 3 + 0] = rgb[i * 3 + 1] = rgb[i * 3 + 2] = g;
		}

		char name[64];
		Q_snprintf(name, sizeof(name), "fgdump%u_mv.png", fg_dump_run);
		stbi_write_png(name, ext.width, ext.height, 3, rgb, ext.width * 3);
		Com_Printf("DLSS-G: wrote %s - mv px mean |%.3f| avg (%.3f, %.3f) max %.2f, "
			"%.1f%% exactly zero, %zu non-finite\n", name, sum / (double)n,
			sumx / (double)n, sumy / (double)n, maxmag,
			100.0 * (double)zeros / (double)n, nonfinite);
	}

	Z_Free(mv);
	Z_Free(rgb);
}

static void fg_debug_dump_frames(unsigned int generated_count)
{
	static cvar_t *cv_dump = NULL;
	if (!cv_dump) cv_dump = Cvar_Get("pt_dlss_fg_dump", "0", 0);
	if (!cv_dump->integer)
		return;

	/* 2 = skip the swapchain images (seven full-size reads, slow enough to disturb the
	   next frame's timing) and add the motion vector field instead. */
	const int dump_mode = cv_dump->integer;
	Cvar_Set("pt_dlss_fg_dump", "0");   /* one shot */

	/* Each run gets its own prefix. The first control run was destroyed by the run
	   after it, which is exactly the comparison it existed to make. */
	fg_dump_run++;

	/* The frame number ties consecutive dumps to real frames. */
	Com_Printf("DLSS-G: dump %u at frame %llu\n", fg_dump_run,
		(unsigned long long)qvk.frame_counter);

	/* The swapchain images are Vulkan's to read; the D3D12 renderer dumps the rest. */
	if (dump_mode != 2 && fg_read == fg_vulkan_read)
		for (uint32_t i = 0; i < qvk.num_swap_chain_images; i++)
			fg_dump_swapchain_image(i);

	VkExtent2D ext = GetDLSSExtent();
	uint16_t *pixels = Z_Malloc((size_t)ext.width * ext.height * 8);
	if (pixels) {
		if (fg_dump_read_full(VKPT_IMG_DLSS_OUTPUT, pixels, ext))
			{
				char rname[64];
				Q_snprintf(rname, sizeof(rname), "fgdump%u_real.png", fg_dump_run);
				fg_dump_write_png(rname, pixels, ext.width, ext.height);
			}

		for (unsigned int i = 1; i <= generated_count; i++) {
			char name[64];
			Q_snprintf(name, sizeof(name), "fgdump%u_gen%u.png", fg_dump_run, i);
			if (fg_dump_read_full(DLSSGOutputImageIndex(i), pixels, ext))
				fg_dump_write_png(name, pixels, ext.width, ext.height);
		}
		Z_Free(pixels);
	}

	if (dump_mode == 2)
		fg_dump_motion();
}

static void fg_debug_compare_frames(unsigned int generated_count)
{
	static cvar_t *cv_cmp = NULL;
	if (!cv_cmp) cv_cmp = Cvar_Get("pt_dlss_fg_compare", "0", 0);
	if (!cv_cmp->integer || generated_count == 0)
		return;

	static uint16_t *real_now = NULL, *real_prev = NULL, *gen = NULL;
	if (!real_now) {
		real_now  = Z_Malloc(FG_CMP_BYTES);
		real_prev = Z_Malloc(FG_CMP_BYTES);
		gen       = Z_Malloc(FG_CMP_BYTES);
		if (!real_now || !real_prev || !gen)
			return;
	}

	/* TWO CONSECUTIVE FRAMES, not two samples a second apart.

	   The first version stored the previous SAMPLE as the reference, so "real-vs-prev"
	   described a second of motion rather than one frame, and the numbers were unusable
	   as a scale - sometimes far larger than a frame step, sometimes smaller if the view
	   had come back around. The gen1 > gen2 ordering was still meaningful because those
	   share one reference, but at 2x there is no ordering to check, which is exactly the
	   case that needed answering.

	   So arm on the trigger frame, capture the real image, and do the real work on the
	   NEXT frame - whose generated images interpolate between precisely those two. */
	static bool     armed = false;
	static uint64_t last_us = 0;
	uint64_t now = Sys_Microseconds();

	if (!armed) {
		if (last_us != 0 && now - last_us < 1000000)
			return;
		if (fg_cmp_read_region(VKPT_IMG_DLSS_OUTPUT, real_prev))
			armed = true;
		return;
	}

	armed = false;
	last_us = now;

	if (!fg_cmp_read_region(VKPT_IMG_DLSS_OUTPUT, real_now))
		return;

	double step = fg_cmp_mean_abs_diff(real_now, real_prev);

	/* DO NOT GATE ON MOTION. An earlier version rejected samples with step < 0.002 and
	   printed "move the camera" at a player who was moving the whole time - because these
	   are HDR LINEAR means of a small region, where the image mean itself is only ~0.006,
	   so an ordinary frame of motion measures 0.0002-0.006 in absolute terms. The
	   threshold was set from those numbers without noticing what scale they were on.

	   The gate was also unnecessary. It existed because the OLD readout divided by `step`,
	   which is what produced 8091% when step collapsed. `pos` below is self-normalising -
	   it divides by (a+b), not by step - so a small step costs precision, not validity.
	   Print the step so its size is visible, and flag the samples that are genuinely too
	   quiet to trust rather than discarding them. */
	char line[512];
	int off = Q_snprintf(line, sizeof(line),
		"DLSS-G compare: frame step %.5f%s |", step,
		(step < 0.0002) ? " (very low motion, noisy)" : "");

	for (unsigned int i = 1; i <= generated_count; i++) {
		if (!fg_cmp_read_region(DLSSGOutputImageIndex(i), gen))
			continue;

		/* WHERE THIS GENERATED FRAME SITS BETWEEN THE TWO REAL ONES.

		   pos = d(prevReal,gen) / (d(prevReal,gen) + d(gen,real)). Self-normalising, so
		   unlike the old "fraction of a frame step" it does not blow up when the motion
		   is small, and it is directly comparable between multipliers.

		   Generated frame k of N should sit at k/(N+1):
		     2x -> 50
		     3x -> 33, 67
		     4x -> 25, 50, 75

		   MEASURED 2026-09-02, before the create-time MultiFrameCount fix: 4x reported
		   50/50/50 - three copies of the 2x midpoint - which is what "hold, hold, hold,
		   JUMP" looks like from inside. This line is the number that says whether that
		   is fixed, and it is why the metric changed from the old ratio. */
		double a = fg_cmp_mean_abs_diff(real_prev, gen);
		double b = fg_cmp_mean_abs_diff(gen, real_now);
		double pos = (a + b) > 0.0 ? (a * 100.0 / (a + b)) : 0.0;

		off += Q_snprintf(line + off, sizeof(line) - off,
			" gen%u pos %.0f%% (want %.0f%%)",
			i, pos, (double)i * 100.0 / (double)(generated_count + 1));
	}

	Com_Printf("%s\n", line);
}

/* pt_dlss_fg_compare and pt_dlss_fg_dump for the D3D12 renderer: the same tools over its
   images, read by `read` once the frame's list has run (R_EndFrame_D3D12). Its swapchain
   is not dumped. */
bool vkpt_fg_debug_wanted(void)
{
	return Cvar_VariableInteger("pt_dlss_fg_compare") != 0 || Cvar_VariableInteger("pt_dlss_fg_dump") != 0;
}

void vkpt_fg_debug_frames(unsigned int generated, vkpt_fg_read_t read)
{
	if (!read)
		return;
	fg_read = read;
	fg_debug_compare_frames(generated);
	fg_debug_dump_frames(generated);
	fg_read = fg_vulkan_read;
}

/* Debug: paint the CURRENT swapchain image a solid colour. Used by pt_dlss_fg_debug to
   answer "are the generated frames actually reaching the display?" without argument - if
   they are, the screen strobes; if the picture looks normal, they never arrive. One
   colour per generated frame index, so at 4x/6x you can also see how many get through.
   vkpt_final_blit_simple leaves the swapchain image in PRESENT_SRC_KHR, so bounce it
   through TRANSFER_DST and put it back. */
static void
fg_debug_paint_current_swapchain_image(VkCommandBuffer cmd_buf, unsigned int gen_index)
{
	static const VkClearColorValue colours[] = {
		{ { 1.0f, 0.0f, 0.0f, 1.0f } },   // red
		{ { 0.0f, 1.0f, 0.0f, 1.0f } },   // green
		{ { 0.0f, 0.0f, 1.0f, 1.0f } },   // blue
		{ { 1.0f, 1.0f, 0.0f, 1.0f } },   // yellow
		{ { 1.0f, 0.0f, 1.0f, 1.0f } },   // magenta
	};

	VkImageSubresourceRange range = {
		.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
		.baseMipLevel   = 0,
		.levelCount     = 1,
		.baseArrayLayer = 0,
		.layerCount     = 1,
	};

	VkImage img = qvk.swap_chain_images[qvk.current_swap_chain_image_index];

	IMAGE_BARRIER(cmd_buf,
		.image = img,
		.subresourceRange = range,
		.srcAccessMask = 0,
		.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
		.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL
	);

	vkCmdClearColorImage(cmd_buf, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		&colours[gen_index % LENGTH(colours)], 1, &range);

	IMAGE_BARRIER(cmd_buf,
		.image = img,
		.subresourceRange = range,
		.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.dstAccessMask = 0,
		.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR
	);
}

/* Acquire an image with the swapchain lock held, WITHOUT holding it while blocked.

   VkSwapchainKHR needs external synchronisation and the frame generation present thread
   uses it too, so the acquire has to be inside the lock. But a blocking acquire inside
   the lock deadlocks: the images it is waiting for are released by presents that need the
   same lock. So poll with a short timeout and drop the lock between attempts. */
/* SWAPCHAIN IMAGE OWNERSHIP DIAGNOSTICS (2026-10-03). A hang seen while toggling photo
   mode with frame generation on left the main thread polling this acquire forever with
   the present thread idle and nothing queued - i.e. the app already held every image it
   is allowed to, so some image was acquired and never presented. Each image records the
   frame that acquired it (0 = not held); every present clears it. An acquire that hands
   back an image still marked held, or an acquire that has polled for 2 s, prints the
   whole table, so the log names the frame and path that leaked. */
#define VKPT_HELD_SLOTS 16
static bool is_accumulation_rendering_active(void);
static volatile uint64_t swapchain_held_frame[VKPT_HELD_SLOTS];

void vkpt_note_image_presented(uint32_t index)
{
	if (index < VKPT_HELD_SLOTS)
		swapchain_held_frame[index] = 0;
}

static void swapchain_held_reset(void)
{
	for (int i = 0; i < VKPT_HELD_SLOTS; i++)
		swapchain_held_frame[i] = 0;
}

static void swapchain_held_print(const char *why)
{
	char line[256];
	int off = Q_snprintf(line, sizeof(line), "SWAPCHAIN %s: frame %llu, %u images, held:",
		why, (unsigned long long)qvk.frame_counter, qvk.surf_num_images);
	for (uint32_t i = 0; i < qvk.surf_num_images && i < VKPT_HELD_SLOTS && off < (int)sizeof(line) - 24; i++)
		if (swapchain_held_frame[i])
			off += Q_snprintf(line + off, sizeof(line) - off, " %u@%llu", i,
				(unsigned long long)(swapchain_held_frame[i] - 1));
	char tail[96];
	Q_snprintf(tail, sizeof(tail), "; fg queue %d, fg mult %u, photo %d", FGPresent_QueueCount(),
		DLSSGMultiplier(), is_accumulation_rendering_active() ? 1 : 0);
	Com_EPrintf("%s%s\n", line, tail);

	/* The console log is buffered and a hung frame never flushes it, so also append to
	   a file of its own and close it at once. */
	FILE *f = fopen("swapchain_diag.txt", "a");
	if (f) {
		fprintf(f, "%s%s\n", line, tail);
		fclose(f);
	}
}

static VkResult
acquire_next_image_locked(VkSemaphore semaphore, uint32_t *out_index)
{
	const uint64_t diag_start_us = Sys_Microseconds();
	bool diag_reported = false;
	/* DO NOT POLL WHEN NOTHING CAN RELEASE THE LOCK.  (2026-09-17)

	   Under FIFO the present queue is FULL at steady state - that is precisely how
	   FIFO throttles the app to the refresh rate - so this acquire has to WAIT on
	   every frame. The comment at report_present_stats() describing the acquire as
	   returning immediately and deferring the wait to the image_available semaphore
	   only holds while a free image is left; once the queue fills it does not.

	   Waiting by polling a 1 ms timeout and then calling SDL_Delay(0) quantises the
	   frame start to the poll granularity plus whatever the Windows scheduler does
	   with a zero-length sleep. That is easily enough to miss a vblank and eat a
	   whole extra refresh, which is a 33 ms frame among 16 ms frames. MEASURED:
	   54 fps on a 60 Hz panel with ~10 ms of GPU work at 50% render scale - an
	   enormous headroom that FIFO could not convert into a locked 60, while
	   r_maxfps 60 with vsync OFF paced perfectly at the same GPU load.

	   The polling exists to avoid deadlocking against the frame-generation present
	   thread, which releases images and needs this same lock. But that thread only
	   takes the lock when it has presents QUEUED, and only frame generation enqueues
	   any. With FG off nothing is ever queued, so a long wait here cannot deadlock.

	   It stays a TIMEOUT rather than an infinite wait, so the lock is always released
	   eventually even if that reasoning is ever wrong - the loop simply retries. */
	const uint64_t acquire_timeout = (DLSSGMultiplier() > 1)
		? 1000000ull    /* 1 ms  - keep polling while the present thread is live */
		: 50000000ull;  /* 50 ms - effectively blocking, with an escape hatch */

	for (;;) {
		VkResult res;

		FGPresent_SwapchainLock();
#ifdef VKPT_DEVICE_GROUPS
		VkAcquireNextImageInfoKHR acquire_info = {
			.sType = VK_STRUCTURE_TYPE_ACQUIRE_NEXT_IMAGE_INFO_KHR,
			.swapchain = qvk.swap_chain,
			.timeout = acquire_timeout,
			.semaphore = semaphore,
			.fence = VK_NULL_HANDLE,
			.deviceMask = (1 << qvk.device_count) - 1,
		};
		res = vkAcquireNextImage2KHR(qvk.device, &acquire_info, out_index);
#else
		res = vkAcquireNextImageKHR(qvk.device, qvk.swap_chain, acquire_timeout,
			semaphore, VK_NULL_HANDLE, out_index);
#endif
		FGPresent_SwapchainUnlock();

		/* Nothing was acquired and the semaphore was not signalled, so retrying is safe.
		   Yield so the present thread can actually release an image. */
		if (res == VK_TIMEOUT || res == VK_NOT_READY) {
			if (!diag_reported && Sys_Microseconds() - diag_start_us > 2000000ull) {
				diag_reported = true;
				swapchain_held_print("ACQUIRE STUCK 2s");
			}
			SDL_Delay(0);
			continue;
		}

		if ((res == VK_SUCCESS || res == VK_SUBOPTIMAL_KHR) && *out_index < VKPT_HELD_SLOTS) {
			static int double_reports = 0;
			if (swapchain_held_frame[*out_index] && double_reports < 20) {
				double_reports++;
				char why[64];
				Q_snprintf(why, sizeof(why), "image %u acquired while still held", *out_index);
				swapchain_held_print(why);
			}
			swapchain_held_frame[*out_index] = qvk.frame_counter + 1;
		}

		return res;
	}
}

void vkpt_device_wait_idle(void)
{
	FGPresent_SwapchainLock();
	vkpt_sound_lock();
	vkDeviceWaitIdle(qvk.device);
	vkpt_sound_unlock();
	FGPresent_SwapchainUnlock();
}

VkResult vkpt_queue_wait_idle(VkQueue queue)
{
	FGPresent_SwapchainLock();
	VkResult res = vkQueueWaitIdle(queue);
	FGPresent_SwapchainUnlock();
	return res;
}

static uint32_t swapchain_requested_images = 0;


/* Whether the swapchain in use had its vsync overridden by frame generation.
   Recorded at create time: toggling FG while vid_vsync is on changes the present
   mode, and the image-count comparison alone will not notice if the count happens
   to be unchanged (an explicit vid_swapchain_images above the FG floor). */
static bool swapchain_fg_forced_no_vsync = false;

/* True when frame generation should override vid_vsync. Kept as a function so the
   create path and the per-frame recreate check cannot disagree. */
static bool
fg_wants_no_vsync(void)
{
	cvar_t *forced = Cvar_Get("pt_dlss_fg_force_novsync", "0", CVAR_ARCHIVE);
	return forced->integer != 0 && DLSSGMultiplier() > 1 && cvar_vsync->integer != 0;
}

static uint32_t
desired_swapchain_images(void)
{
	uint32_t n = (cvar_swapchain_images->integer > 0)
		? (uint32_t)cvar_swapchain_images->integer : 0;


/* Frame generation presents once per generated frame plus once for the real one,
	   i.e. exactly `multiplier` presents per rendered frame, so a 2-image swapchain
	   cannot work. Ideally MAX_FRAMES_IN_FLIGHT frames each hold a full set plus one
	   being scanned out. At high multipliers that exceeds maxImageCount (8 here) and
	   gets clamped below - which is fine: the acquire then blocks until the
	   presentation engine releases an image, and that backpressure IS the pacing. It
	   cannot deadlock, because the previous frame's presents are already queued and
	   complete independently of this one. */
	unsigned int mult = DLSSGMultiplier();
	if (mult > 1)
	{
		/* MEASURED: do NOT tighten this to mult + 1 on a latency theory. Under FIFO each
		   extra image is another queued present, so fewer images LOOKS like it should cut
		   latency - it does the opposite here. 3 images at 2x measured 395 ms against
		   52 ms at 5: the acquire starves, and the polling loop in
		   acquire_next_image_locked() then burns the frame waiting. Tried 2026-08-29. */
		/* One full group MORE than the frames in flight. With the floor at
		   MAX_FRAMES_IN_FLIGHT * mult + 1 the acquire limit leaves max_pending = 1 at
		   2x, so the main thread blocks until the group has almost drained: measured
		   38.7 ms of stall in a 40 ms frame, settling at 25 rendered / 50 presented on
		   a 60 Hz display that should take 30 / 60. Once the present schedule decides
		   when frames go out, extra images cost nothing in latency - the queue depth is
		   bounded by the schedule, not by the image count - and they stop the acquire
		   starving. (Do NOT read this as a licence to tighten it: 3 images at 2x
		   measured 395 ms per frame, see the note above.) */
		n = max(n, (uint32_t)(MAX_FRAMES_IN_FLIGHT * mult + mult + 1));
	}

	return n;
}

VkResult
create_swapchain(void)
{
    num_accumulated_frames = 0;

	/* create swapchain (query details and ignore them afterwards :-) )*/
	VkSurfaceCapabilitiesKHR surf_capabilities;
	vkGetPhysicalDeviceSurfaceCapabilitiesKHR(qvk.physical_device, qvk.surface, &surf_capabilities);

	if (surf_capabilities.currentExtent.width == 0 || surf_capabilities.currentExtent.height == 0)
		return VK_SUCCESS;

	uint32_t num_formats = 0;
	vkGetPhysicalDeviceSurfaceFormatsKHR(qvk.physical_device, qvk.surface, &num_formats, NULL);
	VkSurfaceFormatKHR *avail_surface_formats = alloca(sizeof(VkSurfaceFormatKHR) * num_formats);
	vkGetPhysicalDeviceSurfaceFormatsKHR(qvk.physical_device, qvk.surface, &num_formats, avail_surface_formats);
	/* Com_Printf("num surface formats: %d\n", num_formats);

	Com_Printf("available surface formats:\n");
	for(int i = 0; i < num_formats; i++)
		Com_Printf("  %s\n", vk_format_to_string(avail_surface_formats[i].format)); */ 


	picked_surface_format_t picked_format = { 0 };
	bool surface_format_found = false;
	if(cvar_hdr->integer != 0) {
		surface_format_found = pick_surface_format_hdr(&picked_format, avail_surface_formats, num_formats);
		qvk.surf_is_hdr = surface_format_found;
		if(!surface_format_found) {
			Com_WPrintf("HDR was requested but no supported surface format was found.\n");
			log_surface_formats(avail_surface_formats, num_formats);
			Cvar_SetByVar(cvar_hdr, "0", FROM_CODE);
			}
	} else {
		qvk.surf_is_hdr = false;
	}
	if(!surface_format_found) {
		// HDR disabled, or fallback to SDR
		surface_format_found = pick_surface_format_sdr(&picked_format, avail_surface_formats, num_formats);
	}
	if(!surface_format_found) {
		Com_EPrintf("no acceptable surface format available!\n");
		return 1;
	}
	/* What the renderer draws into. Under HDR10 that is not the swapchain's own
	   format but the FP16 scRGB images hdr10_present.c puts in front of it, so the
	   render passes, screenshots and everything that tests for scRGB stay as they
	   are. The swapchain itself is created with picked_format.surface_fmt. */
	if (picked_format.hdr10)
		qvk.surf_format = (VkSurfaceFormatKHR){ VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT };
	else
		qvk.surf_format = picked_format.surface_fmt;
	swapchain_hdr_format = qvk.surf_is_hdr ? (cvar_hdr_format ? cvar_hdr_format->integer : 0) : -1;

	uint32_t num_present_modes = 0;
	vkGetPhysicalDeviceSurfacePresentModesKHR(qvk.physical_device, qvk.surface, &num_present_modes, NULL);
	VkPresentModeKHR *avail_present_modes = alloca(sizeof(VkPresentModeKHR) * num_present_modes);
	vkGetPhysicalDeviceSurfacePresentModesKHR(qvk.physical_device, qvk.surface, &num_present_modes, avail_present_modes);
	bool immediate_mode_available = false;

	for (int i = 0; i < num_present_modes; i++) {
		if (avail_present_modes[i] == VK_PRESENT_MODE_IMMEDIATE_KHR) {
			immediate_mode_available = true;
			break;
		}
	}

	bool mailbox_mode_available = false;
	for (int i = 0; i < num_present_modes; i++) {
		if (avail_present_modes[i] == VK_PRESENT_MODE_MAILBOX_KHR) {
			mailbox_mode_available = true;
			break;
		}
	}

	qvk.surf_vsync = (cvar_vsync->integer != 0);
	qvk.surf_vsync_mailbox = (cvar_vsync_mailbox->integer != 0);

	/* Frame generation used to force a non-vsync present mode here, because back when
	   presents were issued from the main thread FIFO divided the render rate by the
	   multiplier. THAT REASONING IS OBSOLETE: presents now go through the present
	   thread, so FIFO paces them to vblank without touching the render loop, and it
	   is the only way to get tear-free, refresh-aligned output on a fixed-refresh
	   panel. An unaligned present rate (83/s into 60Hz, say) beats against the
	   display and reads as "same motion, worse pacing".
	
	   vid_vsync is therefore respected again. pt_dlss_fg_force_novsync 1 restores the
	   old override for comparison. NOTE: under FIFO the presented rate is capped at
	   the refresh rate, so pick a multiplier with rendered * multiplier <= refresh -
	   beyond that the queue backs up and the acquire throttles rendering. */
	static cvar_t *cvar_fg_force_novsync = NULL;
	if (!cvar_fg_force_novsync)
		cvar_fg_force_novsync = Cvar_Get("pt_dlss_fg_force_novsync", "0", CVAR_ARCHIVE);

	bool fg_forces_no_vsync = cvar_fg_force_novsync->integer != 0
		&& fg_wants_no_vsync()
		&& (immediate_mode_available || mailbox_mode_available);
	swapchain_fg_forced_no_vsync = fg_forces_no_vsync;

	if (qvk.surf_vsync && !fg_forces_no_vsync) {
		qvk.present_mode = (qvk.surf_vsync_mailbox && mailbox_mode_available)
			? VK_PRESENT_MODE_MAILBOX_KHR : VK_PRESENT_MODE_FIFO_KHR;
	} else if (immediate_mode_available) {
		qvk.present_mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
	} else {
		qvk.present_mode = VK_PRESENT_MODE_MAILBOX_KHR;
	}

	if (fg_forces_no_vsync) {
		static bool fg_vsync_warned = false;
		if (!fg_vsync_warned) {
			fg_vsync_warned = true;
			Com_Printf("DLSS-G: vid_vsync is on; overriding to a non-vsync present mode."
				" Frame generation cannot help under FIFO.\n");
		}
	}

	if(surf_capabilities.currentExtent.width != ~0u) {
		qvk.extent_unscaled = surf_capabilities.currentExtent;
	}
	else {
		qvk.extent_unscaled.width = min(surf_capabilities.maxImageExtent.width, qvk.win_width);
		qvk.extent_unscaled.height = min(surf_capabilities.maxImageExtent.height, qvk.win_height);

		qvk.extent_unscaled.width = max(surf_capabilities.minImageExtent.width, qvk.extent_unscaled.width);
		qvk.extent_unscaled.height = max(surf_capabilities.minImageExtent.height, qvk.extent_unscaled.height);
	}

	/* Swapchain image count.

	   This used to be a hard 2. With FIFO (vid_vsync 1) two images means the
	   presentation engine owns one and the app owns the other, so nothing can
	   be queued ahead: after presenting, the next acquire blocks until vblank
	   releases the other image. The GPU then sits idle for whatever is left of
	   the refresh interval, and any frame that overruns the interval - which
	   the added DLSS work makes far easier - misses the next vblank entirely
	   and the rate halves (60 -> 30, 144 -> 72). That reads as "the frame rate
	   dropped and the GPU is not busy", and it clears up when the swapchain is
	   recreated (a resolution change, or toggling fullscreen) purely because
	   that re-rolls the phase against vblank.

	   minImageCount + 1 gives one image of slack, so the app can build the next
	   frame while the previous one waits to be scanned out.

	   The image COUNT is not the bug, measured 2026-08-28: starting at 2 is bad,
	   switching to 4 is bad, switching back to 2 is good - and the log shows identical
	   swapchain parameters in the bad and good states. What fixes it is the RECREATE,
	   not what is recreated, which is also why toggling fullscreen has always cleared
	   it. Whatever is wrong is state that survives the initial create and is reset by
	   any subsequent one. Do not spend time tuning this number FOR THE STALL.

	   Frame generation is a separate matter: it genuinely needs more than 2, because
	   it presents twice per rendered frame. desired_swapchain_images() floors the
	   count at DLSSG_MIN_SWAPCHAIN_IMAGES whenever pt_dlss_fg is on, overriding the
	   vid_swapchain_images cvar (which both q2config.cfg files pin to 2). */
	swapchain_requested_images = desired_swapchain_images();

	uint32_t num_images;
	if (swapchain_requested_images > 0)
		num_images = swapchain_requested_images;
	else
		num_images = surf_capabilities.minImageCount + 1;

	num_images = max(num_images, surf_capabilities.minImageCount);
	if(surf_capabilities.maxImageCount > 0)
		num_images = min(num_images, surf_capabilities.maxImageCount);

	qvk.surf_num_images = num_images;

	Com_Printf("Swapchain: %u images (min %u, max %u), %ux%u, present mode %s [%s]\n",
		num_images, surf_capabilities.minImageCount, surf_capabilities.maxImageCount,
		qvk.extent_unscaled.width, qvk.extent_unscaled.height,
		qvk.present_mode == VK_PRESENT_MODE_FIFO_KHR ? "FIFO (vsync)" :
		qvk.present_mode == VK_PRESENT_MODE_IMMEDIATE_KHR ? "IMMEDIATE" : "MAILBOX",
		swapchain_reason);
	// issue #33: which HDR swapchain this is, so a report shows it
	if (qvk.surf_is_hdr)
		Com_Printf("HDR output: %s (%s, vid_hdr_format %d)\n",
			picked_format.hdr10 ? "HDR10/PQ, encoded from scRGB" : "scRGB",
			qvk_format_to_string(picked_format.surface_fmt.format),
			cvar_hdr_format ? cvar_hdr_format->integer : 0);

	// Ask for exclusive fullscreen. SDL_WINDOW_FULLSCREEN only sets the display mode -
	// with Vulkan the swapchain is still an ordinary windowed one to the compositor, and
	// whether it gets independent flip or gets composited is DWM's choice, made afresh on
	// every swapchain creation. This is the only way to claim the flip outright.
	qvk.surf_fse_acquired = false;
	bool want_fse = qvk.supports_fse
		&& cvar_fullscreen_exclusive->integer != 0
		&& vid_fullscreen->integer != 0;

#ifdef _WIN32
	VkSurfaceFullScreenExclusiveWin32InfoEXT fse_win32 = {
		.sType    = VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_WIN32_INFO_EXT,
		.hmonitor = vkpt_get_window_monitor(),
	};
	if (!fse_win32.hmonitor)
		want_fse = false;

	VkSurfaceFullScreenExclusiveInfoEXT fse_info = {
		.sType = VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT,
		.pNext = &fse_win32,
		.fullScreenExclusive = VK_FULL_SCREEN_EXCLUSIVE_APPLICATION_CONTROLLED_EXT,
	};
	const void* fse_chain = want_fse ? (const void*)&fse_info : NULL;
#else
	const void* fse_chain = NULL;   // VK_EXT_full_screen_exclusive is Win32-only
#endif

	/* Reflex latency tracking is opted into per swapchain, at creation. Chained ahead
	   of the full-screen-exclusive info so both can be present. */
	/* THE SWAPCHAIN OPT-IN FOLLOWS pt_reflex NOW, AND THAT MATTERS.
	
	   latencyModeEnable was hardcoded VK_TRUE whenever VK_NV_low_latency2 existed, so
	   pt_reflex 0 only skipped the sleep call - the swapchain stayed opted into
	   NVIDIA's low-latency frame pacing and there was no way to switch Reflex off
	   from inside the game.
	
	   That is the leading suspect for the engine NEVER tearing with vid_vsync 0:
	   IMMEDIATE, exclusive fullscreen acquired, 100 fps into a 60 Hz panel, frame
	   generation off - and no tear line at any rate. Matt confirmed other titles DO
	   tear on the same display, so it is this engine, not the screen. Present mode
	   selection is verified correct (IMMEDIATE is queried for support before use),
	   which leaves the driver-side pacing this flag turns on.
	
	   pt_reflex 0 + vid_restart now genuinely removes Reflex from the swapchain. */
	cvar_t *cvar_reflex_mode = Cvar_Get("pt_reflex", "1", CVAR_ARCHIVE);
	const bool want_latency_mode = qvk.supports_low_latency
	                            && cvar_reflex_mode->integer != 0;

	VkSwapchainLatencyCreateInfoNV latency_info = {
		.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_LATENCY_CREATE_INFO_NV,
		.pNext = fse_chain,
		.latencyModeEnable = VK_TRUE,
	};

	const void* swpch_pnext = fse_chain;
	if (want_latency_mode)
		swpch_pnext = &latency_info;

	VkSwapchainCreateInfoKHR swpch_create_info = {
		.sType                 = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
		.pNext                 = swpch_pnext,
		.surface               = qvk.surface,
		.minImageCount         = num_images,
		.imageFormat           = picked_format.surface_fmt.format,
		.imageColorSpace       = picked_format.surface_fmt.colorSpace,
		.imageExtent           = qvk.extent_unscaled,
		.imageArrayLayers      = 1, /* only needs to be changed for stereoscopic rendering */ 
		.imageUsage            = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT
							   | VK_IMAGE_USAGE_TRANSFER_SRC_BIT
							   | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
		.imageSharingMode      = VK_SHARING_MODE_EXCLUSIVE, /* VK_SHARING_MODE_CONCURRENT if not using same queue */
		.queueFamilyIndexCount = 0,
		.pQueueFamilyIndices   = NULL,
		.preTransform          = surf_capabilities.currentTransform,
		.compositeAlpha        = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, /* no alpha for window transparency */
		.presentMode           = qvk.present_mode,
		.clipped               = VK_FALSE, /* do not render pixels that are occluded by other windows */
		//.clipped               = VK_TRUE, /* do not render pixels that are occluded by other windows */
		.oldSwapchain          = VK_NULL_HANDLE, /* need to provide previous swapchain in case of window resize */
	};

	if(vkCreateSwapchainKHR(qvk.device, &swpch_create_info, NULL, &qvk.swap_chain) != VK_SUCCESS) {
		Com_EPrintf("error creating swapchain\n");
		return 1;
	}

	// APPLICATION_CONTROLLED only makes the mode available - it has to be taken. Failing
	// is not fatal: the swapchain still works, we just did not get the flip.
#ifdef _WIN32
	if (want_fse && qvkAcquireFullScreenExclusiveModeEXT)
	{
		VkResult fse_res = qvkAcquireFullScreenExclusiveModeEXT(qvk.device, qvk.swap_chain);
		qvk.surf_fse_acquired = (fse_res == VK_SUCCESS);
		Com_Printf("Full-screen exclusive: %s\n",
			qvk.surf_fse_acquired ? "acquired" : qvk_result_to_string(fse_res));
	}
#endif

	/* Frame generation phase-locks its presents to this. Started here rather than at
	   renderer init because it is per-MONITOR, and the window may not have been on this
	   one before. Starting twice is a no-op. */
#ifdef _WIN32
	{
		char gdi_device[64];
		if (vkpt_get_window_gdi_device(gdi_device, sizeof(gdi_device))) {
			FGPresent_VBlankStart(gdi_device);
			Reflex_DetectVRR(gdi_device);
		}
	}
#endif
	// the screen's HDR figures (hdr_display.c): another monitor, or HDR just came on
	vkpt_hdr_detect_display();

	vkGetSwapchainImagesKHR(qvk.device, qvk.swap_chain, &qvk.num_swap_chain_images, NULL);
	assert(qvk.num_swap_chain_images);
	qvk.swap_chain_images = malloc(qvk.num_swap_chain_images * sizeof(*qvk.swap_chain_images));
	vkGetSwapchainImagesKHR(qvk.device, qvk.swap_chain, &qvk.num_swap_chain_images, qvk.swap_chain_images);

	/* HDR10 (issue #33): the swapchain's images are only presented; the renderer gets
	   FP16 images of its own in their place, and vkpt_hdr10_encode copies each one
	   across, PQ-encoded, just before the frame's submit. */
	if (picked_format.hdr10) {
		VkImage *draw_images = vkpt_hdr10_swapchain_create(qvk.swap_chain_images,
			qvk.num_swap_chain_images, qvk.extent_unscaled);
		if (!draw_images) {
			Com_WPrintf("HDR10 output could not be set up, HDR is off.\n");
			free(qvk.swap_chain_images);
			qvk.swap_chain_images = NULL;
			qvk.num_swap_chain_images = 0;
			vkDestroySwapchainKHR(qvk.device, qvk.swap_chain, NULL);
			qvk.swap_chain = VK_NULL_HANDLE;
			Cvar_SetByVar(cvar_hdr, "0", FROM_CODE);
			return create_swapchain();
		}
		qvk.swap_chain_images = draw_images;   // the swapchain's own array went with it
	}

	/* The Reflex sleep mode is a property of the swapchain, so it has to be re-applied
	   to each new one. */
	Reflex_OnSwapchainCreated(qvk.swap_chain);

	qvk.swap_chain_image_views = malloc(qvk.num_swap_chain_images * sizeof(*qvk.swap_chain_image_views));
	for(int i = 0; i < qvk.num_swap_chain_images; i++) {
		VkImageViewCreateInfo img_create_info = {
			.sType      = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
			.image      = qvk.swap_chain_images[i],
			.viewType   = VK_IMAGE_VIEW_TYPE_2D,
			.format     = picked_format.swapchain_view_fmt,
#if 1
			.components = {
				VK_COMPONENT_SWIZZLE_R,
				VK_COMPONENT_SWIZZLE_G,
				VK_COMPONENT_SWIZZLE_B,
				VK_COMPONENT_SWIZZLE_A
			},
#endif
			.subresourceRange = {
				.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
				.baseMipLevel   = 0,
				.levelCount     = 1,
				.baseArrayLayer = 0,
				.layerCount     = 1
			}
		};

		if(vkCreateImageView(qvk.device, &img_create_info, NULL, qvk.swap_chain_image_views + i) != VK_SUCCESS) {
			Com_EPrintf("error creating image view!");

			free(qvk.swap_chain_image_views);
			qvk.swap_chain_image_views = NULL;

			free(qvk.swap_chain_images);
			qvk.swap_chain_images = NULL;

			qvk.num_swap_chain_images = 0;
			return 1;
		}
	}

	/* One present-wait semaphore per swapchain image - see the field comment in vkpt.h. */
	qvk.semaphores_present = malloc(qvk.num_swap_chain_images * sizeof(*qvk.semaphores_present));
	for (int i = 0; i < qvk.num_swap_chain_images; i++) {
		VkSemaphoreCreateInfo sem_info = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
		_VK(vkCreateSemaphore(qvk.device, &sem_info, NULL, qvk.semaphores_present + i));
		ATTACH_LABEL_VARIABLE(qvk.semaphores_present[i], SEMAPHORE);
	}

	VkCommandBuffer cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_graphics);

	for (int image_index = 0; image_index < qvk.num_swap_chain_images; image_index++)
	{
		IMAGE_BARRIER(cmd_buf,
			.image = qvk.swap_chain_images[image_index],
			.subresourceRange = {
				.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
				.baseMipLevel = 0,
				.levelCount = 1,
				.baseArrayLayer = 0,
				.layerCount = 1
			},
			.srcAccessMask = 0,
			.dstAccessMask = 0,
			.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
			.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
		);
	}
	// HDR10: the swapchain's own images and the scratch image (the loop above did the frame images)
	vkpt_hdr10_initial_layouts(cmd_buf);

	vkpt_submit_command_buffer_simple(cmd_buf, qvk.queue_graphics, true);
	vkpt_wait_idle(qvk.queue_graphics, &qvk.cmd_buffers_graphics);

	return VK_SUCCESS;
}

VkResult
create_command_pool_and_fences(void)
{
	VkCommandPoolCreateInfo cmd_pool_create_info = {
		.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
		.queueFamilyIndex = qvk.queue_idx_graphics,
		.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
	};

	/* command pool and buffers */
	_VK(vkCreateCommandPool(qvk.device, &cmd_pool_create_info, NULL, &qvk.cmd_buffers_graphics.command_pool));
	
	cmd_pool_create_info.queueFamilyIndex = qvk.queue_idx_transfer;
	_VK(vkCreateCommandPool(qvk.device, &cmd_pool_create_info, NULL, &qvk.cmd_buffers_transfer.command_pool));

	if (qvk.async_compute_available)
	{
		cmd_pool_create_info.queueFamilyIndex = qvk.queue_idx_compute;
		_VK(vkCreateCommandPool(qvk.device, &cmd_pool_create_info, NULL, &qvk.cmd_buffers_compute.command_pool));
	}

	/* fences and semaphores */
	for (int frame = 0; frame < MAX_FRAMES_IN_FLIGHT; frame++)
	{
		for (int gpu = 0; gpu < qvk.device_count; gpu++)
		{
			semaphore_group_t* group = &qvk.semaphores[frame][gpu];

			VkSemaphoreCreateInfo semaphore_info = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
		
			_VK(vkCreateSemaphore(qvk.device, &semaphore_info, NULL, &group->image_available));
			_VK(vkCreateSemaphore(qvk.device, &semaphore_info, NULL, &group->render_finished));
			for (int fg = 0; fg < DLSSG_MAX_GENERATED_FRAMES; fg++)
				_VK(vkCreateSemaphore(qvk.device, &semaphore_info, NULL, &group->image_available_fg[fg]));
			_VK(vkCreateSemaphore(qvk.device, &semaphore_info, NULL, &group->transfer_finished));
			_VK(vkCreateSemaphore(qvk.device, &semaphore_info, NULL, &group->trace_finished));
			_VK(vkCreateSemaphore(qvk.device, &semaphore_info, NULL, &group->fog_inputs_ready));
			_VK(vkCreateSemaphore(qvk.device, &semaphore_info, NULL, &group->primary_finished));
			_VK(vkCreateSemaphore(qvk.device, &semaphore_info, NULL, &group->fog_finished));

			ATTACH_LABEL_VARIABLE(group->image_available, SEMAPHORE);
			ATTACH_LABEL_VARIABLE(group->render_finished, SEMAPHORE);
			for (int fg = 0; fg < DLSSG_MAX_GENERATED_FRAMES; fg++)
				ATTACH_LABEL_VARIABLE(group->image_available_fg[fg], SEMAPHORE);
			ATTACH_LABEL_VARIABLE(group->transfer_finished, SEMAPHORE);
			ATTACH_LABEL_VARIABLE(group->trace_finished, SEMAPHORE);
			ATTACH_LABEL_VARIABLE(group->fog_inputs_ready, SEMAPHORE);
			ATTACH_LABEL_VARIABLE(group->primary_finished, SEMAPHORE);
			ATTACH_LABEL_VARIABLE(group->fog_finished, SEMAPHORE);

			group->trace_signaled = false;
		}
	}

	VkFenceCreateInfo fence_info = {
		.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
		.flags = VK_FENCE_CREATE_SIGNALED_BIT, /* fence's initial state set to be signaled
												  to make program not hang */
	};
	for(int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
		_VK(vkCreateFence(qvk.device, &fence_info, NULL, qvk.fences_frame_sync + i));
		ATTACH_LABEL_VARIABLE(qvk.fences_frame_sync[i], FENCE);
	}

	return VK_SUCCESS;
}

static void
append_string_list(const char** dst, uint32_t* dst_count, uint32_t dst_capacity, const char** src, uint32_t src_count)
{
	assert(*dst_count + src_count <= dst_capacity);
	dst += *dst_count;
	memcpy((void*)dst, src, sizeof(char*) * src_count);
	*dst_count += src_count;
}

/* How much a device is preferred for the path tracer, by kind: a real GPU over a
   CPU rasteriser, a discrete GPU over an integrated one. See the device pick in
   init_vulkan (issue #62). */
static int
device_type_rank(VkPhysicalDeviceType type)
{
	switch (type)
	{
	case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:   return 4;
	case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return 3;
	case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:    return 2;
	case VK_PHYSICAL_DEVICE_TYPE_CPU:            return 0;
	default:                                     return 1;
	}
}

static const char *
device_type_name(VkPhysicalDeviceType type)
{
	switch (type)
	{
	case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:   return "discrete GPU";
	case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return "integrated GPU";
	case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:    return "virtual GPU";
	case VK_PHYSICAL_DEVICE_TYPE_CPU:            return "CPU";
	default:                                     return "other";
	}
}

bool
init_vulkan(void)
{
	Com_Printf("----- init_vulkan -----\n");

	/* layers */
	get_vk_layer_list(&qvk.num_layers, &qvk.layers);
	Com_Printf("Available Vulkan layers: \n");
	for(int i = 0; i < qvk.num_layers; i++) {
		Com_Printf("  %s\n", qvk.layers[i].layerName);
	}
	
	/* instance extensions */

	if (!SDL_Vulkan_GetInstanceExtensions(qvk.window, &qvk.num_sdl2_extensions, NULL)) {
		Com_EPrintf("Couldn't get SDL2 Vulkan extension count\n");
		return false;
	}

	qvk.sdl2_extensions = malloc(sizeof(char*) * qvk.num_sdl2_extensions);
	if (!SDL_Vulkan_GetInstanceExtensions(qvk.window, &qvk.num_sdl2_extensions, qvk.sdl2_extensions)) {
		Com_EPrintf("Couldn't get SDL2 Vulkan extensions\n");
		return false;
	}

	Com_Printf("Vulkan instance extensions required by SDL2: \n");
	for (int i = 0; i < qvk.num_sdl2_extensions; i++) {
		Com_Printf("  %s\n", qvk.sdl2_extensions[i]);
	}

	int num_inst_ext_combined = qvk.num_sdl2_extensions + LENGTH(vk_requested_instance_extensions);
	char **ext = alloca(sizeof(char *) * (num_inst_ext_combined + 1));
	memcpy(ext, qvk.sdl2_extensions, qvk.num_sdl2_extensions * sizeof(*qvk.sdl2_extensions));
	memcpy(ext + qvk.num_sdl2_extensions, vk_requested_instance_extensions, sizeof(vk_requested_instance_extensions));

	get_vk_extension_list(NULL, &qvk.num_extensions, &qvk.extensions); /* valid here? */

	/* VK_EXT_swapchain_colorspace (issue #33). The HDR swapchain's colour space,
	   VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT, belongs to this instance extension, and
	   the spec only lets a driver return it from vkGetPhysicalDeviceSurfaceFormatsKHR
	   when the extension is ENABLED. It never was - upstream never enabled it either -
	   and it worked only because NVIDIA listed scRGB regardless. A driver that follows
	   the spec lists sRGB alone, and vid_hdr 1 then fails with "no supported surface
	   format" while Windows HDR is plainly on. Asked for only when the loader lists it:
	   an unknown instance extension fails vkCreateInstance outright. */
	inst_swapchain_colorspace = false;
	for (int i = 0; i < qvk.num_extensions; i++) {
		if (!strcmp(qvk.extensions[i].extensionName, VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME)) {
			ext[num_inst_ext_combined++] = VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME;
			inst_swapchain_colorspace = true;
			break;
		}
	}
	Com_Printf("Supported Vulkan instance extensions: \n");
	for(int i = 0; i < qvk.num_extensions; i++) {
		int requested = 0;
		for(int j = 0; j < num_inst_ext_combined; j++) {
			if(!strcmp(qvk.extensions[i].extensionName, ext[j])) {
				requested = 1;
				break;
			}
		}
		Com_Printf("  %s%s\n", qvk.extensions[i].extensionName, requested ? " (requested)" : "");
	}

	/* create instance */
	VkInstanceCreateInfo inst_create_info = {
		.sType                   = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
		.pApplicationInfo        = &vk_app_info,
		.enabledExtensionCount   = num_inst_ext_combined,
		.ppEnabledExtensionNames = (const char * const*)ext,
	};

	qvk.enable_validation = false;

	if (cvar_vk_validation->integer)
	{
		inst_create_info.ppEnabledLayerNames = vk_validation_layers;
		inst_create_info.enabledLayerCount = LENGTH(vk_validation_layers);

		/* ENABLE debugPrintfEXT. The device already requests
		   VK_KHR_shader_non_semantic_info, and the messenger above now listens
		   on INFO, so this is the last piece: the validation layer only
		   interprets debugPrintfEXT when the feature is switched on.

		   GPU-assisted validation and printf share machinery and conflict, so
		   the core checks are DISABLED here - this instance is for reading
		   shader prints, not for validating. Flip back to plain
		   `vk_validation 1` for sync/validation work.

		   The buffer size cvar matters: prints are staged in a device buffer
		   and silently TRUNCATED when it fills, which looks exactly like "the
		   shader did not print". Keep prints gated to one cell. */
		/* THE TWO CHECKS THAT FIND MEMORY AND ORDERING FAULTS, both off by
		   default because each costs a large multiple of the frame time.

		     vk_sync_validation 1   every read/write hazard between passes,
		                            submissions and frames, including the ones
		                            a pipeline barrier is missing. This is the
		                            one that adjudicates the cross-frame
		                            history hazard described in
		                            vkpt_record_froxel_command_buffer: the
		                            scatter pass samples the volume the
		                            ADJACENT frame writes, and every barrier in
		                            that function is intra-frame. If that race
		                            is real, this names it with both accesses.

		     vk_gpu_av 1            GPU-assisted validation: instruments every
		                            shader to bounds-check descriptor and
		                            buffer access on the device. This is what
		                            catches an out-of-bounds access that
		                            robustBufferAccess would otherwise clamp
		                            silently, and it reports the shader and the
		                            instruction rather than an address.

		   Neither is a substitute for the other. Sync validation sees ordering
		   and no memory contents; GPU-AV sees accesses and no ordering. A fault
		   that neither reports is genuinely outside what the layer can model,
		   which is when a driver bug becomes the residual explanation rather
		   than the first guess.

		   GPU-AV and debugPrintfEXT share the same instrumentation machinery
		   and conflict, so printf wins when both are asked for - it is the more
		   specific request. Sync validation composes with either. */
		static VkValidationFeatureEnableEXT  feature_enables[4];
		static VkValidationFeatureDisableEXT feature_disables[4];
		static VkValidationFeaturesEXT validation_features = {
			.sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT,
			.pEnabledValidationFeatures = feature_enables,
			.pDisabledValidationFeatures = feature_disables
		};
		uint32_t num_enables = 0, num_disables = 0;

		const bool want_printf = Cvar_Get("vk_shader_printf", "0", 0)->integer != 0;
		const bool want_sync   = Cvar_Get("vk_sync_validation", "0", 0)->integer != 0;
		const bool want_gpu_av = Cvar_Get("vk_gpu_av", "0", 0)->integer != 0;

		if (want_printf)
		{
			feature_enables[num_enables++]   = VK_VALIDATION_FEATURE_ENABLE_DEBUG_PRINTF_EXT;
			feature_disables[num_disables++] = VK_VALIDATION_FEATURE_DISABLE_CORE_CHECKS_EXT;

			if (want_gpu_av)
				Com_WPrintf("vk_gpu_av ignored: it conflicts with vk_shader_printf.\n");
		}
		else if (want_gpu_av)
		{
			feature_enables[num_enables++] = VK_VALIDATION_FEATURE_ENABLE_GPU_ASSISTED_EXT;
			feature_enables[num_enables++] = VK_VALIDATION_FEATURE_ENABLE_GPU_ASSISTED_RESERVE_BINDING_SLOT_EXT;
		}

		if (want_sync)
			feature_enables[num_enables++] = VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT;

		if (num_enables || num_disables)
		{
			validation_features.enabledValidationFeatureCount  = num_enables;
			validation_features.disabledValidationFeatureCount = num_disables;
			validation_features.pNext = inst_create_info.pNext;
			inst_create_info.pNext = &validation_features;

			Com_Printf("Vulkan validation: printf=%d sync=%d gpu_av=%d\n",
				(int)want_printf, (int)want_sync, (int)(want_gpu_av && !want_printf));
		}

		qvk.enable_validation = true;
	}

	VkResult result = vkCreateInstance(&inst_create_info, NULL, &qvk.instance);

	if (result == VK_ERROR_LAYER_NOT_PRESENT)
	{
		Com_WPrintf("Vulkan validation layer is requested through cvar %s but is not available.\n", cvar_vk_validation->name);

		// Try again, this time without the validation layer

		inst_create_info.enabledLayerCount = 0;
		result = vkCreateInstance(&inst_create_info, NULL, &qvk.instance);
		qvk.enable_validation = false;
	}
	else if (cvar_vk_validation->integer)
	{
		Com_WPrintf("Vulkan validation layer is enabled, expect degraded game performance.\n");
	}

	if (result != VK_SUCCESS)
	{
		Com_Error(ERR_FATAL, "Failed to initialize a Vulkan instance.\nError code: %s", qvk_result_to_string(result));
		return false;
	}

#define VK_EXTENSION_DO(a) \
		q##a = (PFN_##a) vkGetInstanceProcAddr(qvk.instance, #a); \
		if (!q##a) { Com_EPrintf("warning: could not load instance function %s\n", #a); }
	LIST_EXTENSIONS_INSTANCE
#undef VK_EXTENSION_DO

	/* setup debug callback */
	VkDebugUtilsMessengerCreateInfoEXT dbg_create_info = {
		.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
		/* INFO is included because debugPrintfEXT output arrives at INFO
		   severity - without it the shader prints are produced and silently
		   dropped. It is noisy, which is why it is gated on vk_validation. */
		.messageSeverity =
			VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT
			| VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT
			| VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT,
		.messageType =
			  VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT
			| VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT
			/* only ever delivered once the device enables
			   VK_EXT_device_address_binding_report; see vk_gpu_diag */
			| VK_DEBUG_UTILS_MESSAGE_TYPE_DEVICE_ADDRESS_BINDING_BIT_EXT,
		.pfnUserCallback = vk_debug_callback,
		.pUserData = NULL
	};

	_VK(qvkCreateDebugUtilsMessengerEXT(qvk.instance, &dbg_create_info, NULL, &qvk.dbg_messenger));

	


	/* create surface */
	if(!SDL_Vulkan_CreateSurface(qvk.window, qvk.instance, &qvk.surface)) {
		Com_EPrintf("SDL2 could not create a surface!\n");
		return false;
	}

	/* pick physical device (iterate over all but pick device 0 anyways) */
	uint32_t num_devices = 0;
	_VK(vkEnumeratePhysicalDevices(qvk.instance, &num_devices, NULL));
	if(num_devices == 0)
		return false;
	VkPhysicalDevice *devices = alloca(sizeof(VkPhysicalDevice) *num_devices);
	_VK(vkEnumeratePhysicalDevices(qvk.instance, &num_devices, devices));	

#ifdef VKPT_DEVICE_GROUPS
	uint32_t num_device_groups = 0;

	if (cvar_sli->integer)
		_VK(vkEnumeratePhysicalDeviceGroups(qvk.instance, &num_device_groups, NULL));

	VkDeviceGroupDeviceCreateInfo device_group_create_info;
	VkPhysicalDeviceGroupProperties device_group_info;
	device_group_info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES;
	device_group_info.pNext = NULL;

	if(num_device_groups > 0) {
		// we always use the first group
		num_device_groups = 1;
		_VK(vkEnumeratePhysicalDeviceGroups(qvk.instance, &num_device_groups, &device_group_info));

		if (device_group_info.physicalDeviceCount > VKPT_MAX_GPUS)
		{
			Com_EPrintf("SLI: device group 0 has %d devices, which is more than maximum supported count (%d).\n",
				device_group_info.physicalDeviceCount, VKPT_MAX_GPUS);
			return false;
		}

		device_group_create_info.sType = VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO;
		device_group_create_info.pNext = NULL;
		device_group_create_info.physicalDeviceCount = device_group_info.physicalDeviceCount;
		device_group_create_info.pPhysicalDevices = device_group_info.physicalDevices;

		qvk.device_count = device_group_create_info.physicalDeviceCount;
		for(int i = 0; i < qvk.device_count; i++) {
			qvk.device_group_physical_devices[i] = device_group_create_info.pPhysicalDevices[i];
		}
		Com_Printf("SLI: using device group 0 with %d device(s).\n", qvk.device_count);
	}
	else
	{
		qvk.device_count = 1;
		if (!cvar_sli->integer)
			Com_Printf("SLI: multi-GPU support disabled through the 'sli' console variable.\n");
		else
			Com_Printf("SLI: no device groups found, using a single device.\n");
	}
#else
	qvk.device_count = 1;
#endif

	/* PICKING THE DEVICE (issue #62: Intel UHD 630 + llvmpipe + GTX 1660 Ti, Linux).
	   It used to take the FIRST device in the list with the ray tracing API. Mesa's
	   llvmpipe (lavapipe) has offered both APIs since Mesa 24 and enumerated before the
	   NVIDIA card, so the game picked a CPU rasteriser. Now, among the devices offering
	   an API, the best kind of device wins (device_type_rank); ties keep list order, so
	   a machine with one kind of GPU picks exactly as before.
	   The optional extensions (Reflex, present id, FSE, fault reports, memory budget,
	   PTLAS, clusters) are read off the PICKED device after this loop. They used to be
	   OR'd over every device here, so the 1660 Ti's VK_NV_low_latency2 was requested on
	   llvmpipe and vkCreateDevice failed with VK_ERROR_EXTENSION_NOT_PRESENT. */
	int picked_device_with_ray_pipeline = -1;
	int picked_device_with_ray_query = -1;
	int rank_ray_pipeline = -1;
	int rank_ray_query = -1;
	VkDriverId picked_driver_ray_query = VK_DRIVER_ID_MAX_ENUM;
	qvk.use_ray_query = false;

	for(int i = 0; i < num_devices; i++)
	{
		VkPhysicalDeviceDriverProperties driver_properties = {
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES,
			.pNext = NULL
		};

		VkPhysicalDeviceProperties2 dev_properties2 = {
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
			.pNext = &driver_properties
		};
		vkGetPhysicalDeviceProperties2(devices[i], &dev_properties2);

		VkPhysicalDeviceFeatures dev_features;
		vkGetPhysicalDeviceFeatures(devices[i], &dev_features);

		const VkPhysicalDeviceType dev_type = dev_properties2.properties.deviceType;
		const int rank = device_type_rank(dev_type);

		Com_Printf("Physical device %d: %s (%s)\n", i, dev_properties2.properties.deviceName,
			device_type_name(dev_type));

		uint32_t num_ext;
		vkEnumerateDeviceExtensionProperties(devices[i], NULL, &num_ext, NULL);

		VkExtensionProperties *ext_properties = alloca(sizeof(VkExtensionProperties) * num_ext);
		vkEnumerateDeviceExtensionProperties(devices[i], NULL, &num_ext, ext_properties);

		bool has_ray_pipeline = false;
		bool has_ray_query = false;

		Com_Printf("Supported Vulkan device extensions:\n");
		for(int j = 0; j < num_ext; j++)
		{
			Com_Printf("  %s\n", ext_properties[j].extensionName);

			if (!strcmp(ext_properties[j].extensionName, VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME))
				has_ray_pipeline = true;

			if (!strcmp(ext_properties[j].extensionName, VK_KHR_RAY_QUERY_EXTENSION_NAME))
				has_ray_query = true;
		}

		if (has_ray_pipeline && rank > rank_ray_pipeline)
		{
			picked_device_with_ray_pipeline = i;
			rank_ray_pipeline = rank;
		}

		if (has_ray_query && rank > rank_ray_query)
		{
			picked_device_with_ray_query = i;
			rank_ray_query = rank;
			picked_driver_ray_query = driver_properties.driverID;
		}
	}

	int picked_device = -1;
	const int best_rank = max(rank_ray_query, rank_ray_pipeline);

	/* An explicit ray_tracing_api is honoured on the best kind of device that has ray
	   tracing at all - never by moving the game onto a CPU device while a GPU offers
	   the other API. */
	if (!Q_strcasecmp(cvar_ray_tracing_api->string, "query") && picked_device_with_ray_query >= 0
		&& rank_ray_query == best_rank)
	{
		qvk.use_ray_query = true;
		picked_device = picked_device_with_ray_query;
	}
	else if (!Q_strcasecmp(cvar_ray_tracing_api->string, "pipeline") && picked_device_with_ray_pipeline >= 0
		&& rank_ray_pipeline == best_rank)
	{
		qvk.use_ray_query = false;
		picked_device = picked_device_with_ray_pipeline;
	}

	if (picked_device < 0)
	{
		if (Q_strcasecmp(cvar_ray_tracing_api->string, "auto"))
		{
			Com_WPrintf("Requested Ray Tracing API (%s) is not available, switching to automatic selection.\n", cvar_ray_tracing_api->string);
		}

		if (picked_device_with_ray_query >= 0 && rank_ray_query == best_rank
			&& picked_driver_ray_query == VK_DRIVER_ID_NVIDIA_PROPRIETARY)
		{
			// Pick KHR_ray_query on NVIDIA drivers, if available.
			qvk.use_ray_query = true;
			picked_device = picked_device_with_ray_query;
		}
		else if (picked_device_with_ray_pipeline >= 0 && rank_ray_pipeline == best_rank)
		{
			// Pick KHR_ray_tracing_pipeline otherwise
			qvk.use_ray_query = false;
			picked_device = picked_device_with_ray_pipeline;
		}
		else if (picked_device_with_ray_query >= 0)
		{
			// The best device has ray query only
			qvk.use_ray_query = true;
			picked_device = picked_device_with_ray_query;
		}
	}

	if (picked_device < 0)
	{
		Com_Error(ERR_FATAL, "No ray tracing capable GPU found.");
	}

	qvk.physical_device = devices[picked_device];

	/* The optional extensions, checked on the picked device only (see the top of the
	   device pick): a mixed system must not request one GPU's extensions on another.
	   Reset first, so a vid_restart after a vk_gpu_diag change drops what it no longer
	   asks for. */
	{
		uint32_t num_ext;
		vkEnumerateDeviceExtensionProperties(qvk.physical_device, NULL, &num_ext, NULL);
		VkExtensionProperties *ext_properties = alloca(sizeof(VkExtensionProperties) * num_ext);
		vkEnumerateDeviceExtensionProperties(qvk.physical_device, NULL, &num_ext, ext_properties);

		/* vk_gpu_diag - HOW MUCH GPU-FAULT INSTRUMENTATION TO ASK FOR.

		   Gated because the instrumentation is not free of side effects, and
		   the first session under it did not reproduce the fault it was added
		   to catch. Enabling VK_EXT_device_fault makes the driver track
		   faults, which can move allocations; a checkpoint is a token in the
		   command stream between passes, which perturbs scheduling. Either
		   can hide a race, and this bug already looks race-shaped - it is
		   suppressed by the same things that suppress the fog fade.

		     0 - neither. Byte-for-byte the behaviour before any of this, for
		         reproducing the crash.
		     1 - device fault only. No command-stream change at all, so the
		         frame is scheduled exactly as at 0, but a lost device still
		         reports its address. Try this FIRST when 2 will not crash.
		     2 - both, so a fault also names the pass that was in flight.

		   CVAR_REFRESH: both are requested at device creation, so a change
		   needs a vid_restart.

		   Default 0 since 2026-11-04: Matt measured 1-2 fps from 2 -> 0, and the
		   hangs this was added for were overclock-related. Set 2 when hunting a
		   device loss. */
		const int gpu_diag = Cvar_Get("vk_gpu_diag", "0",
			CVAR_REFRESH | CVAR_ARCHIVE)->integer;

		qvk.supports_fse = false;
		qvk.supports_low_latency = false;
		qvk.supports_present_id = false;
		qvk.supports_ptlas = false;
		qvk.supports_clusters = false;
		qvk.supports_device_fault = false;
		qvk.supports_address_binding_report = false;
		qvk.supports_checkpoints = false;
		qvk.supports_memory_budget = false;

		for (uint32_t k = 0; k < num_ext; k++)
		{
			const char *ext_name = ext_properties[k].extensionName;

#ifdef _WIN32
			if (!strcmp(ext_name, VK_EXT_FULL_SCREEN_EXCLUSIVE_EXTENSION_NAME))
				qvk.supports_fse = true;
#endif

			// NVIDIA Reflex (reflex.c)
			if (!strcmp(ext_name, VK_NV_LOW_LATENCY_2_EXTENSION_NAME))
				qvk.supports_low_latency = true;

			if (!strcmp(ext_name, VK_KHR_PRESENT_ID_EXTENSION_NAME))
				qvk.supports_present_id = true;

			// the partitioned TLAS (pt_ptlas); its feature is asked at device creation.
			// Off on Vulkan, so never asked for: VKPT_PTLAS in vkpt.h (issue #27)
			if (VKPT_PTLAS && !strcmp(ext_name, VK_NV_PARTITIONED_ACCELERATION_STRUCTURE_EXTENSION_NAME))
				qvk.supports_ptlas = true;

			// clustered dynamic geometry (pt_clusters); its feature is asked at device creation
			if (!strcmp(ext_name, VK_NV_CLUSTER_ACCELERATION_STRUCTURE_EXTENSION_NAME))
				qvk.supports_clusters = true;

			if (gpu_diag >= 1 && !strcmp(ext_name, VK_EXT_DEVICE_FAULT_EXTENSION_NAME))
				qvk.supports_device_fault = true;

			/* Every memory bind and unbind - images and driver-internal
			   allocations included - with its address range, so a fault address
			   can be named even when it is in no buffer this engine created. */
			if (gpu_diag >= 1 && !strcmp(ext_name, VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME))
				qvk.supports_address_binding_report = true;

			if (gpu_diag >= 2 && !strcmp(ext_name, VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME))
				qvk.supports_checkpoints = true;

			// the game's video memory against Windows' budget for it (vk_vram_usage)
			if (!strcmp(ext_name, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME))
				qvk.supports_memory_budget = true;
		}

		/* NGX's extensions: a mixed AMD + NVIDIA system must not request NVX
		   extensions on the AMD one. */
		int found = 0;
		for (int j = 0; j < LENGTH(vk_requested_device_extensions_ngx); j++)
		{
			for (uint32_t k = 0; k < num_ext; k++)
			{
				if (!strcmp(ext_properties[k].extensionName, vk_requested_device_extensions_ngx[j]))
				{
					found++;
					break;
				}
			}
		}
		qvk.supports_ngx = (found == LENGTH(vk_requested_device_extensions_ngx));
		if (!qvk.supports_ngx)
			Com_Printf("NVX extensions not available: DLSS, DLSS-G and DLSS 5 are disabled on this GPU.\n");
	}

	{
		VkPhysicalDeviceDriverProperties driver_properties = {
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES,
			.pNext = NULL
		};

		VkPhysicalDeviceProperties2 dev_properties2 = {
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
			.pNext = &driver_properties
		};

		vkGetPhysicalDeviceProperties2(devices[picked_device], &dev_properties2);

		// Store the timestamp period to get correct profiler results
		qvk.timestampPeriod = dev_properties2.properties.limits.timestampPeriod;

		Com_Printf("Picked physical device %d: %s (%s)\n", picked_device, dev_properties2.properties.deviceName,
			device_type_name(dev_properties2.properties.deviceType));
		Com_Printf("Using %s\n", (qvk.use_ray_query ? VK_KHR_RAY_QUERY_EXTENSION_NAME : VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME));

#ifdef _WIN32
		if (dev_properties2.properties.vendorID == 0x10de) // NVIDIA vendor ID
		{
			uint32_t driver_major = (dev_properties2.properties.driverVersion >> 22) & 0x3ff;
			uint32_t driver_minor = (dev_properties2.properties.driverVersion >> 14) & 0xff;

			Com_Printf("NVIDIA GPU detected. Driver version: %u.%02u\n", driver_major, driver_minor);
			
			uint32_t required_major = 0;
			uint32_t required_minor = 0;
			int nfields = sscanf(cvar_min_driver_version_nvidia->string, "%u.%u", &required_major, &required_minor);
			if (nfields == 2)
			{
				if (driver_major < required_major || driver_major == required_major && driver_minor < required_minor)
				{
					Com_Error(ERR_FATAL, "This game requires NVIDIA Graphics Driver version to be at least %u.%02u, "
						"while the installed version is %u.%02u.\nPlease update the NVIDIA Graphics Driver.",
						required_major, required_minor, driver_major, driver_minor);
				}
			}
		}
		else if (driver_properties.driverID == VK_DRIVER_ID_AMD_PROPRIETARY)
		{
			Com_Printf("AMD GPU detected. Driver version: %s\n", driver_properties.driverInfo);

			uint32_t present_major = 0;
			uint32_t present_minor = 0;
			uint32_t present_patch = 0;
			int nfields_present = sscanf(driver_properties.driverInfo, "%u.%u.%u", &present_major, &present_minor, &present_patch);

			uint32_t required_major = 0;
			uint32_t required_minor = 0;
			uint32_t required_patch = 0;
			int nfields_required = sscanf(cvar_min_driver_version_amd->string, "%u.%u.%u", &required_major, &required_minor, &required_patch);

			if (nfields_present == 3 && nfields_required == 3)
			{
				if (present_major < required_major || present_major == required_major && present_minor < required_minor || present_major == required_major && present_minor == required_minor && present_patch < required_patch)
				{
					Com_Error(ERR_FATAL, "This game requires AMD Radeon Software version to be at least %s, while the installed version is %s.\nPlease update the AMD Radeon Software.",
						cvar_min_driver_version_amd->string, driver_properties.driverInfo);
				}
			}
		}
#endif
	}

	// Query device 16-bit float capabilities
	VkPhysicalDevice16BitStorageFeatures features_16bit_storage = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES,
	};
	{
		VkPhysicalDeviceVulkan12Features device_features_1_2 = {
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
			.pNext = &features_16bit_storage
		};
		VkPhysicalDeviceFeatures2 device_features = {
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2_KHR,
			.pNext = &device_features_1_2
		};
		vkGetPhysicalDeviceFeatures2(qvk.physical_device, &device_features);
		qvk.supports_fp16 = device_features_1_2.shaderFloat16 && features_16bit_storage.storageBuffer16BitAccess;
		qvk.supports_storage_image_without_format = device_features.features.shaderStorageImageReadWithoutFormat
		                                         && device_features.features.shaderStorageImageWriteWithoutFormat;
	}
	Com_Printf("FP16 support: %s\n", qvk.supports_fp16 ? "yes" : "no");

	vkGetPhysicalDeviceMemoryProperties(qvk.physical_device, &qvk.mem_properties);

	/* queue family and create physical device */
	uint32_t num_queue_families = 0;
	vkGetPhysicalDeviceQueueFamilyProperties(qvk.physical_device, &num_queue_families, NULL);
	VkQueueFamilyProperties *queue_families = alloca(sizeof(VkQueueFamilyProperties) * num_queue_families);
	vkGetPhysicalDeviceQueueFamilyProperties(qvk.physical_device, &num_queue_families, queue_families);

	// Com_Printf("num queue families: %d\n", num_queue_families);

	qvk.queue_idx_graphics = -1;
	qvk.queue_idx_transfer = -1;
	uint32_t graphics_family_queue_count = 0;

	/* pt_transfer_on_graphics 1 (read at device creation, so set it on the command
	   line or vid_restart): put the per-frame staging uploads on the graphics queue
	   instead of a dedicated transfer family. Diagnostic for the "upload lights"
	   profiler spikes - see the UPLOAD SPIKE TRACKER in profiler.c. */
	const bool transfer_on_graphics = Cvar_Get("pt_transfer_on_graphics", "0", 0)->integer != 0;

	for(int i = 0; i < num_queue_families; i++) {
		if(!queue_families[i].queueCount)
			continue;
		VkBool32 present_support = 0;
		vkGetPhysicalDeviceSurfaceSupportKHR(qvk.physical_device, i, qvk.surface, &present_support);

		const int supports_graphics = queue_families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT;
		const int supports_compute = queue_families[i].queueFlags & VK_QUEUE_COMPUTE_BIT;
		const int supports_transfer = queue_families[i].queueFlags & VK_QUEUE_TRANSFER_BIT;

		if(supports_graphics && supports_compute && qvk.queue_idx_graphics < 0) {
			if(!present_support)
				continue;
			qvk.queue_idx_graphics = i;
			graphics_family_queue_count = queue_families[i].queueCount;
		}
		if(supports_transfer && (qvk.queue_idx_transfer < 0 || qvk.queue_idx_graphics == qvk.queue_idx_transfer)) {
			qvk.queue_idx_transfer = i;
		}
	}

	if(transfer_on_graphics && qvk.queue_idx_graphics >= 0)
		qvk.queue_idx_transfer = qvk.queue_idx_graphics;

	/* ASYNC COMPUTE: a family with COMPUTE and no GRAPHICS, i.e. the hardware's
	   async compute engine. Work submitted there runs concurrently with the
	   graphics queue and fills the shader units the ray tracing passes leave idle
	   while they wait on traversal. Needs timestamps, because the profiler markers
	   of the passes moved there are written from this queue.

	   If the only such family is the one the transfer queue already took, a second
	   queue from it is used, so the per-frame uploads and the async work do not
	   serialise behind each other; with only one queue there, async compute is
	   simply not used. Multi-GPU (device groups) never uses it. */
	qvk.queue_idx_compute = -1;
	uint32_t compute_queue_index = 0;
	for(int i = 0; i < num_queue_families; i++) {
		const VkQueueFlags flags = queue_families[i].queueFlags;
		if(!queue_families[i].queueCount
		   || !(flags & VK_QUEUE_COMPUTE_BIT) || (flags & VK_QUEUE_GRAPHICS_BIT)
		   || queue_families[i].timestampValidBits == 0)
			continue;
		if(i == qvk.queue_idx_transfer) {
			// usable only as its second queue; keep looking for a family of its own
			if(queue_families[i].queueCount >= 2 && qvk.queue_idx_compute < 0) {
				qvk.queue_idx_compute = i;
				compute_queue_index = 1;
			}
			continue;
		}
		qvk.queue_idx_compute = i;
		compute_queue_index = 0;
		break;
	}
	qvk.async_compute_available = qvk.queue_idx_compute >= 0 && qvk.device_count == 1;
	if(!qvk.async_compute_available)
		qvk.queue_idx_compute = -1;
	qvk.queue_families_graphics_compute[0] = (uint32_t)qvk.queue_idx_graphics;
	qvk.queue_families_graphics_compute[1] = (uint32_t)qvk.queue_idx_compute;

	/* THE SOUND'S QUEUE (sound_trace.c): the reflections traced on the GPU are
	   submitted from the sound's simulation thread, so they need a queue nothing
	   else uses. The first compute-only family with one left after the transfer
	   and async compute queues taken from it. No timestamps needed. */
	qvk.queue_idx_sound = -1;
	uint32_t sound_queue_index = 0;
	for(int i = 0; i < num_queue_families && qvk.device_count == 1; i++) {
		const VkQueueFlags flags = queue_families[i].queueFlags;
		uint32_t taken = 0;
		if(!(flags & VK_QUEUE_COMPUTE_BIT) || (flags & VK_QUEUE_GRAPHICS_BIT))
			continue;
		if(i == qvk.queue_idx_transfer)
			taken = 1;
		if(i == qvk.queue_idx_compute)
			taken = max(taken, compute_queue_index + 1);
		if(queue_families[i].queueCount > taken) {
			qvk.queue_idx_sound = i;
			sound_queue_index = taken;
			break;
		}
	}

	Com_Printf("Vulkan queue families: graphics %d, transfer %d, compute %d%s, sound %d\n",
		qvk.queue_idx_graphics, qvk.queue_idx_transfer, qvk.queue_idx_compute,
		qvk.async_compute_available ? "" : " (no async compute)", qvk.queue_idx_sound);

	if(qvk.queue_idx_graphics < 0 || qvk.queue_idx_transfer < 0) {
		Com_Error(ERR_FATAL, "Could not find a suitable Vulkan queue family!\n");
		return false;
	}
	
	float queue_priorities = 1.0f;
	int num_create_queues = 0;
	VkDeviceQueueCreateInfo queue_create_info[4];
	static const float two_queue_priorities[2] = { 1.0f, 1.0f };

	/* A DEDICATED PRESENT QUEUE, when the graphics family has a second queue.

	   vkQueuePresentKHR is a queue operation and a single queue processes its
	   submissions in order, so a present issued on the graphics queue AFTER the next
	   frame's render submit cannot reach the display until that render has completed on
	   the GPU. With frame generation that put a whole rendered frame's worth of GPU work
	   between the present call and the flip and made every present of a group flip in one
	   burst - PresentMon measured display changes 0.11 ms apart with a 33 ms gap, i.e.
	   half the presented frames never visible. The present thread therefore gets a queue
	   of its own; the render submits it must not queue behind stay on queue_graphics.
	   Same queue family, so swapchain images need no ownership transfer. */
	const bool want_present_queue = graphics_family_queue_count >= 2;
	static const float graphics_queue_priorities[2] = { 1.0f, 1.0f };

	{
		VkDeviceQueueCreateInfo q = {
			.sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
			.queueCount       = want_present_queue ? 2 : 1,
			.pQueuePriorities = want_present_queue ? graphics_queue_priorities : &queue_priorities,
			.queueFamilyIndex = qvk.queue_idx_graphics,
		};

		queue_create_info[num_create_queues++] = q;
	};
	if(qvk.queue_idx_transfer != qvk.queue_idx_graphics) {
		// the compute queue shares this family when it is queue 1 of it
		const bool with_compute = qvk.async_compute_available && qvk.queue_idx_compute == qvk.queue_idx_transfer;
		VkDeviceQueueCreateInfo q = {
			.sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
			.queueCount       = with_compute ? 2 : 1,
			.pQueuePriorities = with_compute ? two_queue_priorities : &queue_priorities,
			.queueFamilyIndex = qvk.queue_idx_transfer,
		};
		queue_create_info[num_create_queues++] = q;
	};
	if(qvk.async_compute_available && qvk.queue_idx_compute != qvk.queue_idx_transfer) {
		VkDeviceQueueCreateInfo q = {
			.sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
			.queueCount       = 1,
			.pQueuePriorities = &queue_priorities,
			.queueFamilyIndex = qvk.queue_idx_compute,
		};
		queue_create_info[num_create_queues++] = q;
	};
	/* the sound's queue: one more of a family already asked for, or a family of
	   its own. Below the render work in priority, as far as that means anything. */
	static float sound_family_priorities[16];
	if(qvk.queue_idx_sound >= 0 && sound_queue_index < LENGTH(sound_family_priorities)) {
		for(uint32_t k = 0; k < LENGTH(sound_family_priorities); k++)
			sound_family_priorities[k] = k < sound_queue_index ? 1.0f : 0.5f;
		int found = -1;
		for(int k = 0; k < num_create_queues; k++)
			if(queue_create_info[k].queueFamilyIndex == (uint32_t)qvk.queue_idx_sound)
				found = k;
		if(found < 0) {
			VkDeviceQueueCreateInfo q = {
				.sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
				.queueFamilyIndex = qvk.queue_idx_sound,
			};
			found = num_create_queues++;
			queue_create_info[found] = q;
		}
		queue_create_info[found].queueCount = sound_queue_index + 1;
		queue_create_info[found].pQueuePriorities = sound_family_priorities;
	} else {
		qvk.queue_idx_sound = -1;
	}

#ifdef VKPT_DEVICE_GROUPS
	if (qvk.device_count > 1) {
		features_16bit_storage.pNext = &device_group_create_info;
	}
#endif

	VkPhysicalDeviceAccelerationStructureFeaturesKHR physical_device_as_features = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR,
		.pNext = &features_16bit_storage,
		.accelerationStructure = VK_TRUE,
	};

	VkPhysicalDeviceRayTracingPipelineFeaturesKHR physical_device_rt_pipeline_features = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR,
		.pNext = &physical_device_as_features,
		.rayTracingPipeline = VK_TRUE
	};

	VkPhysicalDeviceRayQueryFeaturesKHR physical_device_ray_query_features = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR,
		.pNext = &physical_device_as_features,
		.rayQuery = VK_TRUE
	};

	VkPhysicalDeviceVulkan12Features device_features_vk12 = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
		.descriptorIndexing = VK_TRUE,
		.shaderFloat16 = qvk.supports_fp16,
		.shaderSampledImageArrayNonUniformIndexing = VK_TRUE,
		.shaderStorageBufferArrayNonUniformIndexing = VK_TRUE,
		.runtimeDescriptorArray = VK_TRUE,
		.samplerFilterMinmax = VK_TRUE,
		.bufferDeviceAddress = VK_TRUE,
		.bufferDeviceAddressMultiDevice = qvk.device_count > 1 ? VK_TRUE : VK_FALSE,
		/* vkLatencySleepNV signals a TIMELINE semaphore, so Reflex cannot work without
		   this. It is core in 1.2 and universally supported on anything that has the
		   low latency extension. */
		.timelineSemaphore = VK_TRUE,
	};

	VkPhysicalDeviceFaultFeaturesEXT device_features_fault = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT,
		.deviceFault = VK_TRUE,
	};
	VkPhysicalDeviceAddressBindingReportFeaturesEXT device_features_binding_report = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ADDRESS_BINDING_REPORT_FEATURES_EXT,
		.reportAddressBinding = VK_TRUE,
	};
	VkPhysicalDevicePresentIdFeaturesKHR device_features_present_id = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR,
		.presentId = VK_TRUE,
	};
	VkPhysicalDeviceFeatures2 device_features = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2_KHR,
		.pNext = &device_features_vk12,
		.features = {
			.robustBufferAccess = VK_TRUE,
			.fullDrawIndexUint32 = VK_TRUE,
			.imageCubeArray = VK_TRUE,
			.independentBlend = VK_TRUE,
			.geometryShader = VK_FALSE,
			.tessellationShader = VK_FALSE,
			.sampleRateShading = VK_FALSE,
			.dualSrcBlend = VK_FALSE,
			.logicOp = VK_FALSE,
			.multiDrawIndirect = VK_FALSE,
			.drawIndirectFirstInstance = VK_FALSE,
			.depthClamp = VK_FALSE,
			.depthBiasClamp = VK_FALSE,
			.fillModeNonSolid = VK_FALSE,
			.depthBounds = VK_FALSE,
			.wideLines = VK_FALSE,
			.largePoints = VK_FALSE,
			.alphaToOne = VK_FALSE,
			.multiViewport = VK_FALSE,
			.samplerAnisotropy = VK_TRUE,
			.textureCompressionETC2 = VK_FALSE,
			.textureCompressionASTC_LDR = VK_FALSE,
			.textureCompressionBC = VK_FALSE,
			.occlusionQueryPrecise = VK_FALSE,
			.pipelineStatisticsQuery = VK_TRUE,
			.vertexPipelineStoresAndAtomics = VK_FALSE,
			.fragmentStoresAndAtomics = VK_FALSE,
			.shaderTessellationAndGeometryPointSize = VK_FALSE,
			.shaderImageGatherExtended = VK_FALSE,
			.shaderStorageImageExtendedFormats = VK_TRUE,
			.shaderStorageImageMultisample = VK_FALSE,
			/* NVIDIA Flow's compute shaders (flow.c) declare their storage images
			   without a format; ours all name one. */
			.shaderStorageImageReadWithoutFormat = qvk.supports_storage_image_without_format,
			.shaderStorageImageWriteWithoutFormat = qvk.supports_storage_image_without_format,
			.shaderUniformBufferArrayDynamicIndexing = VK_TRUE,
			.shaderSampledImageArrayDynamicIndexing = VK_TRUE,
			.shaderStorageBufferArrayDynamicIndexing = VK_TRUE,
			.shaderStorageImageArrayDynamicIndexing = VK_TRUE,
			.shaderClipDistance = VK_FALSE,
			.shaderCullDistance = VK_FALSE,
			.shaderFloat64 = VK_FALSE,
			.shaderInt64 = VK_FALSE,
			.shaderInt16 = qvk.supports_fp16,
			.shaderResourceResidency = VK_FALSE,
			.shaderResourceMinLod = VK_FALSE,
			.sparseBinding = VK_FALSE,
			.sparseResidencyBuffer = VK_FALSE,
			.sparseResidencyImage2D = VK_FALSE,
			.sparseResidencyImage3D = VK_FALSE,
			.sparseResidency2Samples = VK_FALSE,
			.sparseResidency4Samples = VK_FALSE,
			.sparseResidency8Samples = VK_FALSE,
			.sparseResidency16Samples = VK_FALSE,
			.sparseResidencyAliased = VK_FALSE,
			.variableMultisampleRate = VK_FALSE,
			.inheritedQueries = VK_FALSE,
		}
	};
	VkDeviceCreateInfo dev_create_info = {
		.sType                   = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
		.pNext                   = &device_features,
		.pQueueCreateInfos       = queue_create_info,
		.queueCreateInfoCount    = num_create_queues
	};

	uint32_t max_extension_count = LENGTH(vk_requested_device_extensions_common);
	max_extension_count += max(LENGTH(vk_requested_device_extensions_ray_pipeline), LENGTH(vk_requested_device_extensions_ray_query));
	max_extension_count += LENGTH(vk_requested_device_extensions_ngx);
	max_extension_count += LENGTH(vk_requested_device_extensions_debug);
	max_extension_count += 1; /* VK_EXT_full_screen_exclusive */
	max_extension_count += 2; /* VK_NV_low_latency2, VK_KHR_present_id */
	max_extension_count += 2; /* VK_EXT_device_fault, VK_NV_device_diagnostic_checkpoints */
	max_extension_count += 1; /* VK_EXT_device_address_binding_report */
	max_extension_count += 1; /* VK_NV_partitioned_acceleration_structure */
	max_extension_count += 1; /* VK_NV_cluster_acceleration_structure */
	max_extension_count += 1; /* VK_EXT_memory_budget */

	const char** device_extensions = alloca(sizeof(char*) * max_extension_count);
	uint32_t device_extension_count = 0;

	append_string_list(device_extensions, &device_extension_count, max_extension_count, 
		vk_requested_device_extensions_common, LENGTH(vk_requested_device_extensions_common));

	if (qvk.use_ray_query)
	{
		append_string_list(device_extensions, &device_extension_count, max_extension_count,
			vk_requested_device_extensions_ray_query, LENGTH(vk_requested_device_extensions_ray_query));

		device_features_vk12.pNext = &physical_device_ray_query_features;
	}
	else
	{
		append_string_list(device_extensions, &device_extension_count, max_extension_count,
			vk_requested_device_extensions_ray_pipeline, LENGTH(vk_requested_device_extensions_ray_pipeline));

		device_features_vk12.pNext = &physical_device_rt_pipeline_features;
	}
	
	if (qvk.supports_ngx)
	{
		append_string_list(device_extensions, &device_extension_count, max_extension_count,
			vk_requested_device_extensions_ngx, LENGTH(vk_requested_device_extensions_ngx));
	}

	if (qvk.enable_validation)
	{
		append_string_list(device_extensions, &device_extension_count, max_extension_count,
			vk_requested_device_extensions_debug, LENGTH(vk_requested_device_extensions_debug));
	}

	// Full-screen exclusive. Without it a Vulkan swapchain on Windows is an ordinary
	// windowed one as far as the compositor is concerned, whatever SDL did with the
	// display mode, and whether it gets independent flip is entirely DWM's choice.
#ifdef _WIN32
	if (qvk.supports_fse)
	{
		static const char* fse_ext[] = { VK_EXT_FULL_SCREEN_EXCLUSIVE_EXTENSION_NAME };
		append_string_list(device_extensions, &device_extension_count, max_extension_count,
			fse_ext, LENGTH(fse_ext));
	}
#endif

	// NVIDIA Reflex. Modern Reflex is a plain Vulkan extension - no SDK, no DLL, no
	// Streamline interposer. It only became reachable when the Vulkan headers moved off
	// 1.2.162, which predates the extension.
	if (qvk.supports_low_latency)
	{
		static const char* ll_ext[] = { VK_NV_LOW_LATENCY_2_EXTENSION_NAME };
		append_string_list(device_extensions, &device_extension_count, max_extension_count,
			ll_ext, LENGTH(ll_ext));
	}

	// Lets the driver tie a present back to the Reflex markers for that frame.
	if (qvk.supports_present_id)
	{
		static const char* pid_ext[] = { VK_KHR_PRESENT_ID_EXTENSION_NAME };
		append_string_list(device_extensions, &device_extension_count, max_extension_count,
			pid_ext, LENGTH(pid_ext));
	}

	/* GPU-FAULT POST-MORTEM. Requested whenever the driver offers them, because
	   the whole point is to have them already on the frame that dies - a fault
	   that only reproduces once an hour is not one you get to opt into
	   afterwards. See LIST_EXTENSIONS_DEVICE_FAULT in vkpt.h. */
	if (qvk.supports_device_fault)
	{
		static const char* fault_ext[] = { VK_EXT_DEVICE_FAULT_EXTENSION_NAME };
		append_string_list(device_extensions, &device_extension_count, max_extension_count,
			fault_ext, LENGTH(fault_ext));
		
		device_features_fault.pNext = (void*)device_features.pNext;
		device_features.pNext = &device_features_fault;
	}

	if (qvk.supports_address_binding_report)
	{
		static const char* binding_ext[] = { VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME };
		append_string_list(device_extensions, &device_extension_count, max_extension_count,
			binding_ext, LENGTH(binding_ext));

		device_features_binding_report.pNext = (void*)device_features.pNext;
		device_features.pNext = &device_features_binding_report;
	}

	if (qvk.supports_checkpoints)
	{
		static const char* cp_ext[] = { VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME };
		append_string_list(device_extensions, &device_extension_count, max_extension_count,
			cp_ext, LENGTH(cp_ext));
	}

	if (qvk.supports_memory_budget)
	{
		static const char* budget_ext[] = { VK_EXT_MEMORY_BUDGET_EXTENSION_NAME };
		append_string_list(device_extensions, &device_extension_count, max_extension_count,
			budget_ext, LENGTH(budget_ext));
	}

	/* THE PARTITIONED TLAS (pt_ptlas): the extension and its feature, when the
	   picked device has both - the A/B's twin of the D3D12 renderer's NVAPI route. */
	VkPhysicalDevicePartitionedAccelerationStructureFeaturesNV device_features_ptlas = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PARTITIONED_ACCELERATION_STRUCTURE_FEATURES_NV,
	};
	if (qvk.supports_ptlas)
	{
		VkPhysicalDeviceFeatures2 query = {
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
			.pNext = &device_features_ptlas,
		};
		vkGetPhysicalDeviceFeatures2(qvk.physical_device, &query);
		qvk.supports_ptlas = device_features_ptlas.partitionedAccelerationStructure == VK_TRUE;
	}
	if (qvk.supports_ptlas)
	{
		static const char* ptlas_ext[] = { VK_NV_PARTITIONED_ACCELERATION_STRUCTURE_EXTENSION_NAME };
		append_string_list(device_extensions, &device_extension_count, max_extension_count,
			ptlas_ext, LENGTH(ptlas_ext));

		device_features_ptlas.pNext = (void*)device_features.pNext;
		device_features.pNext = &device_features_ptlas;
	}

	/* CLUSTERED DYNAMIC GEOMETRY (pt_clusters, clusters.h): the extension and its
	   feature where the device has both (pt_clusters_available), but ENABLED only
	   while pt_clusters is 1. It is CVAR_REFRESH, so changing it makes a new device,
	   and pt_clusters 0 runs on one without the feature - nothing of it in the
	   baseline of the A/B (on D3D12 the same goes for NVAPI's pipeline option). */
	VkPhysicalDeviceClusterAccelerationStructureFeaturesNV device_features_clusters = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CLUSTER_ACCELERATION_STRUCTURE_FEATURES_NV,
	};
	if (qvk.supports_clusters)
	{
		VkPhysicalDeviceFeatures2 query = {
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
			.pNext = &device_features_clusters,
		};
		vkGetPhysicalDeviceFeatures2(qvk.physical_device, &query);
		qvk.supports_clusters = device_features_clusters.clusterAccelerationStructure == VK_TRUE;
	}
	qvk.clusters_enabled = qvk.supports_clusters && Cvar_Get("pt_clusters", "0", CVAR_REFRESH)->integer != 0;
	if (qvk.clusters_enabled)
	{
		static const char* clusters_ext[] = { VK_NV_CLUSTER_ACCELERATION_STRUCTURE_EXTENSION_NAME };
		append_string_list(device_extensions, &device_extension_count, max_extension_count,
			clusters_ext, LENGTH(clusters_ext));

		device_features_clusters.pNext = (void*)device_features.pNext;
		device_features.pNext = &device_features_clusters;
	}

	/* Chain the present-id feature in only when the extension is actually enabled -
	   passing a feature struct for an unrequested extension is invalid usage. The
	   Reflex extension itself has no feature struct to enable. */
	if (qvk.supports_present_id)
	{
		device_features_present_id.pNext = (void*)device_features.pNext;
		device_features.pNext = &device_features_present_id;
	}

	dev_create_info.enabledExtensionCount = device_extension_count;
	dev_create_info.ppEnabledExtensionNames = device_extensions;

	/* create device and queue */
	result = vkCreateDevice(qvk.physical_device, &dev_create_info, NULL, &qvk.device);
	if (result != VK_SUCCESS)
	{
		Com_Error(ERR_FATAL, "Failed to create a Vulkan device.\nError code: %s", qvk_result_to_string(result));
		return false;
	}


	
	vkGetDeviceQueue(qvk.device, qvk.queue_idx_graphics, 0, &qvk.queue_graphics);
	vkGetDeviceQueue(qvk.device, qvk.queue_idx_transfer, 0, &qvk.queue_transfer);

	qvk.queue_compute = VK_NULL_HANDLE;
	if (qvk.async_compute_available)
		vkGetDeviceQueue(qvk.device, qvk.queue_idx_compute, compute_queue_index, &qvk.queue_compute);

	qvk.queue_sound = VK_NULL_HANDLE;
	if (qvk.queue_idx_sound >= 0)
		vkGetDeviceQueue(qvk.device, qvk.queue_idx_sound, sound_queue_index, &qvk.queue_sound);

	qvk.queue_present = qvk.queue_graphics;
	qvk.queue_present_dedicated = false;
	if (want_present_queue) {
		VkQueue present_queue = VK_NULL_HANDLE;
		vkGetDeviceQueue(qvk.device, qvk.queue_idx_graphics, 1, &present_queue);
		if (present_queue != VK_NULL_HANDLE && present_queue != qvk.queue_graphics) {
			qvk.queue_present = present_queue;
			qvk.queue_present_dedicated = true;
		}
	}
	Com_Printf("Present queue: %s\n", qvk.queue_present_dedicated
		? "dedicated (graphics family, queue 1)"
		: "shared with graphics - frame generation will flip in bursts");

#define VK_EXTENSION_DO(a) \
	q##a = (PFN_##a) vkGetDeviceProcAddr(qvk.device, #a); \
	if(!q##a) { Com_EPrintf("warning: could not load function %s\n", #a); }

#ifdef _WIN32
	if (qvk.supports_fse)
		qvkAcquireFullScreenExclusiveModeEXT = (PFN_vkAcquireFullScreenExclusiveModeEXT)
			vkGetDeviceProcAddr(qvk.device, "vkAcquireFullScreenExclusiveModeEXT");
#endif

	LIST_EXTENSIONS_ACCEL_STRUCT

	if (!qvk.use_ray_query)
	{
		LIST_EXTENSIONS_RAY_PIPELINE
	}

	if(qvk.enable_validation)
	{
		LIST_EXTENSIONS_DEBUG
	}

	if (qvk.supports_device_fault)
	{
		LIST_EXTENSIONS_DEVICE_FAULT
	}

	if (qvk.supports_checkpoints)
	{
		LIST_EXTENSIONS_CHECKPOINTS
	}

	if (qvk.supports_ptlas)
	{
		LIST_EXTENSIONS_PTLAS
	}

	if (qvk.clusters_enabled)
	{
		LIST_EXTENSIONS_CLUSTERS
	}

#undef VK_EXTENSION_DO

	Com_Printf("-----------------------\n");


	if (DLSSEnabled()) {
		DLSSConstructor(qvk.instance, qvk.device, qvk.physical_device, DLSS_PROJECT_ID, qtrue);
	}
	// what the reconstruction menu may offer, NGX up or not - before the swapchain,
	// which asks DLSSGEnabled
	DLSSPublishAvailability();

	return true;
}

/* A fingerprint of the SPIR-V actually loaded - FNV-1a over every module's
   path, size and bytes, in load order - so a screenshot of the console says
   which shaders the game was really running, whatever pack or loose folder
   they came from. Published as the read-only cvar pt_shader_version (the
   console draws it under the engine version) and printed once per load. */
static uint64_t shader_hash;
static int      shader_hash_modules;

static void shader_hash_add(const void *data, size_t size)
{
	const unsigned char *p = data;
	for (size_t i = 0; i < size; i++) {
		shader_hash ^= p[i];
		shader_hash *= 0x100000001b3ull;
	}
}

static VkShaderModule
create_shader_module_from_file(const char *name, const char *enum_name, bool is_rt_shader)
{
	const char* suffix = "";
	if (is_rt_shader)
	{
		if (qvk.use_ray_query)
			suffix = ".query";
		else
			suffix = ".pipeline";
	}

	char path[1024];
	snprintf(path, sizeof path, "shader_vkpt/%s%s.spv", name ? name : (enum_name + 8), suffix);
	if(!name) {
		int len = 0;
		for(len = 0; path[len]; len++)
			path[len] = tolower(path[len]);
		while(--len >= 0) {
			if(path[len] == '_') {
				path[len] = '.';
				break;
			}
		}
	}

	char *data;
	size_t size;

	size = FS_LoadFile(path, (void**)&data);
	if(!data) {
		Com_EPrintf("Couldn't find shader module %s!\n", path);
		return VK_NULL_HANDLE;
	}

	shader_hash_add(path, strlen(path));
	shader_hash_add(&size, sizeof(size));
	shader_hash_add(data, size);
	shader_hash_modules++;

	VkShaderModule module;

	VkShaderModuleCreateInfo create_info = {
		.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
		.codeSize = size,
		.pCode = (uint32_t *) data,
	};

	_VK(vkCreateShaderModule(qvk.device, &create_info, NULL, &module));

	Z_Free(data);

	return module;
}

VkResult
vkpt_load_shader_modules()
{
	VkResult ret = VK_SUCCESS;

	shader_hash = 0xcbf29ce484222325ull;
	shader_hash_modules = 0;
#define SHADER_MODULE_DO(a) do { \
	qvk.shader_modules[a] = create_shader_module_from_file(shader_module_file_names[a], #a, IS_RT_SHADER); \
	ret = (ret == VK_SUCCESS && qvk.shader_modules[a]) ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED; \
	if(qvk.shader_modules[a]) { \
		ATTACH_LABEL_VARIABLE_NAME((uint64_t)qvk.shader_modules[a], SHADER_MODULE, #a); \
	}\
	} while(0);

#define IS_RT_SHADER false
	LIST_SHADER_MODULES;
#undef IS_RT_SHADER
#define IS_RT_SHADER true
	LIST_RT_RGEN_SHADER_MODULES
	if(!qvk.use_ray_query)
	{
		LIST_RT_PIPELINE_SHADER_MODULES
	}
#undef IS_RT_SHADER

#undef SHADER_MODULE_DO

	{
		char ver[32];
		// fold to 32 bits: 8 hex digits is plenty to tell two sets apart
		Q_snprintf(ver, sizeof(ver), "%08x", (unsigned)(shader_hash ^ (shader_hash >> 32)));
		Cvar_FullSet("pt_shader_version", ver, CVAR_ROM, FROM_CODE);
		Com_Printf("Shader version: %s (%d modules, %s)\n", ver, shader_hash_modules,
		           qvk.use_ray_query ? "ray query" : "ray pipeline");
	}

	return ret;
}

VkResult
vkpt_destroy_shader_modules()
{
	for (int i = 0; i < NUM_QVK_SHADER_MODULES; i++)
	{
		vkDestroyShaderModule(qvk.device, qvk.shader_modules[i], NULL);
		qvk.shader_modules[i] = VK_NULL_HANDLE;
	}

	return VK_SUCCESS;
}

VkResult
destroy_swapchain(void)
{
	swapchain_held_reset();
	for(int i = 0; i < qvk.num_swap_chain_images; i++) {
		vkDestroyImageView  (qvk.device, qvk.swap_chain_image_views[i], NULL);
		qvk.swap_chain_image_views[i] = VK_NULL_HANDLE;
	}
	free(qvk.swap_chain_image_views);
	qvk.swap_chain_image_views = NULL;

	free(qvk.swap_chain_images);
	qvk.swap_chain_images = NULL;

	// HDR10: the frame images themselves (the array above only held their handles)
	vkpt_hdr10_swapchain_destroy();

	if (qvk.semaphores_present) {
		for (int i = 0; i < qvk.num_swap_chain_images; i++)
			vkDestroySemaphore(qvk.device, qvk.semaphores_present[i], NULL);
		free(qvk.semaphores_present);
		qvk.semaphores_present = NULL;
	}

	qvk.num_swap_chain_images = 0;

	Reflex_OnSwapchainDestroyed();
	vkDestroySwapchainKHR(qvk.device, qvk.swap_chain, NULL);
	qvk.swap_chain = VK_NULL_HANDLE;

	return VK_SUCCESS;
}

int
destroy_vulkan(void)
{
	vkpt_device_wait_idle();

	destroy_swapchain();
	vkDestroySurfaceKHR(qvk.instance, qvk.surface,    NULL);

	for (int frame = 0; frame < MAX_FRAMES_IN_FLIGHT; frame++)
	{
		for (int gpu = 0; gpu < qvk.device_count; gpu++)
		{
			semaphore_group_t* group = &qvk.semaphores[frame][gpu];

			vkDestroySemaphore(qvk.device, group->image_available, NULL);
			vkDestroySemaphore(qvk.device, group->render_finished, NULL);
			for (int fg = 0; fg < DLSSG_MAX_GENERATED_FRAMES; fg++)
				vkDestroySemaphore(qvk.device, group->image_available_fg[fg], NULL);
			vkDestroySemaphore(qvk.device, group->transfer_finished, NULL);
			vkDestroySemaphore(qvk.device, group->trace_finished, NULL);
			vkDestroySemaphore(qvk.device, group->fog_inputs_ready, NULL);
			vkDestroySemaphore(qvk.device, group->primary_finished, NULL);
			vkDestroySemaphore(qvk.device, group->fog_finished, NULL);
		}
	}

	for(int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
		vkDestroyFence(qvk.device, qvk.fences_frame_sync[i], NULL);
	}

	vkpt_free_command_buffers(&qvk.cmd_buffers_graphics);
	vkpt_free_command_buffers(&qvk.cmd_buffers_transfer);
	vkpt_free_command_buffers(&qvk.cmd_buffers_compute);

	vkDestroyCommandPool(qvk.device, qvk.cmd_buffers_graphics.command_pool, NULL);
	vkDestroyCommandPool(qvk.device, qvk.cmd_buffers_transfer.command_pool, NULL);
	if (qvk.cmd_buffers_compute.command_pool)
		vkDestroyCommandPool(qvk.device, qvk.cmd_buffers_compute.command_pool, NULL);
	qvk.cmd_buffers_compute.command_pool = VK_NULL_HANDLE;

	vkDestroyDevice(qvk.device,   NULL);
	// Never leave a destroyed handle behind: the code vkpt shares with the D3D12
	// renderer reads qvk.device != NULL as "Vulkan is running". A stale one after
	// vid_rtx 1 -> 3 sent the D3D12 frame into vkCreateImage on the dead device,
	// and the loader's invalid-handle check abort()ed the game without a word.
	qvk.device = VK_NULL_HANDLE;
	_VK(qvkDestroyDebugUtilsMessengerEXT(qvk.instance, qvk.dbg_messenger, NULL));
	qvk.dbg_messenger = VK_NULL_HANDLE;
	vkDestroyInstance(qvk.instance, NULL);
	qvk.instance = VK_NULL_HANDLE;

	free(qvk.extensions);
	qvk.extensions = NULL;
	qvk.num_extensions = 0;

	free(qvk.layers);
	qvk.layers = NULL;
	qvk.num_layers = 0;

	// Clear the extension function pointers to make sure they don't refer non-requested extensions after vid_restart
#define VK_EXTENSION_DO(a) q##a = NULL;
	LIST_EXTENSIONS_ACCEL_STRUCT
	LIST_EXTENSIONS_RAY_PIPELINE
	LIST_EXTENSIONS_DEBUG
	LIST_EXTENSIONS_INSTANCE
	LIST_EXTENSIONS_DEVICE_FAULT
	LIST_EXTENSIONS_CHECKPOINTS
	LIST_EXTENSIONS_PTLAS
	LIST_EXTENSIONS_CLUSTERS
#undef VK_EXTENSION_DO

	return 0;
}



static int entity_frame_num = 0;
static uint32_t model_entity_ids[2][MAX_MODEL_INSTANCES];
// For `mat create_instance` on a model (process_render_feedback): where each model
// instance's entity stands, and the material index it was drawn with (0 = not a
// placed model: the gun in hand, a brush entity)
static vec3_t   model_instance_origin[2][MAX_MODEL_INSTANCES];
static uint32_t model_instance_material[2][MAX_MODEL_INSTANCES];
// ...and its model handle and mesh, for 'mat split_face_emissive' (mat_model_pick)
static int      model_instance_model[2][MAX_MODEL_INSTANCES];
static int      model_instance_mesh[2][MAX_MODEL_INSTANCES];
// ...and for a brush entity (a door, a platform, a lift), its inline model + 1;
// 0 = not one. Cleared every frame (prepare_entities), set by process_bsp_entity.
static uint16_t model_instance_bsp_model[2][MAX_MODEL_INSTANCES];
static int blood_model_instance_idx = -1;

// Where the blood section starts in the instanced buffers. A HIGH-WATER MARK of
// the model primitives, not simply "after the models" - see the block comment at
// the reservation in prepare_entities.
static uint32_t blood_prim_base = 0;
static int model_entity_id_count[2];
static int light_entity_ids[2][MAX_MODEL_LIGHTS];
static int light_entity_id_count[2];
static int iqm_matrix_count[2];
static ModelInstance model_instances_prev[MAX_MODEL_INSTANCES];

static int num_model_lights = 0;
static light_poly_t model_lights[MAX_MODEL_LIGHTS];
// each model light's identity, for THE KEPT LISTS AND THIS FRAME'S (instance_model_lights;
// 0 = none, for every other kind of light). Zeroed again once partition_bmodel_lights read it.
static uint32_t model_light_ident[MAX_MODEL_LIGHTS];

/*
=================
warn_once_for_model

EVERY WAY A MODEL CAN SILENTLY FAIL TO DRAW GOES THROUGH HERE.

The paths below - no vertex buffer, bone-matrix overflow, instance overflow -
were each marked with an assert() and then a bare return. assert() compiles to
nothing in a release build, which is the only build anybody reporting a bug is
running, so all three were pure silence: the monster is not there, the console
says nothing, and there is no way to tell the case apart from a missing
spawnpoint or a bad model path.

Once per (model, site), so a per-frame draw path cannot flood the console while
still naming the first model that hit it.
=================
*/
static bool warn_once_for_model(const model_t* model, int site)
{
	static const model_t *seen_model[16];
	static int            seen_site[16];
	static int            seen_num;
	int i;

	for (i = 0; i < seen_num; i++)
		if (seen_model[i] == model && seen_site[i] == site)
			return false;

	if (seen_num < q_countof(seen_model)) {
		seen_model[seen_num] = model;
		seen_site[seen_num] = site;
		seen_num++;
	}
	return true;
}

static pbr_material_t const * get_mesh_skin_material(const entity_t* entity, const model_t* model, const maliasmesh_t* mesh)
{
	if (entity->skin)
	{
		return MAT_ForSkin(IMG_ForHandle(entity->skin));
	}

	/* skinnum ARRIVES FROM THE NETWORK AND IS NOT BOUNDED BY ANYTHING.
	   entity_state_t::skinnum is a full int32 that a server - or a recorded
	   demo from a different game - is free to set to whatever it likes, and
	   mesh->materials is MAX_ALIAS_SKINS entries long. Indexing it first and
	   asking whether the answer is non-NULL afterwards reads out of bounds
	   before the test can help. Check the range first. */
	int skinnum = 0;
	int wanted = entity->skinnum + model->skin_base;   // see MOD_MergedModel
	if (entity->skinnum >= 0 && wanted < q_countof(mesh->materials)
		&& mesh->materials[wanted])
		skinnum = wanted;

	// a Doom 3 entity's skin and GUI screens
	return MAT_Remapped(entity, mesh->materials[skinnum]);
}

/* The skin's material - or this placed model's own instance of it, where a .mat
   section names one for where it stands (MAT_EntityInstance: a torch with a
   light_factor of its own). Not for the gun in hand, which stands where the
   player does. */
static pbr_material_t const * get_mesh_material(const entity_t* entity, const model_t* model, const maliasmesh_t* mesh)
{
	pbr_material_t const* mat = get_mesh_skin_material(entity, model, mesh);

	if (mat && mat->has_entity_instances && !(entity->flags & RF_WEAPONMODEL))
	{
		pbr_material_t const* instance = MAT_EntityInstance(mat, entity->origin);
		if (instance)
			return instance;
	}

	return mat;
}

// The pass vkpt_model_vbo_layout put a static model's mesh in (vertex_buffer.c):
// a see-through kind first, then masked, else opaque
static int static_layout_pass(const pbr_material_t* mat)
{
	if (!mat)
		return 0;
	if (MAT_IsTransparent(mat->flags))
		return 2;
	if (MAT_IsMasked(mat->flags))
		return 1;
	return 0;
}

/* WHETHER THIS SKIN FITS THE STATIC BLASES. A static model's opaque, transparent
   and masked BLASes were laid out once, by each mesh's FIRST skin, and the meshes
   of a pass take instance slots in order. A skin that moves a mesh to another
   pass takes it out of that order: every mesh after it in the BLAS reads the
   wrong slot, or one nobody filled. Quake III's Sarge in krusade or roderic
   hides his cigar with the see-through "null" shader where every other skin has
   an opaque cigar, and his head - a one-frame md3, so static - vanished with it
   (Matt, 2026-11-17). Such an entity takes the animated path, which goes by its
   own skin's materials, mesh by mesh. */
static bool static_layout_fits_skin(const entity_t* entity, const model_t* model)
{
	for (int i = 0; i < model->nummeshes; i++)
	{
		const maliasmesh_t* mesh = model->meshes + i;
		const pbr_material_t* mat = get_mesh_material(entity, model, mesh);
		// a mesh the loop skips (compute_mesh_material_flags) leaves its slot
		// out of the order as well: Hunter's harpy feathers, nodraw
		if (!mat || MAT_IsKind(mat->flags, MATERIAL_KIND_INVISIBLE))
			return false;
		if (static_layout_pass(mat) != static_layout_pass(mesh->materials[0]))
			return false;
	}
	return true;
}

/* The mine wall lamps get a cylinder light along the tube (process_regular_entity)
   and a light-flagged material so GI rays don't count that tube twice
   (fill_model_instance). light_mine2 always has, in Q2RTX's green. light_mine1
   is the rerelease's warm tube (its base_glow.png, and the _color 239 201 155
   mgu6m1 gives it) - but only where its skin actually glows: classic Q2RTX's
   material has no emissive map and leaves it a dark fixture, and lighting it
   there would relight boss2. */
static bool wall_lamp_color(const entity_t* entity, const model_t* model, vec3_t color)
{
	if (model->model_class != MCLASS_STATIC_LIGHT)
		return false;

	if (strstr(model->name, "/light1/"))
	{
		pbr_material_t const* material = model->nummeshes ? get_mesh_material(entity, model, model->meshes) : NULL;
		if (!material || !material->image_emissive)
			return false;

		VectorSet(color, 0.45f, 0.38f, 0.29f);  // light2's brightness, warm
		return true;
	}

	VectorSet(color, 0.25f, 0.5f, 0.07f);
	return true;
}

// A quad entity on a Quake III map (RF_Q3_QUAD, client entities.c) wears Quake
// III's powerups/quad lightning instead of the blue shell - once its image is
// in memory; until then, or without the shader, the blue stays.
static bool q3_quad_look(const entity_t* entity)
{
	return (entity->flags & RF_Q3_QUAD) && vkpt_q3_quad_ready();
}

static uint32_t compute_mesh_material_flags(const entity_t* entity, const model_t* model,
	const maliasmesh_t* mesh, bool is_viewer_weapon, bool is_double_sided, float alpha)
{
	pbr_material_t const* material = get_mesh_material(entity, model, mesh);

	if (!material)
	{
		Com_EPrintf("Cannot find material for model '%s'\n", model->name);
		return 0;
	}

	/* a model skin's Quake III program counts once it is drawn (vertex_buffer.c) -
	   but not on your own first-person body (RF_VIEWERMODEL, seen only in mirrors and
	   shadows) unless pt_q3_viewer_model 1. Doom's default skin has one program, the
	   visor's (doom_f: its picture + an additive environment-map glint), and with
	   cl_player_model 2 it kept the Quake III code in on every Quake II map, ~1 ms
	   (Matt's base1, 12-03). Off, the visor in a mirror is its plain picture. */
	static cvar_t *cvar_pt_q3_viewer_model;
	if (!cvar_pt_q3_viewer_model)
		cvar_pt_q3_viewer_model = Cvar_Get("pt_q3_viewer_model", "0", CVAR_ARCHIVE);
	if (!(entity->flags & RF_VIEWERMODEL) || cvar_pt_q3_viewer_model->integer)
		vkpt_material_drawn(material);

	uint32_t material_id = material->flags;

	if (MAT_IsKind(material_id, MATERIAL_KIND_INVISIBLE))
		return 0; // skip the mesh

	if (MAT_IsKind(material_id, MATERIAL_KIND_CHROME))
		material_id = MAT_SetKind(material_id, MATERIAL_KIND_CHROME_MODEL);

	/* A Quake III see-through shader on a model - an effect that only adds light,
	   like q3dm0's xray skeleton, or a layered program that leaves some of what
	   is behind it showing - stays kind TRANSPARENT, the path its world faces
	   take: the program's per-pixel alpha (path_tracer_rgen.h q3_surface_alpha)
	   and the pass-through-with-glow at alpha 0 (primary_rays.rgen) both key on
	   that kind, and TRANSP_MODEL is a dead end (see primary_rays.rgen). */
	const bool q3_see_through = MAT_IsKind(material_id, MATERIAL_KIND_TRANSPARENT)
		&& (material->q3_program || material->q3_additive);

	if ((MAT_IsKind(material_id, MATERIAL_KIND_TRANSPARENT) && !q3_see_through)
		|| (MAT_IsKind(material_id, MATERIAL_KIND_REGULAR) && (alpha < 1.0f)))
		material_id = MAT_SetKind(material_id, MATERIAL_KIND_TRANSP_MODEL);

	// The invisibility powerup (RF_CLOAK, client entities.c): kind WATER for now
	// (Matt, 2026-11-17), whatever the skin's own kind. fill_model_instance's
	// TEXTURE_FLAG_CLOAK keeps it water all over, and lets light straight through.
	if (entity->flags & RF_CLOAK)
		material_id = MAT_SetKind(material_id, MATERIAL_KIND_WATER);

	if (model->model_class == MCLASS_EXPLOSION)
	{
		material_id = MAT_SetKind(material_id, MATERIAL_KIND_EXPLOSION);
		material_id |= MATERIAL_FLAG_LIGHT;
	}

	// rogue's plasma beam. Tagged so primary_rays.rgen can let the view weapon
	// win the primary-ray depth test against it - the beam's first segment
	// starts at the muzzle and runs straight through the gun. See
	// MATERIAL_FLAG_PLAYER_BEAM.
	if (model->model_class == MCLASS_PLAYER_BEAM)
		material_id |= MATERIAL_FLAG_PLAYER_BEAM;

	// [Q2RTX] Effects that belong to one view only - the first-person muzzle
	// flash, and the world-space copy of it that exists purely for mirrors.
	// See the RF_FIRST_PERSON_FX comment in shared.h for why these cannot just
	// use RF_WEAPONMODEL / RF_VIEWERMODEL the way the beam does.
	if (entity->flags & RF_FIRST_PERSON_FX)
		material_id |= MATERIAL_FLAG_FX_FIRST_PERSON;
	if (entity->flags & RF_REFLECTION_FX)
		material_id |= MATERIAL_FLAG_FX_REFLECTION;

	if (is_viewer_weapon)
		material_id |= MATERIAL_FLAG_WEAPON;

	if (is_double_sided)
		material_id |= MATERIAL_FLAG_DOUBLE_SIDED;

	if (!MAT_IsKind(material_id, MATERIAL_KIND_GLASS))
	{
		if (entity->flags & RF_SHELL_RED)
			material_id |= MATERIAL_FLAG_SHELL_RED;
		if (entity->flags & RF_SHELL_GREEN)
			material_id |= MATERIAL_FLAG_SHELL_GREEN;
		// on a Quake III map the quad's blue is Quake III's lightning instead
		// (fill_model_instance's TEXTURE_FLAG_Q3_QUAD)
		if ((entity->flags & RF_SHELL_BLUE) && !q3_quad_look(entity))
			material_id |= MATERIAL_FLAG_SHELL_BLUE;
	}

	return material_id;
}

// An entity's alpha as the path tracer takes it: a cloaked one (RF_CLOAK) is
// water, which is see-through by refracting, not by fading
static float model_entity_alpha(const entity_t* entity)
{
	return ((entity->flags & RF_TRANSLUCENT) && !(entity->flags & RF_CLOAK)) ? entity->alpha : 1.f;
}

uint32_t vkpt_mesh_material_id(const entity_t* entity, const model_t* model, const maliasmesh_t* mesh, bool is_viewer_weapon)
{
	float alpha = model_entity_alpha(entity);
	return compute_mesh_material_flags(entity, model, mesh, is_viewer_weapon, false, alpha);
}

/* a Doom 3 entity's colour now (entity_t.d3_tint, refdef_t.d3_lights), as the
   flags its instance carries: its "colored" glows are tinted by it (LIVE LIGHTS) */
static uint32_t d3_tint_flags(const entity_t* entity)
{
	const refdef_t* fd = vkpt_refdef.fd;
	if (!fd || !fd->d3_lights || entity->d3_tint <= 0 || entity->d3_tint > min(fd->num_d3_lights, MAX_D3_LIGHTS))
		return 0;
	return TEXTURE_FLAG_D3_LIGHT | TEXTURE_FLAG_D3_TINT | ((uint32_t)(entity->d3_tint - 1) << TEXTURE_FLAG_D3_LIGHT_SHIFT);
}

/* A DOOM 3 GLOW ON A CLOCK (client doom3.c GLOWS THAT CHANGE): a commando's
   eyes, a camera's blinking lamp. The entity names its materials whose glow
   reads time, each with a slot holding its level now; a mesh drawn with one
   glows by that slot, whatever the material - TEXTURE_FLAG_D3_LIGHT with no
   TINT, as a light's fixture follows its light (d3_light_level). Its light
   polys too (LIGHT_POLY_MAKE_STYLE). (id) is the material's number, its
   index + 1; 0 = none. */
static int d3_glow_slot(const entity_t* entity, int id)
{
	const refdef_t* fd = vkpt_refdef.fd;
	if (!entity->d3_glow_levels || !fd || !fd->d3_lights || id <= 0)
		return 0;
	for (int i = 0; i < entity->num_d3_glow_levels; i++)
	{
		const int slot = entity->d3_glow_levels[i * 2 + 1];
		if (entity->d3_glow_levels[i * 2] == id && slot > 0 && slot <= min(fd->num_d3_lights, MAX_D3_LIGHTS))
			return slot;
	}
	return 0;
}

// d3_tint_flags, or the material's glow on a clock in its place
static uint32_t d3_mesh_flags(const entity_t* entity, uint32_t material_id)
{
	const int slot = d3_glow_slot(entity, (int)(material_id & MATERIAL_INDEX_MASK) + 1);
	if (slot)
		return TEXTURE_FLAG_D3_LIGHT | ((uint32_t)(slot - 1) << TEXTURE_FLAG_D3_LIGHT_SHIFT);
	return d3_tint_flags(entity);
}

/*
THE BURN AWAY (pt_d3_burn 1, live). Matt, 2026-12-01: "the bodies are supposed
to have disintegration effect and not just disapear". A dead Doom 3 monster
burns: the game sets its shaderParm 7 to the time (idAI::Event_Burn, the
"burnaway" seconds after it falls) and takes the body away 3 s later; its
skin's material eats it away in that time (monsters.mtr: a stage that draws
nothing, alpha-tested at 0.05 + 0.3 * (time - parm7) against imp_dis, cuts
the skin out where that picture's alpha is under it; a second, behind it,
draws the picture itself where the alpha is at or over 0.3 * (time - parm7)
- the fire at the edge of the hole, eating in). The client gives the seconds
(entity_t.d3_burn_time); each mesh whose material has the burn
(pbr_material_t.image_burn) carries in its instance the picture, bit 31 for
its fire, and the two levels now - the cut and the edge - and goes to the
masked pass, where pt_logic_masked lets rays through under the edge, and
get_material makes the band between a glow of the picture's colour
(pt_d3_burn_glow). A mesh burned away to the last of its fire is left out.
0: whole until the game takes it away, as before. Worked out, not seen.
*/
#define D3_BURN_FIRE    (1u << 31)
/* THE BLOODY MELT (client doom3.c d3_melt; Matt, 2026-12-02: "enemies should
have a gibbing effect where instead of their bodies burning up they kind of
bloodly melt away"): the same cut, but mixed with the height over the floor
(ModelInstance melt_z0, melt_height; pt_d3_melt_height) so it goes from the
top down, and wet blood at its edge in place of the fire (pt_d3_melt_wet). */
#define D3_BURN_MELT    (1u << 30)
static cvar_t* cvar_pt_d3_burn;

// the material `material_id` of a burning entity's mesh, if it burns away
static const pbr_material_t* d3_burn_material(const entity_t* entity, uint32_t material_id)
{
	if (!entity->d3_burning)
		return NULL;
	if (!cvar_pt_d3_burn)
		cvar_pt_d3_burn = Cvar_Get("pt_d3_burn", "1", 0);
	if (!cvar_pt_d3_burn->integer)
		return NULL;
	const pbr_material_t* m = MAT_ForIndex((int)(material_id & MATERIAL_INDEX_MASK));
	if (!m || !m->image_burn || !m->burn_cuts || m->image_burn <= r_images)
		return NULL;
	return m;
}

// its levels now: the skin is cut out under `cut`, and its fire shows from `edge` up to that
static void d3_burn_levels(const pbr_material_t* m, const entity_t* entity, float* cut, float* edge)
{
	const float t = max(entity->d3_burn_time, 0.f);
	*cut = m->burn_cut + m->burn_rate * t;
	*edge = m->burn_fire ? min(m->burn_edge + m->burn_rate * t, *cut) : *cut;
	// melting: a band of wet blood at the edge whether or not it had fire
	if (entity->d3_melt)
		*edge = max(min(*edge, *cut - 0.05f), 0.f);
}

static void d3_burn_instance(ModelInstance* instance, const entity_t* entity, uint32_t material_id)
{
	const pbr_material_t* m = d3_burn_material(entity, material_id);
	if (!m)
		return;
	float cut, edge;
	d3_burn_levels(m, entity, &cut, &edge);
	instance->instance_pad0 = (uint32_t)(m->image_burn - r_images) |
		(entity->d3_melt ? D3_BURN_MELT : m->burn_fire ? D3_BURN_FIRE : 0u);
	instance->instance_pad1 = *(const uint32_t*)&cut;
	instance->instance_pad2 = *(const uint32_t*)&edge;
	if (entity->d3_melt)
	{
		instance->melt_z0 = entity->d3_melt_z0;
		instance->melt_height = max(entity->d3_melt_height, 1.f);
	}
}

/* HOLES IN A SKIN SUIT (client doom3.c, the same title; material.c
   d3_skin_suit). An entity's holes (entity_t.d3_holes, in the world, this
   frame) go into the frame's list (InstanceBuffer.d3_holes) for each of its
   meshes whose material is a skin suit, up to D3_HOLES_PER_INSTANCE, while the
   list has room; the mesh's instance names its share, and the cut-out test
   (masked_test.h pt_logic_masked) lets a ray through inside any of them. Such a
   mesh takes the masked pass (process_regular_entity's mesh loop, `holed`) whatever
   its material's mask. */
static int d3_holes_used;     // this frame's, in InstanceBuffer.d3_holes (prepare_entities)

static bool d3_mesh_holed(const entity_t* entity, uint32_t material_id)
{
	if (entity->d3_num_holes <= 0 || !entity->d3_holes)
		return false;
	const pbr_material_t* m = MAT_ForIndex((int)(material_id & MATERIAL_INDEX_MASK));
	return m && m->d3_skin_suit;
}

static void d3_holes_instance(ModelInstance* instance, const entity_t* entity, uint32_t material_id)
{
	instance->d3_hole_first = instance->d3_hole_count = 0;
	instance->d3_hole_pad0 = instance->d3_hole_pad1 = 0;
	if (!d3_mesh_holed(entity, material_id))
		return;
	const int n = min(min(entity->d3_num_holes, D3_HOLES_PER_INSTANCE), MAX_D3_HOLES - d3_holes_used);
	if (n <= 0)
		return;
	memcpy(vkpt_refdef.uniform_instance_buffer.d3_holes + d3_holes_used * D3_HOLE_FLOATS, entity->d3_holes,
		sizeof(float) * D3_HOLE_FLOATS * n);
	instance->d3_hole_first = (uint32_t)d3_holes_used;
	instance->d3_hole_count = (uint32_t)n;
	d3_holes_used += n;
}

/* A CROSS-FADE (client doom3.c d3_fade_swaps; Matt, 2026-12-07, Poppy in
   enpro: "The change in her skin is supposed to fade in but it just switches
   instantly"). Doom 3 draws such a material as two looks at once, each by its
   share - her face, then the rotting one over two seconds. The client names the
   mesh's material as drawn, its second look and that one's share; the instance
   carries the look and the share, and get_material (path_tracer_rgen.h) mixes
   each map of the material toward the look's by it. */
static void d3_fade_instance(ModelInstance* instance, const entity_t* entity, uint32_t material_id)
{
	const int id = (int)(material_id & MATERIAL_INDEX_MASK) + 1;
	for (int i = 0; i < entity->num_material_fades; i++)
	{
		const material_fade_t* f = &entity->material_fades[i];
		if (f->from != id || f->to <= 0 || f->to > MAX_PBR_MATERIALS)
			continue;
		instance->fade_material = (uint32_t)f->to;
		instance->fade_amount = max(0.f, min(f->amount, 1.f));
		return;
	}
}

/* The cluster an entity's model is drawn in: its origin's, or - an origin sunk
   into the floor or a wall - the first of a few points nearby in open space. -1
   when none is. fill_model_instance's rule, and the flame lights' fallback (A
   FLAME'S LIGHTS STAY IN THEIR CLUSTERS AS IT FLICKERS). */
static cvar_t* cvar_pt_model_cluster_joints;

static int entity_origin_cluster(const entity_t* entity)
{
	if (!bsp_world_model || !entity)
		return -1;

	/* WHERE ITS SKELETON IS (Matt, 2026-12-13, RoE erebus1's intro: "only the
	   indirect light is effecting the character model" - a light of 512 and
	   num_bounce_rays 0 left the marine black, and the fire beside him gave no
	   orange; the grenade by the fire was black too). A model Doom 3's game
	   poses (entity_t.joints) stands where its joints put it, which can be far
	   from its entity: a cinematic's actors are placed at an anchor and their
	   animation carries them off - erebus1_intro_plyr_heart_1 stands at
	   -182 970 0 and plays by the heart statue round -190 1276 150, the
	   detonator at 9 -1149 0 - so the cluster of the origin, another area's,
	   gave them another area's light list: lit by bounces only. The box round
	   its joints, placed as the entity is: its centre's cluster, else the
	   origin's rules below. pt_model_cluster_joints 0: the origin's, as before.
	   Live. */
	if (!cvar_pt_model_cluster_joints)
		cvar_pt_model_cluster_joints = Cvar_Get("pt_model_cluster_joints", "1", 0);
	if (cvar_pt_model_cluster_joints->integer && entity->joints && entity->num_joints > 0
		&& !(entity->model & 0x80000000))
	{
		const model_t* model = MOD_ForHandle(entity->model);
		if (model && model->iqmData && (uint32_t)entity->num_joints == model->iqmData->num_poses
			&& model->iqmData->num_poses == model->iqmData->num_joints)
		{
			vec3_t lo, hi;
			VectorSet(lo, entity->joints[3], entity->joints[7], entity->joints[11]);
			VectorCopy(lo, hi);
			for (int j = 1; j < entity->num_joints; j++)
			{
				const float* m = entity->joints + j * 12;     // 3x4 row-major, translation in column 3
				const float t[3] = { m[3], m[7], m[11] };
				for (int a = 0; a < 3; a++)
				{
					lo[a] = min(lo[a], t[a]);
					hi[a] = max(hi[a], t[a]);
				}
			}
			vec3_t axis[3];
			AnglesToAxis(entity->angles, axis);
			const float scale = (entity->scale != 0.f) ? entity->scale : 1.f;
			vec3_t centre;
			VectorCopy(entity->origin, centre);
			for (int a = 0; a < 3; a++)
				VectorMA(centre, (lo[a] + hi[a]) * 0.5f * scale, axis[a], centre);
			const int c = BSP_PointLeaf(bsp_world_model->nodes, centre)->cluster;
			if (c >= 0)
				return c;
		}
	}

	int cluster = BSP_PointLeaf(bsp_world_model->nodes, entity->origin)->cluster;

	// Some mappers sink an entity's origin into the floor or a wall (base1 has a
	// misc_deadsoldier at -1964 1968 -164 whose origin is in solid). A cluster of -1
	// means no light list, so the whole model gets no direct lighting and renders
	// nearly black. Like the brush-model fallback in process_bsp_entity, probe a few
	// points nearby - upward first, since that is the usual case - until one is in
	// open space.
	static const float probe_offsets[][3] = {
		{ 0, 0, 4 }, { 0, 0, 8 }, { 0, 0, 16 }, { 0, 0, 24 }, { 0, 0, 32 },
		{ 8, 0, 8 }, { -8, 0, 8 }, { 0, 8, 8 }, { 0, -8, 8 }, { 0, 0, -8 },
	};
	for (int i = 0; cluster < 0 && i < (int)q_countof(probe_offsets); i++)
	{
		vec3_t probe;
		VectorAdd(entity->origin, probe_offsets[i], probe);
		cluster = BSP_PointLeaf(bsp_world_model->nodes, probe)->cluster;
	}

	/* A MODEL PLANTED DEEP (Matt, 2026-12-12: Dawn of the Machine's map5 tree at
	   -2293 571 106 drew solid black - its origin and every probe above are in the
	   ground, which starts 132 units up; three more of map5's 33 trees are 44-192
	   units down). Up the model itself, then: its first frame's box, placed and
	   turned as the entity is, along the box's centre column and then the origin's,
	   bottom to top, until a point is open. The first frame's, so an animated
	   model's cluster does not change with its frames. */
	if (cluster < 0 && !(entity->model & 0x80000000))
	{
		const model_t* model = MOD_ForHandle(entity->model);
		if (model && model->frames && model->numframes > 0)
		{
			const maliasframe_t* fr = model->frames;
			vec3_t axis[3];
			AnglesToAxis(entity->angles, axis);
			const float scale = (entity->scale != 0.f) ? entity->scale : 1.f;
			const float lo = fr->bounds[0][2], hi = fr->bounds[1][2];
			const float columns[2][2] = {
				{ (fr->bounds[0][0] + fr->bounds[1][0]) * 0.5f, (fr->bounds[0][1] + fr->bounds[1][1]) * 0.5f },
				{ 0.f, 0.f },
			};
			enum { STEPS = 16 };
			for (int c = 0; cluster < 0 && c < 2; c++)
			{
				for (int s = 0; cluster < 0 && s <= STEPS; s++)
				{
					const float local[3] = { columns[c][0], columns[c][1], lo + (hi - lo) * (float)s / STEPS };
					vec3_t probe;
					VectorCopy(entity->origin, probe);
					for (int a = 0; a < 3; a++)
						VectorMA(probe, local[a] * scale, axis[a], probe);
					cluster = BSP_PointLeaf(bsp_world_model->nodes, probe)->cluster;
				}
			}
		}
	}
	return cluster;
}

static void fill_model_instance(ModelInstance* instance, const entity_t* entity, const model_t* model, const maliasmesh_t* mesh,
	const float* transform, uint32_t material_id, int instance_index, int iqm_matrix_index)
{
	int cluster = -1;
	if (vkpt_q3_deform_mesh_cluster(model, mesh, &cluster))
	{
		// a moving Quake III surface (q3deform.c): its origin is the world's, and
		// each of its meshes lies in one known cluster
	}
	else if (vkpt_refdef.fd && (vkpt_refdef.fd->rdflags & RDF_NOWORLDMODEL))
	{
		// No world (the player setup menu): the scene's one light list, list 0,
		// holds its dlights. Looking the menu's origin up in whatever map happens
		// to be loaded behind it would hand the model that map's light list instead.
		cluster = 0;
	}
	else if (bsp_world_model)
	{
		cluster = entity_origin_cluster(entity);
	}

	int frame = entity->frame;
	int oldframe = entity->oldframe;
	if (frame >= model->numframes) frame = 0;
	if (oldframe >= model->numframes) oldframe = 0;

	memcpy(instance->transform, transform, sizeof(float) * 16);
	memcpy(instance->transform_prev, transform, sizeof(float) * 16);
	instance->material = material_id;
	instance->cluster = cluster;
	instance->source_buffer_idx = (int)(model - r_models) + VERTEX_BUFFER_FIRST_MODEL;
	instance->prim_count = mesh->numtris;
	instance->prim_offset_curr_pose_curr_frame = mesh->tri_offset + frame * mesh->numtris;
	instance->prim_offset_prev_pose_curr_frame = mesh->tri_offset + oldframe * mesh->numtris;
	instance->prim_offset_curr_pose_prev_frame = instance->prim_offset_curr_pose_curr_frame;
	instance->prim_offset_prev_pose_prev_frame = instance->prim_offset_prev_pose_curr_frame;
	instance->pose_lerp_curr_frame = entity->backlerp;
	instance->pose_lerp_prev_frame = instance->pose_lerp_curr_frame;
	instance->iqm_matrix_offset_curr_frame = iqm_matrix_index;
	instance->iqm_matrix_offset_prev_frame = instance->iqm_matrix_offset_curr_frame;
	instance->frame = 0;
	instance->alpha = model_entity_alpha(entity);

	// A Quake III effect that only adds light, with no stage program to say so
	// per pixel: nothing of the surface shows, only its glow over what is behind
	// it - alpha 0, as bsp_mesh.c create_poly gives the same shader's world faces
	{
		pbr_material_t const* mesh_material = get_mesh_material(entity, model, mesh);
		if (mesh_material && mesh_material->q3_additive && MAT_IsKind(material_id, MATERIAL_KIND_TRANSPARENT))
			instance->alpha = 0.f;
	}

	instance->render_buffer_idx = 0; // to be filled later
	instance->render_prim_offset = 0;

	// cl_blood_skin: the blood droplets left on this mesh, if any (blood_skin.c)
	float blood_color[3] = { 0.f, 0.f, 0.f };
	instance->blood_skin = vkpt_blood_skin_lookup(entity->blood_key, entity->model,
		(int)(mesh - model->meshes), blood_color);
	instance->blood_r = blood_color[0];
	instance->blood_g = blood_color[1];
	instance->blood_b = blood_color[2];

	// Quake III's quad lightning over this mesh (compute_mesh_material_flags left
	// the blue shell off) - not on glass, which takes no shell either
	instance->texture_flags = (q3_quad_look(entity) && !MAT_IsKind(material_id, MATERIAL_KIND_GLASS))
		? TEXTURE_FLAG_Q3_QUAD : 0;
	// a Doom 3 entity's colour, for its "colored" glows (LIVE LIGHTS), or its
	// glow's level now if the mesh's is on a clock (d3_glow_slot)
	instance->texture_flags |= d3_mesh_flags(entity, material_id);
	// the invisibility powerup: water all over (compute_mesh_material_flags)
	if (entity->flags & RF_CLOAK)
		instance->texture_flags |= TEXTURE_FLAG_CLOAK;
	// Doom 3 architecture the fog's sky bake counts as solid (pt_fog_sky_exposure_arch)
	if (entity->d3_sky_bake && cvar_pt_fog_sky_exposure_arch && cvar_pt_fog_sky_exposure_arch->integer)
		instance->texture_flags |= TEXTURE_FLAG_SKY_BAKE;
	instance->instance_pad0 = instance->instance_pad1 = instance->instance_pad2 = 0;
	instance->melt_z0 = instance->melt_height = 0.f;
	instance->fade_material = 0;
	instance->fade_amount = 0.f;
	// a dead Doom 3 monster burning away (THE BURN AWAY), or melting (THE BLOODY MELT)
	d3_burn_instance(instance, entity, material_id);
	// a Doom 3 material part of the way to its second look (A CROSS-FADE)
	d3_fade_instance(instance, entity, material_id);
	// holes in a Doom 3 skin suit where it was hit (HOLES IN A SKIN SUIT)
	d3_holes_instance(instance, entity, material_id);

	// If this is a static wall light model, the renderer creates a custom set of light polys
	// for this model. Mark the material with the light flag to avoid double contribution and noise
	// from the GI rays. This (together with the custom lights) is a hack that should be replaced
	// by a better model that has a separate mesh for the light rod.
	vec3_t lamp_color;
	if (wall_lamp_color(entity, model, lamp_color))
		instance->material |= MATERIAL_FLAG_LIGHT;
}

// fog_read: the client's own lights, which the froxel fog reads every frame
// under pt_fog_dyn_smooth (window[1] below); false for Flow's and the author's
static void
add_dlights(const dlight_t* dlights, int num_dlights, light_poly_t* light_list, int* num_lights, int max_lights, bsp_t* bsp, int* light_entity_ids, bool fog_read)
{
	fog_read = fog_read && cvar_pt_fog_dyn_smooth && cvar_pt_fog_dyn_smooth->value > 0.f;

	for (int i = 0; i < num_dlights; i++)
	{
		if (*num_lights >= max_lights)
			return;

		const dlight_t* dlight = dlights + i;
		light_poly_t* light = light_list + *num_lights;

		// No BSP: a no-world scene (the player setup menu), whose one light list
		// is list 0 - see vkpt_light_buffer_upload_to_staging.
		light->cluster = bsp ? BSP_PointLeaf(bsp->nodes, dlight->origin)->cluster : 0;

		/* The light's identity for ReSTIR's frame-to-frame remap
		   (update_mlight_prev_to_current). It used to be the dlight's INDEX,
		   i + 1, but the dlight list is rebuilt every frame and its order is
		   not stable: placed lights come last, after muzzle flashes, rockets,
		   temp entities and dynamic_light entities, so any of those coming or
		   going shifted the placed light to another index. The temporal
		   reservoir then followed the index to a different light, and a placed
		   light flickered with pt_restir on. Hashing the position instead keeps
		   a light that stays put matched to itself; one that moves gets a fresh
		   reservoir, which is the right thing for it anyway. */
		uint32_t pos_hash = 2166136261u;
		for (int k = 0; k < 3; k++)
		{
			int32_t q = (int32_t)floorf(dlight->origin[k] * 4.f);
			pos_hash = (pos_hash ^ (uint32_t)q) * 16777619u;
		}
		pos_hash ^= pos_hash >> 15;

		// a light that moves but stays one light says who it is (dlight_t.id:
		// the Quake III skull lamps), and keeps its reservoir as it goes
		if (dlight->id)
		{
			pos_hash = dlight->id * 2654435761u;
			pos_hash ^= pos_hash >> 15;
		}

		entity_hash_t hash;
		hash.entity = (pos_hash & 0x3FFF) | 1; // nonzero: 0 means "no identity"
		hash.mesh = (pos_hash >> 14) & 0xFF;
		// placed lights and dynamic_light entities share the brush-entity
		// lights' bit, which keeps them on the fog's long history - see
		// partition_bmodel_lights()
		hash.bsp = dlight->fixture ? 1 : 0;

		if (light->cluster >= 0)
		{
			//Super wasteful but we want to have all lights in the same list.

			VectorCopy(dlight->origin, light->positions + 0);
			VectorScale(dlight->color, dlight->intensity / 25.f, light->color);
			light->positions[3] = dlight->radius;
			light->material = NULL;
			light->style = 0;
			// carried from the dlight_t, so a `light place ... <volscale>` or a
			// dynamic_light entity key reaches the light buffer intact. Left at
			// the unset sentinel by V_AddSphereLight for everything else.
			light->volumetric_scale = dlight->volumetric_scale;
			// window[] is a stained-glass tile's for DYNLIGHT_WINDOW only; a
			// sphere or spot light uses window[0] to say the player carries it
			// (dlight_t.carried, V_SetLightCarried: Doom 3's flashlight and gun
			// flashes) - its shadow rays then skip the player's own body and gun.
			light->window[0] = dlight->carried ? 1.f : 0.f;
			// ... and window[1] that the froxel fog reads it every frame rather
			// than drawing for it (partition_bmodel_lights) - read on the CPU
			// only: 2 a moving editor light (dlight_t.fog_exact), 1 any other of
			// the client's lights under pt_fog_dyn_smooth (FLASHES AND
			// PROJECTILES ARE NEVER MISSED) - but one that gives the fog nothing
			light->window[1] = dlight->fixture ? 0.f
			                 : dlight->fog_exact ? 2.f
			                 : (fog_read && dlight->volumetric_scale != 0.f) ? 1.f : 0.f;
			light->window[2] = 0.f;

			switch (dlight->light_type) {
			case DLIGHT_SPHERE:
				light->type = DYNLIGHT_SPHERE;
				// lights nothing inside it (positions[4]: shader light_sampling.h
				// A POINT INSIDE THE BALL is an effect puff's) but by the light's
				// own `inside` (a lost soul's Flow fire) - and the slot may hold
				// a spot light's profile from an earlier frame
				light->positions[4] = max(dlight->inside, 0.f);
				light->positions[5] = 0.f;
				hash.model = 0xFE;
				break;
			case DLIGHT_SPOT:
				light->type = DYNLIGHT_SPOT;
				// Copy spot data
				VectorCopy(dlight->spot.direction, light->positions + 6);
				// The two emission profiles overlap in a union in dlight_t, so the
				// cos_* fields hold garbage for a texture-profile light and must
				// never be read for one. positions[4]/[5] mean whatever the profile
				// recorded in spot_emission_profile says they mean; the shader reads
				// them back the same way in spotlight_falloff().
				light->spot_emission_profile = dlight->spot.emission_profile;
				switch (dlight->spot.emission_profile) {
				case DLIGHT_SPOT_EMISSION_PROFILE_FALLOFF:
					light->positions[4] = dlight->spot.cos_total_width;
					light->positions[5] = dlight->spot.cos_falloff_start;
					break;
				case DLIGHT_SPOT_EMISSION_PROFILE_AXIS_ANGLE_TEXTURE:
					// cone half-angle in radians, and the 1D profile texture index
					light->positions[4] = dlight->spot.total_width;
					light->positions[5] = (float)dlight->spot.texture;
					break;
				}
				hash.model = 0xFD;
				break;
			}

			light_entity_ids[(*num_lights)] = *(uint32_t*)&hash;
			(*num_lights)++;

		}
	}
}

static inline void transform_point(const float* p, const float* matrix, float* result)
{
	vec4_t point = { p[0], p[1], p[2], 1.f };
	vec4_t transformed;
	mult_matrix_vector(transformed, matrix, point);
	VectorCopy(transformed, result); // vec4 -> vec3
}

/* A stained glass window light (DYNLIGHT_WINDOW) on a brush entity - Quake 1
   windows that are func_doors (e4m5) - moved with the entity. Its record is not
   three corners (bsp_mesh.c stained_emit_windows, stained_glass.h WindowLight):
   positions[0] and [1] are the glass's texture axes S and T, which a point
   does not move like; positions[2] is the window's extent in the tile, packed,
   which stays as it is; window[] is the tile's u and v offsets and the glass's
   plane distance; spot_emission_profile's low bit says the room side is
   -(S x T).

   A point m of the model is drawn at x = L m + t. Its texture coordinate
   u = S.m + off stays the same at x when S' = L^-T S (then S'.(L m) = S.m),
   with off' = off + S.p0 - S'.x0 for p0 on the glass and x0 = L p0 + t. The
   plane goes through x0, facing the room normal the shader rebuilds from
   S' x T' and the flip bit - which a mirroring L (det < 0) turns over. The
   shader takes S and T to lie in the glass's plane: true for a turn and an
   even scale, all an entity has. */
static void transform_window_light(const light_poly_t* src, const float* m, light_poly_t* dst)
{
	// the linear part, L[r][c] = m[c * 4 + r] (column-major, as mult_matrix_vector)
	float L[3][3];
	for (int r = 0; r < 3; r++)
		for (int c = 0; c < 3; c++)
			L[r][c] = m[c * 4 + r];

	// its cofactors: L^-T = C / det
	float C[3][3];
	C[0][0] = L[1][1] * L[2][2] - L[1][2] * L[2][1];
	C[0][1] = L[1][2] * L[2][0] - L[1][0] * L[2][2];
	C[0][2] = L[1][0] * L[2][1] - L[1][1] * L[2][0];
	C[1][0] = L[0][2] * L[2][1] - L[0][1] * L[2][2];
	C[1][1] = L[0][0] * L[2][2] - L[0][2] * L[2][0];
	C[1][2] = L[0][1] * L[2][0] - L[0][0] * L[2][1];
	C[2][0] = L[0][1] * L[1][2] - L[0][2] * L[1][1];
	C[2][1] = L[0][2] * L[1][0] - L[0][0] * L[1][2];
	C[2][2] = L[0][0] * L[1][1] - L[0][1] * L[1][0];
	float det = L[0][0] * C[0][0] + L[0][1] * C[0][1] + L[0][2] * C[0][2];
	if (fabsf(det) < 1e-12f)
		det = 1e-12f;
	const float inv_det = 1.f / det;

	const float* S = src->positions + 0;
	const float* T = src->positions + 3;
	float* S2 = dst->positions + 0;
	float* T2 = dst->positions + 3;
	for (int r = 0; r < 3; r++)
	{
		S2[r] = (C[r][0] * S[0] + C[r][1] * S[1] + C[r][2] * S[2]) * inv_det;
		T2[r] = (C[r][0] * T[0] + C[r][1] * T[1] + C[r][2] * T[2]) * inv_det;
	}
	dst->positions[6] = src->positions[6];
	dst->positions[7] = src->positions[7];
	dst->positions[8] = src->positions[8];

	// the room side, in the model and in the world
	const int flip = src->spot_emission_profile & 1;
	const int flip2 = flip ^ (det < 0.f ? 1 : 0);
	vec3_t n, n2;
	CrossProduct(S, T, n);
	VectorNormalize(n);
	if (flip)
		VectorInverse(n);
	CrossProduct(S2, T2, n2);
	VectorNormalize(n2);
	if (flip2)
		VectorInverse(n2);

	// a point on the glass, and where it is drawn
	vec3_t p0, x0;
	VectorScale(n, src->window[2], p0);
	transform_point(p0, m, x0);

	dst->window[0] = src->window[0] + DotProduct(S, p0) - DotProduct(S2, x0);
	dst->window[1] = src->window[1] + DotProduct(T, p0) - DotProduct(T2, x0);
	dst->window[2] = DotProduct(n2, x0);
	dst->spot_emission_profile = flip2;
}

/* remap: the entity's material swaps apply (MAT_RemappedLight, SWAPPED LIGHTS) -
   not to polys made from the swapped material already (d3_screen_model_lights).
   pt_light_d3_remap 0: the model's own material, as before (a Doom 3 door's
   unlocked lock light cast its locked red). Live. */
static cvar_t* cvar_pt_light_d3_remap;

/* PLACED INSTANCES' LIGHTS (Matt, 2026-12-13, erebus1: "I set this light
   texture to is_light 1 and it stopped casting light"). A model's light polys
   are made from its mesh's own material as it loads; a placed model draws its
   instance of that material for where it stands (get_mesh_material,
   MAT_EntityInstance) - Gen1_Light_01's lamp, y_utilitylamp.lwo, wears
   striplight3#d369e281. 'is_light 1' on that instance made it a light, so the
   bounce rays that met its glow stopped counting it (a light's glow is its
   light polys' to give: indirect_lighting.rgen is_analytic_light) - and its
   base, striplight3, is no light, so the model had no light polys to give it:
   the lamp glowed brighter and the room went black. Now the instance's own
   light polys are made from it (d3_skin_model_lights, as a skin's are), and
   an instance whose is_light is 0 on a model whose base is a light casts none
   (instance_model_lights, MAT_RemappedLight's rule). pt_light_instance 0: the
   base's light polys only, as before. Live. */
static cvar_t* cvar_pt_light_instance;

static bool light_instances_on(void)
{
	if (!cvar_pt_light_instance)
		cvar_pt_light_instance = Cvar_Get("pt_light_instance", "1", 0);
	return cvar_pt_light_instance->integer != 0;
}

/* A FLAME'S LIGHTS STAY IN THEIR CLUSTERS AS IT FLICKERS (pt_light_frame0_cluster,
   live). A vertex-animated model's glowing triangles are taken from the frame it
   draws (model_light_polys), and each looked its cluster up from its own centre
   there: as Quake's torch flames played their frames, a triangle by a cluster's
   edge or the wall went into the next cluster or into the solid (left out), and
   any such change builds the light lists again - 8.37 million entries on
   Call of the Machine's map5, whose 160 torches are 86 triangles each, out of
   step with each other: Matt's profile, 2026-12-10, built 23 of the last 64
   frames. (cluster_polys): the same triangles in the model's first frame; the
   cluster comes from where that one's centre is, moved with the entity - the
   same while a torch stands, and with a monster as it walks. Where that is in
   the solid, the cluster the entity is drawn in (entity_origin_cluster) - not
   the drawn frame's, which went in and out of the wall (round 2, the same day:
   13,420 -> 13,414 model lights frame to frame, built 15 of 64, each build
   11.4 ms). Frame 0 too. 0 = the drawn frame's always, as before. */
static cvar_t* cvar_pt_light_frame0_cluster;

/* ONE LIGHT PER GLOWING PATCH OF A MODEL (pt_model_light_merge, live; units,
   0 = off). A model casts its glow as one light poly per glowing triangle, and
   Quake's torch flame (progs/flame.mdl) glows on 86 of its 122: Call of the
   Machine's map5 has 156 torches, 13,416 lights, light lists of 6.5 million
   entries - and every light that comes or goes (a muzzle flash, an explosion,
   a rocket: dlights are model lights) builds them all again, 12-15 ms of CPU,
   and stages 26 MB of them to the GPU, the "frame setup" row (Matt, 2026-12-12:
   built 57 of the last 64 frames, light lists 14.65 ms, frame setup 3.24 ms,
   volumetrics 4.4 ms under an explosion).
   The model's light polys are grouped by where they are - a grid of this many
   units laid from the lowest of them - by which of the six axis directions they
   face, and by material and style, all taken from the model's FIRST frame
   (model->light_polys), so the groups and the one each keeps do not change as a
   flame flickers or a monster walks (no list rebuilds, the same light ids for
   ReSTIR). Each group keeps its largest triangle, which shines the group's
   whole power: its colour becomes the sum of area x colour over the group in
   the drawn frame, over its own area. Polygon lights shine from one face, so
   the facing in the key keeps a flame lighting all round. The glow drawn on
   the model is its material's, as before - only the light cast changes, and
   only in where across a group it comes from. A torch: 12 lights at 32.
   OFF BY DEFAULT (Matt, 2026-12-12: "the torch lights don't look right ... like a
   spinning light in a cop car"; "I don't want to hurt the look of the lighting").
   The kept triangle turns with the flame's frames, so its one-sided glow swept
   round the room: offline on flame.mdl's 6 frames, the wall in front swung 198%
   frame to frame, against 28% from all 86 triangles. A triangle averaged from
   the group's first frame stops the sweep (29%), but is still 0.67-1.20x the
   true light round a torch - a different look, so not built. Kept for A/B. */
static cvar_t* cvar_pt_model_light_merge;

typedef struct {
	int cell[3];
	int facing;
	const pbr_material_t* material;
	uint32_t style;
	int rep;            // the poly that shines for the group
	float rep_size;     // its area x brightness in the first frame
	vec3_t power;       // area x colour, summed over the group in the drawn frame
} model_light_group_t;

static int* mlm_group_of;               // per light poly: its group, -1 = shines as itself
static model_light_group_t* mlm_groups;
static int* mlm_table;
static int mlm_alloc, mlm_table_size;

static float mlm_triangle_area(const float* p)
{
	vec3_t e1, e2, n;
	VectorSubtract(p + 3, p + 0, e1);
	VectorSubtract(p + 6, p + 0, e2);
	CrossProduct(e1, e2, n);
	return 0.5f * VectorLength(n);
}

static bool mlm_mergeable(const light_poly_t* l)
{
	return l->type == DYNLIGHT_POLYGON && l->color[0] >= 0.f && !l->q3_glow;
}

/* Fills mlm_group_of for (num) polys drawn as (drawn), keyed on (key), the
   model's first frame; false when nothing merges (the caller shines each). */
static bool model_light_groups(int num, const light_poly_t* drawn, const light_poly_t* key, float cell)
{
	if (num < 2 || !(cell > 0.f))
		return false;

	if (num > mlm_alloc)
	{
		mlm_alloc = max(num, mlm_alloc * 2);
		Z_Free(mlm_group_of);
		Z_Free(mlm_groups);
		mlm_group_of = Z_Malloc(sizeof(int) * mlm_alloc);
		mlm_groups = Z_Malloc(sizeof(model_light_group_t) * mlm_alloc);
	}
	int table_size = 64;
	while (table_size < num * 2)
		table_size *= 2;
	if (table_size > mlm_table_size)
	{
		Z_Free(mlm_table);
		mlm_table = Z_Malloc(sizeof(int) * table_size);
		mlm_table_size = table_size;
	}
	for (int k = 0; k < table_size; k++)
		mlm_table[k] = -1;

	// the grid starts at the lowest centre, so a small model is not cut by the origin
	vec3_t lo = { 1e30f, 1e30f, 1e30f };
	for (int i = 0; i < num; i++)
	{
		if (!mlm_mergeable(key + i))
			continue;
		for (int a = 0; a < 3; a++)
		{
			const float c = (key[i].positions[a] + key[i].positions[3 + a] + key[i].positions[6 + a]) * (1.f / 3.f);
			lo[a] = min(lo[a], c);
		}
	}

	int num_groups = 0;
	const float inv_cell = 1.f / cell;
	for (int i = 0; i < num; i++)
	{
		mlm_group_of[i] = -1;
		const light_poly_t* k = key + i;
		if (!mlm_mergeable(k) || !mlm_mergeable(drawn + i))
			continue;

		vec3_t e1, e2, n;
		VectorSubtract(k->positions + 3, k->positions + 0, e1);
		VectorSubtract(k->positions + 6, k->positions + 0, e2);
		CrossProduct(e1, e2, n);
		int axis = 0;
		if (fabsf(n[1]) > fabsf(n[axis])) axis = 1;
		if (fabsf(n[2]) > fabsf(n[axis])) axis = 2;
		const int facing = axis * 2 + (n[axis] > 0.f ? 1 : 0);

		int c[3];
		for (int a = 0; a < 3; a++)
		{
			const float centre = (k->positions[a] + k->positions[3 + a] + k->positions[6 + a]) * (1.f / 3.f);
			c[a] = (int)floorf((centre - lo[a]) * inv_cell);
		}

		uint32_t h = (uint32_t)c[0] * 73856093u ^ (uint32_t)c[1] * 19349663u ^ (uint32_t)c[2] * 83492791u
			^ (uint32_t)facing * 2654435761u ^ (uint32_t)(uintptr_t)k->material * 40503u ^ k->style * 9973u;
		int slot = (int)(h & (uint32_t)(table_size - 1));
		int g;
		for (;;)
		{
			g = mlm_table[slot];
			if (g < 0)
			{
				g = num_groups++;
				model_light_group_t* ng = mlm_groups + g;
				memcpy(ng->cell, c, sizeof(c));
				ng->facing = facing;
				ng->material = k->material;
				ng->style = k->style;
				ng->rep = -1;
				ng->rep_size = -1.f;
				VectorClear(ng->power);
				mlm_table[slot] = g;
				break;
			}
			const model_light_group_t* og = mlm_groups + g;
			if (og->cell[0] == c[0] && og->cell[1] == c[1] && og->cell[2] == c[2] && og->facing == facing
				&& og->material == k->material && og->style == k->style)
				break;
			slot = (slot + 1) & (table_size - 1);
		}
		mlm_group_of[i] = g;

		model_light_group_t* grp = mlm_groups + g;
		// which one shines: the largest in the first frame, so it stays the same one
		const float size = 0.5f * VectorLength(n) * (k->color[0] + k->color[1] + k->color[2]);
		if (size > grp->rep_size)
		{
			grp->rep_size = size;
			grp->rep = i;
		}
		// and the power it carries: the group's, as drawn now
		const float area = mlm_triangle_area(drawn[i].positions);
		VectorMA(grp->power, area, drawn[i].color, grp->power);
	}

	return num_groups > 0 && num_groups < num;
}

static void instance_model_lights(int num_light_polys, const light_poly_t* light_polys, const float* transform, entity_hash_t hash,
	const entity_t* entity, bool remap, const light_poly_t* cluster_polys, const light_poly_t* merge_polys)
{
	if (!cvar_pt_model_light_merge)
		cvar_pt_model_light_merge = Cvar_Get("pt_model_light_merge", "0", 0);
	const bool merge = merge_polys &&
		model_light_groups(num_light_polys, light_polys, merge_polys, cvar_pt_model_light_merge->value);

	if (!cvar_pt_light_d3_remap)
		cvar_pt_light_d3_remap = Cvar_Get("pt_light_d3_remap", "1", 0);
	remap = remap && entity && entity->material_remap && cvar_pt_light_d3_remap->integer;

	// a placed model's instance (get_mesh_material) casts its own light_factor;
	// its light polys mostly share one material, so one lookup does them all
	const pbr_material_t* last_base = NULL;
	const pbr_material_t* last_material = NULL;
	const bool instance_lights = light_instances_on();  // PLACED INSTANCES' LIGHTS
	int entity_cluster = -2;	// not looked up yet (cluster_polys' fallback)

	for (int nlight = 0; nlight < num_light_polys; nlight++)
	{
		if (num_model_lights >= MAX_MODEL_LIGHTS)
		{
			assert(!"Model light count overflow");
			break;
		}

		// ONE LIGHT PER GLOWING PATCH OF A MODEL: only each group's own
		const int group = merge ? mlm_group_of[nlight] : -1;
		if (group >= 0 && mlm_groups[group].rep != nlight)
			continue;

		const light_poly_t* src_light = light_polys + nlight;
		light_poly_t* dst_light = model_lights + num_model_lights;

		// Transform the light's positions and center - a stained glass window's
		// are its texture axes and extent, not corners (transform_window_light)
		const bool is_window = src_light->type == DYNLIGHT_WINDOW;
		if (is_window)
			transform_window_light(src_light, transform, dst_light);
		else
		{
			transform_point(src_light->positions + 0, transform, dst_light->positions + 0);
			transform_point(src_light->positions + 3, transform, dst_light->positions + 3);
			transform_point(src_light->positions + 6, transform, dst_light->positions + 6);
		}
		transform_point(src_light->off_center, transform, dst_light->off_center);

		// Find the cluster based on the center. Maybe it's OK to use the model's cluster, need to test.
		// (A FLAME'S LIGHTS STAY IN THEIR CLUSTERS AS IT FLICKERS: the first frame's centre first)
		if (cluster_polys)
		{
			vec3_t first_center;
			transform_point(cluster_polys[nlight].off_center, transform, first_center);
			dst_light->cluster = BSP_PointLeaf(bsp_world_model->nodes, first_center)->cluster;
			// in the solid there: the entity's own cluster, which does not flicker
			// either (the drawn frame's centre went in and out of the wall: map5's
			// model lights 13,420 -> 13,414 frame to frame, each a rebuild)
			if (dst_light->cluster < 0)
			{
				if (entity_cluster == -2)
					entity_cluster = entity_origin_cluster(entity);
				dst_light->cluster = entity_cluster;
			}
		}
		else
			dst_light->cluster = BSP_PointLeaf(bsp_world_model->nodes, dst_light->off_center)->cluster;

		// We really need to map these lights to a cluster
		if (dst_light->cluster < 0)
			continue;

		// Copy the other light properties
		VectorCopy(src_light->color, dst_light->color);
		// ... the whole group's power, from this one triangle
		if (group >= 0)
		{
			const float area = mlm_triangle_area(src_light->positions);
			if (area > 1e-6f)
				VectorScale(mlm_groups[group].power, 1.f / area, dst_light->color);
		}
		dst_light->material = src_light->material;
		// the material the entity draws there now, and its glow (SWAPPED LIGHTS)
		if (remap && src_light->material)
		{
			const pbr_material_t* swapped = MAT_Remapped(entity, src_light->material);
			if (swapped != src_light->material)
			{
				if (!MAT_RemappedLight(src_light->material, swapped, src_light->color, dst_light->color))
					continue;
				// a merged group's power on the swapped colour, by brightness
				if (group >= 0)
				{
					const float own = src_light->color[0] + src_light->color[1] + src_light->color[2];
					const float area = mlm_triangle_area(src_light->positions);
					const vec_t* p = mlm_groups[group].power;
					if (own > 1e-6f && area > 1e-6f)
						VectorScale(dst_light->color, (p[0] + p[1] + p[2]) / (area * own), dst_light->color);
				}
				dst_light->material = (pbr_material_t*)swapped;
			}
		}
		// as get_mesh_material: that material's instance for where the model stands
		if (entity && dst_light->material && dst_light->material->has_entity_instances
			&& !(entity->flags & RF_WEAPONMODEL))
		{
			if (dst_light->material != last_base)
			{
				last_base = dst_light->material;
				last_material = MAT_EntityInstance(last_base, entity->origin);
			}
			if (last_material)
			{
				// one whose is_light is 0 casts none; another glow, its colour
				// (PLACED INSTANCES' LIGHTS)
				if (instance_lights && last_material != dst_light->material
					&& !MAT_RemappedLight(dst_light->material, last_material, dst_light->color, dst_light->color))
					continue;
				dst_light->material = (pbr_material_t*)last_material;
			}
		}
		dst_light->style = src_light->style;
		dst_light->type = is_window ? DYNLIGHT_WINDOW : DYNLIGHT_POLYGON;
		dst_light->volumetric_scale = src_light->volumetric_scale;
		// a Quake III program's glow on a door or a lift: copy_light works its
		// colour out from these, as for the world's
		dst_light->emissive_factor = src_light->emissive_factor;
		dst_light->q3_glow = src_light->q3_glow;
		dst_light->q3_samples = src_light->q3_samples;
		memcpy(dst_light->q3_uv, src_light->q3_uv, sizeof(dst_light->q3_uv));
		dst_light->q3_glow_key = 0;     // a copy made every frame: nothing kept
		dst_light->q3_glow_frame = 0;
		// the per-texel light's map and mean (copy_light shines flat when the
		// material swapped above draws another map)
		dst_light->texel_image = src_light->texel_image;
		VectorCopy(src_light->texel_mean, dst_light->texel_mean);

		hash.mesh = nlight; //More a light index than a mesh
		light_entity_ids[entity_frame_num][num_model_lights] = *(uint32_t*)&hash;
		// which light of which entity: the entity's own id (the client's, kept while
		// it stays in view; a brush model's hash has it), not its index this frame
		{
			uint32_t h = (uint32_t)(entity ? entity->id : (int)hash.entity) * 0x9E3779B1u;
			h ^= (uint32_t)hash.model * 0x85EBCA77u;
			h ^= (uint32_t)nlight * 0xC2B2AE3Du;
			h ^= h >> 15;
			h *= 0x2C1B3C6Du;
			h ^= h >> 12;
			model_light_ident[num_model_lights] = h ? h : 1u;
		}

		num_model_lights++;
	}
}

/* A Quake 1 brush entity drawing its other frame set (process_bsp_entity): the
   light polys instanced from `first` on take that set's frame for this step -
   its first frame stepped by the world's count, as animate_material does for
   the faces - and that frame's colour, as animate_light_polys works it out.
   A set with no glow leaves a black light: a held button stops casting red. */
static void q1_alternate_model_lights(int first)
{
	for (int i = first; i < num_model_lights; i++)
	{
		light_poly_t *light = model_lights + i;
		const pbr_material_t *material = light->material;
		if (!material || material->alt_frame <= 0 || material->alt_frame > MAX_PBR_MATERIALS)
			continue;
		if (light->type == DYNLIGHT_WINDOW || material->stained_glass)
			continue;

		const pbr_material_t *alt = r_materials + (material->alt_frame - 1);
		for (int k = world_anim_steps % max(alt->num_frames, 1); k > 0; k--)
			alt = r_materials + alt->next_frame;

		light->material = (pbr_material_t *)alt;
		if (alt->image_emissive)
			VectorScale(alt->image_emissive->light_color, light->emissive_factor, light->color);
		else
			VectorClear(light->color);
		// a per-texel light reads that frame's map, as animate_light_polys has it
		if (light->texel_image && alt->image_emissive)
		{
			light->texel_image = alt->image_emissive;
			VectorCopy(alt->image_emissive->light_color, light->texel_mean);
		}
	}
}

/* An alias model's light triangles for this entity. A vertex-animated one keeps
   a set per frame (models.c extract_model_lights): the frame the entity's pose
   is nearer to - the torch's flame lights the room from where it is drawn. */
static const light_poly_t *model_light_polys(const model_t *model, const entity_t *entity)
{
	if (model->iqmData || model->numframes <= 1)
		return model->light_polys;
	int frame = entity->backlerp >= 0.5f ? entity->oldframe : entity->frame;
	frame %= model->numframes;
	if (frame < 0)
		frame += model->numframes;
	return model->light_polys + (size_t)frame * model->num_light_polys;
}

/* A DOOM 3 SCREEN ON A MODEL, MADE A LIGHT ('mat is_light 1' on a door's
   panel, the crane's: Matt, 2026-11-29, "is_light is not working on any of
   screens/panels"). The mesh's own material is the model's GUI stand-in
   (textures/common/entitygui2), no light, so the model made no light polys
   for it as it loaded; the entity swaps its screen's "<material>@<slot>" onto
   it as it draws (MAT_Remapped). So that mesh's triangles are made lights here,
   every frame, for that entity: white, shining the screen's picture now in
   copy_light (material.c SCREENS AS LIGHTS). A screen is a few triangles. Not
   a skeletal model's (its bind pose is not where it is drawn). */
#define D3_SCREEN_LIGHT_TRIS    64
static void d3_screen_model_lights(const entity_t *entity, const model_t *model, int entity_index)
{
	if (!entity->material_remap || model->type != MOD_ALIAS || !model->meshes || model->iqmData
	    || (entity->flags & (RF_WEAPONMODEL | RF_VIEWERMODEL)) || !bsp_world_model)
		return;

	light_poly_t polys[D3_SCREEN_LIGHT_TRIS];
	int count = 0;
	int frame = model->numframes > 1 ? entity->frame % model->numframes : 0;
	if (frame < 0)
		frame += model->numframes;
	for (int m = 0; m < model->nummeshes && count < D3_SCREEN_LIGHT_TRIS; m++)
	{
		const maliasmesh_t *mesh = model->meshes + m;
		const pbr_material_t *base = mesh->numskins ? mesh->materials[0] : NULL;
		const pbr_material_t *mat = MAT_Remapped(entity, base);
		if (!base || !mat || mat == base || mat->d3_gui_slot1 <= 0 || !(mat->flags & MATERIAL_FLAG_LIGHT)
		    || !mesh->indices || !mesh->positions)
			continue;
		const vec3_t *pos = mesh->positions + (size_t)frame * mesh->numverts;
		for (int tri = 0; tri < mesh->numtris && count < D3_SCREEN_LIGHT_TRIS; tri++)
		{
			light_poly_t *light = polys + count;
			memset(light, 0, sizeof(*light));
			for (int k = 0; k < 3; k++)
				VectorCopy(pos[mesh->indices[tri * 3 + k]], light->positions + k * 3);
			if (!get_triangle_off_center(light->positions, light->off_center, NULL, 1.f))
				continue;
			light->cluster = -1;
			light->material = (pbr_material_t *)mat;
			light->volumetric_scale = LIGHT_VOLUMETRIC_SCALE_UNSET;
			VectorSet(light->color, 1.f, 1.f, 1.f);
			light->emissive_factor = 1.f;
			light->type = DYNLIGHT_POLYGON;
			count++;
		}
	}
	if (!count)
		return;

	float transform[16];
	create_entity_matrix(transform, (entity_t *)entity, false);
	entity_hash_t hash;
	hash.entity = entity_index + 1;
	hash.model = (~entity->model) ^ 0x100;  // apart from the model's own light polys
	hash.mesh = 0;
	hash.bsp = 0;
	instance_model_lights(count, polys, transform, hash, entity, false, NULL, NULL);
}

/* DOOM 3'S FLASHLIGHT AS A GLOWING LENS (refdef_t.d3_lens_glow: client
   doom3.c AN EMISSIVE FLASHLIGHT, d3_flashlight_emissive; GitHub #46). The
   view model's lens (the mesh drawn with models/items/flashlight/bulb: a
   square about 3.3 units across at the flashlight's front, two triangles) is
   made a light this frame, where its joints put it (as skinned_model_lights),
   facing the way the beam went (d3_lens_dir - Doom 3 wound it the other way)
   - so it lights what is in front of it, and the bounces carry it on. Its
   radiance is the glow over its area: the glow is what it sends straight
   ahead in all, whatever the lens's size. Not the lens's own picture: its
   colour is the light's (a light polygon of no material). */
#define D3_LENS_MATERIAL    "models/items/flashlight/bulb"
#define D3_LENS_LIGHT_TRIS  8
static void d3_lens_lights(const entity_t *entity, const model_t *model, int entity_index)
{
	static float pose[IQM_MAX_JOINTS * 12];
	const refdef_t *fd = vkpt_refdef.fd;
	if (!fd || !(entity->flags & RF_WEAPONMODEL) || !bsp_world_model
	    || max(fd->d3_lens_glow[0], max(fd->d3_lens_glow[1], fd->d3_lens_glow[2])) <= 0.f)
		return;
	const iqm_model_t *iqm = model->iqmData;
	if (!iqm || !iqm->positions || !iqm->num_poses || iqm->num_poses > IQM_MAX_JOINTS || !model->meshes)
		return;

	light_poly_t polys[D3_LENS_LIGHT_TRIS];
	int count = 0;
	bool posed = false;
	for (int m = 0; m < model->nummeshes && count < D3_LENS_LIGHT_TRIS; m++)
	{
		const maliasmesh_t *mesh = model->meshes + m;
		const pbr_material_t *mat = mesh->numskins ? mesh->materials[0] : NULL;
		// "doom3/models/items/flashlight/bulb" (models.c: the game's own prefix)
		const char *name = mat ? strchr(mat->name, '/') : NULL;
		if (!name || Q_stricmp(name + 1, D3_LENS_MATERIAL) || !mesh->indices || !mesh->positions)
			continue;
		if (!posed)
		{
			if (!R_ComputeIQMTransforms(iqm, entity, pose))
				return;
			posed = true;
		}
		const uint32_t base = (uint32_t)(mesh->positions - (const vec3_t *)iqm->positions);
		for (int tri = 0; tri < mesh->numtris && count < D3_LENS_LIGHT_TRIS; tri++)
		{
			light_poly_t *light = polys + count;
			memset(light, 0, sizeof(*light));
			for (int k = 0; k < 3; k++)
				MD5_SkinVertices(iqm, pose, base + (uint32_t)mesh->indices[tri * 3 + k], 1, light->positions + k * 3, NULL);
			if (!get_triangle_off_center(light->positions, light->off_center, NULL, 1.f))
				continue;
			light->cluster = -1;
			light->material = NULL;
			light->volumetric_scale = LIGHT_VOLUMETRIC_SCALE_UNSET;
			light->emissive_factor = 1.f;
			light->type = DYNLIGHT_POLYGON;
			count++;
		}
	}
	if (!count)
		return;

	float transform[16];
	create_entity_matrix(transform, (entity_t *)entity, true);
	entity_hash_t hash;
	hash.entity = entity_index + 1;
	hash.model = (~entity->model) ^ 0x200;  // apart from its own light polys and a screen's
	hash.mesh = 0;
	hash.bsp = 0;
	const int first = num_model_lights;
	instance_model_lights(count, polys, transform, hash, NULL, false, NULL, NULL);

	// in the world: each one facing along the beam, and the glow shared out by area
	float area = 0.f;
	for (int i = first; i < num_model_lights; i++)
	{
		light_poly_t *light = model_lights + i;
		vec3_t e1, e2, n;
		VectorSubtract(light->positions + 3, light->positions + 0, e1);
		VectorSubtract(light->positions + 6, light->positions + 0, e2);
		CrossProduct(e1, e2, n);
		if (DotProduct(n, fd->d3_lens_dir) < 0.f)
		{
			vec3_t t;
			VectorCopy(light->positions + 3, t);
			VectorCopy(light->positions + 6, light->positions + 3);
			VectorCopy(t, light->positions + 6);
			get_triangle_off_center(light->positions, light->off_center, NULL, 1.f);
		}
		area += 0.5f * VectorLength(n);
	}
	if (area <= 1e-3f)
	{
		num_model_lights = first;
		return;
	}
	for (int i = first; i < num_model_lights; i++)
		VectorScale(fd->d3_lens_glow, 1.f / area, model_lights[i].color);
}

/* A skeletal model's light polys where its joints put them this frame
   (models.c extract_model_lights: light_poly_verts) - each vertex skinned as
   the mesh's is drawn (MD5_SkinVertices, with the bone matrices
   R_ComputeIQMTransforms makes for the draw), into a scratch copy that the
   caller instances at once. A Doom 3 swinging lamp's tube lights the room
   from where it hangs now (Matt, 2026-11-28, #104). pt_light_skinned 0: none
   (as before, when a skeletal model had no lights at all). Live. */
static const light_poly_t *skinned_lights(const model_t *model, const entity_t *entity,
	const light_poly_t *polys, const uint32_t *verts, int count)
{
	static cvar_t *cvar_pt_light_skinned;
	static light_poly_t *scratch;
	static int scratch_size;
	static float pose[IQM_MAX_JOINTS * 12];

	if (!cvar_pt_light_skinned)
		cvar_pt_light_skinned = Cvar_Get("pt_light_skinned", "1", 0);
	if (!cvar_pt_light_skinned->integer)
		return NULL;

	const iqm_model_t *iqm = model->iqmData;
	if (!iqm || !iqm->num_poses || iqm->num_poses > IQM_MAX_JOINTS)
		return polys;       // the bind pose

	R_ComputeIQMTransforms(iqm, entity, pose);
	if (scratch_size < count)
	{
		scratch = Z_Realloc(scratch, sizeof(light_poly_t) * count);
		scratch_size = count;
	}
	for (int i = 0; i < count; i++)
	{
		light_poly_t *dst = scratch + i;
		*dst = polys[i];
		for (int k = 0; k < 3; k++)
			MD5_SkinVertices(iqm, pose, verts[i * 3 + k], 1, dst->positions + k * 3, NULL);
		get_triangle_off_center(dst->positions, dst->off_center, NULL, 1.f);
	}
	return scratch;
}

static const light_poly_t *skinned_model_lights(const model_t *model, const entity_t *entity)
{
	return skinned_lights(model, entity, model->light_polys, model->light_poly_verts, model->num_light_polys);
}

static const mat4 g_identity_transform = {
	{ 1.f, 0.f, 0.f, 0.f },
	{ 0.f, 1.f, 0.f, 0.f },
	{ 0.f, 0.f, 1.f, 0.f },
	{ 0.f, 0.f, 0.f, 1.f }
};

static void process_bsp_entity(const entity_t* entity, int* instance_count)
{
	InstanceBuffer* uniform_instance_buffer = &vkpt_refdef.uniform_instance_buffer;

	const int current_instance_idx = *instance_count;
	if (current_instance_idx >= MAX_MODEL_INSTANCES)
	{
		assert(!"Entity count overflow");
		return;
	}
	
	float transform[16];
	create_entity_matrix(transform, (entity_t*)entity, false);

	bsp_model_t* model = vkpt_refdef.bsp_mesh_world.models + (~entity->model);

	vec3_t origin;
	
	transform_point(model->center, transform, origin);
	int cluster = BSP_PointLeaf(bsp_world_model->nodes, origin)->cluster;

	if (cluster < 0)
	{
		// In some cases, a model slides into a wall, like a push button, so that its center 
		// is no longer in any BSP node. We still need to assign a cluster to the model,
		// so try the corners of the model instead, see if any of them has a valid cluster.

		for (int corner = 0; corner < 8; corner++)
		{
			vec3_t corner_pt = {
				(corner & 1) ? model->aabb_max[0] : model->aabb_min[0],
				(corner & 2) ? model->aabb_max[1] : model->aabb_min[1],
				(corner & 4) ? model->aabb_max[2] : model->aabb_min[2]
			};

			vec3_t corner_pt_world;
			transform_point(corner_pt, transform, corner_pt_world);

			cluster = BSP_PointLeaf(bsp_world_model->nodes, corner_pt_world)->cluster;

			if (cluster >= 0)
				break;
		}
	}

	entity_hash_t hash;
	hash.entity = entity->id;
	hash.model = ~entity->model;
	hash.mesh = 0;
	hash.bsp = 1;

	memcpy(&model_entity_ids[entity_frame_num][current_instance_idx], &hash, sizeof(uint32_t));
	model_instance_material[entity_frame_num][current_instance_idx] = 0;
	model_instance_bsp_model[entity_frame_num][current_instance_idx] = (uint16_t)(~entity->model + 1);

	ModelInstance* mi = uniform_instance_buffer->model_instances + current_instance_idx;
	memcpy(&mi->transform, transform, sizeof(transform));
	memcpy(&mi->transform_prev, transform, sizeof(transform));
	mi->material = 0;
	mi->cluster = cluster;
	mi->source_buffer_idx = VERTEX_BUFFER_WORLD;
	mi->prim_count = model->geometry.prim_counts[0];
	mi->prim_offset_curr_pose_curr_frame = 0; // bsp models are not processed by the instancing shader
	mi->prim_offset_prev_pose_curr_frame = 0;
	mi->prim_offset_curr_pose_prev_frame = 0;
	mi->prim_offset_prev_pose_prev_frame = 0;
	mi->pose_lerp_curr_frame = 0.f;
	mi->pose_lerp_prev_frame = 0.f;
	mi->iqm_matrix_offset_curr_frame = -1;
	mi->iqm_matrix_offset_prev_frame = -1;
	/* Quake II animates a brush model's textures by its entity frame; Quake
	   animates "+0".."+9" on every face by the clock, five frames a second, as
	   the world's (animate_materials.comp). The model's light polys step with
	   the world (bsp_mesh_animate_light_polys), so with the entity frame e1m1's
	   +0basebtn buttons sat lit on their first frame while the light they cast
	   blinked (Matt, 2026-11-21). The entity frame only says WHICH set: not 0
	   draws the other one ("+abasebtn", yellow, while a button is held in -
	   Quake's alternate_anims), which kept blinking red until 11-25 (Matt). */
	const bool q1_alternate = vkpt_refdef.bsp_mesh_world.q1 && entity->frame != 0;
	/* A Doom 3 brush model the game draws, in mode 1 (its shaderParm7 - a
	   locked door's lock lights, red): its faces' other texinfo, the
	   materials' "%1" copies (bsp_d3.c BRUSH MODELS IN A MODE). The client
	   says so with frame 1 (client/doom3.c). Before, mode 0 always: enpro's
	   hazard door green while locked (Matt, 2026-12-06). */
	const bool d3_alternate = vkpt_refdef.bsp_mesh_world.d3 && entity->frame != 0;
	if (vkpt_refdef.bsp_mesh_world.q1)
		mi->frame = (world_anim_steps & (ANIM_FRAME_ALTERNATE - 1)) | (q1_alternate ? ANIM_FRAME_ALTERNATE : 0);
	else if (vkpt_refdef.bsp_mesh_world.d3)
		mi->frame = d3_alternate ? ANIM_FRAME_ALTERNATE : 0;
	else
		mi->frame = entity->frame;
	mi->alpha = (entity->flags & RF_TRANSLUCENT) ? entity->alpha : 1.f;
	mi->render_buffer_idx = VERTEX_BUFFER_WORLD;
	mi->render_prim_offset = model->geometry.prim_offsets[0];
	mi->blood_skin = 0;
	mi->blood_r = mi->blood_g = mi->blood_b = 0.f;
	mi->texture_flags = d3_tint_flags(entity);    // a Doom 3 entity's colour (LIVE LIGHTS)
	mi->instance_pad0 = mi->instance_pad1 = mi->instance_pad2 = 0;
	mi->melt_z0 = mi->melt_height = 0.f;
	mi->fade_material = 0;
	mi->fade_amount = 0.f;
	mi->d3_hole_first = mi->d3_hole_count = mi->d3_hole_pad0 = mi->d3_hole_pad1 = 0;

	const int first_model_light = num_model_lights;
	instance_model_lights(model->num_light_polys, model->light_polys, transform, hash, NULL, false, NULL, NULL);
	// and the light its "colored" glows cast, in its colour
	if (mi->texture_flags & TEXTURE_FLAG_D3_TINT)
	{
		for (int i = first_model_light; i < num_model_lights; i++)
		{
			light_poly_t *light = model_lights + i;
			if (light->material && light->material->d3_colored && !LIGHT_POLY_D3LIGHT(light->style))
				light->style = LIGHT_POLY_MAKE_STYLE(LIGHT_POLY_STYLE(light->style), entity->d3_tint);
		}
	}
	if (q1_alternate || d3_alternate)
		q1_alternate_model_lights(first_model_light);

	if (vkpt_model_geometry_has_blas(&model->geometry))
	{
		vkpt_pt_instance_model_blas(&model->geometry, mi->transform, VERTEX_BUFFER_WORLD, current_instance_idx, (mi->alpha < 1.f) ? AS_FLAG_TRANSPARENT : 0);
	}

	if (!model->transparent)
	{
		vkpt_shadow_map_add_instance(transform, VERTEX_BUFFER_WORLD, vkpt_refdef.bsp_mesh_world.vertex_data_offset
			+ mi->render_prim_offset * sizeof(prim_positions_t), mi->prim_count);
	}

	(*instance_count)++;
}

#define MESH_FILTER_TRANSPARENT 1
#define MESH_FILTER_OPAQUE 2
#define MESH_FILTER_MASKED 4
#define MESH_FILTER_ALL 7

/* A SEE-THROUGH MODEL MESH CUT OUT BY A MASK this frame (a Doom 3 spectacle
   lens, material.c d3_lens_mask: Swann's sunglasses were two dark rectangles).
   The see-through models' instance was forced opaque, so no mask on it was
   ever asked; with such a mesh it takes the masked hit, which accepts every
   hit on a material with no mask (pt_transparent_masked, live). */
static bool transparent_mesh_masked;

static void process_regular_entity(
	const entity_t* entity, 
	const model_t* model, 
	bool is_viewer_weapon, 
	bool is_double_sided, 
	int* instance_count, 
	int* animated_count, 
	int* num_instanced_prim, 
	int mesh_filter, 
	bool* contains_transparent,
	bool* contains_masked,
	int* iqm_matrix_offset,
	float* iqm_matrix_data)
{
	InstanceBuffer* uniform_instance_buffer = &vkpt_refdef.uniform_instance_buffer;

	float transform[16];
	create_entity_matrix(transform, (entity_t*)entity, is_viewer_weapon);
	
	int current_instance_index = *instance_count;
	int current_animated_index = *animated_count;
	int current_num_instanced_prim = *num_instanced_prim;
	bool caustic_listed = false;

	if (contains_transparent)
		*contains_transparent = false;

	int iqm_matrix_index = -1;
	if (model->iqmData && model->iqmData->num_poses)
	{
		iqm_matrix_index = *iqm_matrix_offset;
		
		if (iqm_matrix_index + model->iqmData->num_poses > MAX_IQM_MATRICES)
		{
			// skeletal models only - an MD2 uses no bone matrices at all, so
			// this budget is spent entirely by .md5/.iqm entities
			if (warn_once_for_model(model, 0))
				Com_WPrintf("Out of IQM bone matrices (%d used of %d); '%s' and other "
					"skeletal models will not be drawn this frame.\n",
					iqm_matrix_index, MAX_IQM_MATRICES, model->name);
			assert(!"IQM matrix buffer overflow");
			return;
		}
		
		R_ComputeIQMTransforms(model->iqmData, entity, iqm_matrix_data + (iqm_matrix_index * 12));
		
		*iqm_matrix_offset += (int)model->iqmData->num_poses;
	}

	float alpha = model_entity_alpha(entity);

	// A cloaked model (RF_CLOAK) is water whatever its materials, and a static
	// model's BLASes are split by those - none of them holds it as transparent -
	// so it takes the animated path, which goes by the kind given here.
	const bool cloak = (entity->flags & RF_CLOAK) != 0;
	// a burning Doom 3 body (THE BURN AWAY) goes to the masked pass mesh by
	// mesh, which a static model's BLASes, split as uploaded, cannot
	bool use_static_blas = vkpt_model_is_static(model) && (mesh_filter != MESH_FILTER_ALL) && !cloak
		&& !entity->d3_burning && static_layout_fits_skin(entity, model);

	const model_vbo_t* vbo = vkpt_get_model_vbo(model);

	/* No uploaded vertex data means there is nothing to instance. This used to
	   be "caught" further down by `mesh->tri_offset < 0`, which never fired:
	   tri_offset lives in hunk memory that is zeroed on allocation and is only
	   ever ASSIGNED by the uploader, so a mesh that was never uploaded carries
	   offset 0 - a valid-looking pointer into a buffer that does not exist. */
	if (!vbo || !vbo->present)      // either backend's buffer (vkpt_model_vbo_mark_uploaded)
	{
		/* Registered during this frame (Doom 3's models, as the game first
		   shows them): uploaded at the start of the next - not worth a
		   warning, which named some 240 models at every Doom 3 map's start. */
		const int index = (int)(model - r_models);
		const bool uploads_next = index >= 0 && index < MAX_RMODELS
			&& vkpt_model_vbo_action(index) == VKPT_MODEL_VBO_UPLOAD;
		if (!uploads_next && warn_once_for_model(model, 1))
			Com_WPrintf("Model '%s' has no vertex buffer and will not be drawn.\n",
				model->name);
		return;
	}

	if (use_static_blas)
	{
		const model_geometry_t* geom = NULL;

		if (mesh_filter & MESH_FILTER_MASKED)
			geom = &vbo->geom_masked;
		else if (mesh_filter & MESH_FILTER_TRANSPARENT)
			geom = &vbo->geom_transparent;
		else
			geom = &vbo->geom_opaque;
		
		if (vkpt_model_geometry_has_blas(geom))
		{
			// ugly typecast
			mat4 transform_;
			memcpy(transform_, transform, sizeof(mat4));

			uint32_t model_index = (uint32_t)(model - r_models);

			vkpt_pt_instance_model_blas(geom, transform_, VERTEX_BUFFER_FIRST_MODEL + model_index, current_instance_index, (alpha < 1.f) ? AS_FLAG_TRANSPARENT : 0);
		}
	}

	for (int i = 0; i < model->nummeshes; i++)
	{
		const maliasmesh_t* mesh = model->meshes + i;

		if (current_instance_index >= MAX_MODEL_INSTANCES)
		{
			if (warn_once_for_model(model, 2))
				Com_WPrintf("Out of model instances (%d); '%s' and later models "
					"will not be drawn this frame.\n", MAX_MODEL_INSTANCES, model->name);
			assert(!"Model instance count overflow");
			break;
		}

		if (!use_static_blas && current_animated_index >= MAX_MODEL_INSTANCES)
		{
			if (warn_once_for_model(model, 3))
				Com_WPrintf("Out of animated model instances (%d); '%s' and later "
					"animated models will not be drawn this frame.\n",
					MAX_MODEL_INSTANCES, model->name);
			assert(!"Animated model count overflow");
			break;
		}

		if (mesh->tri_offset < 0)
		{
			// failed to upload the vertex data - don't instance this mesh
			continue;
		}

		uint32_t material_id = compute_mesh_material_flags(entity, model, mesh, is_viewer_weapon, is_double_sided, alpha);

		if (!material_id)
			continue;

		/* The pass a mesh goes in - and so which of a static model's BLASes is
		   instanced for it - has to agree with how vkpt_model_vbo_layout split
		   the model into those BLASes when it was uploaded, and that tests for a
		   see-through KIND before a mask. A see-through material that is also
		   double-sided, which MAT_IsMasked says yes to (Quake III "cull disable":
		   q3dm0's xray skeleton), came here to the masked pass, whose BLAS holds
		   none of its triangles, while the transparent BLAS that does was never
		   instanced - so it was drawn nowhere. The entity's own alpha is not part
		   of that test: a masked mesh on a fading entity stays masked, as before. */
		pbr_material_t const* layout_material = use_static_blas ? mesh->materials[0] : get_mesh_material(entity, model, mesh);
		const bool transparent_kind = cloak || (layout_material && MAT_IsTransparent(layout_material->flags));

		// burning away (THE BURN AWAY): cut out as a mask is, and once even its
		// fire has gone, not there at all
		bool burning = false;
		if (!use_static_blas && !transparent_kind)
		{
			const pbr_material_t* burn = d3_burn_material(entity, material_id);
			if (burn)
			{
				float cut, edge;
				d3_burn_levels(burn, entity, &cut, &edge);
				if (edge > 1.f)
					continue;
				burning = true;
			}
		}

		// holes in a skin suit (HOLES IN A SKIN SUIT): the masked pass's test cuts them
		const bool holed = !use_static_blas && d3_mesh_holed(entity, material_id);

		if ((MAT_IsMasked(material_id) || burning || holed) && !transparent_kind)
		{
			if (contains_masked)
				*contains_masked = true;

			if (!(mesh_filter & MESH_FILTER_MASKED))
				continue;
		}
		else if (MAT_IsTransparent(material_id) || (alpha < 1.0f))
		{
			if(contains_transparent)
				*contains_transparent = true;

			if(!(mesh_filter & MESH_FILTER_TRANSPARENT))
				continue;

			// cut out by a mask: the see-through models' instance takes the
			// masked hit this frame (prepare_entities, transparent_masked)
			if (!use_static_blas && (mesh_filter == MESH_FILTER_TRANSPARENT))
			{
				const pbr_material_t* cut = MAT_ForIndex((int)(material_id & MATERIAL_INDEX_MASK));
				if (cut && cut->image_mask)
					transparent_mesh_masked = true;
			}
		}
		else
		{
			if (!(mesh_filter & MESH_FILTER_OPAQUE))
				continue;
		}

		// caustic glass on a model (the Q3 health orbs): pt_caustics 2 traces
		// photons through it - once per entity, by its bounding sphere
		if (!caustic_listed && !is_viewer_weapon && vkpt_caustics_material(get_mesh_material(entity, model, mesh)))
		{
			vkpt_caustics_add_model(entity, model, transform);
			caustic_listed = true;
		}

		entity_hash_t hash;
		hash.entity = entity->id;
		hash.model = entity->model;
		hash.mesh = i;
		hash.bsp = 0;

		memcpy(&model_entity_ids[entity_frame_num][current_instance_index], &hash, sizeof(uint32_t));
		VectorCopy(entity->origin, model_instance_origin[entity_frame_num][current_instance_index]);
		model_instance_material[entity_frame_num][current_instance_index] =
			is_viewer_weapon ? 0 : (material_id & MATERIAL_INDEX_MASK);
		model_instance_model[entity_frame_num][current_instance_index] = entity->model;
		model_instance_mesh[entity_frame_num][current_instance_index] = i;
		
		ModelInstance* mi = uniform_instance_buffer->model_instances + current_instance_index;

		fill_model_instance(mi, entity, model, mesh, transform, material_id,
			current_instance_index, iqm_matrix_index);

		if (use_static_blas)
		{
			mi->render_buffer_idx = mi->source_buffer_idx;
			mi->render_prim_offset = mi->prim_offset_curr_pose_curr_frame;

			if (!MAT_IsTransparent(material_id))
			{
				vkpt_shadow_map_add_instance(transform, mi->source_buffer_idx, vbo->vertex_data_offset
					+ mi->render_prim_offset * sizeof(prim_positions_t), mi->prim_count);
			}
		}
		else
		{
			uniform_instance_buffer->animated_model_indices[current_animated_index] = current_instance_index;

			mi->render_buffer_idx = VERTEX_BUFFER_INSTANCED;
			mi->render_prim_offset = current_num_instanced_prim;

			current_animated_index++;
			current_num_instanced_prim += mesh->numtris;
		}

		current_instance_index++;
	}

	// add cylinder lights for wall lamps
	vec4_t color;
	if (wall_lamp_color(entity, model, color))
	{
		vec4_t begin, end;
		vec4_t offset1 = { 0.f, 0.5f, -10.f, 1.f };
		vec4_t offset2 = { 0.f, 0.5f,  10.f, 1.f };

		mult_matrix_vector(begin, transform, offset1);
		mult_matrix_vector(end, transform, offset2);

		entity_hash_t hash;
		hash.entity = entity->id;
		hash.model = entity->model;
		hash.mesh = 0;
		hash.bsp = 0;

		vkpt_build_cylinder_light(model_lights, &num_model_lights, MAX_MODEL_LIGHTS, bsp_world_model, begin, end, color, 1.5f, hash, light_entity_ids[entity_frame_num]);
	}

	*instance_count = current_instance_index;
	*animated_count = current_animated_index;
	*num_instanced_prim = current_num_instanced_prim;
}

/* MODEL EMISSIVES THAT STAY PUT RIDE THE FOG'S LONG HISTORY (Matt, 2026-11-21, of
   Quake 1's torches and braziers: "It's WAY too noisy"; more depth slices and the
   finest fog quality "didn't seem to clean up the noise in any noticeable way" - the
   grain is the short history's ~2.5 frames, not the grid). A model's glowing
   triangles used to ride the short history with the weapon fire
   (pt_fog_froxel_dyn_split, global_ubo.h), as every md2 emissive did.
   One whose entity has not gone more than MODEL_LIGHT_FIXTURE_DIST from where it
   first appeared - a torch, a brazier, an item, a monster before it first walks - is
   now a FIXTURE, like a placed light or a brush entity's emissive: hash.bsp, which
   partition_bmodel_lights packs at the front for the long history. Once an entity
   has moved it stays on the short history for the rest of its life (cent->id is new
   for every life of an entity), so a monster that starts walking switches once, not
   back and forth. The viewer's weapon and the muzzle flashes are never fixtures.
   pt_fog_model_light_fixtures 0 = the old rule, every model light short. Live.

   A LAMP THAT SWINGS IS STILL A FIXTURE (Matt, 2026-12-01, a Doom 3 hanging
   fluorescent swinging on its chain: "These swinging lights should have the
   longer froxel history"). Its glowing tube's light polys left the 8 units on
   the first swing and rode the short history - grain around it - for the rest
   of the map. Now a model light stays a fixture while it ROAMS no farther than
   pt_fog_model_light_roam (96) from where it first appeared AND never moves
   faster than MODEL_LIGHT_FIXTURE_SPEED: a swing of a few dozen units, slowly.
   A monster walking off, or anything thrown or fired - which starts fast -
   still goes short, once. The cost of the long history on a lamp that swings:
   its glow in the fog follows it ~1.7 s behind, as a placed light riding a
   mover's does. pt_fog_model_light_roam 8 = the old rule. Live. */
#define MODEL_LIGHT_FIXTURE_SLOTS   1024    // a power of two
#define MODEL_LIGHT_FIXTURE_PROBES  32
#define MODEL_LIGHT_FIXTURE_DIST    8.f     // world units; an item's bob stays inside
#define MODEL_LIGHT_FIXTURE_SPEED   400.f   // world units a second; a swing is far slower
#define MODEL_LIGHT_FIXTURE_STALE   60      // frames unseen before a slot is reused

static struct {
	int         id;
	bool        moved;
	unsigned    last_frame;
	vec3_t      origin;     // where it first appeared
	vec3_t      last_origin;
	float       last_time;
} model_light_fixtures[MODEL_LIGHT_FIXTURE_SLOTS];
static unsigned model_light_fixture_frame = MODEL_LIGHT_FIXTURE_STALE + 1;
static cvar_t *cvar_pt_fog_model_light_fixtures;
static cvar_t *cvar_pt_fog_model_light_roam;

static bool
model_light_is_fixture(const entity_t *entity)
{
	if (!cvar_pt_fog_model_light_fixtures)
	{
		cvar_pt_fog_model_light_fixtures = Cvar_Get("pt_fog_model_light_fixtures", "1", 0);
		cvar_pt_fog_model_light_roam = Cvar_Get("pt_fog_model_light_roam", "96", 0);
	}
	if (!cvar_pt_fog_model_light_fixtures->integer || entity->id <= 0)
		return false;

	const unsigned frame = model_light_fixture_frame;
	const float now = vkpt_refdef.fd ? vkpt_refdef.fd->time : 0.f;
	int free_slot = -1;

	// its own slot if it has one, else the first stale one along the probe
	for (int p = 0; p < MODEL_LIGHT_FIXTURE_PROBES; p++)
	{
		const int s = (entity->id + p) & (MODEL_LIGHT_FIXTURE_SLOTS - 1);
		if (model_light_fixtures[s].id == entity->id)
		{
			model_light_fixtures[s].last_frame = frame;
			if (!model_light_fixtures[s].moved)
			{
				const float roam = max(cvar_pt_fog_model_light_roam->value, MODEL_LIGHT_FIXTURE_DIST);
				if (DistanceSquared(entity->origin, model_light_fixtures[s].origin) > roam * roam)
					model_light_fixtures[s].moved = true;

				// a swing is slow; a shot, a gib, a running monster is not (the
				// old 8 units had no need to ask)
				const float dt = now - model_light_fixtures[s].last_time;
				if (roam > MODEL_LIGHT_FIXTURE_DIST && dt > 0.f
					&& Distance(entity->origin, model_light_fixtures[s].last_origin) > MODEL_LIGHT_FIXTURE_SPEED * dt)
					model_light_fixtures[s].moved = true;

				VectorCopy(entity->origin, model_light_fixtures[s].last_origin);
				model_light_fixtures[s].last_time = now;
			}
			return !model_light_fixtures[s].moved;
		}
		if (free_slot < 0 && (model_light_fixtures[s].id == 0 ||
			model_light_fixtures[s].last_frame + MODEL_LIGHT_FIXTURE_STALE < frame))
			free_slot = s;
	}

	if (free_slot < 0)
		return false;   // the table is full: the old rule

	model_light_fixtures[free_slot].id = entity->id;
	model_light_fixtures[free_slot].moved = false;
	model_light_fixtures[free_slot].last_frame = frame;
	VectorCopy(entity->origin, model_light_fixtures[free_slot].origin);
	VectorCopy(entity->origin, model_light_fixtures[free_slot].last_origin);
	model_light_fixtures[free_slot].last_time = now;
	return true;
}

/* A Doom 3 model's light polys this frame from model_lights[first] on: its
   "colored" glows in its colour now (LIVE LIGHTS), its glows on a clock at
   their level now (d3_glow_slot). */
static void d3_model_light_styles(const entity_t *entity, int first)
{
	const bool tinted = d3_tint_flags(entity) != 0;
	if (!tinted && !entity->d3_glow_levels)
		return;
	for (int k = first; k < num_model_lights; k++)
	{
		light_poly_t *light = model_lights + k;
		if (!light->material || LIGHT_POLY_D3LIGHT(light->style))
			continue;
		const int glow = d3_glow_slot(entity, (int)(light->material - r_materials) + 1);
		if (glow)
			light->style = LIGHT_POLY_MAKE_STYLE(LIGHT_POLY_STYLE(light->style), glow);
		else if (tinted && light->material->d3_colored)
			light->style = LIGHT_POLY_MAKE_STYLE(LIGHT_POLY_STYLE(light->style), entity->d3_tint);
	}
}

/* SKIN-SWAPPED LIGHTS (models.c vkpt_model_swap_lights): a mesh a Doom 3 skin
   draws with a light's material when its own is none - commoutside's
   moveable_diamondbox_sm crates in skins/diamondbox_sm_dirt, whose lamp went
   dark with 'mat is_light 1' (Matt, 2026-12-09) - lights the room from its
   glowing triangles as a model's own light polys do, posed and placed the
   same way. A mesh whose own material is a light already has its polys
   swapped (instance_model_lights, MAT_RemappedLight); a Doom 3 screen has
   d3_screen_model_lights. pt_light_d3_remap 0: none (as before). Live.
   And a placed model's instance of its material that is a light when the
   material is none - any game's (PLACED INSTANCES' LIGHTS, pt_light_instance):
   the material the mesh draws there, skin then instance, as get_mesh_material
   picks it. */
static void d3_skin_model_lights(const entity_t *entity, const model_t *model, int entity_index)
{
	static light_poly_t *scratch;
	static int scratch_size;

	if (model->type != MOD_ALIAS || !model->meshes || !bsp_world_model || model->model_class == MCLASS_FLASH)
		return;
	if (!cvar_pt_light_d3_remap)
		cvar_pt_light_d3_remap = Cvar_Get("pt_light_d3_remap", "1", 0);
	const bool remap = entity->material_remap && cvar_pt_light_d3_remap->integer;
	const bool instances = light_instances_on() && !(entity->flags & RF_WEAPONMODEL);
	if (!remap && !instances)
		return;

	int count = 0;
	for (int m = 0; m < model->nummeshes; m++)
	{
		const maliasmesh_t *mesh = model->meshes + m;
		const pbr_material_t *base = mesh->numskins ? mesh->materials[0] : NULL;
		const pbr_material_t *mat = remap ? MAT_Remapped(entity, base) : base;
		if (instances && mat && mat->has_entity_instances)
		{
			const pbr_material_t *instance = MAT_EntityInstance(mat, entity->origin);
			if (instance)
				mat = instance;
		}
		if (!base || !mat || mat == base || !(mat->flags & MATERIAL_FLAG_LIGHT) || !mat->image_emissive
		    || mat->d3_gui_slot1 > 0 || ((base->flags & MATERIAL_FLAG_LIGHT) && base->image_emissive))
			continue;
		const model_swap_lights_t *set = vkpt_model_swap_lights((model_t *)model, m, mat);
		if (!set)
			continue;

		// where they are this frame: posed by the joints, or the frame drawn
		const light_poly_t *polys = set->light_polys;
		if (set->light_poly_verts)
			polys = skinned_lights(model, entity, set->light_polys, set->light_poly_verts, set->num_light_polys);
		else if (!model->iqmData && model->numframes > 1)
		{
			int frame = (entity->backlerp >= 0.5f ? entity->oldframe : entity->frame) % model->numframes;
			if (frame < 0)
				frame += model->numframes;
			polys += (size_t)frame * set->num_light_polys;
		}
		if (!polys)
			continue;

		if (scratch_size < count + set->num_light_polys)
		{
			scratch_size = count + set->num_light_polys;
			scratch = Z_Realloc(scratch, sizeof(light_poly_t) * scratch_size);
		}
		memcpy(scratch + count, polys, sizeof(light_poly_t) * set->num_light_polys);
		count += set->num_light_polys;
	}
	if (!count)
		return;

	const bool is_viewer_weapon = (entity->flags & RF_WEAPONMODEL) != 0;
	float transform[16];
	create_entity_matrix(transform, (entity_t *)entity, is_viewer_weapon);
	entity_hash_t hash;
	hash.entity = entity_index + 1;
	hash.model = (~entity->model) ^ 0x180;  // apart from its own light polys and a screen's
	hash.mesh = 0;
	hash.bsp = (!is_viewer_weapon && model_light_is_fixture(entity)) ? 1 : 0;
	const int first = num_model_lights;
	instance_model_lights(count, scratch, transform, hash, entity, false, NULL, NULL);
	d3_model_light_styles(entity, first);
}

static void
prepare_entities(EntityUploadInfo* upload_info)
{
	entity_frame_num = !entity_frame_num;
	memset(model_instance_bsp_model[entity_frame_num], 0, sizeof(model_instance_bsp_model[entity_frame_num]));
	d3_holes_used = 0;      // HOLES IN A SKIN SUIT: the frame's list starts empty
	model_light_fixture_frame++;
	vkpt_caustics_begin_frame();

	InstanceBuffer* instance_buffer = &vkpt_refdef.uniform_instance_buffer;
	
	static int transparent_model_indices[MAX_ENTITIES];
	static int masked_model_indices[MAX_ENTITIES];
	static int viewer_model_indices[MAX_ENTITIES];
	static int viewer_weapon_indices[MAX_ENTITIES];
	static int explosion_indices[MAX_ENTITIES];
	int transparent_model_num = 0;
	int masked_model_num = 0;
	int viewer_model_num = 0;
	int viewer_weapon_num = 0;
	int explosion_num = 0;

	int model_instance_idx = 0;
	int num_instanced_prim = 0; /* need to track this here to find lights */
	int instance_idx = 0;
	int iqm_matrix_offset = 0;

	// Viewer models - seen by bounce and shadow rays, never by the camera - are also
	// how the player setup menu's bounce card (playerconfig.c) gets into its
	// no-world scene, whatever the menu's own view setting says.
	const bool first_person_model = ((vkpt_refdef.fd->rdflags & RDF_NOWORLDMODEL) != 0)
		|| ((CL_PlayerModel() == CL_PLAYER_MODEL_FIRST_PERSON) && cl.baseclientinfo.model);

	for (int i = 0; i < vkpt_refdef.fd->num_entities; i++)
	{
		const entity_t* entity = vkpt_refdef.fd->entities + i;

		if (entity->model & 0x80000000)
		{
			process_bsp_entity(entity, &model_instance_idx); /* embedded in bsp */
		}
		else
		{
			const model_t* model = MOD_ForHandle(entity->model);
			if (model == NULL || model->meshes == NULL)
				continue;

			if (entity->flags & RF_VIEWERMODEL)
				viewer_model_indices[viewer_model_num++] = i;
			else if (entity->flags & RF_WEAPONMODEL)
				viewer_weapon_indices[viewer_weapon_num++] = i;
			else if (model->model_class == MCLASS_EXPLOSION || model->model_class == MCLASS_FLASH)
				explosion_indices[explosion_num++] = i;
			else
			{
				bool contains_transparent = false;
				bool contains_masked = false;
				process_regular_entity(entity, model, false, false, &model_instance_idx, &instance_idx, &num_instanced_prim,
					MESH_FILTER_OPAQUE, &contains_transparent, &contains_masked, &iqm_matrix_offset, qvk.iqm_matrices_shadow);

				if (contains_transparent)
					transparent_model_indices[transparent_model_num++] = i;
				if (contains_masked)
					masked_model_indices[masked_model_num++] = i;
			}

			// A muzzle flash can be a real AREA LIGHT, not just an additive
			// overlay, if its material carries is_light + an emissive map.
			// That is independent of how the flash is DRAWN - the effects hit
			// shader samples base_texture only and never reads the emissive -
			// so this cannot affect the soft alpha falloff.
			//
			// It is off by default because it is not free and not obviously
			// wanted: light extraction makes ONE LIGHT POLY PER TRIANGLE, and
			// these flash models are 48 triangles (24 of them redundant
			// back-facing duplicates), so every shot adds ~48 short-lived area
			// lights - on top of the dynamic light CL_MuzzleFlash already
			// spawns at the same spot.
			if (model->num_light_polys > 0 &&
			    (model->model_class != MCLASS_FLASH || cl_muzzleflash_light->integer))
			{
				float transform[16];
				const bool is_viewer_weapon = (entity->flags & RF_WEAPONMODEL) != 0;
				create_entity_matrix(transform, (entity_t*)entity, is_viewer_weapon);

				/* A moving Quake III surface's lights (q3deform.c: q3dm16's ceiling
				   lamp tiles) were the world's and still are in all but place: the
				   same identity every frame - its entity comes after the client's, so
				   its index moves whenever theirs come and go - and the fog's long
				   history, as they had. They bob a few units, slowly. */
				const bool deform = vkpt_q3_deform_model(model);

				entity_hash_t hash;
				hash.entity = deform ? entity->id : i + 1;
				hash.model = ~entity->model;
				hash.mesh = 0;
				// a torch, a brazier: the fog's long history (model_light_is_fixture)
				hash.bsp = (!is_viewer_weapon && model->model_class != MCLASS_FLASH &&
					(deform || model_light_is_fixture(entity))) ? 1 : 0;

				const light_poly_t *polys = model->light_poly_verts ? skinned_model_lights(model, entity)
				                                                    : model_light_polys(model, entity);
				if (polys)
				{
					// a vertex-animated model's lights take their clusters from its
					// first frame (A FLAME'S LIGHTS STAY IN THEIR CLUSTERS AS IT FLICKERS)
					if (!cvar_pt_light_frame0_cluster)
						cvar_pt_light_frame0_cluster = Cvar_Get("pt_light_frame0_cluster", "1", 0);
					const light_poly_t *cluster_polys = (!model->light_poly_verts && !model->iqmData && model->numframes > 1 &&
						cvar_pt_light_frame0_cluster->integer) ? model->light_polys : NULL;
					const int first_model_light = num_model_lights;
					instance_model_lights(model->num_light_polys, polys, transform, hash, entity, true, cluster_polys,
						model->light_polys);    // ONE LIGHT PER GLOWING PATCH OF A MODEL
					d3_model_light_styles(entity, first_model_light);
				}
			}

			// a Doom 3 screen swapped onto it and made a light (a door's panel)
			d3_screen_model_lights(entity, model, i);
			// a Doom 3 skin's glowing material on a mesh whose own is no light (the crates' lamps),
			// or its placed instance's (PLACED INSTANCES' LIGHTS: erebus1's utility lamp)
			d3_skin_model_lights(entity, model, i);
			// Doom 3's flashlight's lens, made the light (d3_flashlight_emissive)
			d3_lens_lights(entity, model, i);
		}
	}

	upload_info->opaque_prim_count = num_instanced_prim;
	upload_info->transparent_prim_offset = num_instanced_prim;
	transparent_mesh_masked = false;
	
	for (int i = 0; i < transparent_model_num; i++)
	{
		const entity_t* entity = vkpt_refdef.fd->entities + transparent_model_indices[i];

		const model_t* model = MOD_ForHandle(entity->model);
		process_regular_entity(entity, model, false, false, &model_instance_idx, &instance_idx, &num_instanced_prim,
			MESH_FILTER_TRANSPARENT, NULL, NULL, &iqm_matrix_offset, qvk.iqm_matrices_shadow);
	}

	upload_info->transparent_prim_count = num_instanced_prim - upload_info->transparent_prim_offset;
	{
		static cvar_t* pt_transparent_masked;
		if (!pt_transparent_masked)
			pt_transparent_masked = Cvar_Get("pt_transparent_masked", "1", 0);
		upload_info->transparent_masked = transparent_mesh_masked && pt_transparent_masked->integer;
	}
	upload_info->masked_prim_offset = num_instanced_prim;

	for (int i = 0; i < masked_model_num; i++)
	{
		const entity_t* entity = vkpt_refdef.fd->entities + masked_model_indices[i];
		
		const model_t* model = MOD_ForHandle(entity->model);
		process_regular_entity(entity, model, false, true, &model_instance_idx, &instance_idx, &num_instanced_prim,
			MESH_FILTER_MASKED, NULL, NULL, &iqm_matrix_offset, qvk.iqm_matrices_shadow);
	}

	upload_info->masked_prim_count = num_instanced_prim - upload_info->masked_prim_offset;
	upload_info->viewer_model_prim_offset = num_instanced_prim;
	
	/* 'mat author' painting the gun in hand with the camera flown off: freecam.c
	   kept first person for the gun, and your own body - this pass - is left out,
	   so it neither shadows nor reflects onto the gun being painted (Matt,
	   2026-11-23: "lets not render player model if the view weapon is being
	   edited"). Back at "home" it returns. */
	const bool body_left_out = vkpt_freecam_moved() && MAT_AuthorEditingGun();

	if (first_person_model && !body_left_out)
	{
		for (int i = 0; i < viewer_model_num; i++)
		{
			const entity_t* entity = vkpt_refdef.fd->entities + viewer_model_indices[i];
			const model_t* model = MOD_ForHandle(entity->model);
			process_regular_entity(entity, model, false, true, &model_instance_idx, &instance_idx, &num_instanced_prim,
				MESH_FILTER_ALL, NULL, NULL, &iqm_matrix_offset, qvk.iqm_matrices_shadow);
		}
	}

	upload_info->viewer_model_prim_count = num_instanced_prim - upload_info->viewer_model_prim_offset;
	upload_info->viewer_weapon_prim_offset = num_instanced_prim;

	upload_info->weapon_left_handed = false;

	/* A MASKED MESH ON THE GUN IN HAND (pt_weapon_masked). The gun's instance
	   was forced opaque, so no mask on it was ever asked: a Doom 3 machine gun's
	   ammo display - a GUI quad cut out where the GUI draws nothing (material.c
	   apply_d3_gui) - showed its whole quad, a black frame round the display
	   (Matt, 2026-11-28: "There is a black border around it"). With such a mesh
	   the instance takes the masked hit, as your own body's does; a gun with
	   none - every Quake II one - stays on the opaque hit and costs nothing. */
	static cvar_t* pt_weapon_masked;
	if (!pt_weapon_masked)
		pt_weapon_masked = Cvar_Get("pt_weapon_masked", "1", 0);
	bool weapon_masked = false;

	for (int i = 0; i < viewer_weapon_num; i++)
	{
		const entity_t* entity = vkpt_refdef.fd->entities + viewer_weapon_indices[i];
		const model_t* model = MOD_ForHandle(entity->model);
		process_regular_entity(entity, model, true, false, &model_instance_idx, &instance_idx, &num_instanced_prim,
			MESH_FILTER_ALL, NULL, &weapon_masked, &iqm_matrix_offset, qvk.iqm_matrices_shadow);

		if (entity->flags & RF_LEFTHAND)
			upload_info->weapon_left_handed = true;
	}
	upload_info->weapon_masked = weapon_masked && pt_weapon_masked->integer;

	upload_info->viewer_weapon_prim_count = num_instanced_prim - upload_info->viewer_weapon_prim_offset;
	upload_info->explosions_prim_offset = num_instanced_prim;
	
	for (int i = 0; i < explosion_num; i++)
	{
		const entity_t* entity = vkpt_refdef.fd->entities + explosion_indices[i];
		const model_t* model = MOD_ForHandle(entity->model);
		process_regular_entity(entity, model, false, false, &model_instance_idx, &instance_idx, &num_instanced_prim,
			MESH_FILTER_ALL, NULL, NULL, &iqm_matrix_offset, qvk.iqm_matrices_shadow);
	}

	upload_info->explosions_prim_count = num_instanced_prim - upload_info->explosions_prim_offset;

	// Reserve the blood-droplet section at the end of the instanced buffers. Only
	// the SPACE is claimed here - the primitives themselves are written later, in
	// vkpt_blood_update, because they come from a host copy rather than from
	// instance_geometry.comp. num_prims therefore has to cover the reservation, or
	// vkpt_vertex_buffer_ensure_primbuf_size would size the buffer to the models
	// alone and the copy would run off the end of it.
	//
	// The reservation is this frame's ACTUAL droplet count rounded up to whole
	// spheres, not the 512-droplet maximum, so a map with no blood pays nothing.
	//
	// THE BASE IS PINNED, AND THAT IS A PERFORMANCE FIX, NOT TIDINESS.
	//
	// It used to sit immediately after the models, which moves it whenever the
	// set of visible entities changes - a gib spawning, a corpse being freed, the
	// weapon model coming out. Moving it invalidates every byte the device holds
	// for the blood section, because those bytes now belong to a model, so
	// vkpt_blood_update has to send the whole section again: ~100 MB of memcpy
	// into write-combined staging, measured at 6-7 ms. In a firefight that fires
	// on most frames, which is exactly the hitch Matt saw when blood spawned or
	// landed.
	//
	// So the base only ever moves when the models genuinely need more room than
	// they have ever needed since the last map load, and then it moves in
	// 4096-primitive steps. The gap between the models and the base is covered by
	// no BLAS and read by nothing: every section names its own offset and count,
	// and num_prims below only sizes the buffer.
	const uint32_t blood_prims = vkpt_blood_prim_count(vkpt_refdef.fd->num_blood_spheres,
	                                                   vkpt_refdef.fd->num_blood_films);

	if (blood_prims)
	{
		if ((uint32_t)num_instanced_prim > blood_prim_base)
			blood_prim_base = (uint32_t)Q_align(num_instanced_prim, 4096);

		upload_info->blood_prim_offset = blood_prim_base;
		num_instanced_prim = (int)(blood_prim_base + blood_prims);
	}
	else
	{
		upload_info->blood_prim_offset = num_instanced_prim;
	}

	upload_info->blood_prim_count = 0;    // filled in by vkpt_blood_update

	// One ModelInstance backs the whole blood section, purely so that
	// load_and_transform_triangle can recover a primitive index from
	// render_prim_offset. It is deliberately allocated PAST model_entity_id_count,
	// which is set below: it carries no entity hash, so it must not take part in
	// the current-to-previous instance matching.
	blood_model_instance_idx = model_instance_idx;
	if (blood_model_instance_idx < MAX_MODEL_INSTANCES)
	{
		ModelInstance* bmi = instance_buffer->model_instances + blood_model_instance_idx;
		memset(bmi, 0, sizeof(*bmi));
		bmi->render_buffer_idx = VERTEX_BUFFER_INSTANCED;
		bmi->render_prim_offset = upload_info->blood_prim_offset;
		bmi->cluster = -1;
		bmi->alpha = 1.f;
	}
	else
	{
		blood_model_instance_idx = -1;
	}

	upload_info->num_instances = instance_idx;
	upload_info->num_prims  = num_instanced_prim;
	
	memset(instance_buffer->model_current_to_prev, -1, sizeof(instance_buffer->model_current_to_prev));
	memset(instance_buffer->model_prev_to_current, -1, sizeof(instance_buffer->model_prev_to_current));
	memset(instance_buffer->mlight_prev_to_current, ~0u, sizeof(instance_buffer->mlight_prev_to_current));
	
	model_entity_id_count[entity_frame_num] = model_instance_idx;
	for(int i = 0; i < model_entity_id_count[entity_frame_num]; i++) {
		for(int j = 0; j < model_entity_id_count[!entity_frame_num]; j++) {
			entity_hash_t hash;
			memcpy(&hash, &model_entity_ids[entity_frame_num][i], sizeof(entity_hash_t));

			if(model_entity_ids[entity_frame_num][i] == model_entity_ids[!entity_frame_num][j] && hash.entity != 0u) {
				instance_buffer->model_current_to_prev[i] = j;
				instance_buffer->model_prev_to_current[j] = i;

				// Copy the "prev" instance paramters from the previous frame's instance buffer
				ModelInstance* mi_curr = instance_buffer->model_instances + i;
				ModelInstance* mi_prev = model_instances_prev + j;

				memcpy(mi_curr->transform_prev, mi_prev->transform, sizeof(mi_curr->transform_prev));
				mi_curr->prim_offset_curr_pose_prev_frame = mi_prev->prim_offset_curr_pose_curr_frame;
				mi_curr->prim_offset_prev_pose_prev_frame = mi_prev->prim_offset_prev_pose_curr_frame;
				mi_curr->pose_lerp_prev_frame = mi_prev->pose_lerp_curr_frame;
				mi_curr->iqm_matrix_offset_prev_frame = mi_prev->iqm_matrix_offset_curr_frame;
			}
		}
	}

	// Store the number of IQM matrices for the next frame
	iqm_matrix_count[entity_frame_num] = iqm_matrix_offset;

	if (iqm_matrix_count[entity_frame_num] > 0)
	{
		// If we had some matrices previously...
		if (iqm_matrix_count[!entity_frame_num] > 0)
		{
			// Copy over the previous frame IQM matrices into an offset location in the current frame buffer
			memcpy(qvk.iqm_matrices_shadow + (iqm_matrix_count[entity_frame_num] * 12),
				qvk.iqm_matrices_prev, iqm_matrix_count[!entity_frame_num] * 12 * sizeof(float));

			// Patch the previous matrix offsets to point at the new locations
			for (int i = 0; i < model_entity_id_count[entity_frame_num]; i++)
			{
				ModelInstance* instance = &instance_buffer->model_instances[i];
				if (instance->iqm_matrix_offset_prev_frame >= 0) {
					// Offset = current matrix count
					instance->iqm_matrix_offset_prev_frame += iqm_matrix_count[entity_frame_num];
				}
			}
		}

		// Store the current matrices for the next frame
		memcpy(qvk.iqm_matrices_prev, qvk.iqm_matrices_shadow, iqm_matrix_count[entity_frame_num] * 12 * sizeof(float));

		// Upload the current matrices to the staging buffer
		IqmMatrixBuffer* iqm_matrix_staging = vkpt_prep_backend->map_staging(VKPT_STAGING_IQM_MATRICES);

		int total_matrix_count = (iqm_matrix_count[entity_frame_num] + iqm_matrix_count[!entity_frame_num]);
		memcpy(iqm_matrix_staging, qvk.iqm_matrices_shadow, total_matrix_count * 12 * sizeof(float));
		// the device copy only needs what was ever staged (pt_upload_ranges, vertex_buffer.c)
		vkpt_iqm_matrix_buffer_staged((uint32_t)total_matrix_count);

		vkpt_prep_backend->unmap_staging(VKPT_STAGING_IQM_MATRICES);
	}

	// Save the current model instances for the next frame
	memcpy(model_instances_prev, instance_buffer->model_instances, sizeof(ModelInstance) * model_entity_id_count[entity_frame_num]);

	// rows written this frame, + the blood row (pt_upload_ranges, uniform_buffer.c)
	vkpt_uniform_buffer_set_model_instance_count((uint32_t)model_instance_idx + 1);
}

#ifdef VKPT_IMAGE_DUMPS
static void 
copy_to_dump_texture(VkCommandBuffer cmd_buf, int src_image_index)
{
	VkImage src_image = qvk.images[src_image_index];
	VkImage dst_image = qvk.dump_image;

	VkImageCopy image_copy_region = {
		.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
		.srcSubresource.mipLevel = 0,
		.srcSubresource.baseArrayLayer = 0,
		.srcSubresource.layerCount = 1,

		.srcOffset.x = 0,
		.srcOffset.y = 0,
		.srcOffset.z = 0,

		.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
		.dstSubresource.mipLevel = 0,
		.dstSubresource.baseArrayLayer = 0,
		.dstSubresource.layerCount = 1,

		.dstOffset.x = 0,
		.dstOffset.y = 0,
		.dstOffset.z = 0,

		.extent.width = IMG_WIDTH,
		.extent.height = IMG_HEIGHT,
		.extent.depth = 1
	};

	VkImageSubresourceRange subresource_range = {
		.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
		.baseMipLevel = 0,
		.levelCount = 1,
		.baseArrayLayer = 0,
		.layerCount = 1
	};

	IMAGE_BARRIER(cmd_buf,
		.image = src_image,
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_GENERAL,
		.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
	);

	IMAGE_BARRIER(cmd_buf,
		.image = dst_image,
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_HOST_READ_BIT,
		.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_GENERAL,
		.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL
	);

	vkCmdCopyImage(cmd_buf,
		src_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		dst_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		1, &image_copy_region);

	IMAGE_BARRIER(cmd_buf,
		.image = src_image,
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
		.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		.newLayout = VK_IMAGE_LAYOUT_GENERAL
	);

	IMAGE_BARRIER(cmd_buf,
		.image = dst_image,
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_HOST_READ_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		.newLayout = VK_IMAGE_LAYOUT_GENERAL
	);
}
#endif

VkDescriptorSet qvk_get_current_desc_set_textures()
{
	return (qvk.frame_counter & 1) ? qvk.desc_set_textures_odd : qvk.desc_set_textures_even;
}

/* Checksum of a 4x4 matrix for the FOGDIFF log. mode 0 = plain sum, 1 = sum of
   absolute values (a sign flip cancels in the plain sum). Note `mat4` here is
   float[4][4], so the caller must flatten - see the row-pointer trap in the
   fog-fade memory. */
/* The PREVIOUS frame-in-flight index.

   `(idx - 1) % MAX_FRAMES_IN_FLIGHT` on an UNSIGNED idx only gives the right
   answer because 2 divides UINT32_MAX + 1: at idx 0 it computes
   UINT32_MAX % 2 == 1, which is correct for 2 frames in flight. At 3 the same
   expression yields UINT32_MAX % 3 == 0 - the CURRENT index, not the previous -
   so the transfer submission would wait on its own frame's semaphore. Adding
   the modulus before the subtraction is correct for any count. */
#define PREV_FRAME_INDEX(idx) 	(((idx) + MAX_FRAMES_IN_FLIGHT - 1) % MAX_FRAMES_IN_FLIGHT)

static float ubo_mat_sum(const float *m, int absolute)
{
	float acc = 0.f;
	for (int k = 0; k < 16; k++)
		acc += absolute ? fabsf(m[k]) : m[k];
	return acc;
}

/* Whether the readback's material `seen` is what a brush model's primitive
   `drawn` draws: that material, or any frame of its texture animation
   (next_frame cycles, and points at itself for none), or of Quake 1's other
   frame set (alt_frame: a button held in). animate_material picks the frame on
   the GPU, so the readback has the frame, the primitive the first. */
static bool brush_prim_draws_material(uint32_t drawn, uint32_t seen)
{
	for (int set = 0; set < 2; set++)
	{
		uint32_t m = drawn;

		for (int k = 0; k < 64; k++)
		{
			if (m == seen)
				return true;
			const pbr_material_t *mat = MAT_ForIndex((int)m);
			if (!mat || (uint32_t)mat->next_frame == m || (uint32_t)mat->next_frame == drawn)
				break;
			m = (uint32_t)mat->next_frame;
		}

		const pbr_material_t *mat = MAT_ForIndex((int)drawn);
		if (!mat || !mat->alt_frame)
			break;
		drawn = (uint32_t)(mat->alt_frame - 1);
	}
	return false;
}

/* RAY COUNT (path_tracer_rgen.h count_ray; draw_accumulation_stats): the GPU's
   count as last read back - mod 2^32, never cleared - and the rays added up
   from one readback to the next while the stats panel counts them. */
static uint32_t ray_count_last;
static bool     ray_count_have_last;
static uint64_t ray_count_total;

static bool ray_count_wanted(void)
{
	return cvar_pt_accumulation_stats && cvar_pt_accumulation_stats->integer && is_accumulation_rendering_active();
}

static void ray_count_readback(const ReadbackBuffer *readback)
{
	if (!ray_count_wanted()) {
		ray_count_have_last = false;
		return;
	}
	if (ray_count_have_last)
		ray_count_total += (uint32_t)(readback->ray_count - ray_count_last);
	ray_count_last = readback->ray_count;
	ray_count_have_last = true;
}

static void
process_render_feedback(ref_feedback_t *feedback, mleaf_t* viewleaf, bool* sun_visible, float* adapted_luminance)
{
	if (viewleaf)
		feedback->viewcluster = viewleaf->cluster;
	else
		feedback->viewcluster = -1;

	{
		static char const * unknown = "<unknown>";
		char const * view_material = unknown;
		char const * view_material_override = unknown;
		ReadbackBuffer readback;
		vkpt_readback(&readback);
		ray_count_readback(&readback);
		vkpt_flow_stats(&readback);
		MAT_AuthorReadback(&readback);
		{
			float d;
			memcpy(&d, &readback.view_distance, sizeof(d));
			feedback->view_distance = (d > 0.f && d == d) ? d : 1e30f;
		}
		if (readback.material != ~0u)
		{
			int material_id = readback.material & MATERIAL_INDEX_MASK;
			feedback->view_material_index = material_id;
			pbr_material_t const* material = MAT_ForIndex(material_id);
			if (material)
			{
				image_t const* image = material->image_base;
				if (image)
				{
					view_material = image->name;
					view_material_override = image->filepath;
				}
			}
		}
		else
			feedback->view_material_index = -1;

		/* Only static BSP geometry carries a group hash, and only there does
		   readback.primitive index the world primitive buffer - see the field's
		   note in vertex_buffer.h. */
		feedback->view_prim_instance_hash = 0;
		mat_model_pick.baked_model[0] = 0;
		mat_model_pick.baked_tri = -1;

		/* a model file baked into the world where an entity stands - Doom 3's
		   func_static, mars_city1's desk lamp: the file and its triangle, for
		   'mat split_face_emissive' (SPLIT FACES ON WHAT IS BAKED, bsp_mesh.c) */
		if (readback.instance == ~0u && readback.primitive != ~0u
			&& vkpt_refdef.bsp_mesh_world_loaded && vkpt_refdef.bsp_mesh_world.prim_face
			&& readback.primitive < vkpt_refdef.bsp_mesh_world.num_primitives
			&& bsp_world_model && bsp_world_model->d3facesrc)
		{
			const int32_t f = vkpt_refdef.bsp_mesh_world.prim_face[readback.primitive];
			if (f >= 0 && f < bsp_world_model->numfaces)
			{
				const bspd3facesrc_t *src = &bsp_world_model->d3facesrc[f];
				if (src->model > 0 && src->model <= (uint32_t)bsp_world_model->numd3filemodels)
				{
					Q_strlcpy(mat_model_pick.baked_model, bsp_world_model->d3filemodels[src->model - 1],
						sizeof(mat_model_pick.baked_model));
					mat_model_pick.baked_tri = src->tri;
				}
			}
		}

		if (readback.instance == ~0u && readback.primitive != ~0u
			&& vkpt_refdef.bsp_mesh_world_loaded
			&& vkpt_refdef.bsp_mesh_world.prim_instance_hash
			&& readback.primitive < vkpt_refdef.bsp_mesh_world.num_primitives)
		{
			feedback->view_prim_instance_hash =
				vkpt_refdef.bsp_mesh_world.prim_instance_hash[readback.primitive];
		}

		/* A placed model: the hash of where it stands (MAT_EntityInstanceHash). The
		   readback is a frame or two old, so its instance index is checked against
		   both entity frames for one drawn with the material it saw. */
		feedback->view_on_model = false;
		VectorClear(feedback->view_model_origin);
		mat_model_pick.model = 0;
		if (readback.instance != ~0u && readback.instance < MAX_MODEL_INSTANCES && readback.material != ~0u)
		{
			const uint32_t seen = readback.material & MATERIAL_INDEX_MASK;
			for (int f = 0; f < 2; f++)
			{
				const int slot = f ? !entity_frame_num : entity_frame_num;
				if (seen && model_instance_material[slot][readback.instance] == seen)
				{
					feedback->view_on_model = true;
					VectorCopy(model_instance_origin[slot][readback.instance], feedback->view_model_origin);
					feedback->view_prim_instance_hash = MAT_EntityInstanceHash(feedback->view_model_origin);
					// the triangle: readback.primitive counts from the mesh's first
					// (vertex_buffer.h instance_prim)
					if (readback.primitive != ~0u)
					{
						mat_model_pick.model = model_instance_model[slot][readback.instance];
						mat_model_pick.mesh = model_instance_mesh[slot][readback.instance];
						mat_model_pick.tri = (int)readback.primitive;
					}
					break;
				}
			}
		}

		/* A brush entity - a door, a platform, a lift (Matt, 2026-11-26: "This
		   surface is on a moving brush but I wanted create an instance for it").
		   Its faces carry group hashes like the world's: bsp_mesh.c hashes every
		   BSP face, keeps each inline model's groups to itself (face_model_owner)
		   and draws them with the instance (collect_surfaces, face_effective_
		   material). The hash is of the faces where the map puts them, so it
		   holds wherever the door has moved to. Its primitives are one range of
		   the world buffer from render_prim_offset (process_bsp_entity), and the
		   readback has the one relative to that. Checked against both entity
		   frames for one whose primitive draws the material seen, as above. */
		feedback->view_brush_model = 0;
		if (!feedback->view_on_model && readback.instance != ~0u && readback.instance < MAX_MODEL_INSTANCES
			&& readback.primitive != ~0u && readback.material != ~0u
			&& vkpt_refdef.bsp_mesh_world_loaded && vkpt_refdef.bsp_mesh_world.prim_instance_hash)
		{
			const bsp_mesh_t *wm = &vkpt_refdef.bsp_mesh_world;
			const uint32_t seen = readback.material & MATERIAL_INDEX_MASK;

			for (int f = 0; f < 2; f++)
			{
				const int slot = f ? !entity_frame_num : entity_frame_num;
				const int model_idx = (int)model_instance_bsp_model[slot][readback.instance] - 1;

				if (model_idx < 0 || model_idx >= wm->num_models)
					continue;

				const bsp_model_t *model = wm->models + model_idx;

				if (model->geometry.num_geometries == 0 || readback.primitive >= model->geometry.prim_counts[0])
					continue;

				const uint32_t prim = model->geometry.prim_offsets[0] + readback.primitive;

				if (prim >= (uint32_t)wm->num_primitives
					|| !brush_prim_draws_material(wm->primitives[prim].material_id & MATERIAL_INDEX_MASK, seen))
					continue;

				feedback->view_prim_instance_hash = wm->prim_instance_hash[prim];
				feedback->view_brush_model = model_idx;
				break;
			}
		}

		/* 'mat decal': the multiply decal the crosshair's ray went through
		   (primary_rays.rgen skip_multiply_decals), and its group of BSP faces
		   when it is the world's, as above */
		mat_decal_pick.material_index = -1;
		mat_decal_pick.prim_instance_hash = 0;
		mat_decal_pick.distance = 1e30f;
		if (readback.decal_material != ~0u)
		{
			mat_decal_pick.material_index = (int)(readback.decal_material & MATERIAL_INDEX_MASK);
			float d;
			memcpy(&d, &readback.decal_distance, sizeof(d));
			mat_decal_pick.distance = (d > 0.f && d == d) ? d : 1e30f;
			if (readback.decal_instance == ~0u && readback.decal_primitive != ~0u
				&& vkpt_refdef.bsp_mesh_world_loaded
				&& vkpt_refdef.bsp_mesh_world.prim_instance_hash
				&& readback.decal_primitive < vkpt_refdef.bsp_mesh_world.num_primitives)
				mat_decal_pick.prim_instance_hash = vkpt_refdef.bsp_mesh_world.prim_instance_hash[readback.decal_primitive];
		}

		Q_strlcpy(feedback->view_material, view_material, sizeof(feedback->view_material));
		Q_strlcpy(feedback->view_material_override, view_material_override, sizeof(feedback->view_material_override));

		feedback->lookatcluster = readback.cluster;
		feedback->num_light_polys = 0;

		if (vkpt_refdef.bsp_mesh_world_loaded && feedback->lookatcluster >= 0 && feedback->lookatcluster < vkpt_refdef.bsp_mesh_world.num_clusters)
		{
			int* light_offsets = vkpt_refdef.bsp_mesh_world.cluster_light_offsets + feedback->lookatcluster;
			feedback->num_light_polys = light_offsets[1] - light_offsets[0];
		}

		VectorCopy(readback.hdr_color, feedback->hdr_color);
		feedback->adapted_luminance = readback.adapted_luminance;

		*sun_visible = readback.sun_luminance > 0.f;
		*adapted_luminance = readback.adapted_luminance;
		readback_sun_luminance = readback.sun_luminance;
		readback_sky_luminance = readback.sky_luminance;

		/* TEMPORARY fog-fade diagnostic - pt_fog_log 1. GENERATION 2.

		   The shader stores RAW IEEE BITS, so bit-cast them back rather than
		   dividing a clamped integer. Generation 1's encoding could not tell a
		   negative value, a NaN and its own "expect <= 0" sentinel apart - all
		   three printed as 0.000000 - which is what made sessions 9-10 read this
		   as "a += b has no effect". Print the sign and the class explicitly. */
		if (Cvar_Get("pt_fog_log", "0", 0)->integer)
		{
			union { uint32_t u; float f; } pre, vol, post, expect, scale, ratio, sunlum;
			pre.u    = readback.dbg_pre_b;
			vol.u    = readback.dbg_vol_b;
			post.u   = readback.dbg_post_b;
			expect.u = readback.dbg_expect_b;
			scale.u  = readback.dbg_scale_b;
			ratio.u  = readback.dbg_ratio_b;
			sunlum.u = readback.dbg_sunlum_b;

			/* post == expect is the invariant under test. Compare the BITS: a
			   float compare would call NaN != NaN and report a mismatch that is
			   really an equality. */
			const char *cls = (post.u & 0x7f800000u) != 0x7f800000u ? "num"
			                : (post.u & 0x007fffffu) ? "NaN" : "Inf";

			/* RAW floats for the centre cell, one writer per field. Read as a
			   chain from the gate's input to the sky term it produces:

			     dens   density at (80,44,64)
			     gate   cell_has_density, the bool the branch tests
			     in     reached the first line inside that branch (-1 = never)
			     skyvis getSkyVisibility() there, the ray query's raw answer
			     sky    luminance of the sky term, BEFORE any quantisation

			   `sky` is the one that matters. Every grid-wide counter truncates
			   to an integer quantum, so sum_sky reads exactly 0 for a ~6x
			   reduction just as it does for a true zero. This float separates
			   them, and nothing else in the capture can. */
			if (Cvar_Get("pt_fog_log", "0", 0)->integer == 1)
			Com_Printf("FOGCELL dens=%+.9g gate=%+.1f in=%+.1f | skyvis=%+.9g sky=%+.9g [%08x %s] | post=%+.9g frame=%u\n",
				pre.f, expect.f, ratio.f,
				vol.f, post.f, post.u, cls,
				sunlum.f, readback.dbg_frame);

			/* Grid-wide deltas. n MUST be 1410835 every frame - see vertex_buffer.h. */
			{
				static uint32_t p_cells, p_zero, p_neg, p_bad;
				static uint32_t p_tiny, p_sum, p_sky, p_lit;
				static uint32_t p_restir, p_centre, p_lt7;
				static uint32_t p_pad;
				const uint32_t d_cells = readback.dbg_n_cells - p_cells;
				const uint32_t d_zero  = readback.dbg_n_zero  - p_zero;
				const uint32_t d_neg   = readback.dbg_n_neg   - p_neg;
				const uint32_t d_bad   = readback.dbg_n_bad   - p_bad;
				p_cells = readback.dbg_n_cells; p_zero = readback.dbg_n_zero;
				p_neg   = readback.dbg_n_neg;   p_bad  = readback.dbg_n_bad;
				const uint32_t d_tiny = readback.dbg_n_tiny  - p_tiny;
				const uint32_t d_sum  = readback.dbg_sum_q   - p_sum;
				const uint32_t d_sky  = readback.dbg_sum_sky - p_sky;
				const uint32_t d_lit  = readback.dbg_sum_lit - p_lit;
				p_tiny = readback.dbg_n_tiny;  p_sum = readback.dbg_sum_q;
				p_sky  = readback.dbg_sum_sky; p_lit = readback.dbg_sum_lit;
				const uint32_t d_restir = readback.dbg_n_restir - p_restir;
				const uint32_t d_centre = readback.dbg_n_centre - p_centre;
				const uint32_t d_lt7    = readback.dbg_n_lt7    - p_lt7;
				p_restir = readback.dbg_n_restir; p_centre = readback.dbg_n_centre;
				p_lt7    = readback.dbg_n_lt7;
				const uint32_t d_pad = readback.dbg_n_pad - p_pad;
				p_pad = readback.dbg_n_pad;

				/* sliceq/slicen - the centre z slice at 1e9, and its cell count.
				   mean is q/n in raw units of 1e-9, i.e. the average post luminance
				   on that slice. This is the reading that says whether a frame with
				   sum=0 has fog that is GONE or merely far dimmer than sum_q can
				   resolve - a distinction nothing else in this capture can make. */
				static uint32_t p_sq, p_sn;
				const uint32_t d_sq = readback.dbg_slice_q - p_sq;
				const uint32_t d_sn = readback.dbg_slice_n - p_sn;
				p_sq = readback.dbg_slice_q; p_sn = readback.dbg_slice_n;

				/* disp - froxel dispatches RECORDED on the cpu since the last
				   line. tag - the frame index the shader stamped into the
				   buffer we just read. Together they say which half of the
				   apparatus is moving, which differencing GPU counters against
				   each other cannot:

				     disp=1 tag advancing   - everything is working; a zero
				       counter really means the shader computed zero.
				     disp=1 tag FROZEN      - the pass is being recorded every
				       frame but nothing it writes is reaching the readback.
				       Every counter reads 0 for the same reason, and none of
				       them is evidence about the fog.
				     disp=0                 - the pass was gated off, so the
				       fog is missing because it was never computed.

				   fc/fi are qvk.frame_counter and current_frame_index, to pair
				   the copy with the read: the staging buffer sampled here was
				   filled MAX_FRAMES_IN_FLIGHT frames ago, so a tag that lags by
				   exactly that much is correct and not a freeze. */
				static uint32_t p_disp;
				const uint32_t d_disp = vkpt_froxel_dispatch_count - p_disp;
				p_disp = vkpt_froxel_dispatch_count;

				/* Every magnitude is printed beside the COUNT of cells that fed
				   it, which is what makes a q of 0 readable at all:
				     c == 0  the quantity is genuinely zero
				     c == n  it is positive everywhere but under the sum's
				             quantum, i.e. dimmed rather than switched off
				   scat and int are the two INDEPENDENT collapse detectors - the
				   scatter pass's own post total, and the integrate pass reading
				   the finished volume back out. They should agree; if they ever
				   disagree the fault is between the two passes, not in either. */
				/* pt_fog_log 2 - QUIET MODE. THE INSTRUMENT WAS SUPPRESSING THE BUG.

				   `pt_fog_log 1` emits FOGGRID, FOGCELL, FOGLOG and FOGENV every
				   frame. At 200 fps that is close to a thousand Com_Printf calls
				   a second, each formatting and writing through the log file, and
				   it costs enough CPU time to stop the GPU being driven flat out.
				   Since the fade is measured to happen ONLY when the card runs
				   flat out, turning the telemetry on turns the bug off:

				     Matt, saturated, no logging      - fog fades, plainly visible
				     Matt, same command + pt_fog_log 1 - no visible fade at all

				   Every capture in this investigation was taken at level 1. So
				   none of them recorded a session where the fog was actually
				   fading, and the 85-88% "collapsed" the counters reported in all
				   of them is something OTHER than the visible fade. That is the
				   same conclusion the debug-view A/B reached from the other side,
				   and it is why the branchop2 signature and the picture disagree.

				   Level 2 classifies on the CPU every frame - the deltas above are
				   already computed, so this is a few comparisons and no I/O - and
				   prints only when the state CHANGES, plus one summary a second.
				   That is roughly three orders of magnitude less output while
				   keeping full fidelity on exactly the thing worth seeing, the
				   transitions.

				   USE LEVEL 2 FOR ANYTHING THAT NEEDS THE BUG TO BE HAPPENING.
				   Level 1 remains for a slow, fully instrumented look where
				   suppressing the fade does not matter. */
				const int fog_log_level = Cvar_Get("pt_fog_log", "0", 0)->integer;

				const bool full = (d_zero == d_cells && d_sq == d_cells);
				const bool collapsed = full && d_lt7 == 0 && d_sn == 0 && d_sum == 0;
				const bool healthy   = full && d_lt7 == d_cells && d_sn == d_cells;

				if (fog_log_level >= 2)
				{
					static int last_state = -1;   /* -1 unknown, 0 healthy, 1 collapsed, 2 neither */
					static unsigned last_summary_ms;
					static uint32_t n_frames, n_collapsed;

					const int state = collapsed ? 1 : (healthy ? 0 : 2);
					n_frames++;
					if (state == 1) n_collapsed++;

					const unsigned now = Sys_Milliseconds();
					if (state != last_state)
					{
						Com_Printf("FOGSTATE %-9s frame=%u n=%u int=%u\n",
							state == 1 ? "COLLAPSED" : state == 0 ? "healthy" : "neither",
							readback.dbg_frame, d_cells, d_neg);
						last_state = state;
					}
					if (now - last_summary_ms >= 1000)
					{
						last_summary_ms = now;
						Com_Printf("FOGRATE %u frames, %u collapsed (%.1f%%)\n",
							n_frames, n_collapsed,
							n_frames ? 100.0f * (float)n_collapsed / (float)n_frames : 0.0f);
						n_frames = n_collapsed = 0;
					}
				}
				else
				Com_Printf("FOGGRID n=%-9u pad=%-9u | first=%-9u op=%-10u after_op=%-9u | branch=%-9u after_br=%-9u last=%-9u | int=%-10u | tag=%u\n",
					/* Argument count is checked against the format: 10 specifiers, 10 values.
					   An earlier version of this line printed five unconditional counters
					   through four slots, which silently shifted every argument after them -
					   the integrate cross-check ended up in the tag column and looked broken
					   when it was fine. Keep these aligned. */
					d_cells, d_pad,
					d_zero, d_centre, d_sq,
					d_lt7, d_sn, d_sum,
					d_neg,
					readback.dbg_frame);
			}
		}






	}
}

// reference_mode_t is in vkpt.h: vkpt_frame_prep_t carries one to the D3D12 renderer

/* Radiance cache (pt_sharc): never in photo mode - the cache is biased, and that mode
   is the reference - and only at exactly 2 bounces, the one setting the video menu
   offers it for. With 1 bounce it only adds bias; from 3 on, real bounces carry the
   light it approximates. Gates both the cache update and the shaders' use of it.

   Never without a world either (the player setup menu): the cache is a world-space
   voxel grid, and the menu model standing at the origin filled the voxels round it
   with the railgun's emission, then read it back on every bounce that landed in
   them - solid red blocks over the model with grid-straight edges. Being off for
   a frame also queues a clear, so none of that reaches the level afterwards. */
static bool sharc_active(const reference_mode_t *ref_mode)
{
	if (vkpt_refdef.fd && (vkpt_refdef.fd->rdflags & RDF_NOWORLDMODEL))
		return false;

	return cvar_pt_sharc->value != 0 && !ref_mode->enable_accumulation && ref_mode->num_bounce_rays == 2.f;
}

static int
get_accumulation_rendering_framenum(void)
{
	return max(128, cvar_pt_accumulation_rendering_framenum->integer);
}

static bool is_accumulation_rendering_active(void)
{
	// pt_dlss5_drugs pauses the game the way the pause key does, but it needs the
	// real-time DLSS path (and DLSS 5) running, not photo mode.
	if (DLSS5DrugsActive())
		return false;
	return cl_paused->integer == 2 && sv_paused->integer && cvar_pt_accumulation_rendering->integer > 0;
}

/* pt_accumulation_rendering 3: photo mode as a pure, unbiased path-traced reference.
   Modes 1 and 2 already drop SHaRC and ReSTIR GI (both gate on temporal_blend_factor)
   but kept ReSTIR DI, whose temporal reuse is biased (+1..3% measured on base2, more
   with initial visibility) and clamps W at pt_restir_max_w. Mode 3 also turns off
   ReSTIR DI and the froxel fog's ReSTIR, and forces the full-resolution fog march, so
   the only estimators left are plain RIS light sampling and the BRDF bounce rays. */
static bool is_pure_accumulation_active(void)
{
	return is_accumulation_rendering_active() && cvar_pt_accumulation_rendering->integer == 3;
}

/* PHOTO MODE BYPASSES DLSS.

   Accumulation rendering converges a static frame by averaging hundreds of
   independent samples, and it is the one mode where the path tracer's own
   output IS the final image - there is nothing for DLSS to reconstruct. Worse,
   both DLSS modes actively damage it:

     - Ray Reconstruction is a denoiser. Run over an already-converged frame it
       removes detail it mistakes for residual noise, so the image stops getting
       sharper long before the sample count says it should.
     - Super Resolution is temporal, and it is being lied to about the jitter.
       primary_rays.rgen takes its photo-mode branch (temporal_blend_factor > 0)
       and offsets each ray by a RANDOM sub-pixel amount, ignoring
       global_ubo.sub_pixel_jitter - which is exactly the value that gets handed
       to NGX as the jitter offset. DLSS therefore resolves against a sample
       pattern that has nothing to do with where the rays actually went.

   Both are easy to miss in motion and obvious the moment you sit still and
   watch the image converge, which is the entire point of the mode.

   Skipping DLSS costs no resolution here: drs_process() already forces the
   render scale to at least 100% while accumulation is active, so
   VKPT_IMG_TAA_OUTPUT is at the unscaled extent and the substitute blit below
   is a 1:1 copy rather than an upscale. (It is written as a blit, not a copy,
   so it still does the right thing if drs_enable pins the scale under 100.)

   pt_accumulation_bypass_dlss 0 restores the old behaviour for comparison. */
static bool accumulation_bypasses_dlss(void)
{
	if (!is_accumulation_rendering_active())
		return false;

	if (!cvar_pt_accumulation_bypass_dlss || cvar_pt_accumulation_bypass_dlss->integer == 0)
		return false;

	return DLSSEnabled() ? true : false;
}

bool vkpt_fg_bypassed(void)
{
	return accumulation_bypasses_dlss();
}

/* The stand-in for DLSSApply() while photo mode is bypassing it: put the
   accumulated frame where the rest of the DLSS arm expects to find it.

   VKPT_IMG_TAA_OUTPUT holds the linear accumulated colour that
   asvgf_taau.comp's temporal_blend_factor branch just wrote, at
   extent_taa_output; VKPT_IMG_DLSS_OUTPUT is at extent_unscaled and is what
   bloom, tone mapping, frame generation and the final blit all read. While
   accumulation is active drs_process() has already pinned the render scale at
   100% or above, so the two extents match and this is a plain copy - the blit
   form only matters if drs_enable holds the scale below that.

   vkpt_taa() emits no barrier on TAA_OUTPUT of its own (DLSSApply does its own
   BARRIER_COMPUTE on the way in), so the compute-write -> transfer-read barrier
   here is load-bearing, not decoration. */
static void
vkpt_blit_accumulated_to_dlss_output(VkCommandBuffer cmd_buf)
{
	VkImageSubresourceRange subresource_range = {
		.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
		.baseMipLevel   = 0,
		.levelCount     = 1,
		.baseArrayLayer = 0,
		.layerCount     = 1
	};

	IMAGE_BARRIER(cmd_buf,
		.image            = qvk.images[VKPT_IMG_TAA_OUTPUT],
		.subresourceRange = subresource_range,
		.srcAccessMask    = VK_ACCESS_SHADER_WRITE_BIT,
		.dstAccessMask    = VK_ACCESS_TRANSFER_READ_BIT,
		.oldLayout        = VK_IMAGE_LAYOUT_GENERAL,
		.newLayout        = VK_IMAGE_LAYOUT_GENERAL);

	IMAGE_BARRIER(cmd_buf,
		.image            = qvk.images[VKPT_IMG_DLSS_OUTPUT],
		.subresourceRange = subresource_range,
		.srcAccessMask    = 0,
		.dstAccessMask    = VK_ACCESS_TRANSFER_WRITE_BIT,
		.oldLayout        = VK_IMAGE_LAYOUT_GENERAL,
		.newLayout        = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

	VkImageSubresourceLayers subresource = {
		.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
		.mipLevel       = 0,
		.baseArrayLayer = 0,
		.layerCount     = 1
	};

	VkImageBlit blit_region = {
		.srcSubresource = subresource,
		.srcOffsets[0] = { .x = 0, .y = 0, .z = 0 },
		.srcOffsets[1] = {
			.x = (int32_t)qvk.extent_taa_output.width,
			.y = (int32_t)qvk.extent_taa_output.height,
			.z = 1
		},
		.dstSubresource = subresource,
		.dstOffsets[0] = { .x = 0, .y = 0, .z = 0 },
		.dstOffsets[1] = {
			.x = (int32_t)qvk.extent_unscaled.width,
			.y = (int32_t)qvk.extent_unscaled.height,
			.z = 1
		},
	};

	vkCmdBlitImage(cmd_buf,
		qvk.images[VKPT_IMG_TAA_OUTPUT], VK_IMAGE_LAYOUT_GENERAL,
		qvk.images[VKPT_IMG_DLSS_OUTPUT], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		1, &blit_region, VK_FILTER_LINEAR);

	IMAGE_BARRIER(cmd_buf,
		.image            = qvk.images[VKPT_IMG_DLSS_OUTPUT],
		.subresourceRange = subresource_range,
		.srcAccessMask    = VK_ACCESS_TRANSFER_WRITE_BIT,
		.dstAccessMask    = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
		.oldLayout        = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		.newLayout        = VK_IMAGE_LAYOUT_GENERAL);
}

static void draw_shadowed_string(int x, int y, int flags, size_t maxlen, const char* s)
{
	R_SetColor(0xff000000u);
	SCR_DrawStringEx(x + 1, y + 1, flags, maxlen, s, SCR_GetFont());
	R_SetColor(~0u);
	SCR_DrawStringEx(x, y, flags, maxlen, s, SCR_GetFont());
}

/*
=================
update_photo_mode_aperture

Photo mode opens at its sharpest, not at the gameplay aperture.

pt_aperture defaults to 2.0 world units, and at photo mode's converged quality
that is a heavy, obvious defocus - while the first thing usually wanted out of
photo mode is a clean, sharp frame. Getting one meant holding Shift and rolling
the wheel down some thirty clicks EVERY time the mode was entered, because the
adjust in R_InterceptKey_RTX is multiplicative: 10% a click, 1% with Ctrl.

So entering photo mode snaps the aperture to pt_photo_aperture, and leaving it
puts back whatever the game was using. The wheel still works from there - this
sets the starting point, not a limit.

RESTORING IS NOT POINTLESS, even though the value is overwritten again on the
next entry. Under the default pt_dof 1 the aperture only exists inside photo
mode at all (see the enable_dof switch in prepare_ubo) so there is nothing to
disturb - but pt_dof 2 and 3 use it while the game is being PLAYED, and
silently leaving a pinhole camera behind would change how the game looks
afterwards.

pt_photo_aperture below zero turns the whole thing off. Zero is allowed and
gives a true pinhole; the wheel's own floor of 0.01 lifts it off zero again on
the first click up, so it is not a trap.
=================
*/
static void update_photo_mode_aperture(bool active)
{
	// < 0 means photo mode has not taken the aperture over, so there is
	// nothing to hand back. Keyed on this rather than on (active) alone so
	// that switching pt_photo_aperture off mid-session cannot restore a
	// value that was never saved.
	static float saved_aperture = -1.f;
	static bool was_active = false;

	if (active == was_active)
		return;

	was_active = active;

	if (active) {
		if (cvar_pt_photo_aperture->value < 0.f)
			return;

		saved_aperture = cvar_pt_aperture->value;
		Cvar_SetByVar(cvar_pt_aperture, va("%f", cvar_pt_photo_aperture->value), FROM_CODE);
	} else if (saved_aperture >= 0.f) {
		Cvar_SetByVar(cvar_pt_aperture, va("%f", saved_aperture), FROM_CODE);
		saved_aperture = -1.f;
	}
}

/*
=================
draw_accumulation_stats

pt_accumulation_stats 1: a panel in the top left corner while photo mode
accumulates, showing how many frames have gone into the image, how long it
has been running, and how long it took to reach the target. Unlike the
progress text it never fades, in either pt_accumulation_rendering mode, so it
has to be switched off before the screenshot.

(frames) is the count past the warm-up frames, so it starts at 0 and matches
the frames the blend has actually taken. num_accumulated_frames resets
whenever the image restarts (view moved, a setting changed), and the clock
restarts with it.
=================
*/
// 1234567 -> "1.23 M", as cpu_bench writes its rates
static void format_big_count(double n, char *buf, size_t size)
{
	if (n >= 1e9)
		Q_snprintf(buf, size, "%.2f G", n * 1e-9);
	else if (n >= 1e6)
		Q_snprintf(buf, size, "%.2f M", n * 1e-6);
	else if (n >= 1e3)
		Q_snprintf(buf, size, "%.1f k", n * 1e-3);
	else
		Q_snprintf(buf, size, "%.0f", n);
}

static void draw_accumulation_stats(int frames, int target)
{
	static unsigned start_ms;
	static unsigned target_reached_ms;
	static int last_frames = -1;
	const unsigned now = Sys_Milliseconds();

	frames = max(0, frames);

	// a restart - or the very first frame - resets the clock, and the rays
	if (frames < last_frames || last_frames < 0 || num_accumulated_frames <= 1) {
		start_ms = now;
		target_reached_ms = 0;
		ray_count_total = 0;
	}
	last_frames = frames;

	if (!target_reached_ms && frames >= target)
		target_reached_ms = now;

	// not over the texture editor's panel (mat_author.c); the clock and the
	// ray count go on, so the numbers are right when it closes
	if (!cvar_pt_accumulation_stats->integer || MAT_AuthorActive())
		return;

	const float elapsed = (now - start_ms) * 0.001f;
	char text[MAX_QPATH];
	int x = 5, y = 5;

	R_SetScale(0.5f);
	R_SetAlphaScale(1.f);

	draw_shadowed_string(x, y, UI_LEFT, MAX_QPATH, "Accumulation");
	y += 10;

	Q_snprintf(text, sizeof(text), "Frames:  %d / %d (%d%%)", frames, target,
	           (int)(min(1.f, frames / (float)target) * 100.f));
	draw_shadowed_string(x, y, UI_LEFT, MAX_QPATH, text);
	y += 10;

	Q_snprintf(text, sizeof(text), "Elapsed: %d:%04.1f", (int)(elapsed / 60.f), fmodf(elapsed, 60.f));
	draw_shadowed_string(x, y, UI_LEFT, MAX_QPATH, text);
	y += 10;

	Q_snprintf(text, sizeof(text), "Rate:    %.1f frames/s", elapsed > 0.f ? frames / elapsed : 0.f);
	draw_shadowed_string(x, y, UI_LEFT, MAX_QPATH, text);
	y += 10;

	/* (Matt, 2026-12-04: "rays per sec, samples per sec and total rays and
	   total samples", as cpu_bench shows.) A sample is one pixel's path - a
	   frame is one a pixel - so samples are frames x the render size; rays are
	   the path tracer's own count (RAY COUNT), from the clock's start. */
	{
		const double samples = (double)frames * qvk.extent_render.width * qvk.extent_render.height;
		const double rays = (double)ray_count_total;
		const double secs = max(elapsed, 1e-3f);
		char total[32], rate[32];

		format_big_count(samples, total, sizeof(total));
		format_big_count(samples / secs, rate, sizeof(rate));
		Q_snprintf(text, sizeof(text), "Samples: %s  (%s/s)", total, rate);
		draw_shadowed_string(x, y, UI_LEFT, MAX_QPATH, text);
		y += 10;

		format_big_count(rays, total, sizeof(total));
		format_big_count(rays / secs, rate, sizeof(rate));
		Q_snprintf(text, sizeof(text), "Rays:    %s  (%s/s)", total, rate);
		draw_shadowed_string(x, y, UI_LEFT, MAX_QPATH, text);
		y += 10;
	}

	if (target_reached_ms) {
		const float t = (target_reached_ms - start_ms) * 0.001f;
		Q_snprintf(text, sizeof(text), "Target reached in %d:%04.1f", (int)(t / 60.f), fmodf(t, 60.f));
	} else if (frames > 0) {
		const float remaining = (target - frames) * (elapsed / frames);
		Q_snprintf(text, sizeof(text), "Remaining: ~%d:%04.1f", (int)(remaining / 60.f), fmodf(remaining, 60.f));
	} else {
		Q_strlcpy(text, "Warming up...", sizeof(text));
	}
	draw_shadowed_string(x, y, UI_LEFT, MAX_QPATH, text);

	R_SetScale(1.f);
}

static void
evaluate_reference_mode(reference_mode_t* ref_mode)
{
	const bool photo_mode = is_accumulation_rendering_active();

	// before the branch below, so the very first accumulated frame is already
	// using the photo mode aperture rather than converging the old one. Keyed on
	// photo mode itself, so a menu frame in between does not hand it back.
	update_photo_mode_aperture(photo_mode);

	/* Photo mode accumulates the WORLD view. The player setup menu's no-world
	   frame, opened from photo mode, used to be accumulated too: its model is
	   animated, so that averaged it into a smear, and the photo then carried on
	   accumulating over whatever the menu had left behind. The menu renders as
	   it does in play, and the photo starts over when the menu closes. */
	const bool accumulating = photo_mode
		&& !(vkpt_refdef.fd && (vkpt_refdef.fd->rdflags & RDF_NOWORLDMODEL));

	if (accumulating)
	{
		num_accumulated_frames++;

		const int num_warmup_frames = 5;
		int num_frames_to_accumulate = get_accumulation_rendering_framenum();
		// mat author lights a fraction of the pixels a frame (MAT_AuthorSparseRate):
		// that many more frames to the same samples a pixel, so 100% is the same photo
		const float author_rate = MAT_AuthorSparseRate();
		if (author_rate > 0.f)
			num_frames_to_accumulate = (int)ceilf((float)num_frames_to_accumulate / author_rate);

		ref_mode->enable_accumulation = true;
		ref_mode->enable_denoiser = false;
		ref_mode->rr_denoiser = false;
		// The reference gets at least two bounces, and as many as gameplay uses -
		// but none when they are set to none (Matt, 2026-11-28: "I am seeing
		// bounced light when I set pt_num_bounce_rays to 0"): 0 lights a photo
		// with direct light only, as it does the game.
		ref_mode->num_bounce_rays = cvar_pt_num_bounce_rays->value == 0.f ? 0
			: max(2, min(8, round(cvar_pt_num_bounce_rays->value)));
		/* pt_accumulation_keep_averaging (default 1): a plain average of every frame
		   since the photo started, so the image keeps settling for as long as it is
		   left. pt_accumulation_rendering_framenum is then only when the progress text
		   reads 100%. 0 = the old (stock) rule: past framenum each new frame weighs
		   1/framenum, a rolling window, so anything rarer than about once per
		   framenum frames per pixel stays as specks for good - Matt, 2026-11-17:
		   glass "never converges" in photo mode (mgu3m3 monitors, q3dm0 bulbs). */
		int blend_frames = max(1, num_accumulated_frames - num_warmup_frames);
		if (!cvar_pt_accumulation_keep_averaging->integer)
			blend_frames = min(blend_frames, num_frames_to_accumulate);
		ref_mode->temporal_blend_factor = 1.f / (float)blend_frames;
		ref_mode->reflect_refract = max(4, cvar_pt_reflect_refract->integer);

		switch (cvar_pt_accumulation_rendering->integer)
		{
		case 1:
		case 3: {
			char text[MAX_QPATH];
			float percentage = powf(max(0.f, (num_accumulated_frames - num_warmup_frames) / (float)num_frames_to_accumulate), 0.5f);
			Q_snprintf(text, sizeof(text), "%s: accumulating samples... %d%%",
				cvar_pt_accumulation_rendering->integer == 3 ? "Photo mode (pure path tracing)" : "Photo mode",
				(int)(min(1.f, percentage) * 100.f));

			int frames_after_accumulation_finished = num_accumulated_frames - num_warmup_frames - num_frames_to_accumulate;
			float hud_alpha = max(0.f, min(1.f, (50 - frames_after_accumulation_finished) * 0.02f)); // fade out for 50 frames after accumulation finishes

			int x = r_config.width / 4;
			int y = 30;
			R_SetScale(0.5f);
			R_SetAlphaScale(hud_alpha);
			draw_shadowed_string(x, y, UI_CENTER, MAX_QPATH, text);

			if (cvar_pt_dof->integer)
			{
				x = 5;
				y = r_config.height / 2 - 55;
				Q_snprintf(text, sizeof(text), "Focal Distance: %.1f", cvar_pt_focus->value);
				draw_shadowed_string(x, y, UI_LEFT, MAX_QPATH, text);

				y += 10;
				Q_snprintf(text, sizeof(text), "Aperture: %.2f", cvar_pt_aperture->value);
				draw_shadowed_string(x, y, UI_LEFT, MAX_QPATH, text);

				y += 10;
				draw_shadowed_string(x, y, UI_LEFT, MAX_QPATH, "Use Mouse Wheel, Shift, Ctrl to adjust");
			}

			R_SetAlphaScale(1.f);

			SCR_SetHudAlpha(hud_alpha);
			break;
		}
		case 2:
			SCR_SetHudAlpha(0.f);
			break;
		}

		draw_accumulation_stats(num_accumulated_frames - num_warmup_frames, num_frames_to_accumulate);
	}
	else
	{
		num_accumulated_frames = 0;

		ref_mode->enable_accumulation = false;
		ref_mode->enable_denoiser = !!cvar_flt_enable->integer;

		// DLSS Ray Reconstruction replaces the denoiser - it must be fed the raw noisy
		// path-traced signal. Running A-SVGF first violates RR's core assumption of
		// independent samples (RR guide 3.5: "RR assumes independent samples") because
		// A-SVGF accumulates temporally, and stacking two denoisers destroys the noise
		// statistics RR was trained on.
		//
		// enable_denoiser == false is the engine's existing, self-consistent "no Q2RTX
		// denoiser" configuration: it makes get_is_gradient() stop reading A-SVGF's
		// gradient image, and keeps specular demodulation paired up between
		// direct_lighting.rgen and compositing.comp.
		ref_mode->rr_denoiser = DLSSBypassDenoiser() ? true : false;
		if (ref_mode->rr_denoiser)
			ref_mode->enable_denoiser = false;
		if (cvar_pt_num_bounce_rays->value == 0.5f)
			ref_mode->num_bounce_rays = 0.5f;
		else
			ref_mode->num_bounce_rays = max(0, min(8, round(cvar_pt_num_bounce_rays->value))); // up to 8 - see pt_num_bounce_rays
		ref_mode->temporal_blend_factor = 0.f;
		ref_mode->reflect_refract = max(0, cvar_pt_reflect_refract->integer);
	}

	ref_mode->reflect_refract = min(10, ref_mode->reflect_refract);
}

static void
evaluate_taa_settings(const reference_mode_t* ref_mode)
{
	qvk.effective_aa_mode = AA_MODE_OFF;
	qvk.extent_taa_output = qvk.extent_render;

	if (!ref_mode->enable_denoiser)
		return;

	int flt_taa = cvar_flt_taa->integer;
	qboolean dlssEnabled = DLSSEnabled();

	if (dlssEnabled) {
		// DLSS resolves temporally itself. Under Ray Reconstruction the player may put
		// TAA back underneath it (turning RR on sets flt_taa 0 - DLSS.c's
		// DlssRayReconstructionSelected): at render resolution, as DLSS upscales.
		// Super Resolution alone keeps it off, as before.
		if (!DLSSRayReconstructionActive())
			flt_taa = AA_MODE_OFF;
		else if (flt_taa == AA_MODE_UPSCALE)
			flt_taa = AA_MODE_TAA;
	}

	if (flt_taa == AA_MODE_TAA)
	{
		qvk.effective_aa_mode = AA_MODE_TAA;
	}
	else if (flt_taa == AA_MODE_UPSCALE) // TAAU
	{
		if (qvk.extent_render.width > qvk.extent_unscaled.width || qvk.extent_render.height > qvk.extent_unscaled.height)
		{
			qvk.effective_aa_mode = AA_MODE_TAA;
		}
		else
		{
			qvk.effective_aa_mode = AA_MODE_UPSCALE;
			qvk.extent_taa_output = qvk.extent_unscaled;
		}
	}
}

static void
prepare_sky_matrix(float time, vec3_t sky_matrix[3])
{
	if (sky_rotation != 0.f)
	{
		SetupRotationMatrix(sky_matrix, sky_axis, (sky_autorotate ? time : 1.f) * sky_rotation);
	}
	else
	{
		VectorSet(sky_matrix[0], 1.f, 0.f, 0.f);
		VectorSet(sky_matrix[1], 0.f, 1.f, 0.f);
		VectorSet(sky_matrix[2], 0.f, 0.f, 1.f);
	}
}

static void
prepare_camera(const vec3_t position, const vec3_t direction, mat4_t data)
{
	vec3_t forward, right, up;
	VectorCopy(direction, forward);
	VectorNormalize(forward);

	if (fabsf(forward[2]) < 0.99f)
		VectorSet(up, 0.f, 0.f, 1.f);
	else
		VectorSet(up, 0.f, 1.f, 0.f);

	CrossProduct(forward, up, right);
	CrossProduct(right, forward, up);
	VectorNormalize(up);
	VectorNormalize(right);

	float aspect = 1.75f;
	float tan_half_fov_x = 1.f;
	float tan_half_fov_y = tan_half_fov_x / aspect;

	VectorCopy(position, data + 0);
	VectorCopy(forward, data + 4);
	VectorMA(data + 4, -tan_half_fov_x, right, data + 4);
	VectorMA(data + 4, tan_half_fov_y, up, data + 4);
	VectorScale(right, 2.f * tan_half_fov_x, data + 8);
	VectorScale(up, -2.f * tan_half_fov_y, data + 12);
}

/* SPARSE RENDERING (pt_sparse, global_ubo.h): the fraction of the pixels this frame
   lights, or 0 for all of them - what the shaders read as pt_sparse, decided after the
   rest of the UBO. Both renderers run this (vkpt_prepare_frame). When the cvar is on
   the console hears what it settled on whenever that changes: the rate, or why not. */
static float
sparse_rendering_rate(const reference_mode_t *ref_mode, const QVKUniformBuffer_t *ubo)
{
	static float last_rate = -1.f; // printed (dynamic resolution moves the automatic one)
	static const char *last_reason = NULL;

	const float setting = cvar_pt_sparse->value;
	const uint32_t width = qvk.extent_render.width, height = qvk.extent_render.height;
	const char *reason = NULL;
	float rate = 0.f;
	// mat author's photo mode: its own rate, the accumulation filling in what a frame
	// skips (MAT_AuthorSparseRate) - whatever pt_sparse says
	const float author = ref_mode->enable_accumulation ? MAT_AuthorSparseRate() : 0.f;

	if (author > 0.f)
		rate = author;
	else if (setting <= 0.f)
		reason = "";
	// DLSS-RR fills the pixels it skips in. A-SVGF on top of it (pt_dlss_bypass_denoiser
	// 0) would take them for noise, and photo mode accumulates every pixel.
	else if (!ref_mode->rr_denoiser || ref_mode->enable_denoiser || ref_mode->enable_accumulation)
		reason = "needs DLSS Ray Reconstruction with pt_dlss_bypass_denoiser 1, and not in photo mode";
	// ReSTIR GI is allowed (Remix turns sparse rendering off under it): a skipped pixel
	// carries its GI reservoir forward and lights nothing - see sparse_inactive_pixel in
	// direct_lighting.rgen and RESTIR_GI_CAND_SPARSE in restir_gi.h
	// the radiance cache's debug views show the cache itself
	else if (ubo->pt_sharc >= 3.f)
		reason = "off in the pt_sharc debug views";
	else if (setting >= 1.f)
	{
		// Remix's automatic rate at its default quality (rtx.sparseRendering): tuned at
		// 2227x1238, 4K with DLSS Auto, and scaled by pixel count to the 0.69
		const float pixels = max(1.f, (float)width * (float)height);
		rate = 0.357f * powf(2227.f * 1238.f / pixels, 0.69f);
		if (rate > 0.75f)
		{
			rate = 0.f;
			reason = "off - the render resolution is too low to gain from it";
		}
	}
	else
		rate = setting;

	if (rate > 0.f)
		rate = max(rate, 1.f / 16.f);
	if (rate >= 1.f)
		rate = 0.f;

	// (the tool's rate is often pt_sparse's own 0.5: going in or out still says so)
	static bool last_author = false;
	if (reason != last_reason || fabsf(rate - last_rate) >= 0.02f || (author > 0.f) != last_author)
	{
		last_author = author > 0.f;
		if (author > 0.f)
			Com_Printf("mat author: photo mode lights %.0f%% of the pixels a frame (%ux%u, mat_author_sparse)\n",
				rate * 100.f, width, height);
		else if (setting > 0.f && rate > 0.f)
			Com_Printf("pt_sparse: lighting %.0f%% of the pixels a frame (%ux%u)\n", rate * 100.f, width, height);
		else if (reason && reason[0])
			Com_Printf("pt_sparse: %s\n", reason);
		last_rate = rate;
		last_reason = reason;
	}
	return rate;
}

/*
A Bot Match is on screen (for tm_exposure_speed_bots): a local game the Bot
Match menu started (bot_match 1 - Start Server's games are 2, even with bots
in them, and the campaign's 0). Against people everyone's eye is equally
slow, so only here does it matter.
*/
static bool R_BotMatchView(void)
{
	static cvar_t *bot_match;

	if (cls.state != ca_active || !sv_running->integer)
		return false;
	if (!bot_match)
		bot_match = Cvar_FindVar("bot_match");
	return bot_match && bot_match->integer == 1;
}

static void
prepare_ubo(refdef_t *fd, mleaf_t* viewleaf, const reference_mode_t* ref_mode, const vec3_t sky_matrix[3], bool render_world, int waterLevel)
{
	const bsp_mesh_t* wm = &vkpt_refdef.bsp_mesh_world;

	float P[16];
	float V[16];

	QVKUniformBuffer_t *ubo = &vkpt_refdef.uniform_buffer;
	memcpy(ubo->V_prev, ubo->V, sizeof(float) * 16);
	memcpy(ubo->P_prev, ubo->P, sizeof(float) * 16);
	memcpy(ubo->invP_prev, ubo->invP, sizeof(float) * 16);
	ubo->cylindrical_hfov_prev = ubo->cylindrical_hfov;
	ubo->projection_fov_scale_prev[0] = ubo->projection_fov_scale[0];
	ubo->projection_fov_scale_prev[1] = ubo->projection_fov_scale[1];
	ubo->prev_taa_output_width = ubo->taa_output_width;
	ubo->prev_taa_output_height = ubo->taa_output_height;

	{
		float raw_proj[16];
		create_projection_matrix(raw_proj, vkpt_refdef.z_near, vkpt_refdef.z_far, fd->fov_x, fd->fov_y);

		// In some cases (ex.: player setup), 'fd' will describe a viewport that is not full screen.
		// Simulate that with a projection matrix adjustment to avoid modifying the rendering code.

		float viewport_proj[16] = {
			[0] = (float)fd->width / (float)qvk.extent_unscaled.width,
			[12] = (float)(fd->x * 2 + fd->width - (int)qvk.extent_unscaled.width) / (float)qvk.extent_unscaled.width,
			[5] = (float)fd->height / (float)qvk.extent_unscaled.height,
			[13] = -(float)(fd->y * 2 + fd->height - (int)qvk.extent_unscaled.height) / (float)qvk.extent_unscaled.height,
			[10] = 1.f,
			[15] = 1.f
		};

		mult_matrix_matrix(P, viewport_proj, raw_proj);
	}
	create_view_matrix(V, fd);
	memcpy(ubo->V, V, sizeof(float) * 16);
	memcpy(ubo->P, P, sizeof(float) * 16);
	inverse(V, *ubo->invV);
	inverse(P, *ubo->invP);

	/* CAMERA PROJECTION. Every mode except PROJECTION_RECTILINEAR bypasses the
	   projection matrix built above and warps the view direction in closed form
	   instead - see projection.glsl. What the shader needs from here is the scale
	   that maps the screen edge to the edge of that projection's plane, which is a
	   handful of transcendentals per frame and so is computed here rather than once
	   per pixel. The horizontal scale is the vertical one times the UNSCALED aspect,
	   because the projection is a property of the output image, not of whatever
	   internal resolution DLSS or the resolution scaler happens to be rendering at.

	   The player setup view stays rectilinear: it is a viewport-adjusted
	   sub-rectangle of the screen, which the curved modes have no notion of. */
	int projection = render_world ? cvar_pt_projection->integer : PROJECTION_RECTILINEAR;

	const float vfov = fd->fov_y * (float)M_PI / 180.f;
	const float unscaled_aspect = (float)qvk.extent_unscaled.width / (float)qvk.extent_unscaled.height;
	float fov_scale[2] = { 0.f, 0.f };
	float cylindrical_hfov = 0.f;

	switch (projection)
	{
	case PROJECTION_RECTILINEAR:
	default:
		/* P and invP carry the whole projection; nothing else is needed. */
		break;

	case PROJECTION_PANINI:
		fov_scale[1] = tanf(vfov * 0.5f);
		fov_scale[0] = fov_scale[1] * unscaled_aspect;
		break;

	case PROJECTION_STEREOGRAPHIC:
		fov_scale[1] = tanf(vfov * 0.5f * STEREOGRAPHIC_ANGLE);
		fov_scale[0] = fov_scale[1] * unscaled_aspect;
		break;

	case PROJECTION_CYLINDRICAL:
		/* The odd one out: it keeps the matrix for its VERTICAL scale (P[1][1] in
		   cylindrical_forward) and wants a horizontal field ANGLE rather than a plane
		   half-extent, so it does not use fov_scale at all. */
		{
			float rad_per_pixel = atanf(tanf(vfov * 0.5f) / ((float)qvk.extent_unscaled.height * 0.5f));
			cylindrical_hfov = rad_per_pixel * (float)qvk.extent_unscaled.width;
		}
		break;

	case PROJECTION_EQUIRECTANGULAR:
		fov_scale[1] = vfov * 0.5f;
		fov_scale[0] = fov_scale[1] * unscaled_aspect;
		break;

	case PROJECTION_MERCATOR:
		fov_scale[1] = logf(tanf((float)M_PI * 0.25f + vfov * 0.25f));
		fov_scale[0] = fov_scale[1] * unscaled_aspect;
		break;
	}

	ubo->pt_projection = projection;
	ubo->cylindrical_hfov = cylindrical_hfov;
	ubo->projection_fov_scale[0] = fov_scale[0];
	ubo->projection_fov_scale[1] = fov_scale[1];
	
	ubo->current_frame_idx = qvk.frame_counter;
	ubo->width = qvk.extent_render.width;
	ubo->height = qvk.extent_render.height;
	ubo->prev_width = qvk.extent_render_prev.width;
	ubo->prev_height = qvk.extent_render_prev.height;
	ubo->inv_width = 1.0f / (float)qvk.extent_render.width;
	ubo->inv_height = 1.0f / (float)qvk.extent_render.height;
	ubo->unscaled_width = qvk.extent_unscaled.width;
	ubo->unscaled_height = qvk.extent_unscaled.height;
	ubo->taa_image_width = qvk.extent_taa_images.width;
	ubo->taa_image_height = qvk.extent_taa_images.height;
	ubo->taa_output_width = qvk.extent_taa_output.width;
	ubo->taa_output_height = qvk.extent_taa_output.height;
	ubo->current_gpu_slice_width = qvk.gpu_slice_width;
	ubo->prev_gpu_slice_width = qvk.gpu_slice_width_prev;
	ubo->screen_image_width = qvk.extent_screen_images.width;
	ubo->screen_image_height = qvk.extent_screen_images.height;
	ubo->water_normal_texture = water_normal_texture ? (int)(water_normal_texture - r_images) : 0;
	ubo->pt_swap_checkerboard = 0;

	// Field layout. See the comment on pt_fullres_fields in global_ubo.h.
	if (pt_field_offset_prev == 0)
		pt_field_offset_prev = vkpt_pt_field_width();   // first frame - no history yet

	// Not half-res in photo mode (Matt, 2026-11-17: "photo mode should never have
	// denoising or TAA"): a row a frame skips is filled from the row beside it, and
	// accumulated that is a two-row vertical blur over every glass and water pixel
	// of the reference. Both layers are traced on every row; the images are the
	// same size either way (PT_FIELD_ROW_TRACED is the only reader).
	ubo->pt_fullres_fields = DLSSSplitFieldsEnabled()
		? ((DLSSFieldHalfRes() && !ref_mode->enable_accumulation) ? PT_FIELDS_HALFRES : PT_FIELDS_FULLRES)
		: PT_FIELDS_CHECKERBOARD;
	ubo->pt_field_offset = (int)vkpt_pt_field_width();
	ubo->pt_prev_field_offset = (int)pt_field_offset_prev;
	pt_field_offset_prev = vkpt_pt_field_width();

	// flt_enable answers "is A-SVGF running". This answers "will anything denoise this
	// frame", which is what the path-selection and material heuristics actually want to
	// know - DLSS-RR is a denoiser even when A-SVGF is bypassed.
	ubo->pt_denoiser_present = (ref_mode->enable_denoiser || ref_mode->rr_denoiser) ? 1 : 0;

	qvk.extent_render_prev = qvk.extent_render;
	qvk.gpu_slice_width_prev = qvk.gpu_slice_width;

	/* What the camera itself is in. A Quake II leaf is all one thing, but a Quake III
	   leaf can be part water, part air, and its `contents` is only what its middle is
	   in: Team Arena's mpterra3 has leaves from 160 up to 1408 with the water's top at
	   816, middle 784, so both bases above the lake drew the underwater warp and
	   extinction on dry land (Matt, 2026-12-23). There the point is tested against the
	   leaf's brushes, as the physics does. */
	int camera_cluster_contents = !viewleaf ? 0
		: viewleaf->pointtest ? CM_PointContents(fd->vieworg, bsp_world_model->nodes)
		: viewleaf->contents;

	if (camera_cluster_contents & CONTENTS_WATER)
		ubo->medium = MEDIUM_WATER;
	else if (camera_cluster_contents & CONTENTS_SLIME)
		ubo->medium = MEDIUM_SLIME;
	else if (camera_cluster_contents & CONTENTS_LAVA)
		ubo->medium = MEDIUM_LAVA;
	else
		ubo->medium = MEDIUM_NONE;

	/* THE GAME GETS THE LAST WORD, BUT ONLY WHERE THE WORLD HAD NO ANSWER.

	   waterLevel 3 means the EYE is submerged, which V_RenderView now takes from
	   RDF_UNDERWATER - the game's own gi.pointcontents test at the view origin.
	   It catches what the lookup above cannot: BSP_PointLeaf walks the WORLD tree,
	   so a pool that is a brush model - a func_water, or any liquid that moves -
	   leaves the view leaf reading empty while the player is up to their eyes in
	   it.

	   Guarded on MEDIUM_NONE, which the unguarded version was not. RDF_UNDERWATER
	   is set for slime and lava as well as water (p_view.c tests all three), so
	   forcing MEDIUM_WATER unconditionally would take a correct MEDIUM_SLIME off
	   the view leaf and tint a slime pit like clean water. This only fills the
	   gap; where the leaf knows which liquid it is, it keeps that. */
	if (waterLevel == 3 && ubo->medium == MEDIUM_NONE) {
		ubo->medium = MEDIUM_WATER;
	}

	ubo->time = fd->time;
	ubo->num_static_primitives = 0;
	if (wm->geom_opaque.prim_counts)      ubo->num_static_primitives += wm->geom_opaque.prim_counts[0];
	if (wm->geom_transparent.prim_counts) ubo->num_static_primitives += wm->geom_transparent.prim_counts[0];
	if (wm->geom_masked.prim_counts)      ubo->num_static_primitives += wm->geom_masked.prim_counts[0];
	// Without a world the light buffer holds only the frame's model lights, from
	// index 0 (see vkpt_light_buffer_upload_to_staging).
	ubo->num_static_lights = render_world ? vkpt_refdef.bsp_mesh_world.num_light_polys : 0;

	vkpt_fog_upload(ubo->fog_volumes);

	// The rerelease's per-map atmospheric fog. Unlike fog_volumes above (which
	// are hand-authored AABBs driven by the "fog" console command), this comes
	// off the map's own worldspawn keys and drives the density of the medium the
	// god-ray pass marches, so it scatters light instead of tinting pixels.
	{
		mapfog_params_t mf;
		bool got_mapfog = CL_GetMapFog(&mf);

		/* FOGMODE - print ONLY when the map fog's enable/mode CHANGES.

		   THIS IS THE PROBE THAT SHOULD HAVE EXISTED ON DAY ONE. The froxel
		   debug views localised the fade to getSkyVisibility not being CALLED
		   at all (view 17 drops toward path 0, rather than rising to path 3
		   "blocked"), and the only test that can stop it being called is
		   `fog_mode >= 3` inside fog_sky_inscatter. fog_mode has exactly two
		   writers, right here: mf.mode when CL_GetMapFog succeeds, and 0 when
		   it FAILS.

		   CL_GetMapFog fails on `!cl_mapfog.valid || !cl_fog || !cl_fog->integer`,
		   so any of those flipping mid-game takes the fog out of mode 3, sends
		   it down getClusterLightInscatter instead - which never calls
		   fog_sky_inscatter and is scaled by pt_fog_light_scale with a knee
		   rather than pt_fog_vol_scale - and ALSO sets fog_enable 0, which makes
		   getDensity return the bare world_box. A different, dimmer regime, on a
		   map whose fog is sky-driven. That is the fade.

		   Printed on CHANGE only, so it costs nothing and cannot perturb what it
		   measures - which matters here more than usual, because pt_fog_log 1
		   prints every frame and that alone slows the client enough to suppress
		   the fade entirely. Gated on pt_fog_log >= 1 so it rides along with the
		   quiet mode the harness already uses. */
		{
			static bool  fm_init = false;
			static bool  fm_got = false;
			static int   fm_mode = -1;
			static int   fm_clfog = -1;
			static int   fm_envt = -1;
			static int   fm_sunonly = -1;
			cvar_t *fm_cv = Cvar_Get("cl_fog", "1", 0);   // mapfog.c's default
			int fm_now = fm_cv ? fm_cv->integer : -1;
			int fm_m = got_mapfog ? mf.mode : 0;

			/* AND THE TWO INPUTS TO fog_sun_is_the_sky(), which is the EARLIER
			   exit and the one the picture now points at.

			       bool fog_sun_is_the_sky()
			       {
			           return global_ubo.pt_fog_sky_sun_only != 0
			               && global_ubo.environment_type == ENVIRONMENT_DYNAMIC;
			       }

			   When it is true, fog_sky_inscatter returns vec3(0) at its very
			   first statement - BEFORE getSkyVisibility is ever called. That is
			   exactly what debug view 17 shows happening: the sky path drops
			   toward 0 ("never called") rather than rising to 3 ("ray blocked"),
			   so the ray is not coming back wrong, it is not being traced.

			   environment_type is written in physical_sky.c from `!render_world`
			   and `light->use_physical_sky`, both of which should be constant
			   during play - so if this moves, that is the bug, and it is on the
			   CPU rather than anywhere in the GPU fog path. */
			int fm_env = (int)ubo->environment_type;
			int fm_sun = (int)ubo->pt_fog_sky_sun_only;

			if (!fm_init || fm_got != got_mapfog || fm_mode != fm_m
			    || fm_clfog != fm_now || fm_envt != fm_env || fm_sunonly != fm_sun) {
				if (fm_init && Cvar_Get("pt_fog_log", "0", 0)->integer)
					Com_Printf("FOGMODE frame=%d CL_GetMapFog=%d mode=%d cl_fog=%d "
					           "env_type=%d sun_only=%d (was %d/%d/%d/%d/%d)\n",
					           (int)qvk.frame_counter, (int)got_mapfog, fm_m, fm_now,
					           fm_env, fm_sun,
					           (int)fm_got, fm_mode, fm_clfog, fm_envt, fm_sunonly);
				fm_init = true;
				fm_got = got_mapfog;
				fm_mode = fm_m;
				fm_clfog = fm_now;
				fm_envt = fm_env;
				fm_sunonly = fm_sun;
			}
		}

		if (got_mapfog) {
			ubo->fog_enable     = 1;
			ubo->fog_density    = mf.density;
			ubo->fog_hf_density = mf.hf_density;
			ubo->fog_hf_falloff = mf.hf_falloff;
			ubo->fog_hf_start_z = mf.hf_start_z;
			ubo->fog_hf_end_z   = mf.hf_end_z;
			ubo->fog_color_r    = mf.color[0];
			ubo->fog_color_g    = mf.color[1];
			ubo->fog_color_b    = mf.color[2];
			ubo->fog_hf_start_r = mf.hf_start_color[0];
			ubo->fog_hf_start_g = mf.hf_start_color[1];
			ubo->fog_hf_start_b = mf.hf_start_color[2];
			ubo->fog_hf_end_r   = mf.hf_end_color[0];
			ubo->fog_hf_end_g   = mf.hf_end_color[1];
			ubo->fog_hf_end_b   = mf.hf_end_color[2];
			ubo->fog_hf_color_start_z = mf.hf_color_start_z;
			ubo->fog_hf_color_end_z   = mf.hf_color_end_z;
			ubo->fog_color_layers     = mf.color_layers;
			ubo->fog_mode       = mf.mode;
			ubo->fog_vol_density_ratio = 1.0f;   // retired; see FOG_LOCAL_DENSITY

			/* A MAP'S HAZE IS THE COLOUR OF ITS SKY. A map with no fog of its
			   own - every Quake III map (their fog brushes are volumes, fog.c),
			   most Quake II ones - got CL_GetMapFog's flat WHITE medium, and
			   white haze lit by q3dm1's nearly white q3map_sun (1 .77 .77,
			   intensity 80) washed its blood-red sky out to pink-white (Matt,
			   2026-11-16: "The fog should be red on this map to match the sky
			   color", then "I know I told you to put a regular white medium on
			   every level but maybe it should match the sky color"). The
			   medium's colour is the map's skybox average instead, its brightest
			   channel at 1: the hue, not the brightness, so a red sky makes red
			   haze at the same strength - as id did by hand, fog_color 0.91 0.61
			   0.27 for the unit1_ sky. tim_hell's clouds average 1 .10 .02. Only
			   under the map's own sky: getFogColorMap keeps the physical sky's
			   medium white whatever this says. pt_fog_sky_color 0 = the white
			   medium, for an A/B.
			   NOT ON DOOM 3 MAPS (Matt, 2026-11-30, a white ceiling strip with
			   a pink cloud round it: "inside the level the fog should be a
			   neutral white that mostly takes the color of the light"). Doom
			   3's sky cube is Mars, so every level's haze came out red and
			   white lamps lit it pink - indoors, where the sky is never seen.
			   White there: outdoors the haze still goes Mars-red, from the
			   sky's own light. pt_fog_sky_color 2 = the sky's colour on Doom 3
			   too (the old way), live. */
			static cvar_t *cvar_pt_fog_sky_color;
			if (!cvar_pt_fog_sky_color)
				cvar_pt_fog_sky_color = Cvar_Get("pt_fog_sky_color", "1", CVAR_ARCHIVE);
			const float sky_peak = max(avg_envmap_color[0], max(avg_envmap_color[1], avg_envmap_color[2]));
			const bool d3_map = vkpt_refdef.bsp_mesh_world_loaded && vkpt_refdef.bsp_mesh_world.d3;
			if (cvar_pt_fog_sky_color->integer && (!d3_map || cvar_pt_fog_sky_color->integer >= 2)
				&& mf.no_map_fog && sky_peak > 1e-3f) {
				ubo->fog_color_r = avg_envmap_color[0] / sky_peak;
				ubo->fog_color_g = avg_envmap_color[1] / sky_peak;
				ubo->fog_color_b = avg_envmap_color[2] / sky_peak;
			}
		} else {
			ubo->fog_enable = 0;
			ubo->fog_mode   = 0;
			ubo->fog_vol_density_ratio = 1.0f;
		}

		/* AND THE MAP'S FOG STOPS AT THE WATERLINE - see pt_fog_underwater.

		   Clearing fog_enable is the whole implementation, and it is not a trick:
		   it says "this map has no fog definition", which while the eye is under
		   water is exactly the truth we want the renderer to act on. Every
		   consequence is one a classic map already relies on every frame -
		   getDensity falls back to the flat world_box medium and getFogColor to
		   white, god_rays.comp drops its local lights and its fog extinction and
		   keeps the sun, and god_rays_filter.comp stops letting the froxel grid
		   replace that march and forces transmittance to 1.

		   So the shafts survive and the haze does not, which is the split that was
		   wanted: the objection to fog underwater is that it double-counts the
		   water's own extinction and tints the water with the map's AIR fog, and
		   none of that is true of a sunbeam.

		   Read from `medium`, which prepare_ubo set above from the view leaf plus
		   RDF_UNDERWATER - the same fact the warp and the screen blend use, so the
		   three cannot disagree about where the waterline is.

		   fog_mode goes with it. It is only ever read as `fog_enable != 0 &&
		   fog_mode >= N`, so it is redundant - but leaving a mode behind on a
		   disabled fog is the kind of half-state somebody reads later and believes. */
		if (ubo->medium != MEDIUM_NONE && cvar_pt_fog_underwater->value <= 0.f) {
			ubo->fog_enable = 0;
			ubo->fog_mode   = 0;
		}
		// fog_num_model_lights is NOT set here - num_model_lights is not built
		// until add_dlights() further down this frame. See there.
		//
		// The camera's own cluster. The fog march needs a light list per point
		// along the ray, and the per-pixel cluster texture only gives it the one
		// at the far END of the ray - which is why fog right in front of the
		// player was being lit by lights in a distant room. Near the camera this
		// is the correct list.
		ubo->fog_camera_cluster = viewleaf ? viewleaf->cluster : -1;
		/* TEMPORARY DIAGNOSTIC for the fog fade - pt_fog_log 1. Remove when done.
		   Prints the per-frame inputs that could flip the whole fog term, at full
		   precision, so a bimodal one shows up against the luminance series. */
		if (Cvar_Get("pt_fog_log", "0", 0)->integer)
		{
			/* V_prev must EQUAL V at a stationary camera - it is last frame's V,
			   copied at the top of this function. dP MUST BE EXACTLY ZERO TOO, and
			   the note that used to stand here - "P carries the DLSS sub-pixel
			   jitter, so dP is expected to be small but non-zero" - IS WRONG. P is
			   built from create_projection_matrix and the viewport adjustment and
			   nothing else; sub_pixel_jitter is applied PER RAY in
			   primary_rays.rgen and in asvgf_taau, and is never multiplied into
			   this matrix. So a non-zero dP at a fixed camera and viewport is a
			   fault, not the expected noise floor, and reading it as "small but
			   expected" would hide exactly the reprojection drift this diagnostic
			   exists to catch.

			   (Remix makes the same point from the other side: its volumetrics
			   reprojects with explicitly NON-JITTERED matrices, because it
			   accumulates and filters the volume itself and a jittered history
			   lookup is pure blur. Ours is already jitter-free - that lead is
			   dead, and this comment is what was keeping it alive.)

			   These two numbers are what world_to_prev_froxel_uvw reprojects
			   with, and either being non-zero at a stationary camera would
			   explain the froxel history being lost. */
			/* mat4 is `float[4][4]` (shader_structs.h), so ubo->V[k] is a ROW
			   POINTER - subtracting those gives a pointer difference, not a value
			   one. It compiles silently and prints a constant (32, the float
			   distance V->V_prev). Flatten to float* first. */
			const float *pV = (const float *)ubo->V, *pVp = (const float *)ubo->V_prev;
			const float *pP = (const float *)ubo->P, *pPp = (const float *)ubo->P_prev;
			float dV = 0.f, dP = 0.f;
			for (int k = 0; k < 16; k++)
			{
				dV = max(dV, fabsf(pV[k] - pVp[k]));
				dP = max(dP, fabsf(pP[k] - pPp[k]));
			}
			/* env/sunonly - THE TWO INPUTS TO fog_sun_is_the_sky().

			   fog_sky_inscatter() returns EXACTLY vec3(0) when both are set
			   (fog_medium.glsl:1038), which takes the whole sky term out of the
			   fog in one frame and leaves the scatter volume to drain through its
			   own history feedback - an instant source cut seen as a gradual fade.

			   Worth printing on THIS map in particular: xswamp is listed in
			   sky_procedural_maps, so it starts on the dynamic sky, but its own
			   cfg notes that the drop pod's target_sky re-issues CS_SKY* and puts
			   the map's skybox back. If environment_type is moving between
			   DYNAMIC and STATIC while the player stands still, that alone flips
			   the fog's sky term on and off, and no shader is misbehaving. */
			/* EVERY REMAINING FACTOR IN THE FOG'S SKY TERM.

			   sky_term = sky_radiance * FOG_SKY_SOLID_ANGLE * pt_fog_sky_scale
			              * sky_vis * FOG_ISOTROPIC_PHASE     (fog_medium.glsl:1061)

			   The grid-wide sum of sky_vis has been measured across a collapse
			   and moves by 0.31%, while the sky term itself goes to EXACTLY
			   zero - so the ray query is not what is failing and one of the
			   scalars below has to be going to zero with it. env=1
			   (ENVIRONMENT_STATIC) selects fog_sky_r/g/b as sky_radiance, and
			   those come from avg_envmap_color, which is recomputed every time
			   the sky is registered - and this map's drop pod re-issues CS_SKY*
			   through a target_sky. isolate is here because
			   pt_fog_isolate == 2 zeroes sky_term outright at :1076. */
			if (Cvar_Get("pt_fog_log", "0", 0)->integer == 1)
			Com_Printf("FOGENV env=%d sunonly=%.3f sky_rgb=%.6f %.6f %.6f "
			           "skyscale=%.4f envscale=%.4f isolate=%.1f fade=%.4f "
			           "volscale=%.6f ratio=%.6f\n",
				(int)ubo->environment_type, ubo->pt_fog_sky_sun_only,
				ubo->fog_sky_r, ubo->fog_sky_g, ubo->fog_sky_b,
				ubo->pt_fog_scale_skybox, ubo->pt_env_scale,
				ubo->pt_fog_isolate, ubo->fog_sky_fade,
				/* THE TWO FACTORS THE SKY TERM IS MULTIPLIED BY.

				       inscatter += vol_inscatter * pt_fog_vol_scale * 0.005
				                  * fog_vol_density_ratio;

				   dbg_sum_sky - the sum of luminance(vol_inscatter) taken
				   immediately before this line - is bit-identical on collapsed
				   and healthy frames (5681844 either way), while post
				   afterwards falls below 1e-8 everywhere. vol_inscatter is
				   therefore right and the multiplier is not, and both of its
				   factors are written here on the CPU rather than computed on
				   the GPU. fog_vol_density_ratio in particular is
				   cl_volumetric_fog_density / cl_fog_scale out of
				   CL_GetMapFog, and this map's cfg sets that cvar to the
				   mangled literal "2pt.0". */
				ubo->pt_fog_scale_sun, ubo->fog_vol_density_ratio);

			if (Cvar_Get("pt_fog_log", "0", 0)->integer == 1)
			Com_Printf("FOGLOG cluster=%d org=%.4f %.4f %.4f dV=%.8f dP=%.8f enable=%d mode=%d\n",
				ubo->fog_camera_cluster, fd->vieworg[0], fd->vieworg[1], fd->vieworg[2],
				dV, dP, ubo->fog_enable, ubo->fog_mode);

			/* EVERY FOG UBO SCALAR, REPORTED ONLY WHEN IT CHANGES.

			   The recorded claim that "every CPU-side fog input is identical on
			   both kinds of frame" was only ever checked for cluster, origin,
			   dV/dP, enable and mode. It never covered the fog COLOUR, the
			   height-fog band, fog_sky_fade, fog_sky_r/g/b, environment_type or
			   the scale cvars - and `result.rgb = inscatter * albedo * density`
			   plus the sky term's radiance are built entirely out of those.

			   Printing them all every frame buries the signal, so snapshot them
			   and print only what MOVED. A field that flips in long blocks will
			   name itself against the collapse flag. fog_frame_time is excluded:
			   it legitimately changes every frame. */
			{
				static float prev[40];
				static int   have_prev = 0;
				const struct { const char *name; float v; } cur[] = {
					{ "enable",        (float)ubo->fog_enable },
					{ "mode",          (float)ubo->fog_mode },
					{ "env_type",      (float)ubo->environment_type },
					{ "density",       ubo->fog_density },
					{ "hf_density",    ubo->fog_hf_density },
					{ "hf_falloff",    ubo->fog_hf_falloff },
					{ "hf_start_z",    ubo->fog_hf_start_z },
					{ "hf_end_z",      ubo->fog_hf_end_z },
					{ "color_r",       ubo->fog_color_r },
					{ "color_g",       ubo->fog_color_g },
					{ "color_b",       ubo->fog_color_b },
					{ "hf_start_r",    ubo->fog_hf_start_r },
					{ "hf_start_g",    ubo->fog_hf_start_g },
					{ "hf_start_b",    ubo->fog_hf_start_b },
					{ "hf_end_r",      ubo->fog_hf_end_r },
					{ "hf_end_g",      ubo->fog_hf_end_g },
					{ "hf_end_b",      ubo->fog_hf_end_b },
					{ "sky_fade",      ubo->fog_sky_fade },
					{ "sky_trace",     (float)ubo->fog_sky_trace },
					{ "sky_r",         ubo->fog_sky_r },
					{ "sky_g",         ubo->fog_sky_g },
					{ "sky_b",         ubo->fog_sky_b },
					{ "vol_ratio",     ubo->fog_vol_density_ratio },
					{ "num_model_lt",  (float)ubo->fog_num_model_lights },
					{ "cluster",       (float)ubo->fog_camera_cluster },
					{ "pt_sky_scale",  ubo->pt_fog_scale_skybox },
					{ "pt_sun_scale",  ubo->pt_fog_scale_sun },
					{ "pt_brightness", ubo->pt_fog_brightness },
					{ "god_intensity", ubo->god_rays_intensity },
					/* getDensity's OWN inputs - never logged before, and the
					   bisection now points straight at getDensity. world_box is
					   clamp(3 - 2*|(p - world_center) * world_half_size_inv|)
					   multiplied over three axes, so if ANY of these six moves
					   out of range the product is exactly zero and the fog
					   vanishes whole - which is the measured symptom. */
					{ "world_cx",      ubo->world_center[0] },
					{ "world_cy",      ubo->world_center[1] },
					{ "world_cz",      ubo->world_center[2] },
					{ "world_hsi_x",   ubo->world_half_size_inv[0] },
					{ "world_hsi_y",   ubo->world_half_size_inv[1] },
					{ "world_hsi_z",   ubo->world_half_size_inv[2] },
					{ "pt_density_max", ubo->pt_fog_density_max },
					/* invP IS WHAT PLACES EVERY FROXEL. froxel_to_world
					   unprojects the cell's NDC through global_ubo.invP, so if
					   this moves, every cell's world position moves - and the
					   bisection has just shown (stage 10) that pinning the cell
					   position makes the fog perfectly stable.

					   Logged as checksums rather than 32 fields. `sum` catches
					   any change; `absum` catches a sign flip that `sum` would
					   cancel. invV is included because froxel_to_world uses it
					   to reach world space. */
					{ "invP_sum",    ubo_mat_sum((const float *)ubo->invP, 0) },
					{ "invP_absum",  ubo_mat_sum((const float *)ubo->invP, 1) },
					{ "invV_sum",    ubo_mat_sum((const float *)ubo->invV, 0) },
					{ "invV_absum",  ubo_mat_sum((const float *)ubo->invV, 1) },
				};
				const int n = (int)(sizeof(cur) / sizeof(cur[0]));
				char line[1024];
				int len = 0;

				for (int k = 0; k < n; k++)
				{
					if (have_prev && prev[k] == cur[k].v)
						continue;
					len += Q_snprintf(line + len, sizeof(line) - len, " %s=%.6f",
						cur[k].name, cur[k].v);
					if (len >= (int)sizeof(line) - 64)
						break;
				}
				for (int k = 0; k < n; k++)
					prev[k] = cur[k].v;

				if (len > 0)
					Com_Printf("FOGDIFF%s\n", line);
				have_prev = 1;
			}
		}
		// fog_frame_time is NOT set here - prepare_ubo does not have the frame
		// delta. It is filled in by the caller, next to fog_num_model_lights.

		// Trace real sky visibility per march point instead of relying on the
		// per-cluster estimate below. The cluster masks cannot distinguish an open
		// canyon floor from a cave with a sight line out; a ray can. Set to 0 to
		// A/B against the old behaviour.
		ubo->fog_sky_trace = Cvar_Get("pt_fog_sky_trace", "1", CVAR_ARCHIVE)->integer;

		// Sky exposure, faded over time rather than switched.
		//
		// The fog samples one cluster - the camera's - for the whole ray, and
		// "does this cluster contain sky" is a hard boolean. Walking from under
		// a rock overhang into the open therefore made the sky fog appear in a
		// single frame, which reads as a glitch. Easing it converts that pop
		// into a short fade. It does NOT make the answer any more correct: the
		// real fix is per-march-point sky visibility, which needs a froxel grid.
		{
			static unsigned prev_ms = 0;
			static float    sky_fade = 0.f;

			// NEITHER available mask answers "can this point see the sky", and
			// they fail in OPPOSITE directions:
			//
			//   sky_cluster_mask - clusters that CONTAIN sky faces. Too strict:
			//     standing in the open on a canyon floor, the sky brushes are
			//     far overhead in a different cluster, so this reads 0 and the
			//     fog vanishes even with open sky directly above.
			//   sky_visibility  - union of the PVS of sky clusters, i.e. "could
			//     POTENTIALLY see sky". Too permissive: caves connected to the
			//     outdoors by any sight line read 1 and fill with sky fog.
			//
			// So take the strict one at full strength and the PVS one at a
			// fraction of it, and expose that fraction. pt_fog_sky_pvs 0 is the
			// strict behaviour, 1 is the permissive one, and in between trades
			// one artifact against the other. This is a stopgap for a real
			// visibility test - i.e. the froxel grid - not a solution.
			float sky_target = 0.f;
			if (viewleaf && viewleaf->cluster >= 0) {
				int c = viewleaf->cluster;
				const bsp_mesh_t *wm = &vkpt_refdef.bsp_mesh_world;
				if (wm->sky_cluster_mask[c >> 3] & (1 << (c & 7)))
					sky_target = 1.f;
				else if (wm->sky_visibility[c >> 3] & (1 << (c & 7)))
					sky_target = Cvar_Get("pt_fog_sky_pvs", "0.5", CVAR_ARCHIVE)->value;
			}

			unsigned now = Sys_Milliseconds();
			float dt = (prev_ms && now > prev_ms) ? (now - prev_ms) * 0.001f : 0.f;
			prev_ms = now;
			if (dt > 0.25f) dt = 0.25f;     // a hitch or a level load must not snap it

			// ~250 ms to cross most of the way
			float rate = 1.f - expf(-dt / 0.1f);
			sky_fade += (sky_target - sky_fade) * rate;

			ubo->fog_sky_fade = sky_fade;
		}

		// The map's own skybox radiance, for the fog's sky term. This is the
		// same value that is handed to the light buffer as sky_radiance, and it
		// is computed from the actual skybox images - unlike
		// sun_color_ubo.sky_color, which physical_sky.comp writes and is
		// therefore ZERO on every map that ships its own skybox.
		ubo->fog_sky_r = avg_envmap_color[0] * ubo->pt_env_scale;
		ubo->fog_sky_g = avg_envmap_color[1] * ubo->pt_env_scale;
		ubo->fog_sky_b = avg_envmap_color[2] * ubo->pt_env_scale;
	}

#define UBO_CVAR_DO(name, default_value) ubo->name = cvar_##name->value;
	UBO_CVAR_LIST
#undef UBO_CVAR_DO

	// pt_sun_needs_sky (global_ubo.h): 1 is Doom 3 maps only, the ones with no
	// hull round them; 2 every map
	ubo->pt_sun_needs_sky = (cvar_pt_sun_needs_sky->integer >= 2
		|| (cvar_pt_sun_needs_sky->integer == 1 && vkpt_refdef.bsp_mesh_world_loaded && vkpt_refdef.bsp_mesh_world.d3))
		? 1.f : 0.f;

	/* A PANE SEEN IN A PANE, ON DOOM 3 (Matt, 2026-12-09, mars_city1's kitchen:
	   "reflections in reflections are not working on doom3 ... but it looks like
	   they are working on photo mode" - the soda machines reflected in a kitchen
	   pane, seen in the snack machine's glass). Only the first pane splits the two
	   fields; under a denoiser a later pane followed its most probable path
	   (pt_glass_secondary_stochastic 0: refract while F < 0.75), so that pane's
	   reflection was never traced in play. Photo mode samples it. Mode 1 samples it
	   in play too - "they come back in the DLSS view with glass secondary
	   stochastic and it doesn't look as blury in doom3". On 11-06 he found mode 1
	   "super noisy with DLSS-RR" on Quake II glass, so the other games keep
	   pt_glass_secondary_stochastic as it is, and a Doom 3 map takes
	   pt_d3_glass_secondary_stochastic (default 1; -1 = whatever
	   pt_glass_secondary_stochastic says). */
	{
		static cvar_t *cvar_pt_d3_glass_secondary;
		if (!cvar_pt_d3_glass_secondary)
			cvar_pt_d3_glass_secondary = Cvar_Get("pt_d3_glass_secondary_stochastic", "1", CVAR_ARCHIVE);
		if (vkpt_refdef.bsp_mesh_world_loaded && vkpt_refdef.bsp_mesh_world.d3
			&& cvar_pt_d3_glass_secondary->integer >= 0)
			ubo->pt_glass_secondary_stochastic = (float)cvar_pt_d3_glass_secondary->integer;
	}

	// pt_fog_d3_sky_tint (global_ubo.h): a Doom 3 map's haze is white inside
	// and the sky's red out under it - only on Doom 3 maps, and only under
	// pt_fog_sky_color 1 (0 = white everywhere, 2 = the sky's colour
	// everywhere, as the medium above is set); 0 everywhere else
	{
		static cvar_t *fog_sky_color;
		if (!fog_sky_color)
			fog_sky_color = Cvar_Get("pt_fog_sky_color", "1", CVAR_ARCHIVE);
		const bool d3_map = vkpt_refdef.bsp_mesh_world_loaded && vkpt_refdef.bsp_mesh_world.d3;
		if (!d3_map || fog_sky_color->integer != 1 || ubo->fog_enable == 0)
			ubo->pt_fog_d3_sky_tint = 0.f;
		ubo->pt_fog_d3_sky_tint = max(ubo->pt_fog_d3_sky_tint, 0.f);
	}

	/* QUAKE 1 WATER, LESS MURKY (Matt, 2026-11-25): "I usually use .35 but that's
	   way too dark on quake 1 levels because they don't put a lot of light
	   sources in underwater areas so everything is pitch black. Can we make .35
	   everywhere else = .10 in quake 1?" On a Quake 1 map the slider's value is
	   scaled by pt_q1_water_density (0.10 / 0.35), so one slider still sets both.

	   ONLY WHILE THE EYE IS IN THE LIQUID (Matt, same day): "I didn't think that
	   was going to effect the look of the water from the outside ... if you are
	   looking down on the water it looks like the value set but if you under the
	   water there is less extinction". ubo->medium (set above, from the view leaf
	   and the game's RDF_UNDERWATER) is the liquid the camera is in. Above the
	   surface it is MEDIUM_NONE, and the water seen from there - the refracted
	   leg in reflect_refract.rgen, the bounces under the surface, the haze
	   god_rays.comp marches in it (pt_water_fog_above) - keeps the slider's own
	   value. Submerged, everything pt_water_density does is scaled: the
	   extinction (water.glsl) and the light scattered inside the water
	   (god_rays.comp). It switches as the eye breaks the surface, in the same
	   frame the medium itself does. Both renderers: D3D12 fills its UBO here
	   too. */
	if (vkpt_refdef.bsp_mesh_world_loaded && vkpt_refdef.bsp_mesh_world.q1 && ubo->medium != MEDIUM_NONE)
		ubo->pt_water_density *= max(0.f, cvar_pt_q1_water_density->value);

	/* NO FOG IN QUAKE III WATER (Matt, 2026-11-27: "Do not draw the quake3 fog
	   brushes if they are in water", and "I don't want you to change how water
	   works on the rest of the games"). What reads as a fog volume in Team
	   Arena's water - under it, and looking down into it - is the sun's
	   in-scatter god_rays.comp marches through the water medium: pass 0 while
	   the eye is submerged (pt_water_fog_below), pass 1 for the leg refracted
	   down through the surface (pt_water_fog_above). Those maps have no fog
	   brushes at all (their fog lumps are empty); real fog brushes are kept out
	   of liquid legs by fog_q3.glsl's q3_fog_leg_in_liquid. pt_q3_water_fog
	   scales both on a QUAKE III map (bsp->q3, set at map load for both
	   renderers): 0 (default) = none, the water only absorbs and tints by its
	   own extinction, as Quake III's clear water looks; 1 = as on the other
	   games. A Quake II or Quake 1 map is never touched. Live. */
	{
		static cvar_t *cvar_pt_q3_water_fog;
		if (!cvar_pt_q3_water_fog)
			cvar_pt_q3_water_fog = Cvar_Get("pt_q3_water_fog", "0", CVAR_ARCHIVE);
		if (vkpt_fog_world_is_q3())
		{
			const float q3_water_fog = max(0.f, cvar_pt_q3_water_fog->value);
			ubo->pt_water_fog_below *= q3_water_fog;
			ubo->pt_water_fog_above *= q3_water_fog;
		}
	}

	// A Quake 1 sky's three settings. As seen: its texture's own colours times
	// pt_q1_sky_brightness, whatever it lights the map with (the shader hands
	// back the colours times the bake's scale times pt_q1_sky_light, so this
	// divides those out). Its fog: the sky term times pt_q1_sky_fog. Its light
	// goes in with the cloud height, after vkpt_q3_sky_upload.
	{
		const int shown = q1_sky_shown();
		vec3_t tint;
		q1_sky_light_tint(tint);    // its light's colour: env_map, not the sky as drawn
		Vector4Set(ubo->q1_sky_light_tint, tint[0], tint[1], tint[2], 0.f);
		q1_sky_fog(ubo->q1_sky_fog);    // the sky as drawn: the rerelease's "_skyfog"
		if (shown) {
			ubo->pt_sky_brightness *= max(0.f, cvar_pt_q1_sky_brightness->value) / (q1_sky_scale * q1_sky_light());
			const float fog = max(0.f, cvar_pt_q1_sky_fog->value);
			ubo->fog_sky_r *= fog * tint[0];
			ubo->fog_sky_g *= fog * tint[1];
			ubo->fog_sky_b *= fog * tint[2];
		}
		if (sky_q1_active->integer != shown)
			Cvar_SetInteger(sky_q1_active, shown, FROM_CODE);   // for the menu
	}

	// tm_exposure_speed_bots: in a Bot Match the eye adapts this many times
	// faster, both ways. An explosion's flash pulls the exposure down within a
	// few frames, and the slow way back (tm_exposure_speed_down 1, a one-second
	// time constant) left the picture dark for a second or two after it, while
	// the bots, which see the world and not the picture, fight on (Matt, 11-17).
	// Every adaptation keeps its shape, just compressed in time.
	if (R_BotMatchView()) {
		float k = Cvar_ClampValue(cvar_tm_exposure_speed_bots, 1, 20);

		ubo->tm_exposure_speed_up *= k;
		ubo->tm_exposure_speed_down *= k;
	}

	// d3_eye_adapt: how much the eye adapts on a Doom 3 map (Matt, 12-16: "if
	// you are hit with anything you are blind for a very long time"). 1 = as
	// before; lower lifts the picture back toward a steady eye that ignores any
	// brightening shorter than d3_eye_hold seconds (a hit, a fireball, muzzle
	// flashes), so they darken it that much less, and 0 leaves the steady eye
	// alone: no flash darkens the view. It is never darker than the usual eye
	// (12-17: the first version's 10-second slow eye was, after every flash -
	// "darken but never recover"). Live; tone_mapping_curve.comp says how.
	// Every other map keeps the usual eye.
	{
		const bool d3_map = vkpt_refdef.bsp_mesh_world_loaded && vkpt_refdef.bsp_mesh_world.d3;
		ubo->eye_adapt_lift = d3_map ? 1.f - Cvar_ClampValue(cvar_d3_eye_adapt, 0.f, 1.f) : 0.f;
		// the materials it moves (GUI screens, "noshadows" glows, decals) are Doom 3's
		if (!d3_map)
			ubo->pt_pom_overlay = 0;
		ubo->eye_adapt_hold = max(cvar_d3_eye_hold->value, 0.f);
	}

	// A Quake III sun lights the haze as brightly as at pt_q3_sun_scale 0.1 (Matt liked
	// q3dm1's fog; only the light on the ground was too bright). Skybox mode only: that
	// is where the map's own sun is used (vkpt_evaluate_sun_light).
	if (vkpt_physical_sky_uses_skybox())
		ubo->pt_fog_scale_sun *= vkpt_q3_sun_fog_ratio();

	// pt_dlss_particle_layer: Ray Reconstruction composites the layer, so it exists only
	// while RR denoises a live frame, and only with full-resolution fields, where field 0's
	// pixel is the output pixel the shaders write it at. Anything else - A-SVGF, photo-mode
	// accumulation, checkerboard fields - keeps the effects in the colour. DLSS.c reads
	// this resolved value to decide whether to hand the layer over.
	//
	// And only while the frame FILLS the render-resolution images (issue #28, 11-15). They
	// are made for the largest scale reachable (get_taa_image_extent: the top of DRS's
	// range, or photo mode's 100% under pt_photo_mode_reserve 1, which every config from
	// 11-06..11-13 still carries) and the frame sits in their top-left corner. Every other
	// RR input is cut to that corner by InRenderSubrectDimensions, but the transparency
	// layer has a subrect BASE only, and RR stretches the whole image over the output: a
	// second copy of every particle, shrunk toward the top-left corner by frame / image
	// (DLSS Quality's 66% inside images made for 100%). Vulkan cannot declare a smaller
	// extent instead (NGX samples the real image by the declared one - DLSSGApply's note),
	// and a D3D12 resource reports its own. So the effects stay in the colour then.
	const bool frame_fills_images = qvk.extent_render.width == qvk.extent_taa_images.width
	                             && qvk.extent_render.height == qvk.extent_taa_images.height;
	if (!(DLSSRayReconstructionActive() && !ref_mode->enable_accumulation
	      && ubo->pt_fullres_fields != PT_FIELDS_CHECKERBOARD && frame_fills_images))
		ubo->pt_dlss_particle_layer = 0.f;

	// HDR output: the peak in use (tm_hdr_peak_nits 0 = what the screen reports), and
	// the test patterns only while a menu is in front of the world (hdr_display.c)
	vkpt_hdr_prepare_ubo(ubo, uis.menuDepth > 0 && uis.activeMenu && uis.activeMenu->clear_view, render_world);

	// pt_accumulation_rendering 3 - see is_pure_accumulation_active().
	if (ref_mode->enable_accumulation && is_pure_accumulation_active())
	{
		ubo->pt_restir = 0.f;
		ubo->pt_restir_gi = 0.f;
		ubo->pt_sharc = 0.f;
		ubo->pt_fog_restir = 0.f;
		ubo->pt_fog_accum_march = 1.f;
	}

	// ReSTIR DI is for DLSS-RR. Under A-SVGF its reused samples are correlated from frame
	// to frame, so the temporal filter cannot average them and they show as sparkle -
	// worst on glass. Measured at base1's window 2026-10-10: 2.6x the frame-to-frame noise
	// of plain light sampling, 17% darker, +2.4 ms. Turning off A-SVGF's antilag did not
	// help, so it is the samples, not the gradients. Plain sampling is what stock Q2RTX
	// runs here.
	if (ref_mode->enable_denoiser && !DLSSRayReconstructionActive())
		ubo->pt_restir = 0.f;

	qboolean dlss_enabled = DLSSEnabled();

	if (!ref_mode->enable_denoiser)
	{
		// Disable fake specular because it is not supported without the denoiser, and the
		// result looks too dark with it missing.
		//
		// This applies to DLSS-RR too, and used to be skipped for it. Fake specular is
		// synthesized from the LF spherical harmonics at the end of asvgf_atrous.comp,
		// which does not run when flt_enable is 0; compositing.comp, the shader that
		// replaces it, does not compute it, and RR cannot - it never sees the SH data.
		// Meanwhile indirect_lighting.rgen scales the *real* traced indirect specular by
		// (1 - fake_specular_weight) on the assumption that the fake term will make up the
		// difference, so at the default threshold of 0.2 every surface rougher than 0.3
		// has its indirect specular multiplied by zero with nothing to add it back. On a
		// rough metal that is nearly all of its indirect light, because get_reflectivity
		// leaves a metal with no diffuse albedo for the LF/HF channels to modulate.
		// Setting the threshold to 1 also flips specular_pdf back to 1.0 for pure metals,
		// so their bounce rays are sampled from the GGX lobe again instead of being split
		// 50/50 with a diffuse lobe that carries no energy.
		if (!ref_mode->rr_denoiser || cvar_pt_dlss_indirect_spec->integer != 0)
			ubo->pt_fake_roughness_threshold = 1.f;

		if (!ref_mode->rr_denoiser)
		{
			// swap the checkerboard fields every frame in reference or noisy mode to accumulate 
			// both reflection and refraction in every pixel
			ubo->pt_swap_checkerboard = (qvk.frame_counter & 1);
		}
		// Swapping the checkerboard is specific to having no temporal denoiser at all: with
		// DLSS-RR it would make every glass pixel alternate between the reflection and
		// refraction path each frame, which is maximal temporal instability for a temporal
		// denoiser.

		if (ref_mode->enable_accumulation)
		{
			ubo->pt_texture_lod_bias = -log2f(sqrtf(get_accumulation_rendering_framenum()));

			// disable the other stabilization hacks
			ubo->pt_specular_anti_flicker = 0.f;
			ubo->pt_sun_bounce_range = 10000.f;
			ubo->pt_ndf_trim = 1.f;
		}
	}
	else if (qvk.effective_aa_mode == AA_MODE_UPSCALE || qvk.effective_aa_mode == AA_MODE_DLSS)
	{
		// adjust texture LOD bias to the resolution scale, i.e. use negative bias if scale is < 100
		float resolution_scale = (drs_effective_scale != 0) ? (float)drs_effective_scale : (float)scr_viewsize->integer;
		resolution_scale *= 0.01f;
		clamp(resolution_scale, 0.1f, 1.f);

		if (qvk.effective_aa_mode == AA_MODE_DLSS) {
			resolution_scale = GetDLSSResolutionScale();
		}

		ubo->pt_texture_lod_bias = cvar_pt_texture_lod_bias->value + log2f(resolution_scale);
	}

	/* NOT during accumulation. This assignment is unconditional over the whole
	   if/else above, so with DLSS on it used to overwrite the accumulation LOD
	   bias set a few lines up - the one that says "500 samples will resolve the
	   aliasing, so read the sharpest mip". At pt_accumulation_rendering_framenum
	   500 that intended bias is -log2(sqrt(500)) = -4.48; what landed instead was
	   0 + log2(0.5) = -1.0 on pt_dlss 1. Roughly three and a half mip levels of
	   blur baked into every texture in what is supposed to be a ground-truth
	   reference image.

	   It is also wrong on its own terms here: GetDLSSResolutionScale() is a fixed
	   per-mode constant, but drs_process() has already pinned the render scale to
	   100% for accumulation, so it was compensating for an upscale that is not
	   happening. Independent of pt_accumulation_bypass_dlss - the sample count is
	   what justifies the sharper mip, not whether DLSS filters the result. */
	if (DLSSEnabled() && !ref_mode->enable_accumulation) {
		ubo->pt_texture_lod_bias = cvar_pt_texture_lod_bias->value + log2f(GetDLSSResolutionScale());
	}

	{
		// figure out if DoF should be enabled in the current rendering mode

		bool enable_dof = true;

		switch (cvar_pt_dof->integer)
		{
		case 0: enable_dof = false; break;
		case 1: enable_dof = ref_mode->enable_accumulation; break;
		case 2: enable_dof = !ref_mode->enable_denoiser; break;
		default: enable_dof = true; break;
		}

		if (cvar_pt_projection->integer != PROJECTION_RECTILINEAR)
		{
			// DoF does not make physical sense with the non-rectilinear projections
			enable_dof = false;
		}

		if (!enable_dof)
		{
			// if DoF should not be enabled, make the aperture size zero
			ubo->pt_aperture = 0.f;
		}
	}

	// number of polygon vertices must be an integer
	ubo->pt_aperture_type = roundf(ubo->pt_aperture_type);

	ubo->temporal_blend_factor = ref_mode->temporal_blend_factor;
	ubo->flt_enable = ref_mode->enable_denoiser;
	ubo->flt_taa = qvk.effective_aa_mode;
	/* Whether DLSS is actually running, as pt_dlssdn below: the raw cvar stays
	   set in the config without NGX (and in the D3D12 renderer, which has no
	   DLSS yet), and the interleave and tone mapping take their DLSS branches on
	   it - the picture DLSS would have finished, with no DLSS to finish it. */
	ubo->pt_dlss = DLSSEnabled() ? DLSSMode() : 0;
	// Whether RR is actually running, not the raw pt_dlss_dldn cvar: that stays 1 in the
	// config after DLSS is switched off (the RR menu entry is hidden at pt_dlss 0), and
	// reflect_refract.rgen reads this to randomise the reflect/refract split per pixel -
	// which, under A-SVGF, left glass and water swimming in noise.
	ubo->pt_dlssdn = DLSSRayReconstructionActive() ? 1 : 0;
	ubo->pt_num_bounce_rays = ref_mode->num_bounce_rays;
	ubo->pt_reflect_refract = ref_mode->reflect_refract;

	if (ref_mode->num_bounce_rays < 1.f)
		ubo->pt_specular_mis = 0; // disable MIS if there are no specular rays

	if (!sharc_active(ref_mode))
		ubo->pt_sharc = 0.f;

	ubo->pt_min_log_sky_luminance = exp2f(ubo->pt_min_log_sky_luminance);
	ubo->pt_max_log_sky_luminance = exp2f(ubo->pt_max_log_sky_luminance);

	memcpy(ubo->cam_pos, fd->vieworg, sizeof(float) * 3);
	ubo->cluster_debug_index = cluster_debug_index;

	if (!temporal_frame_valid)
	{
		ubo->flt_temporal_lf = 0;
		ubo->flt_temporal_hf = 0;
		ubo->flt_temporal_spec = 0;
		ubo->flt_taa = 0;
	}

	if (qvk.effective_aa_mode == AA_MODE_UPSCALE || DLSSEnabled())
	{
		int taa_index = (int)(qvk.frame_counter % NUM_TAA_SAMPLES);
		ubo->sub_pixel_jitter[0] = taa_samples[taa_index][0];
		ubo->sub_pixel_jitter[1] = taa_samples[taa_index][1];
	}
	else
	{
		ubo->sub_pixel_jitter[0] = 0.f;
		ubo->sub_pixel_jitter[1] = 0.f;
	}

	/* The jitter the LAST frame was traced with (pt_dlss_reflect_flow: a patch
	   found in last frame's picture sat at its pixel centres plus this). Kept per frame
	   counter, so a second call in one frame changes nothing; no record of the
	   frame before = the same as now. */
	{
		static vec2_t jitter_of[2];
		static uint64_t jitter_frame[2] = { UINT64_MAX, UINT64_MAX };
		const uint64_t f = qvk.frame_counter;
		jitter_of[f & 1][0] = ubo->sub_pixel_jitter[0];
		jitter_of[f & 1][1] = ubo->sub_pixel_jitter[1];
		jitter_frame[f & 1] = f;
		const bool have_prev = jitter_frame[(f - 1) & 1] == f - 1;
		ubo->sub_pixel_jitter_prev_x = have_prev ? jitter_of[(f - 1) & 1][0] : ubo->sub_pixel_jitter[0];
		ubo->sub_pixel_jitter_prev_y = have_prev ? jitter_of[(f - 1) & 1][1] : ubo->sub_pixel_jitter[1];
	}

	// also on without a world: the player setup menu's bounce card is a viewer model
	ubo->first_person_model = CL_PlayerModel() == CL_PLAYER_MODEL_FIRST_PERSON || !render_world;

	ubo->pt_sparse = sparse_rendering_rate(ref_mode, ubo);

	memset(ubo->environment_rotation_matrix, 0, sizeof(ubo->environment_rotation_matrix));
	VectorCopy(sky_matrix[0], ubo->environment_rotation_matrix[0]);
	VectorCopy(sky_matrix[1], ubo->environment_rotation_matrix[1]);
	VectorCopy(sky_matrix[2], ubo->environment_rotation_matrix[2]);
	

	if (wm->num_cameras > 0)
	{
		for (int n = 0; n < wm->num_cameras; n++)
		{
			// a Quake 1 teleporter: its gate and destination, the shader turns the ray
			if (wm->cameras[n].q1_gate)
				vkpt_cameras_q1_gate(wm, n, *ubo->security_camera_data[n]);
			// a Quake III portal: a transform of the ray, not a picture (cameras.c)
			else if (wm->cameras[n].portal && wm->cameras[n].placed)
				vkpt_cameras_q3_transform(wm, n, vkpt_refdef.fd ? vkpt_refdef.fd->time : 0.f, *ubo->security_camera_data[n]);
			else
				prepare_camera(wm->cameras[n].pos, wm->cameras[n].dir, *ubo->security_camera_data[n]);
		}
	}
	else
	{
		ubo->pt_cameras = 0;
	}

	ubo->num_cameras = wm->num_cameras;

	// 'mat author': the brush cursor and the map it paints (mat_author.c)
	MAT_AuthorFillUBO(ubo);
}

/* pt_fog_froxel_dyn_split puts a cluster's model lights on the SHORT froxel
   history and its BSP lights on the long one, and tells them apart by index
   (fog_light_static_count in fog_medium.glsl). Emissive surfaces on brush
   entities - doors, trains, mgu4m1's tomf/shoot01 crate clamps - are fixtures,
   not flashes, so they belong with the BSP lights. So do the dlights that stay
   put - lights placed with the light editor and dynamic_light entities, which
   add_dlights() gives the same hash.bsp bit (dlight_t.fixture) - and a map's
   lasers, which vkpt_build_beam_lights marks (RF_BEAM_FIXTURE,
   pt_fog_froxel_map_beams). prepare_entities
   instances the brush lights interleaved with the md2 lights in entity order;
   this moves all of them to the front, keeping the order otherwise, and counts
   them for the fog. Reordering
   is safe for ReSTIR: update_mlight_prev_to_current matches lights by hash,
   not by index, and the ids move with their lights. */
static int num_bmodel_lights = 0;

/* MOVING LIGHTS SHADED EXACTLY (fog_medium.glsl fog_light_exact_count,
   pt_fog_dyn_exact): the moving light-editor lights - riding a Doom 3 light, on
   a model's joint (dlight_t.fog_exact, add_dlights' window[1]) - go right after
   the fixtures, before every other model light, and num_exact_lights counts
   them: [fixtures][moving editor lights][the rest, Flow's last as before]. */
static int num_exact_lights = 0;
// how many of the last model lights are Flow's (FLASHES AND PROJECTILES ARE
// NEVER MISSED, below): the fog reads those every frame too, where they are
static int num_fog_flow_lights = 0;

/* FLASHES AND PROJECTILES ARE NEVER MISSED (pt_fog_dyn_smooth, fog_medium.glsl
   fog_dynamic_smooth; Matt, 2026-12-13: "would be awesome if we could come up
   with smooth that looks better for those fast moving lights, like for muzzle
   flashes and projectiles"). Under it the client's own dynamic lights - a
   gun's flash, a rocket, a bolt, an explosion, the flashlight (add_dlights'
   window[1] = 1; not Flow's, not a model's glowing triangles) - join that
   group behind the moving editor lights (window[1] = 2), and a froxel cell
   reads the first pt_fog_dyn_smooth of the group every frame instead of
   drawing for them among every moving light. The first few get a ray of their
   own, so they go in the order of what they are worth to this view: power
   over the square of the distance from the eye. The order changes from frame
   to frame; the lights are matched by hash, not by index. */
static float
fog_read_key(const light_poly_t *l, const float *eye)
{
	if (l->window[1] > 1.5f)
		return 3.0e38f;     // a moving editor light: first, in the order they came
	const float lum = 0.2126f * l->color[0] + 0.7152f * l->color[1] + 0.0722f * l->color[2];
	const float radius = l->positions[3];
	const float d2 = DistanceSquared(l->positions, eye);
	return lum * radius * radius / max(d2, 64.f * 64.f);
}

// 0 a fixture, 1 a light the fog reads every frame, 2 any other
static int model_light_group(int i, const int *ids)
{
	if (((const entity_hash_t*)&ids[i])->bsp)
		return 0;
	const light_poly_t *l = &model_lights[i];
	if ((l->type == DYNLIGHT_SPHERE || l->type == DYNLIGHT_SPOT) && l->window[1] > 0.5f)
		return 1;
	return 2;
}

/* THE KEPT LISTS AND THIS FRAME'S (vertex_buffer.c, where the whole of it is
   told): which model lights go in the kept light lists - built again only when
   they change - and which into the small lists made every frame. Kept: the
   fixtures above (torches, braziers, brush models' glows, placed lights) that
   have not changed cluster for pt_light_list_split_hold seconds. This frame's:
   every other light - flashes, projectiles, monsters - and a fixture that moved
   to another cluster within the hold (Matt, 2026-12-12: "what happens with a map
   light that moves? ... Like a light fixture on an elevator"): a lift's lamp
   costs the kept lists one build as it starts to move and one when it has
   stood the hold. The shaders read the two as one list, so the lights and
   their odds are the same either way. 1 = split, 0 = one list as before. Live. */
static cvar_t *cvar_pt_light_list_split;
static cvar_t *cvar_pt_light_list_split_hold;
static int num_kept_lights = -1;    // the first this many model lights are kept; -1 = not split

// where each fixture light was, by model_light_ident: its cluster, and when it
// last changed (the renderer's clock, fd->time); open addressing, 0 = empty
#define MLIGHT_TRACK_BITS 15
static struct {
	uint32_t ident;
	int      cluster;
	float    changed;
} mlight_track[1 << MLIGHT_TRACK_BITS];
static int mlight_track_count;
static float mlight_track_time;

/* NEWCOMERS WAIT THE HOLD (Matt, 2026-12-19, Dimension of the Machine's start
   map: "bad cpu performance" - light lists 18.95 ms on a frame, the kept lists
   (7.0M entries) built 14 of the last 64 frames). Its nine misc_fireball
   spawners throw a lava ball every 3-8 s each: progs/lavaball.mdl, 20 glowing
   triangles. A new entity is a fixture until it has gone 96 units or faster
   than 400 u/s (model_light_is_fixture), and a light first seen joined the
   kept lists at once - so each ball built them as it appeared, and again as
   its triangles crossed into other clusters and left. Offline (scratchpad
   mg1start/lavasim.py: the map's own clusters and spawners, the ball's
   triangles, 70 fps): 3.2 builds a second, 3 of every 64 frames.
   Now a SMALL arrival - fewer than pt_light_list_split_admit fixture lights
   first seen in one frame - rides this frame's lists for the hold, as a light
   that moved does, and is kept only if it then still stands where it was: a
   ball is gone or moving before then, so it builds nothing. A large arrival -
   a map's first frame, the table started again, a room's worth come into view
   - is kept at once, as before (this frame's part has room for only an eighth
   of the lists). 0 = every newcomer kept at once, as before. Live. */
static cvar_t *cvar_pt_light_list_split_admit;
static int mlight_new_slot[MAX_MODEL_LIGHTS];    // this frame's newcomers: their track slots
static int mlight_new_light[MAX_MODEL_LIGHTS];   // ... and their model lights
static int mlight_new_count;

// whether the light changed cluster within the last `hold` seconds; one first
// seen has, when `wait_new` (NEWCOMERS WAIT THE HOLD), until let in below
static bool
mlight_moved(uint32_t ident, int cluster, float now, float hold, bool wait_new, int light)
{
	const uint32_t mask = (1u << MLIGHT_TRACK_BITS) - 1;
	for (uint32_t s = (ident * 2654435761u) >> (32 - MLIGHT_TRACK_BITS);; s = (s + 1) & mask)
	{
		if (mlight_track[s].ident == 0)
		{
			// first seen: where it is, never moved - or, waiting, just come
			mlight_track[s].ident = ident;
			mlight_track[s].cluster = cluster;
			mlight_track[s].changed = -1e30f;
			mlight_track_count++;
			if (!wait_new || mlight_new_count >= MAX_MODEL_LIGHTS)
				return false;
			mlight_track[s].changed = now;
			mlight_new_slot[mlight_new_count] = (int)s;
			mlight_new_light[mlight_new_count] = light;
			mlight_new_count++;
			return true;
		}
		if (mlight_track[s].ident != ident)
			continue;
		if (mlight_track[s].cluster != cluster)
		{
			mlight_track[s].cluster = cluster;
			mlight_track[s].changed = now;
		}
		return now - mlight_track[s].changed < hold;
	}
}

static void
partition_bmodel_lights(void)
{
	static light_poly_t sorted_lights[MAX_MODEL_LIGHTS];
	static int sorted_ids[MAX_MODEL_LIGHTS];
	static uint8_t groups[MAX_MODEL_LIGHTS];
	int *ids = light_entity_ids[entity_frame_num];
	int n = 0, count[4] = { 0, 0, 0, 0 };

	if (!cvar_pt_light_list_split)
	{
		cvar_pt_light_list_split = Cvar_Get("pt_light_list_split", "1", 0);
		cvar_pt_light_list_split_hold = Cvar_Get("pt_light_list_split_hold", "1", 0);
		cvar_pt_light_list_split_admit = Cvar_Get("pt_light_list_split_admit", "256", 0);
	}
	const bool split = cvar_pt_light_list_split->integer != 0;
	const float now = vkpt_refdef.fd ? vkpt_refdef.fd->time : 0.f;
	const float hold = cvar_pt_light_list_split_hold->value;
	const int admit = cvar_pt_light_list_split_admit->integer;
	// a new map, a demo started again (the clock went back), or the table full of
	// entities long gone: start the table again - each light where it is, unmoved
	if (split && (now < mlight_track_time || mlight_track_count > (3 << MLIGHT_TRACK_BITS) / 4))
	{
		memset(mlight_track, 0, sizeof(mlight_track));
		mlight_track_count = 0;
	}
	mlight_track_time = now;
	mlight_new_count = 0;
	const bool wait_new = split && admit > 0 && hold > 0.f;

	// 0 a fixture that stays put (kept), 1 a fixture that moved within the hold
	// or came within it (split only), 2 a light the fog reads every frame (a
	// moving editor light, the client's own under pt_fog_dyn_smooth), 3 any other
	for (int i = 0; i < num_model_lights; i++)
	{
		int g = model_light_group(i, ids);
		if (g > 0)
			g++;
		else if (split && model_light_ident[i] && mlight_moved(model_light_ident[i], model_lights[i].cluster, now, hold, wait_new, i))
			g = 1;
		groups[i] = (uint8_t)g;
		count[g]++;
	}

	// NEWCOMERS WAIT THE HOLD - but not a large arrival: kept now, as before
	if (mlight_new_count >= admit)
	{
		for (int k = 0; k < mlight_new_count; k++)
		{
			mlight_track[mlight_new_slot[k]].changed = -1e30f;
			groups[mlight_new_light[k]] = 0;
		}
		count[1] -= mlight_new_count;
		count[0] += mlight_new_count;
	}

	bool in_order = true;
	for (int i = 1; i < num_model_lights; i++)
	{
		if (groups[i] < groups[i - 1])
		{
			in_order = false;
			break;
		}
	}
	memset(model_light_ident, 0, sizeof(uint32_t) * num_model_lights);    // for the next frame's
	num_bmodel_lights = count[0] + count[1];
	num_exact_lights = count[2];
	num_kept_lights = split ? count[0] : -1;

	// FLASHES AND PROJECTILES ARE NEVER MISSED: the lights the fog reads every
	// frame go in the order of what they are worth to this view (fog_read_key),
	// the moving editor lights first - a cell reads only the first few
	static int read_index[MAX_MODEL_LIGHTS];
	static float read_key[MAX_MODEL_LIGHTS];
	int n_read = 0;
	bool read_in_order = true;
	if (count[2] > 1 && cvar_pt_fog_dyn_smooth->value > 0.f && vkpt_refdef.fd)
	{
		for (int i = 0; i < num_model_lights; i++)
		{
			if (groups[i] != 2)
				continue;
			const float key = fog_read_key(&model_lights[i], vkpt_refdef.fd->vieworg);
			int pos = n_read++;
			// a stable insertion: equal keys stay in the order they came
			for (; pos > 0 && read_key[pos - 1] < key; pos--)
			{
				read_key[pos] = read_key[pos - 1];
				read_index[pos] = read_index[pos - 1];
				read_in_order = false;
			}
			read_key[pos] = key;
			read_index[pos] = i;
		}
	}

	// already in order: no group before one it should follow
	if (in_order && read_in_order)
		return;

	for (int group = 0; group < 4; group++)
	{
		if (!count[group])
			continue;
		if (group == 2 && n_read > 0)
		{
			for (int k = 0; k < n_read; k++)
			{
				sorted_lights[n] = model_lights[read_index[k]];
				sorted_ids[n] = ids[read_index[k]];
				n++;
			}
			continue;
		}
		for (int i = 0; i < num_model_lights; i++)
		{
			if (groups[i] != group)
				continue;
			sorted_lights[n] = model_lights[i];
			sorted_ids[n] = ids[i];
			n++;
		}
	}

	memcpy(model_lights, sorted_lights, sizeof(light_poly_t) * n);
	memcpy(ids, sorted_ids, sizeof(int) * n);
}

/* LAST FRAME'S LIGHTS FOUND BY HASH (pt_light_match_hash, live). A light not at
   its index of last frame was looked for through ALL of last frame's, from the
   first. When one light drops out or comes in near the front of the list,
   every light after it is such a search: n^2/2 compares. Call of the Machine's
   map5 has 13,364 model lights (156 wall torches x 86 glowing flame triangles,
   GitHub #42), and Matt's profile there, 2026-12-10: "scene setup" 37 ms, of
   which the lights' rows were 16 - the other ~21 ms in no row of its own.
   The loop alone, offline (scratchpad mlbench), 13,364 torch-light ids, one
   dropped: at index 100, 18.7 ms a frame; at 6,000, 15.2; at 13,000, 1.0;
   none, 0.01. Now last frame's ids go into an open-addressed table on the
   first miss, the first index of each id kept - the one the search found - so
   the map is the same as before. 0 = the search, as before. */
#define MLIGHT_MATCH_BITS 15
#if (1 << MLIGHT_MATCH_BITS) < 2 * MAX_MODEL_LIGHTS
#error "the light-match table must be at least twice MAX_MODEL_LIGHTS"
#endif
static cvar_t* cvar_pt_light_match_hash;
static int mlight_match_table[1 << MLIGHT_MATCH_BITS];	// last frame's index + 1; 0 = empty

static inline uint32_t mlight_match_slot(int id)
{
	return ((uint32_t)id * 2654435761u) >> (32 - MLIGHT_MATCH_BITS);
}

static void mlight_match_build(const int* prev_ids, int prev_count)
{
	const uint32_t mask = (1u << MLIGHT_MATCH_BITS) - 1;
	memset(mlight_match_table, 0, sizeof(mlight_match_table));
	for (int j = 0; j < prev_count; j++)
	{
		for (uint32_t s = mlight_match_slot(prev_ids[j]);; s = (s + 1) & mask)
		{
			const int e = mlight_match_table[s];
			if (e == 0)
			{
				mlight_match_table[s] = j + 1;
				break;
			}
			if (prev_ids[e - 1] == prev_ids[j])
				break;	// a lower index has this id: the search found that one
		}
	}
}

// last frame's index of (id), -1 when it had none
static int mlight_match_find(const int* prev_ids, int id)
{
	const uint32_t mask = (1u << MLIGHT_MATCH_BITS) - 1;
	for (uint32_t s = mlight_match_slot(id);; s = (s + 1) & mask)
	{
		const int e = mlight_match_table[s];
		if (e == 0)
			return -1;
		if (prev_ids[e - 1] == id)
			return e - 1;
	}
}

static void
update_mlight_prev_to_current()
{
	if (!cvar_pt_light_match_hash)
		cvar_pt_light_match_hash = Cvar_Get("pt_light_match_hash", "1", 0);
	const bool hashed = cvar_pt_light_match_hash->integer != 0;
	bool table_built = false;

	const int* cur_ids = light_entity_ids[entity_frame_num];
	const int* prev_ids = light_entity_ids[!entity_frame_num];
	const int prev_count = light_entity_id_count[!entity_frame_num];

	light_entity_id_count[entity_frame_num] = num_model_lights;
	for (int i = 0; i < light_entity_id_count[entity_frame_num]; i++) {
		entity_hash_t hash = *(entity_hash_t*)&cur_ids[i];
		if (hash.entity == 0u) continue;
		// a map's fixed lights come in the same order every frame: the same
		// index first, so hundreds of them (a Quake 1 map's light entities,
		// lightedit.c) are not a search each
		if (i < prev_count && cur_ids[i] == prev_ids[i]) {
			vkpt_refdef.uniform_instance_buffer.mlight_prev_to_current[i] = i;
			continue;
		}
		if (hashed) {
			if (!table_built) {
				mlight_match_build(prev_ids, prev_count);
				table_built = true;
			}
			const int j = mlight_match_find(prev_ids, cur_ids[i]);
			if (j >= 0)
				vkpt_refdef.uniform_instance_buffer.mlight_prev_to_current[j] = i;
			continue;
		}
		for (int j = 0; j < prev_count; j++) {
			if (cur_ids[i] == prev_ids[j]) {
				vkpt_refdef.uniform_instance_buffer.mlight_prev_to_current[j] = i;
				break;
			}
		}
	}
}

static float lastFrameTime = 0.f;
static float lastWallClocktime = 0.f;

/* THE BACKEND HOOKS OF THE FRAME'S CPU HALF. vkpt_prepare_frame and what it
   calls write the light and IQM staging through these, grow the animation
   buffers and load a new sky preset's scatter tables - the only places in it
   that need the GPU. These are Vulkan's; the D3D12 renderer installs its own
   (src/refresh/d3d12) and R_Init_RTX puts these back. */
static BufferResource_t *vulkan_staging_buffer(vkpt_staging_t which)
{
	switch (which)
	{
	case VKPT_STAGING_LIGHTS:       return &qvk.buf_light_staging[qvk.current_frame_index];
	case VKPT_STAGING_IQM_MATRICES: return &qvk.buf_iqm_matrices_staging[qvk.current_frame_index];
	case VKPT_STAGING_LIGHT_COUNTS: return &qvk.buf_light_counts_history[qvk.frame_counter % LIGHT_COUNT_HISTORY];
	case VKPT_STAGING_READBACK:     return &qvk.buf_readback_staging[qvk.current_frame_index];
	}
	assert(!"unknown staging buffer");
	return &qvk.buf_light_staging[qvk.current_frame_index];
}

static void *vulkan_map_staging(vkpt_staging_t which)
{
	return buffer_map(vulkan_staging_buffer(which));
}

static void vulkan_unmap_staging(vkpt_staging_t which)
{
	buffer_unmap(vulkan_staging_buffer(which));
}

static void vulkan_load_world(bsp_mesh_t *mesh, bsp_t *bsp)
{
	vkpt_sky_exposure_begin_map(bsp, &mesh->world_aabb);
	vkpt_light_buffers_create(mesh);
	_VK(vkpt_vertex_buffer_upload_bsp_mesh(mesh));
}

static void vulkan_upload_envmap(int w, int h, byte *data)
{
	vkpt_textures_upload_envmap(w, h, data);
}

/* pt_q3_shaders (update_q3_shaders): the pipelines that read spec_q3 made again
   with the new value - a shader reload of just the entries whose value changed:
   "pt|" for the path tracer's, "godrays|" and "flow|" for the fog's. Called from
   vkpt_prepare_frame, before this frame records anything that uses them; the GPU
   idles first, so nothing in flight still holds the old ones. */
static bool vulkan_set_q3_shaders(bool pt, bool fog)
{
	const char *entries[3];
	int num_entries = 0;
	if ((vkpt_spec_q3 != 0) != pt)
		entries[num_entries++] = "pt|";
	if ((vkpt_spec_q3_fog != 0) != fog) {
		entries[num_entries++] = "godrays|";
		entries[num_entries++] = "flow|";
	}
	const unsigned start = Sys_Milliseconds();

	vkpt_device_wait_idle();
	vkpt_spec_q3 = pt ? 1 : 0;
	vkpt_spec_q3_fog = fog ? 1 : 0;

	for (int i = LENGTH(vkpt_initialization) - 1; i >= 0; i--) {
		VkptInit_t *init = vkpt_initialization + i;
		for (int e = 0; e < num_entries; e++) {
			if (strcmp(init->name, entries[e]) || !init->is_initialized)
				continue;
			init->is_initialized = init->destroy ? !(init->destroy() == VK_SUCCESS) : 0;
		}
	}
	for (int i = 0; i < LENGTH(vkpt_initialization); i++) {
		VkptInit_t *init = vkpt_initialization + i;
		for (int e = 0; e < num_entries; e++) {
			if (strcmp(init->name, entries[e]) || init->is_initialized)
				continue;
			init->is_initialized = init->initialize ? (init->initialize() == VK_SUCCESS) : 1;
			if (!init->is_initialized)
				Com_Error(ERR_FATAL, "Couldn't initialize %s.\n", init->name);
		}
	}

	Com_DPrintf("Quake III shader code: path tracer %s, fog %s: pipelines made in %u ms\n",
		pt ? "in" : "out", fog ? "in" : "out", Sys_Milliseconds() - start);
	return true;
}

static const vkpt_prep_backend_t vulkan_prep_backend = {
	.map_staging = vulkan_map_staging,
	.unmap_staging = vulkan_unmap_staging,
	.ensure_primbuf_size = vkpt_vertex_buffer_ensure_primbuf_size,
	.load_sky_preset = vkpt_physical_sky_load_preset,
	.upload_envmap = vulkan_upload_envmap,
	.load_world = vulkan_load_world,
	.reserve_blood_staging = vkpt_blood_reserve_vk_staging,
	.set_q3_shaders = vulkan_set_q3_shaders,
};

const vkpt_prep_backend_t *vkpt_prep_backend = &vulkan_prep_backend;

/* QUAKE III SHADER CODE ON DEMAND, pt_q3_shaders: 1 = auto (default), 0 = never,
   2 = always.

   The Quake III features - q3_stages.glsl's shader programs, q3_sky.glsl's cloud
   layers, fog_q3.glsl's fog brushes, the map's own sun (q3map_sun), portals, the
   quad shell, alpha_glass and glass caustics - cost registers in the heavy passes
   even where a branch skips them: the compiler keeps room for the code a wave
   might run, so a Quake II map paid for them in occupancy (q3_program_material in
   the indirect and reflect bounces, the caustic code in direct lighting, the fog
   brushes in the god rays and froxel passes). Each shader now tests spec_q3, a
   specialization constant (shader/global_ubo.h); made with 0, the code is not in
   the pipeline at all.

   Decided from the frame: the world is a Quake III map, or the UBO or the material
   table has any of those features (a Quake II map can borrow glass caustics through
   a .mat, so the materials count wherever they are). A different answer switches the
   backend: Vulkan makes the path tracer's, the fog's and Flow's pipelines again (the
   GPU idles, as for reload_shader); D3D12 swaps to its other set of PSOs, made the
   first time it is wanted. Everything it looks at is fixed for a map, so it switches
   on the first frame of a map of the other kind, a `mat` edit, or this cvar. The
   pipelines start at 0, so Quake II maps never switch. 0 is for an A/B on a Quake III
   map: its sky clouds, fog brushes, sun, programs and portals are gone, the rest of
   the picture is right. */
static bool q3_content_present(const QVKUniformBuffer_t *ubo)
{
	const bsp_mesh_t *wm = &vkpt_refdef.bsp_mesh_world;

	if (wm->q3 || vkpt_q3_materials_in_use)
		return true;
	if (ubo->q3_sky_num_layers > 0 || ubo->map_sun_active || ubo->q3_quad_active)
		return true;
	for (int i = 0; i < MAX_FOG_VOLUMES && ubo->fog_volumes[i].is_active; i++)
		if (ubo->fog_volumes[i].is_active == 2)     // fog.c: a Quake III fog brush
			return true;
	for (int i = 0; i < wm->num_cameras; i++)
		if (wm->cameras[i].portal)
			return true;
	return false;
}

/* THE FOG'S OWN ANSWER (12-03). The fog's pipelines - god rays, their filter, the
   froxel grid's reservoir / spatial / scatter passes, Flow's ambient light - read
   only four of the features above: fog brushes, the map's own sun, Quake III sky
   clouds and stained glass (their spec_q3 0 builds are byte-identical to the 1
   builds with just those four compiled out: build/tools/spvstats/variants.py).
   A Doom 3 map has programs and caustic glass but none of the four, so it ran
   the fog's Quake III code for nothing: +0.1 ms in froxel reservoir + spatial at
   mc_underground's start (d3perf.cfg). */
/* The first thing that wants the code, for the switch's console line: a Quake II map
   with the code in pays ~1 ms for it, so the line names its cause. */
static const char *q3_content_reason(const QVKUniformBuffer_t *ubo, bool render_world, int mode)
{
	static char reason[MAT_NAME_MAX + 32];
	const bsp_mesh_t *wm = &vkpt_refdef.bsp_mesh_world;

	if (mode != 1)
		return mode >= 2 ? "pt_q3_shaders 2" : "pt_q3_shaders 0";
	if (!render_world)
		return vkpt_q3_materials_in_use ? "a model's material, no world" : "no world";
	if (wm->q3)
		return "a Quake III map";
	if (vkpt_q3_materials_in_use && vkpt_q3_materials_first >= 0) {
		const pbr_material_t *m = &r_materials[vkpt_q3_materials_first];
		Q_snprintf(reason, sizeof(reason), "material %s%s%s%s%s%s", m->name,
			m->q3_program ? " program" : "", m->alpha_glass ? " alpha_glass" : "",
			m->glass_caustic > 0.f ? " caustic" : "", m->caustic_ripple > 0.f ? " caustic_ripple" : "",
			m->stained_glass ? " stained_glass" : "");
		return reason;
	}
	if (ubo->q3_sky_num_layers > 0)
		return "Quake III sky layers";
	if (ubo->map_sun_active)
		return "the map's own sun";
	if (ubo->q3_quad_active)
		return "a quad shell";
	for (int i = 0; i < MAX_FOG_VOLUMES && ubo->fog_volumes[i].is_active; i++)
		if (ubo->fog_volumes[i].is_active == 2)
			return "a Quake III fog brush";
	for (int i = 0; i < wm->num_cameras; i++)
		if (wm->cameras[i].portal)
			return "a portal";
	return "nothing";
}

static bool q3_fog_content_present(const QVKUniformBuffer_t *ubo)
{
	if (ubo->q3_sky_num_layers > 0 || ubo->map_sun_active || vkpt_q3_stained_in_use)
		return true;
	for (int i = 0; i < MAX_FOG_VOLUMES && ubo->fog_volumes[i].is_active; i++)
		if (ubo->fog_volumes[i].is_active == 2)     // fog.c: a Quake III fog brush
			return true;
	return false;
}

/* A FRAME WITH NO WORLD - the player setup preview, the model grid - decides too,
   but only ever to switch the code ON, for its models' programs. It used to be
   left out altogether, so the menu drew whatever the last world frame had chosen:
   with no map, or a Quake II map or demo behind it, the code was out, and every
   Quake III skin drawn by a program showed its still picture instead - Sarge's
   krusade all fire (the stage under the skin), Phobos his scrolling fx layer,
   Uriel's and Xaero's faces their glow over the whole head, Crash's visor and
   Klesk's eyes frozen (Matt, 2026-11-17). It never switches OFF: a menu over a
   Quake III map would otherwise fight the world's frames, rebuilding the
   pipelines twice a frame. The two agree anyway, as vkpt_q3_materials_in_use
   counts every registered material, the preview's included. */
static void update_q3_shaders(const QVKUniformBuffer_t *ubo, bool render_world)
{
	static cvar_t *cvar_pt_q3_shaders = NULL;
	if (!cvar_pt_q3_shaders)
		cvar_pt_q3_shaders = Cvar_Get("pt_q3_shaders", "1", 0);

	const int mode = cvar_pt_q3_shaders->integer;
	bool want, want_fog;
	if (render_world) {
		want = mode >= 2 || (mode == 1 && q3_content_present(ubo));
		want_fog = mode >= 2 || (mode == 1 && q3_fog_content_present(ubo));
	} else {
		want = mode >= 2 || (mode == 1 && (vkpt_spec_q3 != 0 || vkpt_q3_materials_in_use));
		// a frame without a world keeps the fog's (it draws no fog), except for cvar 0 / 2
		want_fog = mode >= 2 || (mode == 1 && vkpt_spec_q3_fog != 0);
	}
	/* A model skin that would need the code is registered but not drawn (MODEL SKINS
	   COUNT WHEN DRAWN, vertex_buffer.c): its pipelines are made now, as the map
	   starts, so the frame it first appears on only swaps sets - not a half-second
	   stop in the middle of a bot match. Free once they exist. */
	if (render_world && mode == 1 && !want && vkpt_q3_materials_registered
		&& vkpt_prep_backend->prepare_q3_shaders)
		vkpt_prep_backend->prepare_q3_shaders(true, want_fog);

	if (((vkpt_spec_q3 != 0) == want && (vkpt_spec_q3_fog != 0) == want_fog)
		|| !vkpt_prep_backend->set_q3_shaders)
		return;
	// what asked for the code - a Quake II map turning it on costs ~1 ms (12-03)
	Com_Printf("Quake III code: path tracer %s, fog %s (%s)\n", want ? "in" : "out", want_fog ? "in" : "out",
		q3_content_reason(ubo, render_world, mode));
	vkpt_prep_backend->set_q3_shaders(want, want_fog);
}

/* STAINED GLASS SHAFTS IN THE GOD RAYS MARCH (pt_fog_window_march; global_ubo.h
   fog_window_in_march, god_rays.comp march_windows; Matt, 2026-12-11: "can we just
   use god rays so they look more stable?"). The window lights the march shades this
   frame, into the UBO by light_polys index as vertex_buffer.c lays the lights out -
   the map's own first, then the model lights (map7's windows are on brush entities).
   Those whose cluster the camera's can see; past MAX_FOG_WINDOWS the brightest for
   their distance. The grid leaves out exactly these, so a window over the limit
   keeps its grid fog as before. None - the old way - unless the cvar is on, fog is
   on at cl_fog 3 (the only mode whose grid shades a window at all), the grid runs
   (not in photo mode, whose own march samples windows unbiased), and
   pt_fog_froxel_reflect is not 1, where the march keeps every light for the
   reflections and must not lose its windows to this. */
static void fog_window_list(QVKUniformBuffer_t *ubo, bool run_froxel, const vec3_t camera)
{
	ubo->fog_num_windows = 0;
	if (!run_froxel || ubo->pt_fog_window_march == 0.f || ubo->fog_enable == 0 || ubo->fog_mode < 3
	    || (int)ubo->pt_fog_froxel_reflect == 1 || !bsp_world_model)
		return;

	const bsp_mesh_t *wm = &vkpt_refdef.bsp_mesh_world;
	// NULL: a map without vis data, or the camera outside the world - every window
	const byte *pvs = BSP_GetPvs(bsp_world_model, ubo->fog_camera_cluster);
	const int num_clusters = bsp_world_model->vis ? bsp_world_model->vis->numclusters : 0;

	int best_index[MAX_FOG_WINDOWS];
	float best_score[MAX_FOG_WINDOWS];
	int n = 0;
	for (int pass = 0; pass < 2; pass++)
	{
		const light_poly_t *lights = pass ? model_lights : wm->light_polys;
		const int count = pass ? num_model_lights : wm->num_light_polys;
		const int base = pass ? wm->num_light_polys : 0;
		for (int i = 0; i < count && base + i < MAX_LIGHT_POLYS; i++)
		{
			const light_poly_t *l = lights + i;
			if (l->type != DYNLIGHT_WINDOW)
				continue;
			if (pvs && (l->cluster < 0 || l->cluster >= num_clusters || !Q_IsBitSet(pvs, l->cluster)))
				continue;

			// off_center: 2 units into the room from the glass's middle
			vec3_t d;
			VectorSubtract(l->off_center, camera, d);
			const float score = max(max(l->color[0], l->color[1]), l->color[2])
			                  / (DotProduct(d, d) + 64.f * 64.f);

			// kept best first: drop the weakest when full
			int at = n;
			while (at > 0 && best_score[at - 1] < score)
				at--;
			if (at >= MAX_FOG_WINDOWS)
				continue;
			const int last = min(n, MAX_FOG_WINDOWS - 1);
			for (int k = last; k > at; k--)
			{
				best_index[k] = best_index[k - 1];
				best_score[k] = best_score[k - 1];
			}
			best_index[at] = base + i;
			best_score[at] = score;
			n = min(n + 1, MAX_FOG_WINDOWS);
		}
	}

	ubo->fog_num_windows = n;
	for (int k = 0; k < n; k++)
		ubo->fog_window_lights[k >> 2][k & 3] = (float)best_index[k];
}

/* THE ARCHITECTURE SETTLES (god_rays.c, pt_fog_sky_exposure_arch): the Doom 3
   models the fog's sky bake counts as solid (entity_t.d3_sky_bake) as one
   number - which, where, in what pose - so god_rays.c can tell when they move
   and when they have stopped. 0 = none, or the cvar off. */
static uint32_t sky_bake_hash(uint32_t h, const void* data, size_t size)
{
	const byte* b = data;
	for (size_t i = 0; i < size; i++)
		h = (h ^ b[i]) * 16777619u;     // FNV-1a
	return h;
}

static uint32_t sky_bake_signature(const refdef_t* fd)
{
	if (!cvar_pt_fog_sky_exposure_arch || !cvar_pt_fog_sky_exposure_arch->integer || !fd)
		return 0;
	uint32_t h = 2166136261u;
	bool any = false;
	for (int i = 0; i < fd->num_entities; i++)
	{
		const entity_t* e = fd->entities + i;
		if (!e->d3_sky_bake)
			continue;
		any = true;
		h = sky_bake_hash(h, &e->model, sizeof(e->model));
		h = sky_bake_hash(h, e->origin, sizeof(e->origin));
		h = sky_bake_hash(h, e->angles, sizeof(e->angles));
		if (e->joints && e->num_joints > 0)
			h = sky_bake_hash(h, e->joints, (size_t)e->num_joints * 12 * sizeof(float));
	}
	return any ? (h ? h : 1u) : 0u;
}

/* THE FRAME'S CPU HALF, shared with the D3D12 renderer: everything
   R_RenderFrame_RTX did before its first command buffer, except what is
   Vulkan's own (cpu_bench's screen, the async-fog queue switch, NVIDIA Flow).
   It fills vkpt_refdef - the UBO, the instance buffer, the light polys and the
   TLAS instance list - and the light and IQM staging, through
   vkpt_prep_backend. Returns false when there is nothing to render. */
bool
vkpt_prepare_frame(refdef_t *fd, int waterLevel, vkpt_frame_prep_t *prep)
{
	memset(prep, 0, sizeof(*prep));
	vkpt_refdef.fd = fd;
	bool render_world = (fd->rdflags & RDF_NOWORLDMODEL) == 0;
	prep->render_world = render_world;

	// what the gun in your hands is made of, for 'mat view_weapon' (material.c)
	if (render_world)
		MAT_NoteViewWeapon(fd);

	// Quake III surfaces that move (q3deform.c) are entities of their own, added
	// to the client's list for this frame - the client sets it afresh every frame
	if (render_world)
	{
		int num_entities = fd->num_entities;
		const entity_t *entities = vkpt_q3_deform_entities(fd->entities, &num_entities, fd->time);
		if (entities != fd->entities)
		{
			fd->entities = (entity_t *)entities;
			fd->num_entities = num_entities;
		}
	}

	static float previous_time = -1.f;

	float frame_time = min(1.f, max(0.f, fd->time - previous_time));
	previous_time = fd->time;

	/* Photo mode's free camera belongs to the world view. Run on the player setup
	   menu's no-world frame, it wrote the level's camera into the menu's refdef -
	   which the menu keeps, and never sets again - so the model was drawn from
	   wherever the player stood in the map: tiny and off to one side, and still
	   like that after photo mode was left. */
	if (render_world)
		vkpt_freecam_update(cls.frametime);

	/* waterLevel is RDF_UNDERWATER, the game's test at the PLAYER'S EYE. Once
	   photo mode's camera has moved off that eye it describes the wrong point:
	   a player under water forced MEDIUM_WATER (extinction, warp) onto a camera
	   flown out into the air. Ask the same question at the camera instead -
	   CL_PointContents covers moving brush water (func_water) as the game's
	   gi.pointcontents does, which the view-leaf lookup in prepare_ubo cannot. */
	const bool camera_detached = render_world && vkpt_freecam_detached();
	if (camera_detached)
		waterLevel = (cl.bsp && (CL_PointContents(fd->vieworg) & MASK_WATER)) ? 3 : 0;

	static unsigned previous_wallclock_time = 0;
	unsigned current_wallclock_time = Sys_Milliseconds();
	float frame_wallclock_time = (previous_wallclock_time != 0) ? (float)(current_wallclock_time - previous_wallclock_time) * 1e-3f : 0.f;
	previous_wallclock_time = current_wallclock_time;

	if (!temporal_frame_valid)
	{
		if (vkpt_refdef.fd && vkpt_refdef.fd->lightstyles)
			memcpy(vkpt_refdef.prev_lightstyles, vkpt_refdef.fd->lightstyles, sizeof(vkpt_refdef.prev_lightstyles));
		else
			memset(vkpt_refdef.prev_lightstyles, 0, sizeof(vkpt_refdef.prev_lightstyles));
	}

	mleaf_t* viewleaf = bsp_world_model ? BSP_PointLeaf(bsp_world_model->nodes, fd->vieworg) : NULL;
	
	bool sun_visible_prev = false;
	static float prev_adapted_luminance = 0.f;
	float adapted_luminance = 0.f;
	process_render_feedback(&fd->feedback, viewleaf, &sun_visible_prev, &adapted_luminance);

	// Sometimes, the readback returns 1.0 luminance instead of the real value.
	// Ignore these mysterious spikes.
	//
	/* ...AND ANY OTHER ONE-FRAME SPIKE (Matt, 2026-11-21: "sometimes when flow
	   explosions go off the whole screen kind of strobes brightly ... It
	   doesn't happen every time ... when I am killing lots of enemies with
	   rockets"). Everything that glows by the exposure is scaled by this one
	   number - Flow's fire and smoke, the explosion sprites, particles, the
	   beams' lights - so a wrong readback brightens all of them at once, for
	   a frame, and a fireball across the view takes the screen with it
	   through the bloom. The eye cannot move like that: tone_mapping_curve.comp
	   adapts at tm_exposure_speed_up 2 / _down 1 a second on log2, a few
	   hundredths of a stop a frame. So a value more than tm_readback_jump
	   times off the last one, either way, waits: if the next readback agrees
	   with it (a new map, a reset curve, the bots' 20x eye at a low frame
	   rate) it is taken a frame late; a lone one is dropped - and either way
	   it is in the console, with Flow's lights next to it, so the next flash
	   says whether this was it. NOT SEEN TO HAPPEN: a guard and a witness. */
	{
		static float pending_luminance = 0.f;
		static unsigned last_report;
		const float jump = Cvar_ClampValue(cvar_tm_readback_jump, 0.f, 1000.f);

		if (adapted_luminance == 1.0f || !(adapted_luminance >= 0.f) || !isfinite(adapted_luminance)) {
			// the old spike, or nothing a luminance can be
		} else if (jump <= 1.f || prev_adapted_luminance <= 0.f || adapted_luminance <= 0.f
			|| (adapted_luminance <= prev_adapted_luminance * jump && adapted_luminance * jump >= prev_adapted_luminance)) {
			prev_adapted_luminance = adapted_luminance;
			pending_luminance = 0.f;
		} else if (pending_luminance > 0.f
			&& adapted_luminance <= pending_luminance * jump && adapted_luminance * jump >= pending_luminance) {
			// two in a row: the exposure really is there
			prev_adapted_luminance = adapted_luminance;
			pending_luminance = 0.f;
		} else {
			const unsigned now = Sys_Milliseconds();
			if (now - last_report >= 500u) {
				char flow_lights[160];
				last_report = now;
				vkpt_flow_describe_lights(flow_lights, sizeof(flow_lights));
				Com_WPrintf("Exposure readback %.5f after %.5f (x%.1f) in one frame - held back a frame. %s\n",
					adapted_luminance, prev_adapted_luminance, adapted_luminance / prev_adapted_luminance, flow_lights);
			}
			pending_luminance = adapted_luminance;
		}
	}
	
	if (prev_adapted_luminance <= 0.f)
		prev_adapted_luminance = 0.005f;

	LOG_FUNC();
	if (!vkpt_refdef.bsp_mesh_world_loaded && render_world)
	{
		drs_last_frame_world = false;
		return false;
	}

	vec3_t sky_matrix[3];
	prepare_sky_matrix(fd->time, sky_matrix);

	sun_light_t sun_light = { 0 };
	if (render_world)
	{
		vkpt_evaluate_sun_light(&sun_light, sky_matrix, fd->time);

		/* THE SUN'S VISIBILITY IS A THRESHOLDED READBACK OF THE PREVIOUS FRAME,
		   which makes this a feedback loop: sun_visible_prev is
		   `readback.sun_luminance > 0` taken from the frame before last. Gating the
		   sun light on it means the sun's own contribution decides whether the sun
		   is lit next frame, and near the threshold that has no fixed point - it
		   limit-cycles, with a period set by the readback latency.

		   pt_sun_vis_feedback 0 breaks the loop (trust this frame's own evaluation)
		   so the fog oscillation can be A/B'd against it. 1 = the old behaviour. */
		if (!vkpt_physical_sky_needs_update()
		    && Cvar_Get("pt_sun_vis_feedback", "1", CVAR_ARCHIVE)->integer)
			sun_light.visible = sun_light.visible && sun_visible_prev;
	}

	reference_mode_t ref_mode;
	evaluate_reference_mode(&ref_mode);
	evaluate_taa_settings(&ref_mode);
	
	/* A page with `style --clear-view` (HDR settings) is set by eye against the
	   picture behind it, so it gets the world as it plays: no pause blur, no HDR
	   dimming under the menu. */
	const bool menu_clear_view = uis.menuDepth > 0 && uis.activeMenu && uis.activeMenu->clear_view;
	qvk.frame_menu_mode = cl_paused->integer == 1 && uis.menuDepth > 0 && render_world && !menu_clear_view;
	qvk.frame_ui_blur = render_world ? SCR_ItemWheelBlur() : 0.f;

	// Quake II animates wall textures twice a second, Quake 1 five times
	const float world_anim_rate = (vkpt_refdef.bsp_mesh_world_loaded && vkpt_refdef.bsp_mesh_world.q1) ? 5.f : 2.f;
	int new_world_anim_frame = (int)(fd->time * world_anim_rate);
	bool update_world_animations = (new_world_anim_frame != world_anim_frame);
	world_anim_frame = new_world_anim_frame;
	if (update_world_animations)
		world_anim_steps++;





	num_model_lights = 0;
	EntityUploadInfo upload_info = { 0 };
	vkpt_pt_reset_instances();
	vkpt_shadow_map_reset_instances();
	// The static world FIRST in the TLAS instance list (it was after the entities
	// until 11-06; nothing reads an instance's position in the list - the tables
	// are written with it): a partitioned TLAS keeps the first
	// vkpt_pt_num_world_instances in its global partition, and the entities after
	// them keep their indices from frame to frame (ptlas.h).
	if (bsp_world_model && render_world)
	{
		// AS_FLAG_WORLD_STATIC rides along with AS_FLAG_OPAQUE on the static world
		// only (brush models copy geom_opaque's mask, so it is set here rather than
		// there), for the sky-exposure bake - see constants.h.
		vkpt_pt_instance_model_blas(&vkpt_refdef.bsp_mesh_world.geom_opaque,      g_identity_transform, VERTEX_BUFFER_WORLD, -1, AS_FLAG_OPAQUE | AS_FLAG_WORLD_STATIC);
		vkpt_pt_instance_model_blas(&vkpt_refdef.bsp_mesh_world.geom_transparent, g_identity_transform, VERTEX_BUFFER_WORLD, -1, 0);
		vkpt_pt_instance_model_blas(&vkpt_refdef.bsp_mesh_world.geom_masked,      g_identity_transform, VERTEX_BUFFER_WORLD, -1, AS_FLAG_OPAQUE | AS_FLAG_WORLD_STATIC);
		vkpt_pt_instance_model_blas(&vkpt_refdef.bsp_mesh_world.geom_sky,         g_identity_transform, VERTEX_BUFFER_WORLD, -1, 0);
		vkpt_pt_instance_model_blas(&vkpt_refdef.bsp_mesh_world.geom_custom_sky,  g_identity_transform, VERTEX_BUFFER_WORLD, -1, 0);
	}
	vkpt_pt_mark_world_instances();
	CPUPROF_DETAIL_BEGIN(ENT_PREP);	// the profiler's CPU breakdown (cpuprof.h)
	prepare_entities(&upload_info);
	num_fog_flow_lights = 0;
	if (bsp_world_model && render_world)
	{
		vkpt_build_beam_lights(model_lights, &num_model_lights, MAX_MODEL_LIGHTS, bsp_world_model, fd->entities, fd->num_entities, prev_adapted_luminance, light_entity_ids[entity_frame_num], &num_model_lights);
		// the Flow plasma beams', as the rail's beam above (pt_flow_heatbeam_light);
		// before Flow's own lights, so the smoke's probes see them
		vkpt_flow_beam_lights(model_lights, &num_model_lights, MAX_MODEL_LIGHTS, bsp_world_model, light_entity_ids[entity_frame_num]);
		// Doom 3's sparks (r_quad_t R_QUAD_EMIT, pt_spark_lights)
		vkpt_build_quad_lights(model_lights, &num_model_lights, MAX_MODEL_LIGHTS, bsp_world_model, prev_adapted_luminance, light_entity_ids[entity_frame_num]);
		add_dlights(vkpt_refdef.fd->dlights, vkpt_refdef.fd->num_dlights, model_lights, &num_model_lights, MAX_MODEL_LIGHTS, bsp_world_model, light_entity_ids[entity_frame_num], true);
		// 'mat author''s flashlight, at the free camera (moved there above, by
		// vkpt_freecam_update); before Flow's, which must stay the last lights
		dlight_t author_light;
		if (MAT_AuthorCameraLight(vkpt_refdef.fd, &author_light))
			add_dlights(&author_light, 1, model_lights, &num_model_lights, MAX_MODEL_LIGHTS, bsp_world_model, light_entity_ids[entity_frame_num], false);

		// What NVIDIA Flow's fire and plasma give off (pt_flow_lighting), from
		// the glow two frames ago - see flow_lights_collect.
		dlight_t flow_lights[FLOW_MAX_LIGHTS];
		const int num_flow_lights = vkpt_flow_lights(flow_lights, FLOW_MAX_LIGHTS);
		const int first_flow_light = num_model_lights;
		add_dlights(flow_lights, num_flow_lights, model_lights, &num_model_lights, MAX_MODEL_LIGHTS, bsp_world_model, light_entity_ids[entity_frame_num], false);
		// The smoke's probes of the world's light leave these out - the smoke
		// has them already. They are the last of the model lights, and stay so:
		// partition_bmodel_lights moves only the BSP-bound ones, to the front.
		vkpt_flow_set_env(bsp_world_model, vkpt_refdef.bsp_mesh_world.num_light_polys + first_flow_light, num_model_lights - first_flow_light);
		// ... and the froxel fog reads them every frame (pt_fog_dyn_smooth)
		num_fog_flow_lights = num_model_lights - first_flow_light;
	}
	else if (!render_world)
	{
		// The player setup menu lights its model with dlights. Upstream passed them
		// in the UBO; here every light goes through the cluster lists, and this used
		// to run only with a world, so the menu model got none and showed nothing
		// but its own emissives. Without a BSP they all go into list 0, which
		// fill_model_instance gives every no-world instance.
		add_dlights(vkpt_refdef.fd->dlights, vkpt_refdef.fd->num_dlights, model_lights, &num_model_lights, MAX_MODEL_LIGHTS, NULL, light_entity_ids[entity_frame_num], false);
	}
	CPUPROF_DETAIL_END(ENT_PREP);

	CPUPROF_DETAIL_BEGIN(LIGHT_MATCH);
	partition_bmodel_lights();
	update_mlight_prev_to_current();
	CPUPROF_DETAIL_END(LIGHT_MATCH);
	vkpt_prep_backend->ensure_primbuf_size(upload_info.num_prims);

	QVKUniformBuffer_t *ubo = &vkpt_refdef.uniform_buffer;
	prepare_ubo(fd, viewleaf, &ref_mode, sky_matrix, render_world, waterLevel);
	ubo->prev_adapted_luminance = prev_adapted_luminance;

	// Tell the fog march how many model lights this frame has. Model lights are
	// packed contiguously after the static ones, so the range it reads is
	// [num_static_lights, +fog_num_model_lights). This must come AFTER both
	// add_dlights() (which builds the count) and prepare_ubo() (which would
	// otherwise overwrite it), and before the UBO is uploaded to staging.
	ubo->fog_num_model_lights = num_model_lights;
	ubo->fog_num_bmodel_lights = num_bmodel_lights;
	ubo->fog_num_exact_lights = num_exact_lights;
	ubo->fog_num_flow_lights = num_fog_flow_lights;
	// Doom 3's heat haze, for the eye's rays to bend through (pt_heat_haze)
	vkpt_haze_fill_ubo(ubo);

	// How long the frame just rendered took, for the froxel grid's temporal
	// blend. Same fallback the tone mapper uses below: fd->time stops advancing
	// while the game is paused, and a blend weight derived from a zero delta
	// would freeze the volume at whatever it happened to be holding.
	ubo->fog_frame_time = (frame_time > 0.f) ? frame_time : frame_wallclock_time;

	/* THE FOG AFTER A CAMERA CUT - pt_fog_froxel_cut (Matt, 2026-12-01: "when I do
	   a camera cut the fog is really slow to converge until I start moving the
	   camera again").

	   The froxel grid blends each cell with LAST frame's volume at that point, at
	   pt_fog_froxel_history 0.99 - about 1.7 s. After a cut, every cell whose new
	   position still lands inside the old view's frustum fetches the OLD VIEW's
	   fog from there and keeps 99% of it, so the new shot fades in over seconds.
	   Moving the camera hides it: cells pushed outside the old frustum fail the
	   reprojection and start from this frame. Nothing ever told the grid that the
	   history was void - RTX Remix resets its volumetrics on exactly this
	   (resetHistory), Q2RTX had no reset path at all.

	   So: a cut restarts the count, and the blend keeps at most n/(n+1) of the
	   history n frames after it - the cut frame is this frame alone, then a plain
	   running mean (1/2, 2/3, ...) until it reaches the normal weight. A cut is a
	   new map, a jump of more than 192 units in one frame, or the view turning
	   more than 45 degrees in one frame (a Doom 3 cinematic's next shot, a
	   teleport, a respawn). A false alarm - a hard flick - only restarts the mean,
	   on cells that mostly failed the reprojection anyway. Both renderers (this is
	   the shared frame prep). 0 = the old blend. */
	if (render_world)
	{
		static cvar_t *cvar_pt_fog_froxel_cut = NULL;
		static vec3_t cut_prev_org, cut_prev_fwd;
		static const bsp_t *cut_prev_world = NULL;
		static float frames_since_cut = 0.f;
		if (!cvar_pt_fog_froxel_cut)
			cvar_pt_fog_froxel_cut = Cvar_Get("pt_fog_froxel_cut", "1", 0);

		vec3_t fwd;
		AngleVectors(fd->viewangles, fwd, NULL, NULL);
		const bool cut = cut_prev_world != bsp_world_model
		              || Distance(fd->vieworg, cut_prev_org) > 192.f
		              || DotProduct(fwd, cut_prev_fwd) < 0.7071f;
		frames_since_cut = cut ? 0.f : (frames_since_cut < 1e6f ? frames_since_cut + 1.f : 1e6f);
		VectorCopy(fd->vieworg, cut_prev_org);
		VectorCopy(fwd, cut_prev_fwd);
		cut_prev_world = bsp_world_model;

		ubo->fog_history_frames = cvar_pt_fog_froxel_cut->integer ? frames_since_cut : 1e6f;
	}
	else
		ubo->fog_history_frames = 1e6f;

	// THE UNDERWATER SCREEN WARP - strength only; the warp itself lives in
	// water_warp.glsl and is applied to the primary ray in primary_rays.rgen.
	//
	// What goes to the shader is an EASED 0..1, not the boolean `medium`. The
	// warp displaces every pixel's sample position, so switching it on in one
	// frame moves the entire image at once: A-SVGF would survive it, but DLSS
	// gets a frame whose motion vectors describe a jump nothing predicted, and
	// breaking the surface flashes. A sixth of a second of ramp instead reads as
	// the water closing over the lens, and the _prev pair below keeps the motion
	// vectors honest while the ramp is running.
	//
	// prepare_ubo has already set `medium` from the view leaf's contents plus
	// waterLevel, which is the same condition the original games' RDF_UNDERWATER
	// is set on - so this follows the game, not the renderer's own guess.
	{
		static float warp_strength = 0.f;
		static float warp_time = -1.f;

		const float prev_strength = warp_strength;
		const float prev_time = warp_time;

		// A jump in game time is a level load, a demo seek or a long hitch:
		// there is no history to interpolate from, so snap and say so.
		const bool continuous = (warp_time >= 0.f) && (fabsf(ubo->time - warp_time) < 1.f);

		const float target = (ubo->pt_water_warp > 0.f && ubo->medium != MEDIUM_NONE) ? 1.f : 0.f;
		const float dt = ubo->fog_frame_time;

		if (continuous && ubo->pt_water_warp_fade > 0.f && dt > 0.f)
		{
			// Exponential ease. Written against dt rather than per frame so the
			// ramp takes the same 1/rate seconds at 30fps and at 300.
			warp_strength += (target - warp_strength) * (1.f - expf(-ubo->pt_water_warp_fade * dt));
		}
		else
			warp_strength = target;

		// Settle exactly. The shader early-outs on strength <= 0, and an
		// asymptote that never quite reaches zero would keep every pixel paying
		// for a pair of sines for the rest of the map.
		if (fabsf(warp_strength - target) < 1e-3f)
			warp_strength = target;

		ubo->water_warp = warp_strength;
		ubo->water_warp_prev = continuous ? prev_strength : warp_strength;
		ubo->time_prev = continuous ? prev_time : ubo->time;

		warp_time = ubo->time;
	}

	/* WATERLOG - `developer 1`, printed only when something CHANGES.

	   The two eased ramps above and the `medium` they both come off are the
	   whole state of "the eye is under water", and every symptom of getting it
	   wrong looks the same from the outside: the warp not arriving, the warp not
	   leaving, and the fog gate firing on dry land all read as "the water effects
	   are broken". This separates them in one line, and costs nothing when off.

	   On CHANGE only, and quantised, because both strengths are continuous - an
	   every-frame print would be its own performance change, which is exactly the
	   trap pt_fog_log 1 documents a few hundred lines up. */
	{
		// Fetched here rather than taken from the common `developer`, which the
		// refresh module does not link against - the same way the FOGMODE probe
		// above reaches pt_fog_log.
		static cvar_t *wl_dev; if (!wl_dev) wl_dev = Cvar_Get("developer", "0", 0);
		static int last_medium = -1;
		static int last_warp = -1;
		static int last_sub = -1;

		int warp_q = (int)(ubo->water_warp * 20.f + 0.5f);
		int sub_q  = ubo->fog_enable;

		if (wl_dev->integer && (ubo->medium != last_medium || warp_q != last_warp || sub_q != last_sub))
		{
			Com_Printf("WATERLOG medium=%d water_warp=%.3f fog_enable=%d "
			            "pt_water_warp=%.0f amp=%.4f fade=%.1f dt=%.4f\n",
			            ubo->medium, ubo->water_warp, ubo->fog_enable,
			            ubo->pt_water_warp, ubo->pt_water_warp_amp,
			            ubo->pt_water_warp_fade, ubo->fog_frame_time);
			last_medium = ubo->medium;
			last_warp = warp_q;
			last_sub = sub_q;
		}
	}

	// The screen blend is the player's eye too (liquid tint, damage and pickup
	// flashes), so it goes once photo mode's camera has left that eye.
	if (cvar_tm_blend_enable->integer && !camera_detached)
		Vector4Copy(fd->blend, ubo->fs_blend_color);
	else
		Vector4Set(ubo->fs_blend_color, 0.f, 0.f, 0.f, 0.f);

	ubo->weapon_left_handed = upload_info.weapon_left_handed;

	vkpt_physical_sky_update_ubo(ubo, &sun_light, render_world);
	vkpt_q3_sky_upload(ubo, fd->time);
	// a Quake 1 sky's light: its scale, which the shader multiplies the clouds
	// by, times pt_q1_sky_light (the cloud height's size; prepare_ubo divides
	// both back out of the sky as seen)
	if (q1_sky_shown() && ubo->q3_sky_cloud_height < 0.f)
		ubo->q3_sky_cloud_height = -q1_sky_scale * q1_sky_light();
	vkpt_q3_quad_upload(ubo, fd->time);
	vkpt_bloom_update(ubo, frame_time, ubo->medium != MEDIUM_NONE, qvk.frame_menu_mode, qvk.frame_ui_blur);
	vkpt_motion_blur_update(frame_time);

	if(update_world_animations)
		bsp_mesh_animate_light_polys(&vkpt_refdef.bsp_mesh_world);
	vec3_t sky_radiance;
	VectorScale(avg_envmap_color, ubo->pt_env_scale, sky_radiance);
	if (q1_sky_shown()) {
		vec3_t tint;
		q1_sky_light_tint(tint);
		VectorScale(sky_radiance, q1_sky_light(), sky_radiance);
		for (int i = 0; i < 3; i++)
			sky_radiance[i] *= tint[i];
	}
	// THE KEPT LISTS AND THIS FRAME'S: how many of them are kept (partition_bmodel_lights)
	vkpt_light_lists_split(num_kept_lights);
	vkpt_light_buffer_upload_to_staging(render_world, &vkpt_refdef.bsp_mesh_world, bsp_world_model, num_model_lights, model_lights, sky_radiance);
	// LIGHT PINS (vertex_buffer.c): where the table the lists were staged with is
	vkpt_light_pins(&ubo->light_pin_base, &ubo->light_pin_slots);
	/* THE DECAL WALK ONLY WHERE THERE ARE DECALS (12-03): primary_rays'
	   skip_multiply_decals reads the hit's material on every pixel to see whether
	   it is a Doom 3 multiply or glow decal - on every map, ~0.2 ms at
	   mc_underground's start. With no such material registered it cannot find
	   one, so it is off: lossless. The table was just built (above). */
	if (!vkpt_d3_decals_in_use)
		ubo->pt_d3_decal_multiply = 0;

	float shadowmap_view_proj[16];
	float shadowmap_depth_scale;
	vkpt_shadow_map_setup(
		&sun_light,
		vkpt_refdef.bsp_mesh_world.world_aabb.mins,
		vkpt_refdef.bsp_mesh_world.world_aabb.maxs,
		shadowmap_view_proj,
		&shadowmap_depth_scale,
		ref_mode.enable_accumulation && num_accumulated_frames > 1);

	// THE ARCHITECTURE SETTLES (god_rays.c): where the Doom 3 models the fog's
	// sky bake counts stand now - before prepare_ubo decides what is baked
	// (not the menu's model view, which has none of them)
	if (render_world)
		vkpt_sky_exposure_architecture(sky_bake_signature(fd));

	vkpt_god_rays_prepare_ubo(
		ubo,
		&vkpt_refdef.bsp_mesh_world.world_aabb,
		*ubo->P,
		*ubo->V,
		shadowmap_view_proj,
		shadowmap_depth_scale);

	// `cpu_bench` takes its scene from this frame, once the sun, the sky scale,
	// the light styles and the fog's UBO fields are all settled; the GPU still
	// renders this one.
	if (render_world && vkpt_cpu_trace_capture_pending())
		vkpt_cpu_trace_capture(fd, bsp_world_model, &sun_light, (const vec3_t*)sky_matrix, ubo->pt_env_scale,
			prev_adapted_luminance, readback_sun_luminance, readback_sky_luminance, ubo);

	bool god_rays_enabled = vkpt_god_rays_enabled(&sun_light) && render_world;
	// the filter's Quake III fog brushes, which reflect_refract's later bounces continue
	ubo->fog_filter_active = god_rays_enabled ? 1 : 0;
	// the path tracer counts its rays while photo mode's stats panel is up (RAY COUNT)
	ubo->count_rays = ray_count_wanted() ? 1 : 0;
	// the arcade machine's screen through its tube (material.c THE ARCADE MACHINE'S TUBE)
	vkpt_d3_gui_crt_ubo(&ubo->crt_screen_texture, &ubo->crt_screen_mode);
	// (the two slots after them are fog_num_exact_lights and fog_num_flow_lights,
	// set with the fog's counts)

	// Photo mode fog (fog_accum_march in global_ubo.h): the march runs at
	// full resolution and the filter reads it per pixel, so the froxel grid
	// is never sampled and is not dispatched at all.
	const bool fog_accum_march = ref_mode.enable_accumulation
	                           && (cvar_pt_fog_accum_march->value != 0.f || is_pure_accumulation_active());

	// [froxel grid] the map fog's cheap path.
	const bool run_froxel = god_rays_enabled && vkpt_froxel_enabled() && !fog_accum_march;

	// the window lights the march shades instead of the grid (pt_fog_window_march)
	fog_window_list(ubo, run_froxel, fd->vieworg);

	/* THE MARCH NOBODY READS, pt_fog_march_skip (default 1; 0 = always march).

	   god_rays_filter.comp throws the march away (`result = grid`) for EVERY
	   pixel when the map's fog is on, the grid is on, the march is not carrying
	   the sun (fog_sun_in_march: physical sky or a map's own sun), photo mode is not marching
	   per pixel, and pt_fog_froxel_reflect is not 1 (the only mode that keeps the
	   march for reflection pixels). That is every skybox map with fog, and both
	   march passes were still dispatched there: ~0.3 ms for an image the filter
	   overwrites. The march writes nothing else (only GODRAYS_INTERMEDIATE, the
	   ASVGF_COLOR alias, which compositing rewrites before anything else reads
	   it), so skipping it is lossless. MUST MATCH fog_march_discarded() in
	   global_ubo.h, which skips the filter's 5x5 upsample of it. */
	static cvar_t *cvar_pt_fog_march_skip = NULL;
	if (!cvar_pt_fog_march_skip)
		cvar_pt_fog_march_skip = Cvar_Get("pt_fog_march_skip", "1", 0);
	const bool god_rays_march_discarded = cvar_pt_fog_march_skip->integer != 0
		&& ubo->fog_enable != 0
		&& ubo->pt_fog_froxel > 0.f
		&& (int)ubo->pt_fog_froxel_reflect != 1
		&& !(ubo->temporal_blend_factor > 0.f && ubo->pt_fog_accum_march != 0.f)
		&& ubo->environment_type != ENVIRONMENT_DYNAMIC
		&& !ubo->map_sun_active    // a Quake III map's sun: the march carries it too
		&& ubo->fog_num_windows == 0;   // ... and the window shafts (fog_window_list)

	// the pipelines with or without the Quake III code, from what this frame has
	// (after the material table, the sky, the sun and the fog brushes are in)
	update_q3_shaders(ubo, render_world);

	prep->frame_time = frame_time;
	prep->frame_wallclock_time = frame_wallclock_time;
	prep->update_world_animations = update_world_animations;
	prep->ref_mode = ref_mode;
	prep->upload_info = upload_info;
	prep->sun_light = sun_light;
	memcpy(prep->shadowmap_view_proj, shadowmap_view_proj, sizeof(prep->shadowmap_view_proj));
	prep->shadowmap_depth_scale = shadowmap_depth_scale;
	prep->god_rays_enabled = god_rays_enabled;
	prep->fog_accum_march = fog_accum_march;
	prep->run_froxel = run_froxel;
	prep->god_rays_march_discarded = god_rays_march_discarded;
	prep->blood_model_instance = blood_model_instance_idx;
	prep->bsp = bsp_world_model;
	// a frame the cache sits out queues a clear for the next one it runs in
	prep->sharc_active = sharc_active(&ref_mode);
	prep->sharc_clear = sharc_clear_pending;
	sharc_clear_pending = !prep->sharc_active;
	// photon caustics: decided by the emitter list vkpt_light_buffer_upload_to_staging built
	prep->caustics_active = vkpt_caustics_frame(&prep->caustic_photons);
	prep->caustics_clear = caustics_clear_pending;
	caustics_clear_pending = !prep->caustics_active;
	// what this frame was, for profiler_log (profiler.c PROFILER_LOG)
	vkpt_profiler_note_frame(fd, &upload_info, ubo);
	return true;
}

/* renders the map ingame */
void
R_RenderFrame_RTX(refdef_t *fd, int waterLevel)
{
	if (!qvk.swap_chain)
		return;

	vkpt_refdef.fd = fd;
	bool render_world = (fd->rdflags & RDF_NOWORLDMODEL) == 0;

	/* cpu_bench owns the screen while it runs and while its result is up: the
	   frame is the CPU's picture, drawn as a 2D pic, and the GPU renders no world.
	   The player setup menu's no-world frames still render as usual. */
	if (render_world && vkpt_cpu_trace_active())
	{
		vkpt_cpu_trace_draw();
		return;
	}

	vkpt_frame_prep_t prep;
	CPUPROF_DETAIL_BEGIN(SCENE);	// the profiler's CPU breakdown (cpuprof.h)
	const bool prepared = vkpt_prepare_frame(fd, waterLevel, &prep);
	CPUPROF_DETAIL_END(SCENE);
	if (!prepared)
		return;

	QVKUniformBuffer_t *ubo = &vkpt_refdef.uniform_buffer;
	const float frame_time = prep.frame_time;
	const float frame_wallclock_time = prep.frame_wallclock_time;
	const bool update_world_animations = prep.update_world_animations;
	const reference_mode_t ref_mode = prep.ref_mode;
	EntityUploadInfo upload_info = prep.upload_info;
	float *shadowmap_view_proj = prep.shadowmap_view_proj;
	const bool god_rays_enabled = prep.god_rays_enabled;
	const bool fog_accum_march = prep.fog_accum_march;
	const bool run_froxel = prep.run_froxel;
	const bool god_rays_march_discarded = prep.god_rays_march_discarded;

	/* ASYNC COMPUTE, pt_async_compute (default 0 = everything on the graphics
	   queue, exactly as before; 1 = the froxel fog on the compute queue).

	   MEASURED 2026-09-27, 5070 Ti, pt_dlss 5, 2560x1440, 3 runs per arm
	   (fogtmp/auto/async_bench.py): no gain. GPU frame base1 12.77 -> 12.70 ms,
	   xswamp 12.50 -> 12.65 ms (one outlier; 12.51 -> 12.41 without it). The
	   overlap is real but the GPU is already full: BVH build +37% and reflect/
	   refract 1 +53% absorb what the fog stops costing. Hence off by default.

	   The froxel grid is ~1.3 ms of compute that no ray tracing pass reads until
	   the god rays filter, so it moves to the compute queue and overlaps them:

	     graphics  [clears, UBO copy, sky] ->fog_inputs_ready
	               [blood, instancing, BVH, shadow map, primary] ->primary_finished
	               [god rays march, reflect/refract 1, god rays march 2]
	               wait fog_finished -> [god rays filter, reflect/refract 2, lighting]
	     compute   wait fog_inputs_ready -> [ReSTIR reservoir, spatial]
	               wait primary_finished -> [scatter, integrate] ->fog_finished

	   The waits are at COMPUTE_SHADER: every consumer on either side is a
	   compute dispatch (ray query mode) - and in pipeline mode the filter, the
	   first reader of the fog, is still a compute dispatch.

	   Cross-frame ordering needs nothing new. All froxel passes stay on one
	   queue, so the existing pt_fog_xframe_barrier orders them; and each frame's
	   graphics work waits fog_finished before its filter, so the next frame's
	   shadow-map redraw (after pt_fog_smap_war on the graphics queue) is chained
	   behind this frame's scatter reads through that wait. Switching the cvar
	   moves the fog between queues, which that barrier cannot order across, so a
	   switch drains the device once. */
	static cvar_t *cvar_pt_async_compute = NULL;
	if (!cvar_pt_async_compute)
		cvar_pt_async_compute = Cvar_Get("pt_async_compute", "0", 0);
	const bool async_fog = run_froxel && qvk.async_compute_available
	                     && cvar_pt_async_compute->integer != 0;
	{
		static bool prev_async_fog = false;
		if (async_fog != prev_async_fog)
			vkpt_device_wait_idle();
		prev_async_fog = async_fog;
	}

	/* NVIDIA Flow's fire and smoke (flow.c). Flow submits its simulation to
	   the graphics queue itself, so it goes in ahead of every submission below
	   and the primary rays read a finished volume; and it writes this frame's
	   global texture descriptors, which has to happen before any command
	   buffer of the frame binds them. */
	CPUPROF_DETAIL_BEGIN(FLOW);
	vkpt_flow_update(fd, render_world);
	CPUPROF_DETAIL_END(FLOW);

	VkSemaphore transfer_semaphores[VKPT_MAX_GPUS];
	VkSemaphore trace_semaphores[VKPT_MAX_GPUS];
	VkSemaphore prev_trace_semaphores[VKPT_MAX_GPUS];
	VkPipelineStageFlags wait_stages[VKPT_MAX_GPUS];
	uint32_t device_indices[VKPT_MAX_GPUS];
	uint32_t all_device_mask = (1 << qvk.device_count) - 1;
	bool* prev_trace_signaled = &qvk.semaphores[PREV_FRAME_INDEX(qvk.current_frame_index)][0].trace_signaled;
	bool* curr_trace_signaled = &qvk.semaphores[qvk.current_frame_index][0].trace_signaled;

	{
		// Transfer the light buffer from staging into device memory.
		// Previous frame's tracing still uses device memory, so only do the copy after that is finished.
		
		VkCommandBuffer transfer_cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_transfer);
		VkCommandBuffer trace_cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_graphics);

		const VkClearColorValue emptyColor = {
		.float32[0] = 0.0f,
		.float32[1] = 0.0f,
		.float32[2] = 0.0f,
		.float32[3] = 0.0f
			};

		const VkImageSubresourceRange subresource_range_reflect = {
			.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
			.levelCount = 1,
			.layerCount = 1
		};
		VkImageSubresourceRange reflectRange = subresource_range_reflect;
		VkImageSubresourceRange specularRange = subresource_range_reflect;

		vkCmdClearColorImage(trace_cmd_buf, qvk.images[VKPT_IMG_PT_REFLECT_MOTION], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &emptyColor, 1, &reflectRange);

		IMAGE_BARRIER(trace_cmd_buf,
			.image = qvk.images[VKPT_IMG_PT_REFLECT_MOTION],
			.subresourceRange = subresource_range_reflect,
			.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
			.dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
			.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			.newLayout = VK_IMAGE_LAYOUT_GENERAL,
			);

		vkCmdClearColorImage(trace_cmd_buf, qvk.images[VKPT_IMG_PT_ALBEDO], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &emptyColor, 1, &reflectRange);

		IMAGE_BARRIER(trace_cmd_buf,
			.image = qvk.images[VKPT_IMG_PT_ALBEDO],
			.subresourceRange = subresource_range_reflect,
			.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
			.dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
			.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			.newLayout = VK_IMAGE_LAYOUT_GENERAL,
			);

		// VKPT_IMG_PT_RAY_LENGTH is no longer cleared or written: its only reader
		// (indirect_lighting.rgen) has been commented out for a long time.

		vkCmdClearColorImage(trace_cmd_buf, qvk.images[VKPT_IMG_PT_ROUGHNESS], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &emptyColor, 1, &reflectRange);

		IMAGE_BARRIER(trace_cmd_buf,
			.image = qvk.images[VKPT_IMG_PT_ROUGHNESS],
			.subresourceRange = subresource_range_reflect,
			.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
			.dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
			.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			.newLayout = VK_IMAGE_LAYOUT_GENERAL,
			);


		vkCmdClearColorImage(trace_cmd_buf, qvk.images[VKPT_IMG_PT_NORMAL], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &emptyColor, 1, &reflectRange);

		IMAGE_BARRIER(trace_cmd_buf,
			.image = qvk.images[VKPT_IMG_PT_NORMAL],
			.subresourceRange = subresource_range_reflect,
			.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
			.dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
			.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			.newLayout = VK_IMAGE_LAYOUT_GENERAL,
			);






		vkCmdClearColorImage(trace_cmd_buf, qvk.images[VKPT_IMG_PT_SPECULAR_ALBEDO], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &emptyColor, 1, &reflectRange);

		IMAGE_BARRIER(trace_cmd_buf,
			.image = qvk.images[VKPT_IMG_PT_SPECULAR_ALBEDO],
			.subresourceRange = subresource_range_reflect,
			.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
			.dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
			.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			.newLayout = VK_IMAGE_LAYOUT_GENERAL,
			);


		vkCmdClearColorImage(trace_cmd_buf, qvk.images[VKPT_IMG_PT_BEFORE_TRANSPARENT], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &emptyColor, 1, &reflectRange);

		IMAGE_BARRIER(trace_cmd_buf,
			.image = qvk.images[VKPT_IMG_PT_BEFORE_TRANSPARENT],
			.subresourceRange = subresource_range_reflect,
			.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
			.dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
			.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			.newLayout = VK_IMAGE_LAYOUT_GENERAL,
			);


		vkCmdClearColorImage(trace_cmd_buf, qvk.images[VKPT_IMG_PT_RAYLENGTH_DIFFUSE], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &emptyColor, 1, &reflectRange);

		IMAGE_BARRIER(trace_cmd_buf,
			.image = qvk.images[VKPT_IMG_PT_RAYLENGTH_DIFFUSE],
			.subresourceRange = subresource_range_reflect,
			.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
			.dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
			.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			.newLayout = VK_IMAGE_LAYOUT_GENERAL,
			);

		vkCmdClearColorImage(trace_cmd_buf, qvk.images[VKPT_IMG_PT_RAYLENGTH_SPECULAR], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &emptyColor, 1, &reflectRange);

		IMAGE_BARRIER(trace_cmd_buf,
			.image = qvk.images[VKPT_IMG_PT_RAYLENGTH_SPECULAR],
			.subresourceRange = subresource_range_reflect,
			.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
			.dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
			.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			.newLayout = VK_IMAGE_LAYOUT_GENERAL,
			);


		vkCmdClearColorImage(trace_cmd_buf, qvk.images[VKPT_IMG_PT_REFLECTED_ALBEDO], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &emptyColor, 1, &reflectRange);

		IMAGE_BARRIER(trace_cmd_buf,
			.image = qvk.images[VKPT_IMG_PT_REFLECTED_ALBEDO],
			.subresourceRange = subresource_range_reflect,
			.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
			.dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
			.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			.newLayout = VK_IMAGE_LAYOUT_GENERAL,
			);

		vkCmdClearColorImage(trace_cmd_buf, qvk.images[VKPT_IMG_DLSS_RAYLENGTH_SPECULAR], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &emptyColor, 1, &specularRange);

		IMAGE_BARRIER(trace_cmd_buf,
			.image = qvk.images[VKPT_IMG_DLSS_RAYLENGTH_SPECULAR],
			.subresourceRange = subresource_range_reflect,
			.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
			.dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
			.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			.newLayout = VK_IMAGE_LAYOUT_GENERAL,
			);
		

		_VK(vkpt_profiler_query(trace_cmd_buf, PROFILER_FRAME_TIME, PROFILER_START));

		BEGIN_PERF_MARKER(transfer_cmd_buf, PROFILER_UPLOAD_LIGHTS);
		vkpt_light_buffer_upload_staging(transfer_cmd_buf);			
		vkpt_iqm_matrix_buffer_upload_staging(transfer_cmd_buf);
		END_PERF_MARKER(transfer_cmd_buf, PROFILER_UPLOAD_LIGHTS);

		
		for (int gpu = 0; gpu < qvk.device_count; gpu++)
		{
			device_indices[gpu] = gpu;
			transfer_semaphores[gpu] = qvk.semaphores[qvk.current_frame_index][gpu].transfer_finished;
			trace_semaphores[gpu] = qvk.semaphores[qvk.current_frame_index][gpu].trace_finished;
			prev_trace_semaphores[gpu] = qvk.semaphores[PREV_FRAME_INDEX(qvk.current_frame_index)][gpu].trace_finished;
			wait_stages[gpu] = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
		}

		vkpt_submit_command_buffer(
			transfer_cmd_buf, 
			qvk.queue_transfer, 
			all_device_mask, 
			(*prev_trace_signaled) ? qvk.device_count : 0, prev_trace_semaphores, wait_stages, device_indices, 
			qvk.device_count, transfer_semaphores, device_indices, 
			VK_NULL_HANDLE);

		
		*prev_trace_signaled = false;

		

		update_transparency(trace_cmd_buf, *ubo->V, fd->particles, fd->num_particles, fd->entities, fd->num_entities);

		// Copy the UBO contents from the staging buffer.
		// Actual contents are uploaded to the staging UBO below, right before executing the command buffer.
		/* NO OVERLAP BETWEEN FRAMES AT ALL - pt_fog_frame_serialize, default 0.

		   THIS IS A DIAGNOSTIC, NOT A FIX, and it is a yes/no on everything that
		   is left. Every arm in fogtmp/BASELINE.md now agrees the fade happens
		   only when the card is driven flat out: 204 fps fades to 56%, r_maxfps
		   60 retains 89%, vsync-capped retains 100%. A fault that appears only
		   when consecutive frames OVERLAP, in code whose inputs are all provably
		   steady, is a cross-frame hazard - frame N reading a resource that frame
		   N+1 is already rewriting, with only the MAX_FRAMES_IN_FLIGHT-deep fence
		   between them.

		   Rather than guess which resource, remove the overlap. An
		   ALL_COMMANDS -> ALL_COMMANDS execution dependency at the very top of
		   the frame's first command buffer orders EVERY command of every earlier
		   submission before ANY command of this one. Whatever the resource is -
		   the froxel history volumes, the physical sky image, buf_light, the fog
		   TLAS, the uniform buffer, something not yet suspected - it is covered.

		     FADE GONE  -> it IS a cross-frame hazard, and the remaining work is
		       bisecting WHICH resource by making them per-frame one at a time.
		       That is a search with a known end.
		     STILL FADES -> the entire cross-frame theory is dead, including the
		       shadow-map hazard and the history ping-pong, and the fault is
		       intra-frame nondeterminism instead. That would be worth knowing
		       after six days of assuming otherwise.

		   THE CONFOUND, AND IT IS THE WHOLE RISK: serialising costs frame rate,
		   and a lower frame rate suppresses the fade ON ITS OWN. A result from
		   this is only readable if the achieved frame rate STAYS IN THE 190-220
		   band the valid arms sit in. If it drops, the run says nothing and the
		   test has to be done by making resources per-frame instead. The harness
		   prints steady-state fps for exactly this reason - read it first.

		   An execution dependency only, no access masks: this is about ORDER, and
		   the real barriers that flush caches are all still in place. */
		if (Cvar_Get("pt_fog_frame_serialize", "0", 0)->integer)
		{
			vkCmdPipelineBarrier(trace_cmd_buf,
				VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
				VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
				0, 0, NULL, 0, NULL, 0, NULL);
		}

		vkpt_uniform_buffer_copy_from_staging(trace_cmd_buf);

		// put a profiler query without a marker for the frame begin/end - because markers do not 
		// work well across different command lists
		

		BEGIN_PERF_MARKER(trace_cmd_buf, PROFILER_UPDATE_ENVIRONMENT);
		if (render_world)
		{
			vkpt_physical_sky_record_cmd_buffer(trace_cmd_buf);
		}
		END_PERF_MARKER(trace_cmd_buf, PROFILER_UPDATE_ENVIRONMENT);

		/* Async fog: everything the froxel light selection reads is in place
		   here (the uniform buffer copy above, the light buffer via the transfer
		   semaphore this buffer waits on), so the frame's first graphics
		   submission ends here and signals the compute queue. It is submitted
		   below with the rest - the staging UBO is only written after
		   vkpt_pt_create_toplevel. */
		VkCommandBuffer fog_inputs_cmd_buf = VK_NULL_HANDLE;
		if (async_fog)
		{
			fog_inputs_cmd_buf = trace_cmd_buf;
			trace_cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_graphics);
		}

		// Blood droplets. Writes its own section of the instanced buffers by host
		// copy and emits its own barrier, so it is independent of the compute pass
		// below; it only has to land before vkpt_pt_create_all_dynamic builds the
		// BLAS over it.
		vkpt_blood_update(trace_cmd_buf, fd->blood_spheres, fd->num_blood_spheres,
			fd->blood_films, fd->num_blood_films,
			bsp_world_model, fd->vieworg, fd->fov_y, fd->height, blood_model_instance_idx,
			upload_info.blood_prim_offset, &upload_info.blood_prim_count);

		// cl_blood_skin: the masks' painted rows, before anything traces (blood_skin.c)
		vkpt_blood_skin_record(trace_cmd_buf);

		BEGIN_PERF_MARKER(trace_cmd_buf, PROFILER_INSTANCE_GEOMETRY);
		vkpt_instance_geometry(trace_cmd_buf, upload_info.num_instances, update_world_animations);
		END_PERF_MARKER(trace_cmd_buf, PROFILER_INSTANCE_GEOMETRY);

		BEGIN_PERF_MARKER(trace_cmd_buf, PROFILER_BVH_UPDATE);
		vkpt_pt_create_all_dynamic(trace_cmd_buf, qvk.current_frame_index, &upload_info);
		vkpt_pt_create_toplevel(trace_cmd_buf, qvk.current_frame_index, &upload_info, upload_info.weapon_left_handed);
		vkpt_pt_update_descripter_set_bindings(qvk.current_frame_index);
		if (god_rays_enabled)
			vkpt_god_rays_update_tlas_descriptor();
		END_PERF_MARKER(trace_cmd_buf, PROFILER_BVH_UPDATE);

		// the world's light on NVIDIA Flow's smoke, for the march (pt_flow_env)
		BEGIN_PERF_MARKER(trace_cmd_buf, PROFILER_FLOW_SMOKE_LIGHTING);
		vkpt_flow_ambient(trace_cmd_buf);
		END_PERF_MARKER(trace_cmd_buf, PROFILER_FLOW_SMOKE_LIGHTING);

		BEGIN_PERF_MARKER(trace_cmd_buf, PROFILER_SHADOW_MAP);

		/* ORDER THE PREVIOUS FRAME'S READS OF THE SHADOW MAP BEFORE THIS FRAME
		   REDRAWS IT.  pt_fog_smap_war, 1 = on.

		   THERE IS ONE SHADOW MAP.  shadow_map.c declares `static VkImage
		   img_smap;` - a single image, not one per frame in flight - and
		   god_rays.c writes that same view into BOTH froxel descriptor sets.
		   Every frame's froxel scatter pass samples it, and every frame's
		   shadow pass redraws it as a DEPTH ATTACHMENT.

		   The frame fence only proves the frame MAX_FRAMES_IN_FLIGHT (2) back
		   has finished, so frame N's froxel READ and frame N+1's shadow WRITE
		   are unordered, and they overlap more the harder the GPU is driven.
		   That is a write-after-read hazard, and its shape matches the fade
		   exactly: a froxel that samples a half-redrawn shadow map reads as
		   OCCLUDED, its sun term goes to zero, and on a physical-sky map the
		   sun term IS the fog's sky light - fog_sky_inscatter returns vec3(0)
		   outright when fog_sun_is_the_sky().

		   pt_fog_xframe_barrier does NOT cover this. It is COMPUTE -> COMPUTE,
		   and a depth-attachment write is neither, so it cannot order these two
		   however wide its access masks are.

		   WAR needs only an execution dependency - no cache flush - so the
		   access masks are zero and the stage masks do the work. Source is the
		   stages that SAMPLE the map (compute, plus ray tracing where the
		   pipeline path is in use); destination is the depth output that
		   rewrites it.

		   CHECK THE ACHIEVED FRAME RATE when reading any result from this. A
		   barrier that costs frame rate suppresses the fade on its own, because
		   the fade only happens when the card runs flat out - so a slower run
		   that looks fixed has not been fixed. Valid arms sit at 190-220 fps. */
		if (Cvar_Get("pt_fog_smap_war", "1", 0)->integer)
		{
			vkCmdPipelineBarrier(trace_cmd_buf,
				(qvk.use_ray_query
					? (VkPipelineStageFlags)VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
					: (VkPipelineStageFlags)(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
					                       | VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR)),
				VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT
				| VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
				0, 0, NULL, 0, NULL, 0, NULL);
		}

		if (god_rays_enabled)
		{
			vkpt_shadow_map_render(trace_cmd_buf, shadowmap_view_proj,
				vkpt_refdef.bsp_mesh_world.geom_opaque.prim_offsets[0] * 3,
				vkpt_refdef.bsp_mesh_world.geom_opaque.prim_counts[0] * 3,
				0,
				upload_info.opaque_prim_count * 3,
				vkpt_refdef.bsp_mesh_world.geom_transparent.prim_offsets[0] * 3,
				vkpt_refdef.bsp_mesh_world.geom_transparent.prim_counts[0] * 3);
		}
		END_PERF_MARKER(trace_cmd_buf, PROFILER_SHADOW_MAP);

		vkpt_pt_trace_primary_rays(trace_cmd_buf);

		// The host-side image of the uniform buffer is only ready after the `vkpt_pt_create_toplevel` call above
		_VK(vkpt_uniform_buffer_upload_to_staging());

		if (async_fog)
		{
			semaphore_group_t *sem = &qvk.semaphores[qvk.current_frame_index][0];
			VkPipelineStageFlags compute_stage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
			uint32_t device_index = 0;

			vkpt_submit_command_buffer(
				fog_inputs_cmd_buf,
				qvk.queue_graphics,
				all_device_mask,
				qvk.device_count, transfer_semaphores, wait_stages, device_indices,
				1, &sem->fog_inputs_ready, &device_index,
				VK_NULL_HANDLE);

			// The FOG_FROXEL timestamps bracket both halves, so under async compute
			// that row is wall time on the compute queue, including the wait for
			// primary rays; the per-pass rows below it are still pass costs. No
			// debug label for it - a label may not span two command buffers.
			VkCommandBuffer light_selection_cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_compute);
			_VK(vkpt_profiler_query(light_selection_cmd_buf, PROFILER_FOG_FROXEL, PROFILER_START));
			vkpt_record_froxel_light_selection(light_selection_cmd_buf);
			vkpt_submit_command_buffer(
				light_selection_cmd_buf,
				qvk.queue_compute,
				all_device_mask,
				1, &sem->fog_inputs_ready, &compute_stage, &device_index,
				0, 0, 0,
				VK_NULL_HANDLE);

			vkpt_submit_command_buffer(
				trace_cmd_buf,
				qvk.queue_graphics,
				all_device_mask,
				0, 0, 0, 0,
				1, &sem->primary_finished, &device_index,
				VK_NULL_HANDLE);

			VkCommandBuffer shading_cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_compute);
			vkpt_record_froxel_shading(shading_cmd_buf);
			_VK(vkpt_profiler_query(shading_cmd_buf, PROFILER_FOG_FROXEL, PROFILER_STOP));
			vkpt_submit_command_buffer(
				shading_cmd_buf,
				qvk.queue_compute,
				all_device_mask,
				1, &sem->primary_finished, &compute_stage, &device_index,
				1, &sem->fog_finished, &device_index,
				VK_NULL_HANDLE);
		}
		else
		{
			vkpt_submit_command_buffer(
				trace_cmd_buf,
				qvk.queue_graphics,
				all_device_mask,
				qvk.device_count, transfer_semaphores, wait_stages, device_indices,
				0, 0, 0,
				VK_NULL_HANDLE);
		}
	}

	{
		VkCommandBuffer trace_cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_graphics);

		// set when this block's last submission has to wait for the async fog
		VkSemaphore fog_wait = VK_NULL_HANDLE;

		if (god_rays_enabled)
		{
			BEGIN_PERF_MARKER(trace_cmd_buf, PROFILER_GOD_RAYS);
			if (!god_rays_march_discarded)
				vkpt_record_god_rays_trace_command_buffer(trace_cmd_buf, 0, fog_accum_march);
			END_PERF_MARKER(trace_cmd_buf, PROFILER_GOD_RAYS);
		}

		// [froxel grid] the map fog's cheap path. Runs after the march - which
		// still produces the sun shafts - and before the filter, which is what
		// reads the integrated volume this writes. On the compute queue instead
		// under pt_async_compute, see async_fog above.
		if (run_froxel && !async_fog)
		{
			BEGIN_PERF_MARKER(trace_cmd_buf, PROFILER_FOG_FROXEL);
			vkpt_record_froxel_command_buffer(trace_cmd_buf);
			END_PERF_MARKER(trace_cmd_buf, PROFILER_FOG_FROXEL);
		}

		if (ref_mode.reflect_refract > 0)
		{
			BEGIN_PERF_MARKER(trace_cmd_buf, PROFILER_REFLECT_REFRACT_1);
			vkpt_pt_trace_reflections(trace_cmd_buf, 0);
			END_PERF_MARKER(trace_cmd_buf, PROFILER_REFLECT_REFRACT_1);
		}

		if (god_rays_enabled)
		{
			if (ref_mode.reflect_refract > 0 && !god_rays_march_discarded)
			{
				BEGIN_PERF_MARKER(trace_cmd_buf, PROFILER_GOD_RAYS_REFLECT_REFRACT);
				vkpt_record_god_rays_trace_command_buffer(trace_cmd_buf, 1, fog_accum_march);
				END_PERF_MARKER(trace_cmd_buf, PROFILER_GOD_RAYS_REFLECT_REFRACT);
			}

			// The filter is the first reader of the async fog. Everything before
			// it goes to the GPU now, so that work overlaps the fog rather than
			// queueing behind the wait.
			if (async_fog)
			{
				vkpt_submit_command_buffer(
					trace_cmd_buf,
					qvk.queue_graphics,
					all_device_mask,
					0, 0, 0, 0,
					0, 0, 0,
					VK_NULL_HANDLE);

				trace_cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_graphics);
				fog_wait = qvk.semaphores[qvk.current_frame_index][0].fog_finished;
			}

			BEGIN_PERF_MARKER(trace_cmd_buf, PROFILER_GOD_RAYS_FILTER);
			vkpt_record_god_rays_filter_command_buffer(trace_cmd_buf);
			END_PERF_MARKER(trace_cmd_buf, PROFILER_GOD_RAYS_FILTER);
		}

		if (ref_mode.reflect_refract > 1)
		{
			BEGIN_PERF_MARKER(trace_cmd_buf, PROFILER_REFLECT_REFRACT_2);
			for (int pass = 0; pass < ref_mode.reflect_refract - 1; pass++)
			{
				vkpt_pt_trace_reflections(trace_cmd_buf, pass + 1);
			}
			END_PERF_MARKER(trace_cmd_buf, PROFILER_REFLECT_REFRACT_2);
		}

		if (ref_mode.enable_denoiser)
		{
			BEGIN_PERF_MARKER(trace_cmd_buf, PROFILER_ASVGF_GRADIENT_REPROJECT);
			vkpt_asvgf_gradient_reproject(trace_cmd_buf);
			END_PERF_MARKER(trace_cmd_buf, PROFILER_ASVGF_GRADIENT_REPROJECT);
		}

		if (prep.sharc_active)
			vkpt_pt_sharc_update(trace_cmd_buf, prep.sharc_clear);

		if (prep.caustics_active)
			vkpt_pt_caustic_photons(trace_cmd_buf, prep.caustics_clear, prep.caustic_photons);

		vkpt_pt_trace_lighting(trace_cmd_buf, ref_mode.num_bounce_rays);

		VkPipelineStageFlags fog_wait_stage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
		uint32_t fog_wait_device = 0;

		vkpt_submit_command_buffer(
			trace_cmd_buf,
			qvk.queue_graphics,
			all_device_mask,
			fog_wait ? 1 : 0, fog_wait ? &fog_wait : 0, fog_wait ? &fog_wait_stage : 0, fog_wait ? &fog_wait_device : 0,
			qvk.device_count, trace_semaphores, device_indices,
			VK_NULL_HANDLE);

		*curr_trace_signaled = true;
	}

	{
		VkCommandBuffer post_cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_graphics);

		BEGIN_PERF_MARKER(post_cmd_buf, PROFILER_ASVGF_FULL);
		if (ref_mode.enable_denoiser)
		{
			vkpt_asvgf_filter(post_cmd_buf, cvar_pt_num_bounce_rays->value >= 0.5f);
		}
		else
		{
			vkpt_compositing(post_cmd_buf);
		}
		END_PERF_MARKER(post_cmd_buf, PROFILER_ASVGF_FULL);

		vkpt_interleave(post_cmd_buf);

		vkpt_taa(post_cmd_buf);

		/* MOTION BLUR, between the temporal resolve and bloom.

		   The image has to be resolved first - blurring the raw traced frame
		   would smear sampling noise into streaks - and bloom has to come
		   after, so that a streaked highlight blooms along its streak the way
		   a real shutter makes it. Same two-site structure as bloom itself:
		   this arm handles TAA_OUTPUT, and the DLSS arm further down handles
		   DLSS_OUTPUT after the upscale has run. */
		if (!DLSSEnabled() && vkpt_motion_blur_is_enabled())
		{
			BEGIN_PERF_MARKER(post_cmd_buf, PROFILER_MOTION_BLUR);
			vkpt_motion_blur_record_cmd_buffer(post_cmd_buf);
			END_PERF_MARKER(post_cmd_buf, PROFILER_MOTION_BLUR);
		}

		/* CHROMATIC ABERRATION, after motion blur and before bloom - a lens effect
		   on the resolved, still-linear frame. Same two sites as motion blur;
		   the DLSS arm is further down. See chromatic_aberration.comp. */
		if (!DLSSEnabled() && vkpt_chromatic_aberration_is_enabled())
		{
			BEGIN_PERF_MARKER(post_cmd_buf, PROFILER_CHROMATIC_ABERRATION);
			vkpt_chromatic_aberration_record_cmd_buffer(post_cmd_buf);
			END_PERF_MARKER(post_cmd_buf, PROFILER_CHROMATIC_ABERRATION);
		}

		if (!DLSSEnabled()) {
			BEGIN_PERF_MARKER(post_cmd_buf, PROFILER_BLOOM);
			if (vkpt_bloom_will_run()) // the same test motion_blur.c's copy hand-off makes
			{
				vkpt_bloom_record_cmd_buffer(post_cmd_buf);
			}
			END_PERF_MARKER(post_cmd_buf, PROFILER_BLOOM);
		}

#ifdef VKPT_IMAGE_DUMPS
		if (cvar_dump_image->integer)
		{
			copy_to_dump_texture(post_cmd_buf, VKPT_IMG_TAA_OUTPUT);
		}
#endif


		// not for a menu frame opened from photo mode: that one is not accumulated
		// (see evaluate_reference_mode), so it goes through DLSS as it does in play
		if (ref_mode.enable_accumulation && accumulation_bypasses_dlss()) {
			/* Photo mode - see accumulation_bypasses_dlss(). Everything downstream
			   (bloom, tone mapping, the final blit) reads VKPT_IMG_DLSS_OUTPUT when
			   DLSSEnabled(), so the accumulated frame is put there directly instead
			   of being produced by NGX. The rest of the DLSS arm is untouched. */
			vkpt_blit_accumulated_to_dlss_output(post_cmd_buf);

			/* DLSS saw no frames for the whole pause, so whatever history it still
			   holds is from before it. Keep asking for a reset so the first frame
			   after the pause - which is also the first frame of motion again -
			   starts clean instead of blending against a stale pre-pause image. */
			vkpt_dlss_request_history_reset();

			lastFrameTime = frame_time;
			lastWallClocktime = frame_wallclock_time;
		}
		else if (DLSSEnabled()) {
			// the photo-mode preview's rule is in there
			const bool reset_history = vkpt_dlss_take_history_reset(render_world);

			DLSSRenderResolution resObj;
			resObj.inputWidth = qvk.extent_render.width;
			resObj.inputHeight = qvk.extent_render.height;
			resObj.outputWidth = qvk.extent_unscaled.width;
			resObj.outputHeight = qvk.extent_unscaled.height;

			// GPU timestamps around the NGX Evaluate call. DLSS (SR or Ray Reconstruction)
			// records its own work into post_cmd_buf, so this brackets the real cost.
			BEGIN_PERF_MARKER(post_cmd_buf, PROFILER_DLSS);
			DLSSApply(post_cmd_buf, qvk, resObj, ubo->sub_pixel_jitter,
				frame_time <= 0.f ? frame_wallclock_time : frame_time,
				reset_history ? qtrue : qfalse);
			END_PERF_MARKER(post_cmd_buf, PROFILER_DLSS);
			lastFrameTime = frame_time;
			lastWallClocktime = frame_wallclock_time;
		}
		else {
			BEGIN_PERF_MARKER(post_cmd_buf, PROFILER_TONE_MAPPING);
			if (cvar_tm_enable->integer != 0)
			{
				vkpt_tone_mapping_record_cmd_buffer(post_cmd_buf, frame_time <= 0.f ? frame_wallclock_time : frame_time, DLSSEnabled());
			}
			END_PERF_MARKER(post_cmd_buf, PROFILER_TONE_MAPPING);
		}

		

		{
			/* MAKE THE SHADER WRITES VISIBLE TO THE COPY.

			   buf_readback is written by compute and ray-tracing shaders
			   (tone mapping, the path tracer, the froxel passes) and then read
			   here by a TRANSFER.  Submission order gives execution order, but
			   it does NOT give memory VISIBILITY: without a barrier whose
			   dstAccessMask is TRANSFER_READ, the copy may observe some of
			   those writes and not others.

			   That is not theoretical.  It produces a TORN SNAPSHOT - one
			   frame's copy holding a mixture of dwords from different frames -
			   and it is why every generation of fog-fade probe built on this
			   buffer produced arithmetically impossible results: counters
			   written by adjacent instructions in one shader block disagreeing
			   with each other, an unconditional atomicAdd at the top of a block
			   advancing by a full dispatch while a structurally identical one
			   nine lines later read 0.  Any aggregate measured through this
			   buffer before this barrier existed has to be re-taken. */
			VkBufferMemoryBarrier readback_barrier = {
				.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
				.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
				.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
				.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
				.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
				.buffer = qvk.buf_readback.buffer,
				.offset = 0,
				.size = VK_WHOLE_SIZE
			};

			/* AN ILLEGAL STAGE FLAG, AND IT IS ON THE READBACK PATH.

			   This named VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR
			   unconditionally. On a ray QUERY device - which is what this
			   machine runs, and what qvk.use_ray_query selects - the ray
			   tracing pipeline feature is not enabled and that stage is not a
			   legal value:

			     vkCmdPipelineBarrier(): srcStageMask includes
			     VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR when the device
			     does not have rayTracingPipeline enabled.

			   A barrier with an illegal stage is undefined, which matters here
			   more than anywhere else in the frame: this is the barrier that
			   orders the shaders' writes to buf_readback against the copy into
			   the staging buffer that the CPU reads. Every FOGGRID, FOGCELL and
			   probe reading in this investigation arrives through that copy. An
			   unordered readback returns whatever happens to be in memory, which
			   looks exactly like "the counters froze" or "the values are stale"
			   - both of which this investigation has chased at length.

			   Same rule as ACCEL_STRUCT_READ_STAGES in path_tracer.c: keep the
			   ray tracing stage only where it is legal. */
			vkCmdPipelineBarrier(post_cmd_buf,
				qvk.use_ray_query
					? (VkPipelineStageFlags)VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
					: (VkPipelineStageFlags)(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
					                       | VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR),
				VK_PIPELINE_STAGE_TRANSFER_BIT,
				0, 0, NULL, 1, &readback_barrier, 0, NULL);

			VkBufferCopy copyRegion = { 0, 0, sizeof(ReadbackBuffer) };
			vkCmdCopyBuffer(post_cmd_buf, qvk.buf_readback.buffer, qvk.buf_readback_staging[qvk.current_frame_index].buffer, 1, &copyRegion);
		}

		_VK(vkpt_profiler_query(post_cmd_buf, PROFILER_FRAME_TIME, PROFILER_STOP));

		vkpt_submit_command_buffer_simple(post_cmd_buf, qvk.queue_graphics, true);
	}

	frame_ready = true;
	vkpt_finish_frame(&prep);
}

/* The frame's CPU bookkeeping once its commands are recorded, shared with the
   D3D12 renderer: next frame's UBO treats this one as valid history (TAA, the
   A-SVGF histories) only when the denoiser ran. */
void
vkpt_finish_frame(const vkpt_frame_prep_t *prep)
{
	temporal_frame_valid = prep->ref_mode.enable_denoiser;

	drs_last_frame_world = true;

	if (vkpt_refdef.fd && vkpt_refdef.fd->lightstyles) {
		memcpy(vkpt_refdef.prev_lightstyles, vkpt_refdef.fd->lightstyles, sizeof(vkpt_refdef.prev_lightstyles));
	}
}

static void temporal_cvar_changed(cvar_t *self)
{
	temporal_frame_valid = false;
	vkpt_dlss_request_history_reset();
}

// vid_present_stats accumulators. There are only two places this thread can block per
// frame - our own GPU fence and the presentation engine - and splitting them tells a
// GPU-bound frame apart from a present stall, which a utilisation overlay cannot.
static uint64_t present_stats_fence_us = 0;
static uint64_t present_stats_acquire_us = 0;
static uint64_t present_stats_last_us = 0;
static uint64_t present_stats_prev_frame_us = 0;
static uint64_t present_stats_worst_us = 0;
static uint64_t present_stats_worst_fence_us = 0;
static uint64_t present_stats_worst_acquire_us = 0;
static double   present_stats_worst_gpu_ms = 0;
static uint64_t present_stats_prev_fence_total = 0;
static uint64_t present_stats_prev_acquire_total = 0;
static uint32_t present_stats_frames = 0;
static uint32_t present_stats_long_frames = 0;

/* The GPU's whole frame (PROFILER_GPU_FRAME), or up to DLSS where that has no
   reading yet. The present stats compare it with the frame interval, so it has to
   hold everything the GPU does for a frame - the old "frame time" stopped at DLSS
   and read ~1-2 ms short of a GPU-bound frame. */
static double present_stats_gpu_ms(void)
{
	const double whole = vkpt_get_profiler_result(PROFILER_GPU_FRAME);
	return whole > 0.0 ? whole : vkpt_get_profiler_result(PROFILER_FRAME_TIME);
}

/* `mode` and `images`: the presentation the report names (vkpt's present mode and
   swapchain size, or the D3D12 renderer's). */
static void report_present_stats(const char *mode, uint32_t images)
{
	uint64_t now = Sys_Microseconds();
	if (present_stats_last_us == 0)
	{
		// Discard whatever the two accumulators picked up before the window opened -
		// they are unsigned, and subtracting them from a shorter window underflows into
		// a nonsense "cpu" figure.
		present_stats_last_us = now;
		present_stats_prev_frame_us = now;
		present_stats_fence_us = 0;
		present_stats_acquire_us = 0;
		present_stats_prev_fence_total = 0;
		present_stats_prev_acquire_total = 0;
		present_stats_frames = 0;
		return;
	}

	// A 5% tail is invisible in a mean, and a missed vblank is exactly a tail event, so
	// track the worst frame in the window and how many ran long. "long" is relative to
	// the median-ish frame, so it needs no assumption about the refresh rate.
	uint64_t this_frame_us = now - present_stats_prev_frame_us;
	present_stats_prev_frame_us = now;
	if (this_frame_us > present_stats_worst_us)
	{
		// Keep the worst frame's own split, not just its duration. That is what says
		// WHERE a long frame went: low fence means the time was spent outside the
		// renderer entirely (CPU), high fence with normal GPU means we waited an extra
		// vblank, high fence with high GPU means the GPU genuinely spiked.
		present_stats_worst_us = this_frame_us;
		present_stats_worst_fence_us = present_stats_fence_us - present_stats_prev_fence_total;
		present_stats_worst_acquire_us = present_stats_acquire_us - present_stats_prev_acquire_total;
		present_stats_worst_gpu_ms = present_stats_gpu_ms();
	}
	present_stats_prev_fence_total = present_stats_fence_us;
	present_stats_prev_acquire_total = present_stats_acquire_us;

	++present_stats_frames;
	uint64_t window_us = now - present_stats_last_us;
	if (window_us < 1000000)
	{
		// Count frames that took at least 1.5x the running average so far.
		uint64_t avg_so_far = window_us / present_stats_frames;
		if (avg_so_far > 0 && this_frame_us * 2 > avg_so_far * 3)
			++present_stats_long_frames;
		return;
	}

	// GPU ms comes from the timestamp profiler, which is recorded unconditionally -
	// cvar_profiler only gates drawing it. It is the number the fence wait cannot give
	// us: under FIFO, vkAcquireNextImageKHR returns an index immediately and defers the
	// vblank wait to the image_available semaphore, which the GPU waits on, so the wait
	// for vsync lands inside the fence time and not in acquire. GPU well below fence
	// means we are waiting for the display, not for our own work.
	double secs = (double)window_us / 1000000.0;
	Com_Printf("present: %.1f fps | avg %.2f (fence %.2f, acq %.2f, cpu %.2f) GPU %.2f | %u long, worst %.2f (fence %.2f, acq %.2f, cpu %.2f, GPU %.2f) | %s, %u images\n",
		present_stats_frames / secs,
		(double)window_us / 1000.0 / present_stats_frames,
		(double)present_stats_fence_us / 1000.0 / present_stats_frames,
		(double)present_stats_acquire_us / 1000.0 / present_stats_frames,
		(double)(window_us - present_stats_fence_us - present_stats_acquire_us) / 1000.0 / present_stats_frames,
		present_stats_gpu_ms(),
		present_stats_long_frames,
		(double)present_stats_worst_us / 1000.0,
		(double)present_stats_worst_fence_us / 1000.0,
		(double)present_stats_worst_acquire_us / 1000.0,
		(double)(present_stats_worst_us - present_stats_worst_fence_us - present_stats_worst_acquire_us) / 1000.0,
		present_stats_worst_gpu_ms,
		mode, images);

	present_stats_fence_us = 0;
	present_stats_acquire_us = 0;
	present_stats_worst_us = 0;
	present_stats_worst_fence_us = 0;
	present_stats_worst_acquire_us = 0;
	present_stats_worst_gpu_ms = 0;
	present_stats_frames = 0;
	present_stats_long_frames = 0;
	present_stats_last_us = now;
}

/* vid_present_stats for the D3D12 renderer: R_BeginFrame's two waits - its frame
   slot's fence, and the presentation (the swapchain's latency wait, or frame
   generation's present thread) - into the same accumulators and report. */
bool vkpt_present_stats_enabled(void)
{
	return cvar_present_stats && cvar_present_stats->integer != 0;
}

void vkpt_present_stats_frame(uint64_t fence_us, uint64_t present_wait_us, const char *mode, uint32_t images)
{
	present_stats_fence_us += fence_us;
	present_stats_acquire_us += present_wait_us;
	report_present_stats(mode, images);
}

/* Rebuilds every VKPT_INIT_SWAPCHAIN_RECREATE resource. With new_swapchain false the
   swapchain itself is kept: a screen-image extent or profile change (photo mode pins the
   render scale to 100% on pause, which widens the split-field images) does not alter the
   window, and tearing the swapchain down for it also dropped and re-took full-screen
   exclusive mode - ~400 ms of blank monitor on every pause and unpause. */
static void
rebuild_render_resources(bool new_swapchain)
{
	vkpt_device_wait_idle();

	/* vkpt_destroy_all() below destroys and rebuilds EVERY vkpt image, including the
	   colour, depth, motion-vector and DLSS_FG_OUTPUT* images that DLSS-G was created
	   against. The feature has to go with them: keeping it alive across a rebuild left
	   it referring to freed resources, and the next create - triggered by a DLSS mode
	   change, which alters the render extent without touching the output extent -
	   crashed inside nvngx with an access violation. Destroying it here means it is
	   rebuilt lazily by ValidateDLSSGFeature() on the next frame that needs it. */
	/* A queued present still refers to the swapchain we are about to destroy. */
	FGPresent_Drain();

	DestroyDLSSGFeature();
	DLSS5_DestroyFeature();

	vkpt_dlss_request_history_reset();
	vkpt_destroy_all(VKPT_INIT_SWAPCHAIN_RECREATE);
	if (new_swapchain)
	{
		destroy_swapchain();
		SDL_GetWindowSize(qvk.window, &qvk.win_width, &qvk.win_height);
		create_swapchain();
	}
	else
	{
		// console only - photo mode does this on every enter and exit
		Con_SkipNotify(true);
		Com_Printf("Screen images rebuilt, swapchain kept [%s]\n", swapchain_reason);
		Con_SkipNotify(false);
	}
	vkpt_initialize_all(VKPT_INIT_SWAPCHAIN_RECREATE);

	qvk.wait_for_idle_frames = MAX_FRAMES_IN_FLIGHT * 2;
}

static void
recreate_swapchain(void)
{
	rebuild_render_resources(true);
}

static int compare_doubles(const void* pa, const void* pb)
{
	double a = *(double*)pa;
	double b = *(double*)pb;

	if (a < b) return -1; 
	if (a > b) return 1;
	return 0;
}

// DRS (Dynamic Resolution Scaling) functions

static void drs_init(void)
{
	cvar_drs_enable = Cvar_Get("drs_enable", "0", CVAR_ARCHIVE);
	// Target FPS value
	cvar_drs_target = Cvar_Get("drs_target", "60", CVAR_ARCHIVE);
	cvar_drs_target->changed = drs_target_changed;
	// Minimum resolution scale in percents
	cvar_drs_minscale = Cvar_Get("drs_minscale", "50", 0);
	cvar_drs_minscale->changed = drs_minscale_changed;
	// Maximum resolution scale in percents
	cvar_drs_maxscale = Cvar_Get("drs_maxscale", "100", 0);
	cvar_drs_maxscale->changed = drs_maxscale_changed;
	// Resolution regulator parameters, see the `dynamic_resolution_scaling()` function
	cvar_drs_gain = Cvar_Get("drs_gain", "20", 0);
	cvar_drs_adjust_up = Cvar_Get("drs_adjust_up", "0.92", 0);
	cvar_drs_adjust_down = Cvar_Get("drs_adjust_down", "0.98", 0);

	// Value of drs_current_scale from last run. To start with a close-to-desired scale
	cvar_drs_last_scale = Cvar_Get("drs_last_scale", "0", CVAR_ARCHIVE);
}

/* The render scale photo mode pins: at least the output's without DRS, so the
   accumulated frame goes into DLSS_OUTPUT as a copy (accumulation_bypasses_dlss);
   with DRS, the largest it allows - what the screen images are made for. */
static int drs_photo_mode_scale(void)
{
	int scale = !drs_on() ? max(100, scr_viewsize->integer)
	                      : max(cvar_drs_minscale->integer, cvar_drs_maxscale->integer);
	/* Under #53's video memory cap photo mode stays at it too. Its images at the full
	   scale are what did not fit: at 5120x2160 with split fields (on while pt_dlss is,
	   photo mode included) they are 12.3 GB again, beside the DLSS feature that now
	   exists, and a failed screen-image allocation is a fatal error. Its DLSS bypass
	   is a blit, so a scale under 100% is an upscale, as under drs_enable. */
	if (vram_scale_cap)
		scale = min(scale, vram_scale_cap);
	return scale;
}

static void drs_process(void)
{
#define SCALING_FRAMES 5
	static int num_valid_frames = 0;
	static double valid_frame_times[SCALING_FRAMES];

	if (!drs_on())
	{
		num_valid_frames = 0;

		if (is_accumulation_rendering_active())
			drs_effective_scale = drs_photo_mode_scale();
		else
			drs_effective_scale = 0;

		return;
	}

	if (is_accumulation_rendering_active())
	{
		num_valid_frames = 0;
		drs_effective_scale = drs_photo_mode_scale();
		return;
	}

	int last_scale = drs_current_scale;
	if(!last_scale)
		last_scale = cvar_drs_last_scale->integer;
	if(!last_scale)
		last_scale = scr_viewsize->integer;
	/* under a new video memory cap (#53) at once, not after the next 5 frames: the
	   images are remade for the cap, and a scale above it would remake them back */
	if (vram_scale_cap)
		last_scale = min(last_scale, drs_max_scale());

	if (!drs_last_frame_world)
	{
		/* Last frame world was not rendered:
		* Frame times wouldn't be representative, so don't adjust DRS.
		* If DRS wasn't adjusted previously return a constrained default value */
		drs_effective_scale = max(cvar_drs_minscale->integer, min(drs_max_scale(), last_scale));
		return;
	}

	drs_effective_scale = last_scale;

	double ms = vkpt_get_profiler_result(PROFILER_FRAME_TIME);

	// 0ms frame may happen if we just played a cinematic
	if (ms <= 0 || ms > 1000)
		return;

	valid_frame_times[num_valid_frames] = ms;
	num_valid_frames++;

	if (num_valid_frames < SCALING_FRAMES)
		return;

	num_valid_frames = 0;

	qsort(valid_frame_times, SCALING_FRAMES, sizeof(double), compare_doubles);

	double representative_time = 0;
	for(int i = 1; i < SCALING_FRAMES - 1; i++)
		representative_time += valid_frame_times[i];
	representative_time /= (SCALING_FRAMES - 2);

	double target_time = 1000.0 / cvar_drs_target->value;
	double f = cvar_drs_gain->value * (1.0 - representative_time / target_time) - 1.0;

	int scale = drs_effective_scale;
	if (representative_time < target_time * cvar_drs_adjust_up->value)
	{
		f += 0.5;
		clamp(f, 1, 10);
		scale += (int)f;
	}
	else if (representative_time > target_time * cvar_drs_adjust_down->value)
	{
		f -= 0.5;
		clamp(f, -1, -10);
		scale += f;
	}

	drs_current_scale = max(cvar_drs_minscale->integer, min(drs_max_scale(), scale));
	drs_effective_scale = drs_current_scale;
}

/* drs_process for the D3D12 renderer (d3d12_frontend_prepare_frame): its frame's
   GPU time is the same profiler row's (PROFILER_FRAME_TIME), and its world frames
   set drs_last_frame_world through vkpt_finish_frame. Returns the scale in use,
   for the readout R_BeginFrame_RTX feeds back (feedback.resolution_scale). */
int vkpt_drs_update(void)
{
	drs_process();
	return drs_effective_scale ? drs_effective_scale : scr_viewsize->integer;
}

/*
=================
vkpt_report_device_lost

Everything the driver will still answer once the context is dead. Called from
every site that can see VK_ERROR_DEVICE_LOST; it prints and then exits, which
is what the code did before, only now it says why first.

Read the output back to front:

  The CHECKPOINTS are the passes the queue reached. A marker reported at
  BOTTOM_OF_PIPE has finished; one at TOP_OF_PIPE has been fetched but not
  retired. The fault is in the pass on that boundary - usually the first
  TOP_OF_PIPE entry. An empty list means the fault happened before any
  profiled pass, which for this engine means the transfer submission or the
  acceleration-structure build.

  The ADDRESS RECORDS are what the memory unit was actually doing.
  READ_INVALID / WRITE_INVALID with a plausible-looking address is a shader
  running off the end of a buffer; EXECUTE_INVALID is a jump into unmapped
  memory, which on this hardware usually means a corrupt shader binding table
  or acceleration structure rather than a bad index.

NOTE ON robustBufferAccess: the device already enables it, so an ordinary
out-of-range index into a bound storage buffer is CLAMPED, not faulted. What
robustness does NOT cover - and therefore what a fault here is most likely to
be - is buffer-device-address arithmetic (bufferDeviceAddress is enabled),
acceleration-structure traversal over malformed geometry, and descriptors
that point at freed memory.
=================
*/
void vkpt_report_device_lost(const char* context)
{
	Com_EPrintf("================= DEVICE LOST =================" "\n");
	Com_EPrintf("Reported by: %s" "\n", context);

	if (qvk.supports_checkpoints && qvkGetQueueCheckpointDataNV)
	{
		const struct { const char* name; VkQueue queue; } queues[] = {
			{ "graphics", qvk.queue_graphics },
			{ "transfer", qvk.queue_transfer },
			{ "compute",  qvk.queue_compute  },
			{ "present",  qvk.queue_present  },
		};

		for (int q = 0; q < (int)LENGTH(queues); q++)
		{
			if (!queues[q].queue)
				continue;

			/* The present queue is often the graphics queue; asking twice is harmless. */
			uint32_t count = 0;
			qvkGetQueueCheckpointDataNV(queues[q].queue, &count, NULL);
			if (!count)
			{
				/* Say so rather than print nothing: an empty list means the fault
				   was in work with no perf marker - uploads, BLAS/TLAS builds - or
				   before the first marked pass of the frame. */
				Com_EPrintf("Checkpoints on the %s queue: none recorded" "\n", queues[q].name);
				continue;
			}

			VkCheckpointDataNV* data = alloca(sizeof(VkCheckpointDataNV) * count);
			memset(data, 0, sizeof(VkCheckpointDataNV) * count);
			for (uint32_t i = 0; i < count; i++)
				data[i].sType = VK_STRUCTURE_TYPE_CHECKPOINT_DATA_NV;
			qvkGetQueueCheckpointDataNV(queues[q].queue, &count, data);

			Com_EPrintf("Checkpoints on the %s queue (%u):" "\n", queues[q].name, count);
			for (uint32_t i = 0; i < count; i++)
			{
				const char* stage = "?";
				if (data[i].stage & VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT) stage = "finished";
				else if (data[i].stage & VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT) stage = "IN FLIGHT";

				Com_EPrintf("  %-10s %s" "\n", stage,
					data[i].pCheckpointMarker ? (const char*)data[i].pCheckpointMarker : "(null)");
			}
		}
	}
	else
	{
		Com_EPrintf("No checkpoint data: VK_NV_device_diagnostic_checkpoints unavailable%s." "\n",
			Cvar_VariableInteger("vk_gpu_diag") < 2 ? " (vk_gpu_diag 2 turns it on)" : "");
	}

	if (qvk.supports_device_fault && qvkGetDeviceFaultInfoEXT)
	{
		VkDeviceFaultCountsEXT counts = { .sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT };
		VkResult res = qvkGetDeviceFaultInfoEXT(qvk.device, &counts, NULL);

		if (res == VK_SUCCESS || res == VK_INCOMPLETE)
		{
			/* The vendor binary blob is for NVIDIA's own tools and is not something we
			   can print, so ask for none of it - a zero size is how the extension says
			   "skip it". */
			counts.vendorBinarySize = 0;

			VkDeviceFaultInfoEXT info = { .sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT };
			if (counts.addressInfoCount)
			{
				info.pAddressInfos = alloca(sizeof(VkDeviceFaultAddressInfoEXT) * counts.addressInfoCount);
				memset(info.pAddressInfos, 0, sizeof(VkDeviceFaultAddressInfoEXT) * counts.addressInfoCount);
			}
			if (counts.vendorInfoCount)
			{
				info.pVendorInfos = alloca(sizeof(VkDeviceFaultVendorInfoEXT) * counts.vendorInfoCount);
				memset(info.pVendorInfos, 0, sizeof(VkDeviceFaultVendorInfoEXT) * counts.vendorInfoCount);
			}

			res = qvkGetDeviceFaultInfoEXT(qvk.device, &counts, &info);
			if (res == VK_SUCCESS || res == VK_INCOMPLETE)
			{
				Com_EPrintf("Fault: %s" "\n", info.description);

				for (uint32_t i = 0; i < counts.addressInfoCount; i++)
				{
					const VkDeviceFaultAddressInfoEXT* a = &info.pAddressInfos[i];
					const char* kind;
					switch (a->addressType)
					{
					case VK_DEVICE_FAULT_ADDRESS_TYPE_READ_INVALID_EXT:           kind = "READ_INVALID"; break;
					case VK_DEVICE_FAULT_ADDRESS_TYPE_WRITE_INVALID_EXT:          kind = "WRITE_INVALID"; break;
					case VK_DEVICE_FAULT_ADDRESS_TYPE_EXECUTE_INVALID_EXT:        kind = "EXECUTE_INVALID"; break;
					case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_UNKNOWN_EXT: kind = "IP_UNKNOWN"; break;
					case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_INVALID_EXT: kind = "IP_INVALID"; break;
					case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_FAULT_EXT:   kind = "IP_FAULT"; break;
					default:                                                      kind = "NONE"; break;
					}

					/* The address is only known to within addressPrecision, which is a power
					   of two - the fault is somewhere in [addr & ~(p-1), that + p). */
					Com_EPrintf("  %-15s addr 0x%016llx  +/- 0x%llx" "\n", kind,
						(unsigned long long)a->reportedAddress,
						(unsigned long long)a->addressPrecision);

					/* A data address is only useful if it can be named. Instruction
					   pointers are shader code, which is not in any buffer. */
					if (a->addressType == VK_DEVICE_FAULT_ADDRESS_TYPE_READ_INVALID_EXT ||
						a->addressType == VK_DEVICE_FAULT_ADDRESS_TYPE_WRITE_INVALID_EXT ||
						a->addressType == VK_DEVICE_FAULT_ADDRESS_TYPE_EXECUTE_INVALID_EXT)
					{
						vkpt_buffer_registry_report(a->reportedAddress, a->addressPrecision);
						report_address_bindings(a->reportedAddress, a->addressPrecision);
					}
				}

				for (uint32_t i = 0; i < counts.vendorInfoCount; i++)
				{
					const VkDeviceFaultVendorInfoEXT* v = &info.pVendorInfos[i];
					Com_EPrintf("  vendor: %s (fault 0x%llx, code 0x%llx)" "\n", v->description,
						(unsigned long long)v->vendorFaultCode,
						(unsigned long long)v->vendorFaultData);
				}

				if (!counts.addressInfoCount && !counts.vendorInfoCount)
					Com_EPrintf("  (the driver recorded no address or vendor records)" "\n");
			}
			else
				Com_EPrintf("vkGetDeviceFaultInfoEXT failed: %s" "\n", qvk_result_to_string(res));
		}
		else
			Com_EPrintf("vkGetDeviceFaultInfoEXT failed: %s" "\n", qvk_result_to_string(res));
	}
	else
	{
		Com_EPrintf("No fault info: VK_EXT_device_fault unavailable%s." "\n",
			Cvar_VariableInteger("vk_gpu_diag") < 1 ? " (vk_gpu_diag 1 turns it on: the faulting address, at no frame cost)" : "");
	}

	Com_EPrintf("===============================================" "\n");

	/* Everything above went through Com_EPrintf, which reaches logs/console.log the
	   same way the old bare "Device lost!" did - that line survived every one of
	   these, so there is nothing here that needs flushing first. (Com_FlushLogs is
	   the SIGHUP log-rotation hook and is #ifndef _WIN32 anyway.) */
	exit(1);
}

void
R_BeginFrame_RTX(void)
{
	LOG_FUNC();

	qvk.current_frame_index = qvk.frame_counter % MAX_FRAMES_IN_FLIGHT;

	const bool present_stats = (cvar_present_stats && cvar_present_stats->integer != 0);
	// timed always: the waits are taken from the profiler's CPU frame time (cpuprof.h)
	uint64_t t_block_begin = Sys_Microseconds();

	VkResult res_fence = vkWaitForFences(qvk.device, 1, qvk.fences_frame_sync + qvk.current_frame_index, VK_TRUE, ~((uint64_t) 0));

	{
		const uint64_t fence_us = Sys_Microseconds() - t_block_begin;
		CPUPROF_WAITED(fence_us);
		CPUPROF_DETAIL_ADD(WAIT_BEGIN, fence_us);
		CPUPROF_DETAIL_ADD(WAIT_FENCE, fence_us);
		if (present_stats)
			present_stats_fence_us += fence_us;
	}
	
	if (res_fence == VK_ERROR_DEVICE_LOST)
	{
		// TODO implement a good error box or vid_restart or something
		vkpt_report_device_lost("vkWaitForFences on the frame-sync fence");
	}

	if (!qvk.swap_chain)
	{
		VkSurfaceCapabilitiesKHR surf_capabilities;
		vkGetPhysicalDeviceSurfaceCapabilitiesKHR(qvk.physical_device, qvk.surface, &surf_capabilities);

		// see if we're un-minimized again
		if (surf_capabilities.currentExtent.width != 0 && surf_capabilities.currentExtent.height != 0)
		{
			swapchain_reason = "un-minimized";
			recreate_swapchain();
		}
	}

	drs_process();
	if (vkpt_refdef.fd)
	{
		vkpt_refdef.fd->feedback.resolution_scale = (drs_effective_scale != 0) ? drs_effective_scale : scr_viewsize->integer;
	}

	qvk.extent_render = get_render_extent();
	qvk.gpu_slice_width = (get_pt_packed_width() + qvk.device_count - 1) / qvk.device_count;
	
	VkExtent2D extent_screen_images = get_screen_image_extent();
	// not the screen images' size under DLSS (get_taa_image_extent)
	VkExtent2D extent_taa_images = get_taa_image_extent(extent_screen_images);
	uint32_t screen_image_profile = vkpt_screen_image_profile();
	// vid_hdr_format, live: only matters while HDR is on
	const bool hdr_format_changed = qvk.surf_is_hdr && cvar_hdr_format
		&& cvar_hdr_format->integer != swapchain_hdr_format;

	if(!extents_equal(extent_screen_images, qvk.extent_screen_images) || !extents_equal(extent_taa_images, qvk.extent_taa_images)
	   || (!!cvar_hdr->integer != qvk.surf_is_hdr) || (!!cvar_vsync->integer != qvk.surf_vsync)
	   || hdr_format_changed
	   || (!!cvar_vsync_mailbox->integer != qvk.surf_vsync_mailbox)
	   || (screen_image_profile != screen_image_profile_current)
	   || (desired_swapchain_images() != swapchain_requested_images)
	   || (fg_wants_no_vsync() != swapchain_fg_forced_no_vsync))
	{
		swapchain_reason =
			!extents_equal(extent_screen_images, qvk.extent_screen_images) ? "screen image extent changed" :
			!extents_equal(extent_taa_images, qvk.extent_taa_images) ? "TAA image extent changed" :
			(screen_image_profile != screen_image_profile_current) ? "screen image profile changed" :
			(!!cvar_hdr->integer != qvk.surf_is_hdr) ? "vid_hdr changed" :
			hdr_format_changed ? "vid_hdr_format changed" :
			(!!cvar_vsync->integer != qvk.surf_vsync) ? "vid_vsync changed" :
			(!!cvar_vsync_mailbox->integer != qvk.surf_vsync_mailbox) ? "vid_vsync_mailbox changed" :
			(desired_swapchain_images() != swapchain_requested_images)
			? "swapchain image count changed" : "frame generation vsync override changed";
		const bool swapchain_changed = (!!cvar_hdr->integer != qvk.surf_is_hdr) || (!!cvar_vsync->integer != qvk.surf_vsync)
		   || hdr_format_changed
		   || (!!cvar_vsync_mailbox->integer != qvk.surf_vsync_mailbox)
		   || (desired_swapchain_images() != swapchain_requested_images)
		   || (fg_wants_no_vsync() != swapchain_fg_forced_no_vsync);
		qvk.extent_screen_images = extent_screen_images;
		qvk.extent_taa_images = extent_taa_images;
		screen_image_profile_current = screen_image_profile;
		rebuild_render_resources(swapchain_changed);
	}

	// pt_bounce_cull's path lists, which live in the tile buffer only while it is on
	vkpt_pt_ensure_tiles();

retry:;

	if (!qvk.swap_chain) // we're minimized, don't render
		return;

#ifdef VKPT_DEVICE_GROUPS
	VkAcquireNextImageInfoKHR acquire_info = {
		.sType = VK_STRUCTURE_TYPE_ACQUIRE_NEXT_IMAGE_INFO_KHR,
		.swapchain = qvk.swap_chain,
		.timeout = (~((uint64_t) 0)),
		.semaphore = qvk.semaphores[qvk.current_frame_index][0].image_available,
		.fence = VK_NULL_HANDLE,
		.deviceMask = (1 << qvk.device_count) - 1,
	};

	t_block_begin = Sys_Microseconds();
	VkResult res_swapchain = acquire_next_image_locked(
		qvk.semaphores[qvk.current_frame_index][0].image_available,
		&qvk.current_swap_chain_image_index);
#else
	t_block_begin = Sys_Microseconds();
	VkResult res_swapchain = acquire_next_image_locked(
		qvk.semaphores[qvk.current_frame_index][0].image_available,
		&qvk.current_swap_chain_image_index);
#endif
	{
		const uint64_t acquire_us = Sys_Microseconds() - t_block_begin;
		CPUPROF_WAITED(acquire_us);
		CPUPROF_DETAIL_ADD(WAIT_BEGIN, acquire_us);
		if (present_stats)
			present_stats_acquire_us += acquire_us;
	}
	if (present_stats)
	{
		report_present_stats(qvk.present_mode == VK_PRESENT_MODE_FIFO_KHR ? "FIFO" :
			qvk.present_mode == VK_PRESENT_MODE_MAILBOX_KHR ? "MAILBOX" : "IMMEDIATE",
			qvk.surf_num_images);
	}
	if(res_swapchain == VK_ERROR_OUT_OF_DATE_KHR || res_swapchain == VK_SUBOPTIMAL_KHR
	   || res_swapchain == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT) {
		swapchain_reason = (res_swapchain == VK_ERROR_OUT_OF_DATE_KHR) ? "acquire: OUT_OF_DATE" :
			(res_swapchain == VK_SUBOPTIMAL_KHR) ? "acquire: SUBOPTIMAL" : "acquire: FSE MODE LOST";
		recreate_swapchain();
		goto retry;
	}
	else if(res_swapchain != VK_SUCCESS) {
		Com_EPrintf("Error %d in vkAcquireNextImageKHR\n", res_swapchain);
	}

	if (qvk.wait_for_idle_frames) {
		vkpt_device_wait_idle();
		qvk.wait_for_idle_frames--;
	}

	vkResetFences(qvk.device, 1, qvk.fences_frame_sync + qvk.current_frame_index);

	vkpt_reset_command_buffers(&qvk.cmd_buffers_graphics);
	vkpt_reset_command_buffers(&qvk.cmd_buffers_transfer);
	vkpt_reset_command_buffers(&qvk.cmd_buffers_compute);

	// Process the profiler queries - always enabled to support DRS
	{
		/* RECORD, THEN SUBMIT. THIS USED TO SUBMIT FIRST AND RECORD AFTERWARDS.

		   The original order was:

		     reset_cmd_buf          = begin(graphics)
		     reset_cmd_buf_transfer = begin(transfer)
		     submit(reset_cmd_buf)                    <- ended and submitted here
		     vkpt_reset_query_pool(reset_cmd_buf_transfer)
		     vkpt_profiler_next_frame(reset_cmd_buf)  <- recorded into it AFTER

		   so every command `vkpt_profiler_next_frame` emits went into a command
		   buffer that had already been ended and submitted. That is undefined
		   behaviour, and validation reports the cascade it causes:

		     vkCmdWriteTimestamp() / vkCmdPipelineBarrier() /
		     vkCmdBindDescriptorSets() / vkCmdSetCheckpointNV(): was called in
		     VkCommandBuffer ... which is now in an invalid state (instead of
		     recording)

		   `vkCmdSetCheckpointNV` in that list is worth noting on its own: the
		   checkpoints are what vkpt_report_device_lost reads to say which pass
		   faulted, so the crash diagnostic was itself being recorded into an
		   invalid buffer.

		   The transfer command buffer is gone. It was never submitted, so the
		   query-pool reset it carried never executed at all - which is why
		   vkGetQueryPoolResults kept reporting "query not reset" - and
		   vkCmdResetQueryPool is not legal there anyway: the pool must come from
		   a family supporting graphics or compute, and this device picks a
		   DEDICATED transfer family (see the queue selection in
		   create_query_pool's neighbours). Doing the reset on the graphics
		   buffer is both legal and actually runs. */
		VkCommandBuffer reset_cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_graphics);

		vkpt_reset_query_pool(reset_cmd_buf);
		_VK(vkpt_profiler_next_frame(reset_cmd_buf, qfalse));
		// The whole GPU frame starts here, when the frame before it is done -
		// the first thing this frame puts on the graphics queue. Bottom of the
		// pipe, so the tail of that frame is not charged to this one.
		_VK(vkpt_profiler_query_after(reset_cmd_buf, PROFILER_GPU_FRAME, PROFILER_START));

		vkpt_submit_command_buffer_simple(reset_cmd_buf, qvk.queue_graphics, true);


	}

	// a material's rough_scale / metal_scale / emissive_scale changed: those maps
	// are made again at their new size, below (material.c)
	MAT_SyncUploadScales();
	vkpt_textures_destroy_unused();
	vkpt_textures_end_registration();
	vkpt_textures_update_descriptor_set();

	vkpt_vertex_buffer_upload_models();
	vkpt_draw_clear_stretch_pics();

	SCR_SetHudAlpha(1.f);
}

static void grab_view_record(VkCommandBuffer cmd_buf);    // R_GrabView, below

void
R_EndFrame_RTX(void)
{
	LOG_FUNC();

	if (!qvk.swap_chain)
	{
		vkpt_draw_clear_stretch_pics();
		return;
	}

	// 'mat print's picture of the material, over the console
	MAT_DrawPreview();
	// 'mat author's panel, map view and brush cursor
	MAT_AuthorDraw();

	if (cvar_profiler->integer) {
		VkCommandBuffer cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_transfer);

		draw_profiler(cvar_flt_enable->integer != 0, NULL);
	}
		
	if(cvar_tm_debug->integer)
		vkpt_tone_mapping_draw_debug();

	/* Simulation is over by the time the frame is being submitted; the render submit
	   span starts here and closes after vkQueueSubmit. */
	Reflex_SetMarker(VK_LATENCY_MARKER_SIMULATION_END_NV);
	Reflex_SetMarker(VK_LATENCY_MARKER_RENDERSUBMIT_START_NV);

	VkCommandBuffer cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_graphics);

	/* Swapchain images holding the interpolated frames, filled in by the frame
	   generation path below. fg_generated_count stays 0 when FG is off or fell back
	   to the ordinary single present. */
	uint32_t fg_interp_image_index[DLSSG_MAX_GENERATED_FRAMES];
	unsigned int fg_generated_count = 0;

	/* Microseconds this frame spent BLOCKED on the presentation path: waiting for the
	   present queue to drain, and waiting for a swapchain image to come free. This is
	   NOT render work - it is the pacer holding the render loop back - and it has to be
	   subtracted out before the frame interval is used to schedule the next group. See
	   the RUNAWAY note further down for why that subtraction is load-bearing. */
	uint64_t fg_stall_us = 0;

	/* The swapchain image holding the REAL frame. It is now the image R_BeginFrame
	   acquired, blitted BEFORE DLSSGApply - see the note at that blit. Defaults to that
	   image rather than 0: a frame that retargets to the extra images and then restores
	   this index must land back on the image it acquired, or that image is never
	   presented (see the leak note at the extra-image acquire). */
	uint32_t fg_real_image_index = qvk.current_swap_chain_image_index;
	bool fg_real_blitted = false;


	if (frame_ready)
	{
		if (qvk.effective_aa_mode == AA_MODE_UPSCALE)
		{
			vkpt_final_blit_simple(cmd_buf, qvk.images[VKPT_IMG_TAA_OUTPUT], qvk.extent_taa_output);
		}
		else if (DLSSEnabled()) {

			/* The DLSS arm of the motion blur pass - see the note at the other
			   one, after vkpt_taa. Running after the upscale rather than
			   before it is deliberate: blurring at render resolution and then
			   upscaling hands DLSS a frame whose edges have already been
			   smeared, which is exactly the input its sharpening is built to
			   fight. The motion field is still at render resolution here and
			   the shader samples it proportionally. */
			if (vkpt_motion_blur_is_enabled())
			{
				BEGIN_PERF_MARKER(cmd_buf, PROFILER_MOTION_BLUR);
				vkpt_motion_blur_record_cmd_buffer(cmd_buf);
				END_PERF_MARKER(cmd_buf, PROFILER_MOTION_BLUR);
			}

			// The DLSS arm of chromatic aberration - after the upscale, so DLSS
			// never sees the fringe and resolves it away as aliasing.
			if (vkpt_chromatic_aberration_is_enabled())
			{
				BEGIN_PERF_MARKER(cmd_buf, PROFILER_CHROMATIC_ABERRATION);
				vkpt_chromatic_aberration_record_cmd_buffer(cmd_buf);
				END_PERF_MARKER(cmd_buf, PROFILER_CHROMATIC_ABERRATION);
			}

			BEGIN_PERF_MARKER(cmd_buf, PROFILER_BLOOM);
			if (vkpt_bloom_will_run()) // the same test motion_blur.c's copy hand-off makes
			{
				vkpt_bloom_record_cmd_buffer(cmd_buf);
			}
			END_PERF_MARKER(cmd_buf, PROFILER_BLOOM);

			BEGIN_PERF_MARKER(cmd_buf, PROFILER_TONE_MAPPING);
			if (cvar_tm_enable->integer != 0)
			{
				vkpt_tone_mapping_record_cmd_buffer(cmd_buf, lastFrameTime <= 0.f ? lastWallClocktime : lastFrameTime, DLSSEnabled());
			}
			END_PERF_MARKER(cmd_buf, PROFILER_TONE_MAPPING);

			/* THE BARRIER FRAME GENERATION NEEDS ON THE IMAGE IT IS ABOUT TO READ,
			   AND IT MUST NOT BE A SIDE EFFECT OF TONE MAPPING BEING ENABLED.

			   Everything below consumes VKPT_IMG_DLSS_OUTPUT, which DLSS wrote
			   earlier in this same command buffer. The only thing that used to
			   separate that write from these reads was a pair of BARRIER_COMPUTEs
			   INSIDE vkpt_tone_mapping_record_cmd_buffer (tone_mapping.c, around
			   the histogram dispatch and again at the end of the function) - so
			   with tm_enable 0 the whole call is skipped and both barriers go with
			   it. Frame generation then interpolates from a colour image that is
			   still being written, which is exactly the "violent warping, every
			   other frame" that tm_enable 1 appears to cure. It cures nothing; it
			   just puts the barrier back by accident.

			   Emitting it here, at the consumer, is the fix: it is correct whether
			   or not tone mapping ran, and it is idempotent when tone mapping did
			   run (a redundant execution barrier on an image already synchronised
			   costs nothing measurable and cannot be wrong).

			   Sized as write -> read on the whole image, GENERAL to GENERAL, which
			   is the same shape tone_mapping.c's own BARRIER_COMPUTE has. */
			{
				VkImageSubresourceRange subresource_range = {
					.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
					.baseMipLevel   = 0,
					.levelCount     = 1,
					.baseArrayLayer = 0,
					.layerCount     = 1
				};

				IMAGE_BARRIER(cmd_buf,
					.image            = qvk.images[VKPT_IMG_DLSS_OUTPUT],
					.subresourceRange = subresource_range,
					.srcAccessMask    = VK_ACCESS_SHADER_WRITE_BIT,
					.dstAccessMask    = VK_ACCESS_SHADER_READ_BIT,
					.oldLayout        = VK_IMAGE_LAYOUT_GENERAL,
					.newLayout        = VK_IMAGE_LAYOUT_GENERAL);
			}

			// DLSS 5 Neural Rendering: on the finished, tone-mapped, HUD-less frame,
			// before frame generation interpolates it and before the HUD is drawn.
			// Photo mode skips it - accumulation stays the unbiased reference.
			if (DLSS5Enabled() && !accumulation_bypasses_dlss()) {
				DLSS5Apply(cmd_buf, vkpt_dlss5_take_history_reset() ? qtrue : qfalse);
			}


			// Frame generation runs here, on the FINAL pre-HUD image: DLSS output after
			// bloom and tone mapping, and before vkpt_draw_submit_stretch_pics() paints
			// the HUD into the swapchain. That ordering is what makes VKPT_IMG_DLSS_OUTPUT
			// a usable HUD-less colour buffer.
			//
			// NOTE: this only PRODUCES the interpolated frame. Presenting it needs a
			// second, timed vkQueuePresentKHR roughly halfway between two real frames,
			// which does not exist yet - there is exactly one present per rendered frame
			// further down. Until then "pt_dlss_fg_show 1" displays the interpolated
			// image in place of the real one so it can be judged by eye.
			//
			// Photo mode turns frame generation off along with DLSS itself: the scene
			// is paused, so there is no motion to interpolate, and every frame the
			// player sees should be a real accumulation step. Interpolating between
			// two adjacent steps would just show a blend of two sample counts, which
			// is precisely the convergence being watched. See
			// accumulation_bypasses_dlss().
			if (DLSSGEnabled() && !accumulation_bypasses_dlss()) {
				/* HOW MANY GENERATED FRAMES CAN THIS DISPLAY ACTUALLY SHOW?

				   A fixed-refresh display shows at most one frame per refresh interval. Presenting
				   more than that does not raise the frame rate the eye receives - the display just
				   samples the group at whatever phase it drifts into, and because the group repeats
				   once per RENDERED frame, the motion you perceive collapses back to the base rate.
				   That is what 4x at a 35 fps base looks like on a 60Hz panel: 140 presents/s that
				   read as 35, plus the interpolation artifacts and latency of 4x. pt_dlss_fg_debug
				   shows it directly - one colour holds, then drifts, rather than cycling evenly.

				   So cap the generated frames at what fits: round(render interval / refresh
				   interval) presents per group. base 15 -> 4x, base 20 -> 3x, base 30 -> 2x, which
				   is the multiplier table that was previously left to the player to get right.

				   This is deliberately NOT a swapchain change - desired_swapchain_images() keys off
				   DLSSGMultiplier(), which stays at what the user asked for, so the image count is
				   unchanged and nothing recreates. Under FIFO the interval is already
				   multiplier x refresh, so the budget equals the multiplier and this is a no-op.

				   Floored at 1 generated frame: if FG is on the player gets at least 2x rather than
				   having it silently switch itself off, which would oscillate around the boundary. */
				{
					static cvar_t *cv_adapt = NULL;
					if (!cv_adapt) cv_adapt = Cvar_Get("pt_dlss_fg_adapt", "0", CVAR_ARCHIVE);
				   /* DEFAULT 0 - THIS SERVO DOES NOT CONVERGE, do not switch it back on
				      without reading this.

				      The budget is computed from the render interval, but CHANGING the
				      budget changes the render interval - each extra generated frame is
				      another Evaluate and another present. So the control input moves the
				      measured variable and it oscillates. A deadband and a one-second dwell
				      only slowed it down: Matt's log still shows 2x/3x alternating once a
				      second, 81 changes in 89 seconds, saturating the dwell.

				      A group whose size keeps changing cannot be paced, so this was doing
				      more harm than the mismatch it was meant to correct. The multiplier
				      table further down this file is guidance for the PLAYER; picking it
				      automatically needs a measurement that does not depend on the choice
				      (GPU time with FG excluded, say), which does not exist here yet. */

					unsigned int budget = 0;   /* 0 = no limit */
				int hz = Reflex_DisplayRefreshHz();
				if (cv_adapt->integer && hz > 0 && fg_render_interval_us > 0.0) {
					double refresh_us = 1000000.0 / (double)hz;
					double ratio = fg_render_interval_us / refresh_us;   /* presents that fit */

					/* HYSTERESIS IS NOT OPTIONAL HERE.

					   The first version of this rounded `ratio` every frame, and with the
					   interval sitting near a boundary it flapped 2x <-> 3x on ALTERNATE
					   FRAMES - 44 multiplier changes in one short session in Matt's log.
					   A group whose SIZE changes every frame cannot be paced: the slot
					   count, the group duration and the swapchain acquire all move
					   together, so the schedule never settles and the debug colours read
					   as noise. It was almost certainly the worst of the three problems
					   and it was one I introduced.

					   So: a deadband wide enough that ordinary interval jitter cannot
					   cross it, one step at a time, and at most one change a second. */
					static int      cur_presents   = 0;
					static uint64_t last_change_us = 0;
					uint64_t now_cmp = Sys_Microseconds();

					if (cur_presents == 0) {
						/* First look: go straight to the right answer rather than
						   climbing to it one step per second. */
						cur_presents = (int)(ratio + 0.5);
						if (cur_presents < 2) cur_presents = 2;
						last_change_us = now_cmp;
					}
					else {
						int want = cur_presents;
						if (ratio > (double)cur_presents + 0.35)
							want = cur_presents + 1;
						else if (ratio < (double)cur_presents - 0.35)
							want = cur_presents - 1;
						if (want < 2)
							want = 2;

						if (want != cur_presents && now_cmp - last_change_us > 1000000) {
							cur_presents = want;
							last_change_us = now_cmp;
						}
					}

					budget = (unsigned int)(cur_presents - 1);
				}
				DLSSGSetFrameBudget(budget);
				}

				/* Reads the PREVIOUS frame's finished images, before this frame overwrites
				   them. pt_dlss_fg_compare 1, once a second. */
				fg_debug_compare_frames(DLSSGGeneratedFrames());

				/* RETAIN THE REAL FRAME BEFORE EVALUATE, NOT AFTER.
				
				   The real frame used to be blitted from VKPT_IMG_DLSS_OUTPUT *after* DLSSGApply,
				   and that image is the backbuffer handed to DLSS-G. NVIDIA's guide is explicit
				   that manual retention is only safe if the architecture GUARANTEES the buffer is
				   not overwritten, and nothing here guaranteed it. Measured: all 7 swapchain images
				   held GENERATED content (0.14-0.87 from the generated image, 10.2 from the real
				   one) even though the present layer named a different image for the real frame
				   every group. No real frame ever reached the screen - which is why there was no
				   tearing with vsync off and why motion stayed at the base rate however well the
				   presents were paced. Matt called this from the symptoms long before it was
				   measured.
				
				   So take the copy FIRST, into the image R_BeginFrame already acquired. The
				   generated frames go into the extra images instead - the same number of acquires
				   either way, and the present order (generated first, real last) is set by the
				   enqueue, not by which image plays which role. Correct regardless of whether
				   DLSS-G actually clobbers the backbuffer: it is the ordering the SDK asks for. */
				if (DLSSGFeatureReady() && !DLSSGShowInterpolated()
				    && DLSSGGeneratedFrames() > 0 && qvk.device_count == 1)
				{
					fg_real_image_index = qvk.current_swap_chain_image_index;
					vkpt_final_blit_simple(cmd_buf, GetDLSSImage(), GetDLSSExtent());
					if (fg_real_image_index < LENGTH(fg_image_role))
						fg_image_role[fg_real_image_index] = FG_ROLE_REAL;
					fg_real_blitted = true;
				}

				DLSSGApply(cmd_buf, dlssg_reset_history ? qtrue : qfalse);
				dlssg_reset_history = false;
			}

			/* Real frame generation: present every interpolated frame, THEN the real one.
			   The interpolated frames represent moments between the previous real frame and
			   this one, so they all go out first, in index order.
			
			   An Nx multiplier needs N swapchain images: the one R_BeginFrame already took
			   holds generated frame 1, and N-1 more are acquired here along with one for the
			   real frame. Acquiring at this point rather than up front matters: by now the
			   frame is known to be presentable, so no path acquires an image and then fails
			   to present it, which would starve the swapchain. If any acquire fails we fall
			   back to the ordinary single present - nothing has been retargeted yet, and the
			   images acquired so far are still presented, just without interpolation. */
			/* Must agree with the DLSSGApply gate above: with photo mode bypassing
			   frame generation no interpolated image was produced this frame, so the
			   group must collapse to the single real present. Asking for frames that
			   were never generated would present whatever those images still held from
			   before the pause. */
			unsigned int fg_want = accumulation_bypasses_dlss() ? 0u : DLSSGGeneratedFrames();
			/* fg_real_blitted: SWAPCHAIN IMAGE LEAK, fixed 2026-10-03. The real-frame copy
			   above and this block both gate on DLSSGFeatureReady(), but DLSSGApply between
			   them creates the feature lazily. On the frame it was (re)created - startup, and
			   after every photo-mode entry or exit, since the screen-image rebuild destroys
			   it - the copy was skipped, fg_real_image_index stayed 0, and this block still
			   ran: the real frame was presented as image 0 and the image R_BeginFrame
			   acquired was never presented. One image leaked per occurrence until the app
			   held all of them and acquire_next_image_locked() polled forever - the photo
			   mode freeze with frame generation on (dump: main thread in that acquire,
			   present thread idle, swapchain_diag.txt showing all 7 images held). Building
			   the group only when this frame's real copy was taken keeps the two gates in
			   step; the creating frame falls back to a single present. */
			if (fg_want > 0 && fg_real_blitted && DLSSGFeatureReady() && !DLSSGShowInterpolated()
			    && qvk.device_count == 1)
			{
				/* fg_want extra images: fg_want-1 for the remaining generated frames, plus
				   one for the real frame, which is always the last one acquired. */
				/* Vulkan only permits numImages - minImageCount + 1 images to be acquired at
				   once, and a queued present still holds its image. Wait for just enough of the
				   backlog to clear that this group fits, rather than draining completely - a
				   full drain would collapse the one-frame scheduling lead below, which is what
				   lets the GPU finish a frame before its first present falls due. */
				{
					/* Under FIFO every queued present costs a whole refresh interval of latency, so
					   let the previous group finish completely before starting the next: the driver
					   then never holds more than one group and latency stops accumulating with the
					   swapchain image count. This also throttles the render rate to refresh /
					   multiplier, which under FIFO is what it would settle at anyway.
					
					   Outside FIFO nothing is waiting on vblank, so only the acquire limit matters
					   and a deeper queue is free throughput. */
					unsigned int hold_limit = (qvk.surf_num_images > 2)
						? (unsigned int)qvk.surf_num_images - 2u : 1u;
					unsigned int group = fg_want + 1u;
					unsigned int max_pending = (hold_limit > group) ? hold_limit - group : 0u;

					/* Deliberately NOT 0 under FIFO. Waiting for the entire group to drain couples
					   the main thread's frame time to the group duration, which is the other half of
					   the runaway described above. The acquire limit alone is enough. */

					uint64_t stall_begin_us = Sys_Microseconds();
					FGPresent_WaitUntilPending(max_pending);
					fg_stall_us += Sys_Microseconds() - stall_begin_us;
				}

				uint32_t fg_extra[DLSSG_MAX_GENERATED_FRAMES];
				unsigned int fg_acquired = 0;
				bool fg_acquire_ok = true;

				uint64_t acquire_begin_us = Sys_Microseconds();
				for (unsigned int i = 0; i < fg_want; i++) {
					VkResult res_fg = acquire_next_image_locked(
						qvk.semaphores[qvk.current_frame_index][0].image_available_fg[i],
						&fg_extra[i]);

					if (res_fg != VK_SUCCESS && res_fg != VK_SUBOPTIMAL_KHR) {
						static bool fg_acquire_warned = false;
						if (!fg_acquire_warned) {
							fg_acquire_warned = true;
							Com_WPrintf("DLSS-G: swapchain acquire %u/%u failed (%d),"
								" falling back to single present\n", i + 1, fg_want, res_fg);
						}
						fg_acquire_ok = false;
						break;
					}
					fg_acquired++;
				}
				fg_stall_us += Sys_Microseconds() - acquire_begin_us;

				/* A short acquire is not fatal: with fg_acquired extra images we can still show
				   fg_acquired generated frames plus the real one, using the images we did get.
				   DLSS-G already produced all fg_want of them; the surplus is simply not shown
				   this frame. Only fg_acquired == 0 falls all the way back to a single present.
				   Doing it this way means every image acquired above is written and presented,
				   so none can be orphaned. */
				(void)fg_acquire_ok;
				unsigned int fg_show = fg_acquired;

				if (fg_show > 0) {
					/* Generated frame 1 goes into the image R_BeginFrame acquired; the rest go
					   into fg_extra[0 .. fg_show-2]. fg_extra[fg_show-1] takes the real frame. */
					/* Every generated frame goes into an extra image now; the real frame already
					   owns the one R_BeginFrame acquired. Same number of acquires as before. */
					for (unsigned int i = 0; i < fg_show; i++)
						fg_interp_image_index[i] = fg_extra[i];

					/* Each interpolated frame + the HUD. _keep leaves the queued pics in place
					   so the same HUD can be drawn again into every later image; without it the
					   HUD would only appear on the first presented frame of each group. */
					for (unsigned int i = 0; i < fg_show; i++) {
						qvk.current_swap_chain_image_index = fg_interp_image_index[i];
						vkpt_final_blit_simple(cmd_buf, GetDLSSGImage(i + 1), GetDLSSExtent());
						if (qvk.current_swap_chain_image_index < LENGTH(fg_image_role))
							fg_image_role[qvk.current_swap_chain_image_index] = FG_ROLE_GEN;

						{
							static cvar_t *cv_fgdbg = NULL;
							if (!cv_fgdbg) cv_fgdbg = Cvar_Get("pt_dlss_fg_debug", "0", 0);
							if (cv_fgdbg->integer)
								fg_debug_paint_current_swapchain_image(cmd_buf, i);
						}

						vkpt_draw_submit_stretch_pics_keep(cmd_buf);
					}

					fg_generated_count = fg_show;

					/* One-shot: proves frame generation actually engaged at the requested
					   multiplier rather than silently falling back. */
					static unsigned int fg_announced_mult = 0;
					if (fg_announced_mult != fg_show + 1) {
						fg_announced_mult = fg_show + 1;
						Com_Printf("DLSS-G: %ux ACTIVE - %u generated + 1 real = %u presents"
							" per rendered frame, %u swapchain images\n",
							fg_show + 1, fg_show, fg_show + 1, qvk.surf_num_images);
					}

					/* Everything from here on - the real blit below and the HUD pass after the
					   branch - targets the last acquired image instead. */
					qvk.current_swap_chain_image_index = fg_real_image_index;
				}
			}

			/* THE CONTROL. Runs whether or not frame generation is on, because the whole
			   "no real frame reaches the swapchain" finding rests on VKPT_IMG_DLSS_OUTPUT
			   being the real frame, and that has never been verified. With pt_dlss_fg 0 there
			   is no generated content anywhere, so every swapchain image MUST match it. If it
			   does, the reference is sound and the FG path corrupts the copy. If it does not,
			   the reference is the wrong image and every conclusion drawn from it is void -
			   including that one. Matt said the real dump did not look like the game, and that
			   was set aside too readily. */
			fg_debug_dump_frames(DLSSGEnabled() ? DLSSGGeneratedFrames() : 0);

			/* Same reason as fg_want: nothing was interpolated this frame, so there is
			   no interpolated image to show and the real one has to be blitted instead. */
			if (DLSSGShowInterpolated() && !accumulation_bypasses_dlss())
				vkpt_final_blit_simple(cmd_buf, GetDLSSGImage(1), GetDLSSExtent());
			else if (!fg_real_blitted)
				{
				/* Only when frame generation did not already take the copy above. */
				vkpt_final_blit_simple(cmd_buf, GetDLSSImage(), GetDLSSExtent());
				if (qvk.current_swap_chain_image_index < LENGTH(fg_image_role))
					fg_image_role[qvk.current_swap_chain_image_index] = FG_ROLE_REAL;
			}
		}
		else
		{
			VkExtent2D extent_unscaled_half;
			extent_unscaled_half.width = qvk.extent_unscaled.width / 2;
			extent_unscaled_half.height = qvk.extent_unscaled.height / 2;

			if (extents_equal(qvk.extent_render, qvk.extent_unscaled) ||
				(extents_equal(qvk.extent_render, extent_unscaled_half) && drs_effective_scale == 0)) // don't do nearest filter 2x upscale with DRS enabled
				vkpt_final_blit_simple(cmd_buf, qvk.images[VKPT_IMG_TAA_OUTPUT], qvk.extent_taa_output);
			else
				vkpt_final_blit_filtered(cmd_buf);
		}

		// a picture of the 3D view alone, before the 2D goes over it (R_GrabView)
		grab_view_record(cmd_buf);

		frame_ready = false;
	}

	vkpt_draw_submit_stretch_pics(cmd_buf);

	/* Room for one extra entry each: the second acquire to wait on, and the second
	   present to signal. A binary semaphore can only be waited on once, so the two
	   presents cannot share render_finished. */
	enum { FG_SEM_SLOTS = DLSSG_MAX_GENERATED_FRAMES + 1 };
	VkSemaphore wait_semaphores[FG_SEM_SLOTS];
	VkPipelineStageFlags wait_stages[FG_SEM_SLOTS];
	uint32_t wait_device_indices[FG_SEM_SLOTS];
	for (int i = 0; i < FG_SEM_SLOTS; i++) {
		wait_semaphores[i] = VK_NULL_HANDLE;
		wait_stages[i] = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
		wait_device_indices[i] = 0;
	}
	wait_semaphores[0] = qvk.semaphores[qvk.current_frame_index][0].image_available;
	int wait_semaphore_count = 1;

	/* Single GPU presents wait on the per-IMAGE semaphores; the multi-GPU device-group
	   path keeps its per-GPU render_finished semaphores untouched. */
	bool per_image_present_sems = (qvk.device_count == 1 && qvk.semaphores_present != NULL);

	VkSemaphore signal_semaphores[VKPT_MAX_GPUS + DLSSG_MAX_GENERATED_FRAMES];
	uint32_t signal_device_indices[VKPT_MAX_GPUS + DLSSG_MAX_GENERATED_FRAMES];
	int signal_semaphore_count;

	/* With frame generation the present thread establishes readiness through a TIMELINE
	   semaphore and presents with no wait semaphore, so these binary per-image present
	   semaphores must NOT be signalled - nothing would ever wait on them. See
	   fg_present.h: signalling them is what made every present in a group become
	   presentable at the same instant and flip in pairs. */
	const bool fg_thread_presents = (fg_generated_count > 0)
	                             && FGPresent_TimelineAvailable();

	if (fg_thread_presents)
	{
		signal_semaphore_count = 0;
	}
	else if (per_image_present_sems)
	{
		signal_semaphores[0] = qvk.semaphores_present[qvk.current_swap_chain_image_index];
		signal_device_indices[0] = 0;
		signal_semaphore_count = 1;
	}
	else
	{
		for (int gpu = 0; gpu < qvk.device_count; gpu++)
		{
			signal_semaphores[gpu] = qvk.semaphores[qvk.current_frame_index][gpu].render_finished;
			signal_device_indices[gpu] = gpu;
		}
		signal_semaphore_count = qvk.device_count;
	}

	/* One extra acquire to wait on, and one extra present to signal, per generated
	   frame. Each interpolated frame lives in its own swapchain image and so gets
	   that image's own present semaphore; frame generation only ever runs on the
	   single-GPU path, so per_image_present_sems is necessarily true here. */
	for (unsigned int i = 0; i < fg_generated_count; i++)
	{
		wait_semaphores[wait_semaphore_count] = qvk.semaphores[qvk.current_frame_index][0].image_available_fg[i];
		wait_semaphore_count++;

		if (!fg_thread_presents)
		{
			signal_semaphores[signal_semaphore_count] = qvk.semaphores_present[fg_interp_image_index[i]];
			signal_device_indices[signal_semaphore_count] = 0;
			signal_semaphore_count++;
		}
	}

	/* HDR10 swapchain (issue #33): every image this submit presents - each generated
	   frame and the real one - has been drawn, HUD included, into its scRGB frame
	   image. Encode each to PQ into the swapchain image itself. A no-op otherwise. */
	if (vkpt_hdr10_active())
	{
		for (unsigned int i = 0; i < fg_generated_count; i++)
			vkpt_hdr10_encode(cmd_buf, fg_interp_image_index[i]);
		vkpt_hdr10_encode(cmd_buf, qvk.current_swap_chain_image_index);
	}

	// ...and ends with the last of its work before present: the blit, the HUD
	// and frame generation included (see PROFILER_GPU_FRAME).
	_VK(vkpt_profiler_query_after(cmd_buf, PROFILER_GPU_FRAME, PROFILER_STOP));

	vkpt_submit_command_buffer(
		cmd_buf,
		qvk.queue_graphics,
		(1 << qvk.device_count) - 1,
		wait_semaphore_count, wait_semaphores, wait_stages, wait_device_indices,
		signal_semaphore_count, signal_semaphores, signal_device_indices,
		qvk.fences_frame_sync[qvk.current_frame_index]);

	/* Right after the frame submit, so it completes when the frame's work does. */
	uint64_t fg_timeline_value = fg_thread_presents
	                           ? FGPresent_SignalTimeline(qvk.queue_graphics) : 0;

	Reflex_SetMarker(VK_LATENCY_MARKER_RENDERSUBMIT_END_NV);


#ifdef VKPT_IMAGE_DUMPS
	if (cvar_dump_image->integer) {
		_VK(vkpt_queue_wait_idle(qvk.queue_graphics));

		VkImageSubresource subresource = {
			.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
			.arrayLayer = 0,
			.mipLevel = 0
		};

		VkSubresourceLayout subresource_layout;
		vkGetImageSubresourceLayout(qvk.device, qvk.dump_image, &subresource, &subresource_layout);

		void *data;
		_VK(vkMapMemory(qvk.device, qvk.dump_image_memory, 0, qvk.dump_image_memory_size, 0, &data));
		save_to_pfm_file("color_buffer", qvk.frame_counter, IMG_WIDTH, IMG_HEIGHT, (char *)data, subresource_layout.rowPitch, 0);
		vkUnmapMemory(qvk.device, qvk.dump_image_memory);

		Cvar_SetInteger(cvar_dump_image, 0, FROM_CODE);
	}
#endif

	/* Tag the present with this frame's Reflex id so the driver can tie it back to
	   the markers above. Harmless when Reflex is off. */
	uint64_t reflex_present_id = Reflex_CurrentPresentID();
	VkPresentIdKHR present_id_info = {
		.sType          = VK_STRUCTURE_TYPE_PRESENT_ID_KHR,
		.swapchainCount = 1,
		.pPresentIds    = &reflex_present_id,
	};

	VkPresentInfoKHR present_info = {
		.sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
		.pNext              = (Reflex_PresentIdAvailable() && reflex_present_id)
			? &present_id_info : NULL,
		.waitSemaphoreCount = per_image_present_sems ? 1 : (uint32_t)qvk.device_count,
		.pWaitSemaphores    = per_image_present_sems
			? &qvk.semaphores_present[qvk.current_swap_chain_image_index]
			: signal_semaphores,
		.swapchainCount     = 1,
		.pSwapchains        = &qvk.swap_chain,
		.pImageIndices      = &qvk.current_swap_chain_image_index,
		.pResults           = NULL,
	};

#ifdef VKPT_DEVICE_GROUPS
	uint32_t present_device_mask = 1;
	VkDeviceGroupPresentInfoKHR group_present_info = {
		.sType				= VK_STRUCTURE_TYPE_DEVICE_GROUP_PRESENT_INFO_KHR,
		.swapchainCount		= 1,
		.pDeviceMasks		= &present_device_mask,
		.mode				= VK_DEVICE_GROUP_PRESENT_MODE_LOCAL_BIT_KHR,
	};

	if (qvk.device_count > 1) {
		present_info.pNext = &group_present_info;
	}
#endif

	/* The interpolated frame goes out FIRST. Both presents wait on the same submit, so
	   the only thing establishing their order is the order of these two calls.
	
	   No explicit sleep between them: under FIFO the presentation engine already spaces
	   consecutive presents one refresh interval apart, which is exactly the pacing FG
	   wants as long as the renderer keeps up with half the refresh rate. Pacing only
	   needs solving explicitly for the non-FIFO modes and for the case where it does
	   not - see the notes on present pacing. */
	/* ---- Frame generation: hand the whole group to the present thread ----
	
	   The group is [generated 1 .. generated N, real], spread evenly across one frame
	   interval. Issuing them inline does not work: measured, all six of a 6x group
	   landed within ~300us of a 5000us frame, so the display only ever scanned out the
	   last one and every generated frame was discarded unseen.
	
	   The schedule is kept in absolute time and simply advanced by one interval per
	   group, so it self-corrects: if the renderer falls behind, the deadlines are
	   already in the past and everything goes out immediately. */
	bool fg_presented_by_thread = false;

	if (fg_generated_count > 0)
	{
		static uint64_t fg_sched_next_us = 0;
		static uint64_t fg_prev_group_us = 0;

		uint64_t now_us = Sys_Microseconds();

		/* Smoothed interval between rendered frames, with absurd deltas ignored so a
		   level load or a breakpoint does not poison the average.
		
		   SUBTRACT THE STALL - this is the fix for "the base rate never recovers".
		
		   The raw group-to-group delta is NOT the render capability: the main thread is
		   deliberately held back by FGPresent_WaitUntilPending() and by the swapchain
		   acquire, both of which are paced by this very schedule. Feeding that delta back
		   in makes the loop self-referential - the group duration sets the frame time and
		   the frame time sets the group duration - so it is a fixed point at ANY rate. It
		   can only ever ratchet DOWN (a hitch widens the interval permanently) and has no
		   term at all that responds to the GPU getting faster. That is why switching to a
		   lighter DLSS mode did not raise the frame rate: nothing in the schedule could
		   observe the extra headroom.
		
		   `dt - fg_stall_us` is what the frame actually needed with the pacer removed, so
		   the interval converges on what the GPU can really do and the schedule opens up
		   to match. */
		if (fg_prev_group_us != 0) {
			double raw = (double)(now_us - fg_prev_group_us);
			double dt  = raw - (double)fg_stall_us;
			if (raw > 100.0 && raw < 250000.0)
				fg_frame_interval_us = (fg_frame_interval_us > 0.0)
					? fg_frame_interval_us * 0.85 + raw * 0.15 : raw;
			if (dt > 100.0 && dt < 250000.0)
				fg_render_interval_us = (fg_render_interval_us > 0.0)
					? fg_render_interval_us * 0.85 + dt * 0.15 : dt;
		}
		fg_prev_group_us = now_us;

		unsigned int total = fg_generated_count + 1;
		double interval = (fg_render_interval_us > 0.0) ? fg_render_interval_us : 16666.0;

		/* VSYNC OFF MEANS NO SCHEDULE DERIVED FROM THE DISPLAY. Everything below this
		   point used to apply outside FIFO too: the slot clamped to one refresh, then
		   REPLACED by the measured vblank period, a floor of a full refresh between
		   presents, and deadlines a whole GPU frame-time ahead. So a 2x group always
		   spanned two refreshes and the base rate could never exceed refresh / 2 - 30 fps
		   on a 60Hz panel, ~49 on the 98Hz reading in issue #15 - and deadlines holding
		   swapchain images throttled the renderer below even that. Frame generation does
		   not work that way: the base rate is whatever the GPU renders, and the generated
		   frames are slotted evenly between consecutive real ones.

		   So outside FIFO the group is handed to the present thread with RELATIVE slots:
		   the first present flips as soon as the GPU finishes, the rest follow at
		   pace * cadence / total, and a group is abandoned the moment the next one is
		   ready (see FGPresent_Enqueue). pt_dlss_fg_uncapped 0 restores the old schedule
		   for comparison. */
		static cvar_t *cv_uncapped = NULL;
		if (!cv_uncapped) cv_uncapped = Cvar_Get("pt_dlss_fg_uncapped", "1", CVAR_ARCHIVE);
		static cvar_t *cv_pace = NULL;
		if (!cv_pace) cv_pace = Cvar_Get("pt_dlss_fg_pace", "0.95", CVAR_ARCHIVE);

		/* VRR TAKES THE RELATIVE PATH EVEN UNDER FIFO (issue #22). The FIFO schedule below
		   assumes one present retires per vblank, so it pins the slot to the refresh period.
		   On a G-SYNC display there is no fixed vblank - FIFO flips as each present arrives -
		   and a 4x group then spans 4 x 6.94 = 27.8 ms on a 144 Hz panel while a 35 fps
		   render arrives every 28.6. The schedule gains 0.8 ms a frame, the deadlines slide
		   into the past, the presents bunch at the 0.85-slot floor (the reporter's 5.96 ms
		   gaps, then 10.6), and every second or so the anchor jumps forward (the 12.9 ms
		   gaps) - judder - while the lead held each real frame 40 ms and the main thread
		   stalled 27 ms a frame waiting for it. Relative pacing spreads the group over the
		   measured render cadence from the moment it is ready, which is what VRR shows.
		   The refresh period stays as a floor (min_gap_us below). */
		const bool fg_vrr = Reflex_DisplayVRR();
		const bool fg_uncapped = cv_uncapped->integer != 0
			&& (qvk.present_mode != VK_PRESENT_MODE_FIFO_KHR || fg_vrr);
		float fg_pace = cv_pace->value;
		if (fg_vrr) {
			/* Under VRR the slots ARE the display intervals, so pace < 1 shows up directly as
			   a short-short-short-long rhythm. Reflex holds the cadence there, and a group
			   that runs long is cut short by the next one becoming ready. */
			static cvar_t *cv_vrr_pace = NULL;
			if (!cv_vrr_pace) cv_vrr_pace = Cvar_Get("pt_dlss_fg_vrr_pace", "1.0", CVAR_ARCHIVE);
			fg_pace = cv_vrr_pace->value;
		}
		if (fg_pace < 0.5f) fg_pace = 0.5f;
		if (fg_pace > 1.0f) fg_pace = 1.0f;
		const uint32_t fg_group_size = fg_uncapped ? total : 0u;

		/* ORDER MATTERS HERE, and getting it wrong is what produced 14.2 ms present gaps
		   on a 16.67 ms display. The slot, the group duration and the floor all have to be
		   settled BEFORE the anchor, because the anchor's re-anchor window and the floor
		   are both expressed in terms of them. Previously the anchor was computed first
		   from `interval`, which at 30 fps with a 30 ms stall is about 3 ms, so the window
		   collapsed and the group was re-anchored every single frame. */

		/* ---- 1. the slot: how far apart consecutive presents should be ---- */
		double slot = interval / (double)total;

		int refresh_hz = Reflex_DisplayRefreshHz();
		if (refresh_hz > 0) {
			double refresh_slot = 1000000.0 / (double)refresh_hz;

			if (qvk.present_mode == VK_PRESENT_MODE_FIFO_KHR) {
				/* FIFO retires one present per vblank, so the presented rate is the
				   refresh rate whatever we ask for. Pin the slot to it rather than derive
				   it from our own frame rate, and no feedback path is left to run away.
				   Asking for less is actively harmful: the present thread would block
				   inside vkQueuePresentKHR holding the swapchain lock. */
				slot = refresh_slot;
			}
			else if (!fg_uncapped && refresh_slot < slot) {
				/* Never stretch a group wider than the display can resolve. */
				slot = refresh_slot;
			}
		}

		/* ---- 2. the display's own clock, which overrides both ---- */
		static cvar_t *cv_vblank = NULL;
		if (!cv_vblank) cv_vblank = Cvar_Get("pt_dlss_fg_vblank", "1", CVAR_ARCHIVE);
		static cvar_t *cv_vboffset = NULL;
		if (!cv_vboffset) cv_vboffset = Cvar_Get("pt_dlss_fg_vblank_offset", "500", 0);

		uint64_t vb_us = 0;
		double   vb_period_us = 0.0;
		bool     phase_locked = cv_vblank->integer
			&& !fg_uncapped
			&& qvk.present_mode != VK_PRESENT_MODE_FIFO_KHR
			&& FGPresent_VBlankInfo(&vb_us, &vb_period_us)
			&& vb_period_us >= 4000.0 && vb_period_us <= 100000.0;

		if (phase_locked)
			slot = vb_period_us;

		double group_us = slot * (double)total;

		/* ---- 3. the anchor ---- */
		static cvar_t *cv_lead = NULL;
		if (!cv_lead) cv_lead = Cvar_Get("pt_dlss_fg_lead", "1.0", 0);   /* NOT archived.

			   Every present waits on a semaphore for GPU work submitted moments earlier.
			   With no lead the deadlines are all in the PAST by the time that work
			   finishes, so they steer nothing: the group unblocks together and the display
			   shows one frame per RENDERED frame - the base rate, with no tearing, because
			   there is effectively one flip per refresh. An earlier sweep chose 0 on a
			   latency measurement taken before any of this worked, i.e. it optimised
			   latency while the pacing was broken. The lead IS one frame of latency and it
			   is what frame generation inherently costs. */
		double lead = cv_lead->value;
		if (lead < 0.0) lead = 0.0;
		if (lead > 2.0) lead = 2.0;

		/* The lead must cover submit -> this frame's GPU work finished, and neither EMA is
		   that number. The stall-corrected interval is too short by the stall; the RAW
		   interval is too long AND is positive feedback (it contains the stall, and more
		   lead makes more stall - it ran away to 4 fps). So take the work time and add the
		   lateness the present thread measures: too little lead shows up as lateness and
		   lengthens the lead, enough lead drives it to zero. Negative feedback, converges. */
		/* USE THE GPU'S OWN CLOCK. The lead must cover submit -> this frame's GPU work
		   finished, and every proxy tried for it has failed in a different direction:
		
		     - stall-corrected interval: too SHORT. It measures the main thread's
		       unblocked CPU time, which at 4K is ~4 ms while the GPU needs ~35.
		     - raw frame interval: too LONG and POSITIVE FEEDBACK - it contains the
		       stall, more lead makes more stall, and it ran away to 4 fps.
		     - corrected + measured lateness: converges to HALF the correction. Classic
		       proportional offset - the fixed point is lateness = (GPU - corrected)/2,
		       which with GPU 35 and corrected 4 predicts ~15.5 ms and Matt's log showed
		       17.3. Right shape, no integral term, so the error never closes.
		
		   PROFILER_FRAME_TIME is the actual GPU frame time from the timestamp queries.
		   It is measured on the GPU and does not depend on when we present, so there is
		   no loop to run away and no offset to leave behind. The lateness EMA stays as a
		   small additive trim for whatever the timestamps do not cover (submit latency,
		   queue handoff); with the base right it should sit near zero. */
		double gpu_us = vkpt_get_profiler_result(PROFILER_FRAME_TIME) * 1000.0;
		double lead_interval;
		if (gpu_us > 100.0 && gpu_us < 200000.0)
			lead_interval = gpu_us + FGPresent_MeanLatenessUs();
		else
			lead_interval = interval + FGPresent_MeanLatenessUs();
		if (lead_interval < interval)
			lead_interval = interval;

		/* The re-anchor window is in GROUP durations, not in `interval`. With the stall
		   subtracted, `interval` can be a few milliseconds while the group spans a whole
		   33 ms, and a window that small re-anchors every frame - which throws away the
		   absolute schedule and leaves the floor below doing all the spacing. */
		uint64_t base_us = fg_sched_next_us;
		uint64_t anchor_us = now_us + (uint64_t)(lead_interval * lead);
		if (base_us < now_us || base_us > anchor_us + (uint64_t)(group_us * 2.0))
			base_us = anchor_us;

		/* ---- 4. snap onto a real vblank ---- */
		if (phase_locked) {
			int64_t period = (int64_t)vb_period_us;
			int64_t offset = cv_vboffset->integer;
			int64_t delta  = (int64_t)base_us - (int64_t)vb_us - offset;
			int64_t k = (delta > 0) ? ((delta + period - 1) / period) : 0;
			uint64_t snapped = vb_us + (uint64_t)(k * period) + (uint64_t)offset;

			/* Bounded, because this is a timestamp from outside the process: a stale or
			   unrelated clock must only ever cost alignment, never the frame rate. A
			   deadline far in the future holds swapchain images the acquire then spins on,
			   which is this engine's documented route to hundreds of ms per frame. */
			if (snapped >= base_us && snapped <= base_us + (uint64_t)period)
				base_us = snapped;
			else
				phase_locked = false;

			static bool vb_announced = false;
			if (!vb_announced) {
				vb_announced = true;
				Com_Printf("DLSS-G: vblank phase lock ON - period %.2f ms (%.1f Hz), "
					"offset %d us, snap %s\n",
					vb_period_us / 1000.0, 1000000.0 / vb_period_us,
					cv_vboffset->integer, phase_locked ? "accepted" : "REJECTED");
			}
		}

		/* ---- 5. the floor ---- */
		/* THE FLOOR MUST NOT BE SHORTER THAN A REFRESH WHEN PHASE-LOCKED.

		   At 0.85 of a slot it was 14.2 ms against a 16.67 ms display, and it was the
		   BINDING constraint - the measured gaps were 14235, 14221, 14225 us, not the
		   vblank spacing. 14.2 does not divide into 16.67, so the presents walked through
		   the refresh phase continuously: stretches where the display latched the same
		   slot of every group (motion at the base rate) broken by moments where it caught
		   both (a split second of real 60). That is exactly what Matt kept describing.

		   Once the deadlines are vblank-aligned the floor only has to stop genuine
		   bunching, so a full period is right: metering at the floor then still lands one
		   present per refresh instead of sliding between them. */
		uint64_t min_gap_us = phase_locked
			? (uint64_t)vb_period_us
			: (uint64_t)(slot * 0.85);

		/* Relative slots take the floor as a minimum slot width. Only VRR sets one: the
		   panel's fastest refresh, so a group never outruns what it can show. Faster than
		   that, FIFO backs up and IMMEDIATE tears. */
		if (fg_uncapped)
			min_gap_us = (fg_vrr && refresh_hz > 0) ? (uint64_t)(1000000.0 / (double)refresh_hz) : 0;

		/* TRIED AND REVERTED: letting FIFO do the pacing by presenting the whole group
		   immediately (base = now, no slot, no floor). It DOES cut latency hard - 70 ms
		   to 33 ms measured - because FIFO already spaces presents one vblank apart, so
		   the wall-clock schedule looks like pure duplicated delay.
		
		   But it is not duplicated: under FIFO vkQueuePresentKHR BLOCKS once the queue
		   is full, and the present thread holds the swapchain lock while it blocks, which
		   stalls the main thread's acquire and submit. Issuing the group back to back
		   fills the queue immediately and the render loop hitches - smoothness went away
		   even as the latency number improved. Spacing the presents keeps the thread out
		   of that blocking path.
		
		   Latency is bounded by the queue-depth limit below instead.
		   pt_dlss_fg_fifo_pacing 1 re-enables the experiment. */
		static cvar_t *cv_fifo_pacing = NULL;
		if (!cv_fifo_pacing)
			cv_fifo_pacing = Cvar_Get("pt_dlss_fg_fifo_pacing", "0", 0);   /* NOT archived */

		if (qvk.present_mode == VK_PRESENT_MODE_FIFO_KHR && cv_fifo_pacing->integer) {
			base_us = now_us;
			slot = 0.0;
			min_gap_us = 0;
		}

		/* WHICH IMAGE GETS WHAT. All seven swapchain images came back holding GENERATED
		   frames, none holding a real one, while the retarget
		   (qvk.current_swap_chain_image_index = fg_extra[fg_show - 1]) and the real blit
		   after it both read correctly. So print the indices as actually enqueued and
		   stop inferring: if the real frame names an image that a dump then shows holding
		   generated content, the blit is not landing where the present says it is. */
		{
			static cvar_t *cv_idx = NULL;
			if (!cv_idx) cv_idx = Cvar_Get("pt_dlss_fg_indices", "0", 0);
			if (cv_idx->integer > 0) {
				Cvar_SetInteger(cv_idx, cv_idx->integer - 1, FROM_CODE);
				char line[192];
				int off = Q_snprintf(line, sizeof(line), "DLSS-G images: generated");
				for (unsigned int i = 0; i < fg_generated_count; i++)
					off += Q_snprintf(line + off, sizeof(line) - off, " %u",
						fg_interp_image_index[i]);
				Q_snprintf(line + off, sizeof(line) - off, ", real %u (of %u images)",
					qvk.current_swap_chain_image_index, qvk.surf_num_images);
				Com_Printf("%s\n", line);
			}
		}

		fg_presented_by_thread = true;

		for (unsigned int i = 0; i < fg_generated_count; i++) {
			uint64_t target_us = base_us + (uint64_t)(slot * (double)i);

			if (!FGPresent_Enqueue(qvk.swap_chain, fg_interp_image_index[i],
				qvk.semaphores_present[fg_interp_image_index[i]], target_us, min_gap_us, 0,
				qvk.frame_counter, fg_timeline_value, i, fg_group_size, fg_pace))
			{
				/* Queue full or no thread: present inline rather than drop the frame,
				   which would leave its semaphore signalled and its image never
				   released back to the swapchain. */
				/* With the timeline path on, this frame's submit signals NO binary
				   present semaphore, so waiting on one here would stall the
				   presentation engine forever. Establish readiness on the host the
				   same way the present thread does. */
				bool ready = fg_timeline_value != 0
					&& FGPresent_WaitTimeline(fg_timeline_value);
				VkPresentInfoKHR fallback = {
					.sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
					.waitSemaphoreCount = ready ? 0 : 1,
					.pWaitSemaphores    = ready ? NULL
						: &qvk.semaphores_present[fg_interp_image_index[i]],
					.swapchainCount     = 1,
					.pSwapchains        = &qvk.swap_chain,
					.pImageIndices      = &fg_interp_image_index[i],
					.pResults           = NULL,
				};
				FGPresent_SwapchainLock();
				Reflex_NotifyOutOfBandPresent(qvk.queue_present);
				vkQueuePresentKHR(qvk.queue_present, &fallback);
				vkpt_note_image_presented(fg_interp_image_index[i]);
				FGPresent_SwapchainUnlock();
			}
		}

		/* The real frame is the LAST of the group in time - the generated frames sit
		   between the previous real frame and this one. */
		uint64_t real_target_us = base_us + (uint64_t)(slot * (double)fg_generated_count);
		if (!FGPresent_Enqueue(qvk.swap_chain, qvk.current_swap_chain_image_index,
			qvk.semaphores_present[qvk.current_swap_chain_image_index], real_target_us,
			min_gap_us, Reflex_CurrentPresentID(), qvk.frame_counter, fg_timeline_value,
			fg_generated_count, fg_group_size, fg_pace))
		{
			fg_presented_by_thread = false;   // fall through to the inline present below
		}

		/* Advance by the GROUP DURATION (total x slot), not by the measured render
		   interval. `slot` is clamped to the display refresh above, so the group rate is
		   then anchored to the display and NOT to our own frame rate - which is the
		   whole point of the clamp. Advancing by `interval` here left the group rate
		   tied to the render rate, and since the render rate is in turn limited by how
		   fast we present, the loop closed again one level up: 2x settled at 22 rendered
		   / 44 presented on a 60Hz display that could take 30 / 60, and stayed there. */
		fg_sched_next_us = base_us + (uint64_t)(slot * (double)total);
	}

	/* Tell the client how many presents this rendered frame produced, so the FPS
	   readout can report presented frames as well as rendered ones. */
	if (vkpt_refdef.fd)
		vkpt_refdef.fd->feedback.presented_frames = (int)(fg_generated_count + 1);

	/* When the present thread owns this frame's group the real present is already
	   queued with the rest of it; issuing it again here would present the image
	   twice and wait on an already-consumed semaphore. Collect the thread's most
	   recent failure instead, one frame late, which is soon enough to recreate. */
	VkResult res_present;
	if (fg_presented_by_thread) {
		res_present = FGPresent_TakeLastResult();
	} else {
		/* Same hazard as the generated-frame fallback above: when the frame submit went
		   out with no binary present semaphore, this present must not wait on one. */
		if (fg_timeline_value != 0 && FGPresent_WaitTimeline(fg_timeline_value)) {
			present_info.waitSemaphoreCount = 0;
			present_info.pWaitSemaphores    = NULL;
		}
		Reflex_SetMarker(VK_LATENCY_MARKER_PRESENT_START_NV);
		const uint64_t present_t0 = Sys_Microseconds();
		FGPresent_SwapchainLock();
		res_present = vkQueuePresentKHR(qvk.queue_graphics, &present_info);
		vkpt_note_image_presented(qvk.current_swap_chain_image_index);
		FGPresent_SwapchainUnlock();
		// the present can block (a full queue, vsync): waiting (cpuprof.h)
		const uint64_t present_us = Sys_Microseconds() - present_t0;
		CPUPROF_WAITED(present_us);
		CPUPROF_DETAIL_ADD(WAIT_PRESENT, present_us);
		Reflex_SetMarker(VK_LATENCY_MARKER_PRESENT_END_NV);
	}
	if(res_present == VK_ERROR_OUT_OF_DATE_KHR || res_present == VK_SUBOPTIMAL_KHR
	   || res_present == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT || DLSSChanged()) {
		swapchain_reason = (res_present == VK_ERROR_OUT_OF_DATE_KHR) ? "present: OUT_OF_DATE" :
			(res_present == VK_SUBOPTIMAL_KHR) ? "present: SUBOPTIMAL" :
			(res_present == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT) ? "present: FSE MODE LOST" :
			"DLSS settings changed";
		DLSSSwapChainRecreated();
		recreate_swapchain();
	}
	/* Rendered-vs-presented rate, so "frame generation looks like the base rate" can be
	   answered with a number: if the rendered rate collapses when FG is switched on,
	   the interpolation is costing exactly the frames it produces. */
	{
		static cvar_t *cv_stats = NULL;
		if (!cv_stats) cv_stats = Cvar_Get("pt_dlss_fg_stats", "0", 0);
		if (cv_stats->integer) {
			static uint64_t win_start_us = 0;
			static unsigned int win_frames = 0;
			static unsigned int win_presents = 0;
			static uint64_t win_stall_us = 0;
			uint64_t t = Sys_Microseconds();
			if (win_start_us == 0) win_start_us = t;
			win_frames++;
			win_presents += fg_generated_count + 1;
			win_stall_us += fg_stall_us;
			if (t - win_start_us >= 2000000) {
				double secs = (double)(t - win_start_us) / 1000000.0;
				/* `stall` is how much of each frame the PACER held the render loop back.
				   A large stall with a low rendered/s means the schedule, not the GPU, is
				   the limit - under FIFO that is expected (refresh / multiplier), under
				   IMMEDIATE it is a bug. */
				Com_Printf("DLSS-G rate: %.1f rendered/s, %.1f presented/s (x%.2f), stall %.1f ms/frame\n",
					win_frames / secs, win_presents / secs,
					win_frames ? (double)win_presents / (double)win_frames : 1.0,
					win_frames ? (double)win_stall_us / (double)win_frames / 1000.0 : 0.0);
				win_start_us = t; win_frames = 0; win_presents = 0; win_stall_us = 0;
			}
		}
	}

	qvk.frame_counter++;
}

// pt_dlss_debug's view is blitted at the render extent; the picture at the output's.
VkExtent2D GetDLSSExtent() {
	if (DLSSDebugImage(NULL) < 0) {
		return qvk.extent_unscaled;
	}
	else {
		return qvk.extent_taa_output;
	}
}

/* The image the DLSS path puts on screen: DLSS_OUTPUT, or pt_dlss_debug's view raw.
   The views are DLSS.c's table (DLSSDebugImage), which the menu row and the D3D12
   renderer share. An A/B pair is swapped between bindings every frame (LIST_IMAGES_A_B /
   LIST_IMAGES_B_A), so this frame's image of the pair is _A + (frame_counter & 1) - the
   counter only advances at the end of R_EndFrame_RTX, after this blit. */
VkImage GetDLSSImage() {
	int pair = 0;
	int image = DLSSDebugImage(&pair);
	if (image < 0)
		return qvk.images[VKPT_IMG_DLSS_OUTPUT];
	if (pair)
		image += (int)(qvk.frame_counter & 1);
	return qvk.images[image];
}

void
R_ModeChanged_RTX(int width, int height, int flags, int rowbytes, void *pixels)
{
	Com_DPrintf("mode changed %d %d\n", width, height);

	r_config.width  = width;
	r_config.height = height;
	r_config.flags  = flags;

	qvk.wait_for_idle_frames = MAX_FRAMES_IN_FLIGHT * 2;
}

static void
vkpt_show_pvs(void)
{
	if (!vkpt_refdef.fd)
		return;

	if (vkpt_refdef.fd->feedback.lookatcluster < 0)
	{
		memset(cluster_debug_mask, 0, sizeof(cluster_debug_mask));
		cluster_debug_index = -1;
		return;
	}

	BSP_ClusterVis(bsp_world_model, cluster_debug_mask, vkpt_refdef.fd->feedback.lookatcluster, DVIS_PVS);
	cluster_debug_index = vkpt_refdef.fd->feedback.lookatcluster;
}

static float halton(int base, int index) {
	float f = 1.f;
	float r = 0.f;
	int i = index;

	while (i > 0)
	{
		f = f / base;
		r = r + f * (i % base);
		i = i / base;
	}
	return r;
};

// Autocompletion support for ray_tracing_api cvar

/*
=================
vkpt_fog_debug

Prints what the fog march is actually being fed. Exists because the pass can run
- and cost frame time - while producing nothing visible, and the two reasons for
that (no model lights, or a density/brightness of zero) are indistinguishable on
screen. Run it in-game rather than launching an instrumented build.
=================
*/
static void vkpt_fog_debug(void)
{
	mapfog_params_t mf;
	bool have = CL_GetMapFog(&mf);

	Com_Printf("map fog: %s\n", have ? "ACTIVE" : "off (cl_fog 0, or map has no fog keys)");
	if (have) {
		Com_Printf("  mode %d   density %g   heightfog %g  z %.0f..%.0f  falloff %g\n",
			mf.mode, mf.density, mf.hf_density, mf.hf_end_z, mf.hf_start_z, mf.hf_falloff);
		Com_Printf("  rerelease level fog (cl_fog_rerelease): %s\n", mf.color_layers ? "on" : "off");
		Com_Printf("  fog colour %.2f %.2f %.2f   hf %.2f %.2f %.2f at z %.0f -> %.2f %.2f %.2f at z %.0f\n",
			mf.color[0], mf.color[1], mf.color[2],
			mf.hf_end_color[0], mf.hf_end_color[1], mf.hf_end_color[2], mf.hf_color_end_z,
			mf.hf_start_color[0], mf.hf_start_color[1], mf.hf_start_color[2], mf.hf_color_start_z);
	}
	// cl_fog 2 scatters the CLUSTER light list, which is the static lights plus
	// any model lights injected into it - not the model lights alone. A zero
	// model-light count is normal and no longer means the fog has nothing to
	// scatter; the static count is the one that matters.
	Com_Printf("  static lights: %d   (emissive surfaces + sky - the main fog light source)\n",
		vkpt_refdef.bsp_mesh_world.num_light_polys);
	Com_Printf("  model lights last frame: %d   (dynamic: flares, muzzle flashes, dynamic_light)\n",
		num_model_lights);
	Com_Printf("  cluster light list nodes: %d\n", vkpt_refdef.bsp_mesh_world.num_cluster_lights);
}


/* THE CONSOLE COMMANDS BOTH PATH TRACERS HAVE (R_Init_RTX's, and the D3D12
   renderer's through frontend.c). None needs a device: the fog volumes, the PVS
   overlay and the sun preset reach the GPU through prepare_ubo, cpu_bench draws a 2D
   pic, reload_textures goes through IMG_Load. reload_shader stays Vulkan's. */
void vkpt_register_commands(void)
{
	Cmd_AddCommand("fog_debug", (xcommand_t)&vkpt_fog_debug);
	Cmd_AddCommand("profiler_dump", (xcommand_t)&vkpt_profiler_dump);
	Cmd_AddCommand("profiler_log", (xcommand_t)&vkpt_profiler_log);
	Cmd_AddCommand("reload_textures", (xcommand_t)&vkpt_reload_textures);
	Cmd_AddCommand("show_pvs", (xcommand_t)&vkpt_show_pvs);
	Cmd_AddCommand("next_sun", (xcommand_t)&vkpt_next_sun_preset);
	vkpt_hdr_register_commands();
	vkpt_fog_init();
	vkpt_cameras_init();
	vkpt_cpu_trace_init();
}

/* ...and gone again: first thing at a shutdown - cpu_bench's workers read the world
   mesh and the textures. (fog_debug was never removed before 11-06.) */
void vkpt_unregister_commands(void)
{
	vkpt_cpu_trace_shutdown();
	Cmd_RemoveCommand("fog_debug");
	Cmd_RemoveCommand("profiler_dump");
	Cmd_RemoveCommand("profiler_log");
	Cmd_RemoveCommand("reload_textures");
	Cmd_RemoveCommand("show_pvs");
	Cmd_RemoveCommand("next_sun");
	vkpt_hdr_unregister_commands();
	vkpt_fog_shutdown();
	vkpt_cameras_shutdown();
}

static void ray_tracing_api_g(genctx_t *ctx)
{
	Prompt_AddMatch(ctx, "auto");
	Prompt_AddMatch(ctx, "query");
	Prompt_AddMatch(ctx, "pipeline");
}

/* WHAT BOTH PATH TRACERS SET UP BEFORE ANY DEVICE EXISTS: every cvar the
   frame's CPU half and the materials read, the md2 normal table, the TAA
   jitter sequence. R_Init_RTX runs it ahead of init_vulkan, and the D3D12
   renderer runs it too. Nothing here may need a device. */
void
vkpt_init_frontend(void)
{
	/* Reconstructs .md2 vertex normals from the geometry at load time, so the
	   path tracer's barycentric interpolation has something to interpolate -
	   see smooth_quantized_model_normals in models.c for why the file itself
	   cannot supply it. Registered here so both can be typed and completed
	   before any model has been loaded; the loader fetches them again.
	   CVAR_FILES because the normals are baked into the vertex buffer, so a
	   change only lands when the models are reloaded - that flag does it. */
	Cvar_Get("pt_model_smooth_normals", "1", CVAR_ARCHIVE | CVAR_FILES);
	Cvar_Get("pt_model_smooth_angle", "60", CVAR_ARCHIVE | CVAR_FILES);
	cvar_profiler = Cvar_Get("profiler", "0", 0);
	cvar_profiler_samples = Cvar_Get("profiler_samples", "60", CVAR_ARCHIVE);
	cvar_profiler_scale = Cvar_Get("profiler_scale", "0", CVAR_ARCHIVE);   // 0 = auto, as scr_scale
	cvar_vsync = Cvar_Get("vid_vsync", "0", CVAR_ARCHIVE);
	cvar_vsync->changed = NULL; // in case the GL renderer has set it
	/* How many images the swapchain asks for. 0 = pick automatically, which is
	   what you want; 2 reproduces the old hard double-buffered behaviour, and
	   4 adds another frame of queue depth at the cost of latency. Changing it
	   recreates the swapchain, so it can be A/B tested without a restart. */
	cvar_swapchain_images = Cvar_Get("vid_swapchain_images", "0", CVAR_ARCHIVE);
	/* With vsync on, use MAILBOX instead of FIFO. Both are tear-free, but FIFO blocks
	   the acquire and MAILBOX does not - so if the stall is the compositor holding
	   presents, this is immune to it. Note MAILBOX does NOT cap the frame rate, so
	   vid_vsync stops limiting fps; pair it with r_maxfps. Recreates the swapchain. */
	cvar_vsync_mailbox = Cvar_Get("vid_vsync_mailbox", "0", CVAR_ARCHIVE);
	/* Log, once per second, the milliseconds this thread spent blocked in the only two
	   places it can block per frame: our own GPU fence, and the presentation engine,
	   plus GPU ms and the worst frame in the window. Archived, because the fault it
	   exists to catch is intermittent and you cannot switch this on after the fact. */
	cvar_present_stats = Cvar_Get("vid_present_stats", "0", CVAR_ARCHIVE);
	/* Take exclusive fullscreen via VK_EXT_full_screen_exclusive when vid_fullscreen is
	   on. Only applies at swapchain creation, so it needs a vid_restart or a fullscreen
	   toggle to take effect. 0 restores asking DWM nicely. */
	cvar_fullscreen_exclusive = Cvar_Get("vid_fullscreen_exclusive", "1", CVAR_ARCHIVE);
	cvar_hdr = Cvar_Get("vid_hdr", "0", CVAR_ARCHIVE);
	cvar_hdr_format = Cvar_Get("vid_hdr_format", "0", CVAR_ARCHIVE);
	cvar_pt_caustics = Cvar_Get("pt_caustics", "1", CVAR_ARCHIVE);
	cvar_pt_enable_nodraw = Cvar_Get("pt_enable_nodraw", "1", 0);
	/* Synthesize materials for surfaces with LIGHT flag.
	 * 0: disabled
	 * 1: enabled for "custom" materials (not in materials.csv)
	 * 2: enabled for all materials w/o an emissive texture */
	cvar_pt_enable_surface_lights = Cvar_Get("pt_enable_surface_lights", "1", CVAR_FILES);
	/* LIGHT flag synthesis for "warp" surfaces (water, slime),
	 * separately controlled for aesthetic reasons
	 * 0: disabled
	 * 1: hack up a material that emits light but doesn't render with an emissive texture
	 * 2: "full" synthesis (incl emissive texture) */
	cvar_pt_enable_surface_lights_warp = Cvar_Get("pt_enable_surface_lights_warp", "0", CVAR_FILES);
	/* How to choose emissive texture for LIGHT flag synthesis:
	 * 0: Just use diffuse texture
	 * 1: Use (diffuse) pixels above a certain relative brightness for emissive texture */
	cvar_pt_surface_lights_fake_emissive_algo = Cvar_Get("pt_surface_lights_fake_emissive_algo", "1", CVAR_FILES);

	// Threshold for pixel values used when constructing a fake emissive image.
	cvar_pt_surface_lights_threshold = Cvar_Get("pt_surface_lights_threshold", "215", CVAR_FILES);

	// Multiplier for texinfo radiance field to convert radiance to emissive factors
	cvar_pt_bsp_radiance_scale = Cvar_Get("pt_bsp_radiance_scale", "0.001", CVAR_FILES);

	// A light face cut down to its texture's glowing rectangle casts light from every
	// triangle of the cut (1), or from the first only (0: the 2023 speed-up, which
	// left those lights at about half their light, from one diagonal half) - see
	// collect_one_light_poly in bsp_mesh.c. Read at map load; changing it reloads.
	cvar_pt_light_full_panels = Cvar_Get("pt_light_full_panels", "1", CVAR_FILES | CVAR_ARCHIVE);

	// Which of a lamp face's lightmap styles animate the lamp - see get_surf_light_style()
	// in bsp_mesh.c. A style counts only if a light entity carrying it reaches the face:
	// within this many times the entity's "light" value. 0 = the face's first style.
	// Default 0: 1.05 cleaned up base1's style-6 lamp but also stopped the lamps that
	// flash with base1's func_timer lights (t155-t159), and those flashes should stay.
	cvar_pt_light_style_reach = Cvar_Get("pt_light_style_reach", "0", CVAR_FILES);

	// Controls which sky surfaces become poly-lights.
	// 0 -> only the SKY surfaces in clusters listed in sky_clusters.txt
	// 1 -> also surfaces with both SKY and LIGHT flags set
	// 2 -> also surfaces with SKY, LIGHT, and NODRAW flags set become invisible portal lights
	// Nonzero settings should only be used for custom maps where sky surfaces are marked properly for Q2RTX.
	cvar_pt_bsp_sky_lights = Cvar_Get("pt_bsp_sky_lights", "0", 0);

	/* 1 = a Quake 1 map's sky faces are all sky lights, as maps/sky/<map>.txt
	   makes a Quake II map's: nothing else marks them (no SURF_LIGHT, no
	   cluster list), and Quake lit its outdoors from light entities that only
	   ever went into its lightmaps. 0 = the sky lights only through rays that
	   happen to hit it. Read at map load. */
	cvar_pt_q1_sky_lights = Cvar_Get("pt_q1_sky_lights", "1", 0);

	/* 1 = a Doom 3 map's sky faces are all sky lights, so the path tracer aims
	   at the sky through a window and whatever passes in front of it (the
	   intro's ship over mars_city1) shades the room: bsp_d3.c marks them
	   SURF_SKY and nothing else does. 0 = the sky lights only through rays
	   that happen to hit it (as before 2026-11-28). Read at map load. */
	cvar_pt_d3_sky_lights = Cvar_Get("pt_d3_sky_lights", "1", 0);

	/* A QUAKE 1 SKY'S THREE SETTINGS, the environment menu's "quake sky"
	   rows (shown while sky_q1_active, i.e. sky type "rerelease" on a Quake 1
	   map). Any other sky type shows the Q2RTX sky it names and these do
	   nothing.

	   pt_q1_sky_brightness: how bright it LOOKS - 1 = its texture's own
	   colours, as Quake drew it, fullbright. Not tied to its light: lit only
	   as brightly as it looks, the sky lights nothing (sky1 averages about
	   30/255), and drawn as brightly as it needs to be to light the map it
	   blew out to pink-white with its near-black olives showing.
	   pt_q1_sky_light: the light it casts, 1 = as bright on average as its
	   texture's values taken as they are (q1_sky_faces).
	   pt_q1_sky_fog: how much it lights the fog (the fog's sky term), 1 = as
	   much as its light.
	   They multiply pt_sky_brightness, pt_sky_light_scale and
	   pt_fog_scale_skybox, which every map skybox has. */
	cvar_pt_q1_sky_brightness = Cvar_Get("pt_q1_sky_brightness", "1", CVAR_ARCHIVE);
	cvar_pt_q1_sky_light = Cvar_Get("pt_q1_sky_light", "1", CVAR_ARCHIVE);
	cvar_pt_q1_sky_fog = Cvar_Get("pt_q1_sky_fog", "1", CVAR_ARCHIVE);
	/* pt_q1_skyfog: how far the sky as DRAWN goes to the map fog's colour, as a
	   multiplier of the map's own worldspawn "_skyfog" - the rerelease's sky
	   fog (QuakeSpasm's r_skyfog; e1m7 0.85, purple; most id1 maps 0 .. 0.25).
	   1 = as the rerelease draws it, 0 = the sky's texture alone. Its light and
	   its fog term (pt_q1_sky_fog, above) are untouched. q1_sky_fog(). */
	cvar_pt_q1_skyfog = Cvar_Get("pt_q1_skyfog", "1", CVAR_ARCHIVE);
	/* pt_q1_water_density: how murky water, slime and lava are on a Quake 1 map
	   WHILE THE EYE IS IN THEM, as a multiplier of the "underwater murkiness"
	   slider (pt_water_density). Seen from above the surface the liquid keeps
	   the slider's own value (prepare_ubo).
	   Quake 1 maps put few lights under water, so the slider's 0.35 left it
	   pitch black there; 0.10 / 0.35 makes that 0.35 act as 0.10 (Matt,
	   2026-11-25), and any other slider value in the same proportion. 1 = as on
	   every other map. */
	cvar_pt_q1_water_density = Cvar_Get("pt_q1_water_density", "0.285714", CVAR_ARCHIVE);
	/* pt_q1_sky_light_r/g/b: the COLOUR of that light, each a multiplier of
	   its channel (1 1 1 = the sky's own). The sky as seen keeps its colours.
	   The sRGB decode (q1_sky_faces) brought the maroon skies' red back - and
	   into the light with it (Matt, 11-21); this takes it out of the light
	   alone. The fog's sky term takes it too. */
	cvar_pt_q1_sky_light_rgb[0] = Cvar_Get("pt_q1_sky_light_r", "1", CVAR_ARCHIVE);
	cvar_pt_q1_sky_light_rgb[1] = Cvar_Get("pt_q1_sky_light_g", "1", CVAR_ARCHIVE);
	cvar_pt_q1_sky_light_rgb[2] = Cvar_Get("pt_q1_sky_light_b", "1", CVAR_ARCHIVE);
	sky_q1_active = Cvar_Get("sky_q1_active", "0", CVAR_ROM);

	// Let lava light the FOG. Lava that is not already a poly-light glows only
	// through bounce rays, and the fog in-scatters from the light lists alone, so
	// it made no fog at all. 1 builds a second set of lava lights that ONLY the
	// fog reads - the surface lighting is untouched. Brightness is
	// pt_fog_lava_scale. Takes effect on map load.
	cvar_pt_fog_lava = Cvar_Get("pt_fog_lava", "1", CVAR_FILES);

	// 0 -> disabled, regular pause; 1 -> enabled; 2 -> enabled, hide GUI;
	// 3 -> enabled, pure path tracing: no ReSTIR DI/GI, no SHaRC, no fog ReSTIR
	cvar_pt_accumulation_rendering = Cvar_Get("pt_accumulation_rendering", "1", CVAR_ARCHIVE);
	cvar_pt_accumulation_rendering->changed = accumulation_cvar_changed;

	// number of frames to accumulate with linear weights in accumulation rendering modes
	cvar_pt_accumulation_rendering_framenum = Cvar_Get("pt_accumulation_rendering_framenum", "500", 0);

	// 1 -> photo mode shows a stats panel (frames accumulated, elapsed time,
	// time to reach pt_accumulation_rendering_framenum) that does NOT fade out
	// with the progress text. Toggle it off before taking the shot.
	cvar_pt_accumulation_stats = Cvar_Get("pt_accumulation_stats", "0", CVAR_ARCHIVE);
	// see evaluate_reference_mode: 1 = photo mode keeps averaging past framenum
	cvar_pt_accumulation_keep_averaging = Cvar_Get("pt_accumulation_keep_averaging", "1", 0);

	// 1 -> photo mode skips DLSS and shows the accumulated frame as traced (default);
	// 0 -> photo mode keeps running DLSS, as it used to. See accumulation_bypasses_dlss().
	cvar_pt_accumulation_bypass_dlss = Cvar_Get("pt_accumulation_bypass_dlss", "1", CVAR_ARCHIVE);

	// 1 -> the screen images are always made for photo mode's 100% render scale, so
	// pausing into it and out remakes nothing (no stall); 0 -> less video memory,
	// and the images are remade on the way in and out. See render_scale_capacity().
	// Default 0 since 11-13: Matt ran photo mode on D3D12 with 0 and it was fine (the
	// 11-06 D3D12 pause/slow-exit was fixed by the rest of that change), and 1 holds
	// ~4 GB extra at 4K with split fields for the whole session.
	cvar_pt_photo_mode_reserve = Cvar_Get("pt_photo_mode_reserve", "0", CVAR_ARCHIVE);

	// Camera projection; see PROJECTION_* in shader/constants.h, projection.glsl,
	// and the pt_projection entry in doc/client.md.
	// 0 -> perspective (rectilinear), 1 -> panini, 2 -> stereographic,
	// 3 -> cylindrical, 4 -> equirectangular, 5 -> mercator
	cvar_pt_projection = Cvar_Get("pt_projection", "0", CVAR_ARCHIVE);

	// depth of field control:
	// 0 -> disabled
	// 1 -> enabled only in the reference mode
	// 2 -> enabled in the reference and no-denoiser modes
	// 3 -> always enabled (where are my glasses?)
	cvar_pt_dof = Cvar_Get("pt_dof", "1", CVAR_ARCHIVE);

	// The aperture photo mode opens at - see update_photo_mode_aperture.
	// Negative leaves pt_aperture alone, which is the old behaviour.
	cvar_pt_photo_aperture = Cvar_Get("pt_photo_aperture", "0.01", CVAR_ARCHIVE);

	// DLSS-RR: keep the full real indirect specular instead of the A-SVGF fake specular.
	// 1 -> forces pt_fake_roughness_threshold to 1 whenever no A-SVGF pass runs (default)
	// 0 -> previous behaviour, for A/B
	cvar_pt_dlss_indirect_spec = Cvar_Get("pt_dlss_indirect_spec", "1", CVAR_ARCHIVE);

	// freecam mode toggle
	cvar_pt_freecam = Cvar_Get("pt_freecam", "1", CVAR_ARCHIVE);

	// texture filtering mode for non-UI elements:
	// 0 -> linear magnification, anisotropic minification
	// 1 -> nearest magnification, anisotropic minification
	// 2 -> nearest magnification and minification, no mipmaps (noisy)
	cvar_pt_nearest = Cvar_Get("pt_nearest", "0", CVAR_ARCHIVE);
	cvar_pt_nearest->changed = pt_nearest_changed;

	// texture filtering mode for UI elements, follows
	// the gl_bilerp_ cvars, except for `cvar_pt_bilerp_pics` which
	// is only on/off, since vk has no scrap
	cvar_pt_bilerp_chars = Cvar_Get("pt_bilerp_chars", "0", CVAR_ARCHIVE);
	cvar_pt_bilerp_pics = Cvar_Get("pt_bilerp_pics", "0", CVAR_ARCHIVE);
	cvar_pt_bilerp_chars->changed = cvar_pt_bilerp_pics->changed = pt_nearest_changed;

#ifdef VKPT_DEVICE_GROUPS
	cvar_sli = Cvar_Get("sli", "1", CVAR_REFRESH | CVAR_ARCHIVE);
#endif

#ifdef VKPT_IMAGE_DUMPS
	cvar_dump_image = Cvar_Get("dump_image", "0", 0);
#endif

	scr_viewsize = Cvar_Get("viewsize", "100", CVAR_ARCHIVE);
	scr_viewsize->changed = scr_viewsize_changed;

	// enables or disables full screen blending effects
	cvar_tm_blend_enable = Cvar_Get("tm_blend_enable", "1", CVAR_ARCHIVE);

	drs_init();
	vkpt_pt_init_cvars();
	vkpt_motion_blur_init_cvars();
	vkpt_chromatic_aberration_init_cvars();
	vkpt_film_grain_init_cvars();
	vkpt_draw_init_cvars();
	// registered here rather than in their Vulkan init functions, which the D3D12
	// renderer does not run, because the frame's CPU half reads them
	vkpt_bloom_init_cvars();
	vkpt_transparency_init_cvars();
	vkpt_blood_init_cvars();
	vkpt_vertex_buffer_init_cvars();
	InitDLSSCvars();
	InitDLSSGCvars();
	DLSS5_InitCvars();

	// Minimum NVIDIA driver version - this is a cvar in case something changes in the future,
	// and the current test no longer works.
	cvar_min_driver_version_nvidia = Cvar_Get("min_driver_version_nvidia", "460.82", 0);

	// Minimum AMD driver version
	cvar_min_driver_version_amd = Cvar_Get("min_driver_version_amd", "21.1.1", 0);

	// Selects which RT API to use:
	//  auto     - automatic selection based on the GPU
	//  query    - prefer KHR_ray_query
	//  pipeline - prefer KHR_ray_tracing_pipeline
	cvar_ray_tracing_api = Cvar_Get("ray_tracing_api", "auto", CVAR_REFRESH | CVAR_ARCHIVE);
	cvar_ray_tracing_api->generator = &ray_tracing_api_g;

	// When nonzero, the Vulkan validation layer is requested
	cvar_vk_validation = Cvar_Get("vk_validation", "0", CVAR_REFRESH | CVAR_ARCHIVE);

	InitialiseSkyCVars();

	MAT_Init();

#define UBO_CVAR_DO(name, default_value) cvar_##name = Cvar_Get(#name, #default_value, 0);
	UBO_CVAR_LIST
#undef UBO_CVAR_LIST

	// 1 = the same eye as everywhere else; the video menu's "eye adjustment vs
	// bots" picks a faster one (prepare_ubo)
	cvar_tm_exposure_speed_bots = Cvar_Get("tm_exposure_speed_bots", "1", CVAR_ARCHIVE);
	// a readback this many times off the last, either way, waits a frame to
	// be believed (R_RenderFrame_RTX); 0 = take every one, as before
	cvar_tm_readback_jump = Cvar_Get("tm_readback_jump", "3", 0);
	// the Doom 3 effects page's "eye adaptation" slider: 1 = as before (prepare_ubo)
	cvar_d3_eye_adapt = Cvar_Get("d3_eye_adapt", "1", CVAR_ARCHIVE);
	cvar_d3_eye_hold = Cvar_Get("d3_eye_hold", "2", CVAR_ARCHIVE);

	cvar_flt_temporal_hf->changed = temporal_cvar_changed;
	cvar_flt_temporal_lf->changed = temporal_cvar_changed;
	cvar_flt_temporal_spec->changed = temporal_cvar_changed;
	cvar_flt_enable->changed = temporal_cvar_changed;

	cvar_pt_dof->changed = accumulation_cvar_changed;
	cvar_pt_aperture->changed = accumulation_cvar_changed;
	cvar_pt_aperture_type->changed = accumulation_cvar_changed;
	cvar_pt_aperture_angle->changed = accumulation_cvar_changed;
	cvar_pt_focus->changed = accumulation_cvar_changed;
	cvar_pt_freecam->changed = accumulation_cvar_changed;
	cvar_pt_projection->changed = accumulation_cvar_changed;

	cvar_pt_restir->changed = restir_cvar_changed;

	cvar_pt_num_bounce_rays->flags |= CVAR_ARCHIVE;
	cvar_pt_bounce_albedo_power->flags |= CVAR_ARCHIVE; // the video menu's "bounce light strength" slider
	cvar_pt_sharc->flags |= CVAR_ARCHIVE; // the video menu's "SHaRC multi-bounce approximation" toggle
	cvar_pt_restir_gi->flags |= CVAR_ARCHIVE; // the video menu's "ReStir Global Illumination" toggle
	// UBO cvars are registered without CVAR_ARCHIVE, so a console value lasts until the next
	// launch and the header default comes back. This one is a per-setup choice, so keep it.
	cvar_pt_dlss_guide_field->flags |= CVAR_ARCHIVE;
	cvar_pt_dlss_animated_responsive->flags |= CVAR_ARCHIVE; // a tuned strength, like the above
	cvar_pt_fog_froxel_sky_history->flags |= CVAR_ARCHIVE; // the fog menu's "split froxel histories"
	// on a slider in the effects menu, so it has to survive a restart
	cvar_pt_water_density->flags |= CVAR_ARCHIVE;
	// performance choices Matt keeps across launches (11-12: pt_bounce_cull did not save)
	cvar_pt_bounce_cull->flags |= CVAR_ARCHIVE;
	cvar_pt_sparse->flags |= CVAR_ARCHIVE;
	cvar_pt_caustics_photons->flags |= CVAR_ARCHIVE; // the video menu's "caustic photons" (pt_caustics 2)
	// the HDR page's settings (archived there) and the screen's read-only figures
	vkpt_hdr_init_cvars();

	// god_rays.c's, read by the frame's CPU half - which the D3D12 renderer runs
	// without the Vulkan init that made them. After the UBO list: pt_fog_froxel
	// is in both, and the UBO's default has always come first.
	vkpt_god_rays_init_cvars();

	for (int i = 0; i < 256; i++) {
		qvk.sintab[i] = sinf(i * (2 * M_PI / 255));
	}

	for (int i = 0; i < NUM_TAA_SAMPLES; i++)
	{
		taa_samples[i][0] = halton(2, i + 1) - 0.5f;
		taa_samples[i][1] = halton(3, i + 1) - 0.5f;
	}
}

/* The game's use of the card's own memory against what Windows lets it have
   (VK_EXT_memory_budget, device-local heaps): com_vram_usage, as the D3D12 renderer's
   d3d12_vram_usage. 0 without the extension. */
static uint64_t vk_vram_usage(uint64_t *budget)
{
	if (!qvk.supports_memory_budget || qvk.physical_device == VK_NULL_HANDLE)
		return 0;

	VkPhysicalDeviceMemoryBudgetPropertiesEXT mb = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT,
	};
	VkPhysicalDeviceMemoryProperties2 props = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2,
		.pNext = &mb,
	};
	vkGetPhysicalDeviceMemoryProperties2(qvk.physical_device, &props);

	uint64_t used = 0, total = 0;
	for (uint32_t i = 0; i < props.memoryProperties.memoryHeapCount; i++) {
		if (props.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
			used += mb.heapUsage[i];
			total += mb.heapBudget[i];
		}
	}
	if (budget)
		*budget = total;
	return used;
}

/* called when the library is loaded */
ref_type_t
R_Init_RTX(bool total)
{
	registration_sequence = 1;
	qvk.supports_memory_budget = false;	// the extension scan sets it

	if (!VID_Init(GAPI_VULKAN)) {
		Com_Error(ERR_FATAL, "VID_Init failed\n");
		return REF_TYPE_NONE;
	}

	/* Paces the presents when frame generation is on. Idle and harmless otherwise. */
	/* REGISTER THE FRAME-GENERATION DEBUG CVARS UP FRONT.
	
	   They were all created lazily by Cvar_Get inside the render loop, which meant
	   they did not exist until a frame with FG active had run - and the console is
	   open exactly when that is not happening, so typing one got "unknown command".
	   That cost a test run with pt_dlss_fg_stats and another with pt_dlss_fg_indices.
	   The lazy Cvar_Get calls downstream simply fetch these instead. Any new FG debug
	   cvar belongs in this list too. */
	Cvar_Get("pt_dlss_fg_stats", "0", 0);
	Cvar_Get("pt_dlss_fg_debug", "0", 0);
	Cvar_Get("pt_dlss_fg_compare", "0", 0);
	Cvar_Get("pt_dlss_fg_dump", "0", 0);
	Cvar_Get("pt_dlss_fg_indices", "0", 0);
	Cvar_Get("pt_dlss_fg_lead", "1.0", 0);
	Cvar_Get("pt_dlss_fg_vblank_offset", "500", 0);
	Cvar_Get("pt_dlss_fg_fifo_pacing", "0", 0);
	/* Undocumented DLSSG.* parameters, read from the runtime's string table rather than
	   any header - see the note in DLSSG.h. Created here for the reason above: they are
	   fetched inside the Evaluate loop, so without this they do not exist until a frame
	   with FG active has already run. Made that exact mistake again after the comment
	   above says not to. */
	Cvar_Get("pt_dlss_fg_indicator", "0", 0);
	Cvar_Get("pt_dlss_fg_slmode", "0", 0);
	Cvar_Get("pt_dlss_fg_split_eval", "0", 0);
	Cvar_Get("pt_dlss_fg_timeline", "1", 0);
	Cvar_Get("pt_dlss_fg_queue", "1", 0);
	Cvar_Get("pt_dlss_fg_ready_wait", "0", 0);
	/* These three live in DLSS.c and were created inside DLSSGApply, which does not
	   run while the console is open - so they could never be typed. Third time this
	   trap has cost a test run. */
	Cvar_Get("pt_dlss_fg_mvsign", "1", 0);
	Cvar_Get("pt_dlss_fg_cammotion", "1", 0);
	Cvar_Get("pt_dlss_fg_depthinv", "0", 0);
	Cvar_Get("pt_dlss_fg_mvscale", "0", CVAR_ARCHIVE);

	FGPresent_Init();

	extern SDL_Window *sdl_window;
	qvk.window = sdl_window;

	vkpt_init_frontend();
	vkpt_prep_backend = &vulkan_prep_backend;
	// flow.c on Vulkan, whatever renderer ran before
	vkpt_flow_backend = NULL;
	// and DLSS 5's NGX calls (DLSSNR.c)
	DLSS5_SetBackend(NULL);

	qvk.win_width  = r_config.width;
	qvk.win_height = r_config.height;

	IMG_Init();
	IMG_GetPalette();
	MOD_Init();
	
	if(!init_vulkan()) {
		Com_Error(ERR_FATAL, "Couldn't initialize Vulkan.\n");
		return REF_TYPE_NONE;
	}

	/* VIDEO MEMORY, BEFORE THIS RENDERER HAS MADE ANYTHING. Matt, 11-14: Vulkan lost its
	   device on its first frame after a vid_rtx 3 -> 1 switch, from a D3D12 session
	   that had run at 13.7 of 13.9 GB, and nothing said whether D3D12 had given its
	   memory back (its shutdown now says what it left). Anything well above zero here is
	   a previous renderer's. Also the map load's "Map load VRAM:" line, as on D3D12. */
	com_vram_usage = vk_vram_usage;
	{
		uint64_t budget = 0;
		const uint64_t used = vk_vram_usage(&budget);
		if (budget)
			Com_Printf("Vulkan: video memory at start-up %.2f of %.2f GB budget\n",
				used / 1073741824.0, budget / 1073741824.0);
	}

	_VK(create_command_pool_and_fences());
	_VK(create_swapchain());

	vkpt_load_shader_modules();

	/* AFTER init_vulkan: this needs the device to exist and the extension scan to have
	   run, so it cannot sit up beside FGPresent_Init(). */
	Reflex_Init();

	_VK(vkpt_initialize_all(VKPT_INIT_DEFAULT));
	_VK(vkpt_initialize_all(VKPT_INIT_RELOAD_SHADER));
	_VK(vkpt_initialize_all(VKPT_INIT_SWAPCHAIN_RECREATE));

	Cmd_AddCommand("reload_shader", (xcommand_t)&vkpt_reload_shader);
	vkpt_register_commands();

	return REF_TYPE_VKPT;
}

/* called before the library is unloaded */
void
R_Shutdown_RTX(bool total)
{
	vkpt_freecam_reset();
	com_vram_usage = NULL;
	// #53's cap is this device's: the next one (or D3D12's DRS, which shares
	// drs_process) starts without it, and finds out again if it has to
	vram_scale_cap = 0;

	// cpu_bench's workers before the world mesh and the textures they read go away
	vkpt_unregister_commands();

	// Idle FIRST. DLSSDeconstructor releases the NGX feature and everything NGX
	// allocated behind it, and this ran before the wait - so on a vid_restart it could
	// free resources the GPU was still executing against. That is a race, which is the
	// shape of a crash that only shows up after enough resolution or fullscreen
	// switches.
	/* Stop the present thread before anything it might touch is torn down: it holds
	   the swapchain handle and calls into the queue. */
	FGPresent_Shutdown();

	vkpt_device_wait_idle();
	Reflex_Shutdown();
	DLSS5_Shutdown();
	DLSSDeconstructor();

	// Persist current DRS scale
	if (drs_current_scale != 0)
		Cvar_SetInteger(cvar_drs_last_scale, drs_current_scale, FROM_CODE);

	Cmd_RemoveCommand("reload_shader");

	if (vkpt_refdef.bsp_mesh_world_loaded)
	{
		vkpt_vertex_buffer_cleanup_bsp_mesh(&vkpt_refdef.bsp_mesh_world);
		bsp_mesh_destroy(&vkpt_refdef.bsp_mesh_world);
	}

	MAT_Shutdown();
	IMG_FreeAll();
	vkpt_textures_destroy_unused();

	_VK(vkpt_destroy_all(VKPT_INIT_DEFAULT));
	vkpt_destroy_shader_modules();

	if(destroy_vulkan()) {
		Com_EPrintf("destroy_vulkan failed\n");
	}

	IMG_Shutdown();
	MOD_TraceMeshShutdown_RTX();
	MOD_Shutdown(); // todo: currently leaks memory, need to clear submeshes
	VID_Shutdown();
	
}

// for screenshots
byte *
IMG_ReadPixels_RTX(int *width, int *height, int *rowbytes)
{
	if (qvk.surf_format.format != VK_FORMAT_B8G8R8A8_SRGB &&
		qvk.surf_format.format != VK_FORMAT_R8G8B8A8_SRGB)
	{
		Com_EPrintf("IMG_ReadPixels: unsupported swap chain format (%d)!\n", qvk.surf_format.format);
		return NULL;
	}

	VkCommandBuffer cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_graphics);

	VkImage swap_chain_image = qvk.swap_chain_images[qvk.current_swap_chain_image_index];

	VkImageSubresourceRange subresource_range = {
		.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
		.baseMipLevel = 0,
		.levelCount = 1,
		.baseArrayLayer = 0,
		.layerCount = 1
	};
		
	IMAGE_BARRIER(cmd_buf,
		.image = swap_chain_image,
		.subresourceRange = subresource_range,
		.srcAccessMask = 0,
		.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
		.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
	);

	IMAGE_BARRIER(cmd_buf,
		.image = qvk.screenshot_image,
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_HOST_READ_BIT,
		.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_GENERAL,
		.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL
	);

	VkImageCopy img_copy_region = {
		.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
		.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
		.extent = { qvk.extent_unscaled.width, qvk.extent_unscaled.height, 1 }
	};

	vkCmdCopyImage(cmd_buf,
		swap_chain_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		qvk.screenshot_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		1, &img_copy_region);

	IMAGE_BARRIER(cmd_buf,
		.image = swap_chain_image,
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
		.dstAccessMask = 0,
		.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR
	);

	IMAGE_BARRIER(cmd_buf,
		.image = qvk.screenshot_image,
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_HOST_READ_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		.newLayout = VK_IMAGE_LAYOUT_GENERAL
	);

	vkpt_submit_command_buffer_simple(cmd_buf, qvk.queue_graphics, false);
	vkpt_wait_idle(qvk.queue_graphics, &qvk.cmd_buffers_graphics);

	VkImageSubresource subresource = {
		.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
		.arrayLayer = 0,
		.mipLevel = 0
	};

	VkSubresourceLayout subresource_layout;
	vkGetImageSubresourceLayout(qvk.device, qvk.screenshot_image, &subresource, &subresource_layout);

	void *device_data;
	_VK(vkMapMemory(qvk.device, qvk.screenshot_image_memory, 0, qvk.screenshot_image_memory_size, 0, &device_data));
	
	int pitch = qvk.extent_unscaled.width * 3;
	byte *pixels = FS_AllocTempMem(pitch * qvk.extent_unscaled.height);

	for (int row = 0; row < qvk.extent_unscaled.height; row++)
	{
		byte* src_row = (byte*)device_data + subresource_layout.rowPitch * row;
		byte* dst_row = pixels + pitch * (qvk.extent_unscaled.height - row - 1);

		if (qvk.surf_format.format == VK_FORMAT_B8G8R8A8_SRGB)
		{
			for (int col = 0; col < qvk.extent_unscaled.width; col++)
			{
				dst_row[0] = src_row[2];
				dst_row[1] = src_row[1];
				dst_row[2] = src_row[0];

				src_row += 4;
				dst_row += 3;
			}
		}
		else // must be VK_FORMAT_R8G8B8A8_SRGB then
		{
			for (int col = 0; col < qvk.extent_unscaled.width; col++)
			{
				dst_row[0] = src_row[0];
				dst_row[1] = src_row[1];
				dst_row[2] = src_row[2];

				src_row += 4;
				dst_row += 3;
			}
		}
	}

	vkUnmapMemory(qvk.device, qvk.screenshot_image_memory);

	*width = qvk.extent_unscaled.width;
	*height = qvk.extent_unscaled.height;
	*rowbytes = pitch;
	return pixels;
}

/*
THE 3D VIEW ALONE (R_GrabView / IMG_ReadGrabbedView, inc/refresh/images.h).
Doom 3 wants pictures of views for files - an objective's camera shot on the
HUD, a savegame's preview - and client/doom3.c draws them as frames of their
own, under a black screen. So the grab is of the swapchain image just after
the 3D reached it and before the 2D (that black, the HUD) is drawn over it:
recorded into this frame's command buffer (R_EndFrame_RTX), into the
screenshot image, and read once the frame is done. An HDR (scRGB) swapchain
comes back tone mapped to SDR with the UI's white, as D3D12's readback does.
*/
static bool grab_view_wanted, grab_view_ready;

static bool
grab_view_format_ok(void)
{
	return qvk.surf_format.format == VK_FORMAT_B8G8R8A8_SRGB ||
	       qvk.surf_format.format == VK_FORMAT_R8G8B8A8_SRGB ||
	       qvk.surf_format.format == VK_FORMAT_R16G16B16A16_SFLOAT;
}

static void
R_GrabView_RTX(void)
{
	grab_view_wanted = true;
	grab_view_ready = false;
}

// R_EndFrame_RTX: the 3D is on the swapchain image (PRESENT_SRC_KHR, as both
// final blits leave it) and no 2D yet
static void
grab_view_record(VkCommandBuffer cmd_buf)
{
	if (!grab_view_wanted || !grab_view_format_ok())
		return;
	grab_view_wanted = false;

	VkImage swap_chain_image = qvk.swap_chain_images[qvk.current_swap_chain_image_index];
	VkImageSubresourceRange subresource_range = {
		.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
		.baseMipLevel = 0,
		.levelCount = 1,
		.baseArrayLayer = 0,
		.layerCount = 1
	};

	IMAGE_BARRIER(cmd_buf,
		.image = swap_chain_image,
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
		.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
	);
	IMAGE_BARRIER(cmd_buf,
		.image = qvk.screenshot_image,
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_HOST_READ_BIT,
		.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_GENERAL,
		.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL
	);

	VkImageCopy img_copy_region = {
		.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
		.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
		.extent = { qvk.extent_unscaled.width, qvk.extent_unscaled.height, 1 }
	};
	vkCmdCopyImage(cmd_buf,
		swap_chain_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		qvk.screenshot_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		1, &img_copy_region);

	IMAGE_BARRIER(cmd_buf,
		.image = swap_chain_image,
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
		.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR
	);
	IMAGE_BARRIER(cmd_buf,
		.image = qvk.screenshot_image,
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_HOST_READ_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		.newLayout = VK_IMAGE_LAYOUT_GENERAL
	);

	grab_view_ready = true;
}

static byte *
IMG_ReadGrabbedView_RTX(int *width, int *height, int *rowbytes)
{
	if (!grab_view_ready)
		return NULL;
	grab_view_ready = false;

	// the frame that recorded the copy has been submitted: wait for it
	vkQueueWaitIdle(qvk.queue_graphics);

	VkImageSubresource subresource = {
		.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
		.arrayLayer = 0,
		.mipLevel = 0
	};
	VkSubresourceLayout subresource_layout;
	vkGetImageSubresourceLayout(qvk.device, qvk.screenshot_image, &subresource, &subresource_layout);

	void *device_data;
	_VK(vkMapMemory(qvk.device, qvk.screenshot_image_memory, 0, qvk.screenshot_image_memory_size, 0, &device_data));

	const int w = qvk.extent_unscaled.width, h = qvk.extent_unscaled.height;
	const int pitch = w * 3;
	byte *pixels = FS_AllocTempMem(pitch * h);

	// scRGB: the UI's white (ui_hdr_nits) is 1.0
	float white = 1.f;
	if (qvk.surf_format.format == VK_FORMAT_R16G16B16A16_SFLOAT)
	{
		float nits, saturation, video_gamma;
		vkpt_draw_ui_hdr_params(&nits, &saturation, &video_gamma);
		white = 80.f / max(nits, 1.f);
	}

	for (int row = 0; row < h; row++)
	{
		const byte *src_row = (const byte *)device_data + subresource_layout.offset + subresource_layout.rowPitch * row;
		byte *dst_row = pixels + pitch * (h - row - 1);

		for (int col = 0; col < w; col++, dst_row += 3)
		{
			switch (qvk.surf_format.format)
			{
			case VK_FORMAT_B8G8R8A8_SRGB:
				dst_row[0] = src_row[col * 4 + 2];
				dst_row[1] = src_row[col * 4 + 1];
				dst_row[2] = src_row[col * 4 + 0];
				break;
			case VK_FORMAT_R8G8B8A8_SRGB:
				dst_row[0] = src_row[col * 4 + 0];
				dst_row[1] = src_row[col * 4 + 1];
				dst_row[2] = src_row[col * 4 + 2];
				break;
			default:	// VK_FORMAT_R16G16B16A16_SFLOAT
				for (int c = 0; c < 3; c++)
				{
					float v = halfToFloat(((const uint16_t *)src_row)[col * 4 + c]) * white;
					v = isfinite(v) ? max(0.f, min(1.f, v)) : 0.f;
					v = v <= 0.0031308f ? v * 12.92f : 1.055f * powf(v, 1.f / 2.4f) - 0.055f;
					dst_row[c] = (byte)(v * 255.f + 0.5f);
				}
				break;
			}
		}
	}

	vkUnmapMemory(qvk.device, qvk.screenshot_image_memory);

	*width = w;
	*height = h;
	*rowbytes = pitch;
	return pixels;
}

float *
IMG_ReadPixelsHDR_RTX(int *width, int *height)
{
	if (qvk.surf_format.format != VK_FORMAT_R16G16B16A16_SFLOAT)
	{
		Com_EPrintf("IMG_ReadPixelsHDR: unsupported swap chain format (%d)!\n", qvk.surf_format.format);
		return NULL;
	}

	VkCommandBuffer cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_graphics);

	VkImage swap_chain_image = qvk.swap_chain_images[qvk.current_swap_chain_image_index];

	VkImageSubresourceRange subresource_range = {
		.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
		.baseMipLevel = 0,
		.levelCount = 1,
		.baseArrayLayer = 0,
		.layerCount = 1
	};
		
	IMAGE_BARRIER(cmd_buf,
		.image = swap_chain_image,
		.subresourceRange = subresource_range,
		.srcAccessMask = 0,
		.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
		.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
	);

	IMAGE_BARRIER(cmd_buf,
		.image = qvk.screenshot_image,
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_HOST_READ_BIT,
		.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_GENERAL,
		.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL
	);

	VkImageCopy img_copy_region = {
		.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
		.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
		.extent = { qvk.extent_unscaled.width, qvk.extent_unscaled.height, 1 }
	};

	vkCmdCopyImage(cmd_buf,
		swap_chain_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		qvk.screenshot_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		1, &img_copy_region);

	IMAGE_BARRIER(cmd_buf,
		.image = swap_chain_image,
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
		.dstAccessMask = 0,
		.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR
	);

	IMAGE_BARRIER(cmd_buf,
		.image = qvk.screenshot_image,
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_HOST_READ_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		.newLayout = VK_IMAGE_LAYOUT_GENERAL
	);

	vkpt_submit_command_buffer_simple(cmd_buf, qvk.queue_graphics, false);
	vkpt_wait_idle(qvk.queue_graphics, &qvk.cmd_buffers_graphics);

	VkImageSubresource subresource = {
		.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
		.arrayLayer = 0,
		.mipLevel = 0
	};

	VkSubresourceLayout subresource_layout;
	vkGetImageSubresourceLayout(qvk.device, qvk.screenshot_image, &subresource, &subresource_layout);

	void *device_data;
	_VK(vkMapMemory(qvk.device, qvk.screenshot_image_memory, 0, qvk.screenshot_image_memory_size, 0, &device_data));
	
	int pitch = qvk.extent_unscaled.width * 3;
	float *pixels = FS_AllocTempMem(pitch * qvk.extent_unscaled.height * sizeof(float));

	for (int row = 0; row < qvk.extent_unscaled.height; row++)
	{
		uint16_t* src_row = (uint16_t*)((byte*)device_data + subresource_layout.rowPitch * row);
		float* dst_row = pixels + pitch * (qvk.extent_unscaled.height - row - 1);

		for (int col = 0; col < qvk.extent_unscaled.width; col++)
		{
			dst_row[0] = halfToFloat(src_row[0]);
			dst_row[1] = halfToFloat(src_row[1]);
			dst_row[2] = halfToFloat(src_row[2]);

			src_row += 4;
			dst_row += 3;
		}
	}

	vkUnmapMemory(qvk.device, qvk.screenshot_image_memory);

	*width = qvk.extent_unscaled.width;
	*height = qvk.extent_unscaled.height;
	return pixels;
}

/*
==============================================================================

QUAKE III SKIES

A Quake III map's sky is its sky shader (CL_SetSky passes "*<shader name>"):
an optional far box - six images, as a Quake II sky - and over it the cloud
layers, scrolling images that Quake III wraps round a dome "cloud height"
units above the eye. Most of its maps have only the clouds. The path tracer
takes a cube map, so the dome is baked into one here, once per map: for each
texel of each face, Quake III's own R_InitSkyTexCoords gives where its ray
meets the dome and so which point of each layer it shows, and the layers are
blended as their blendFuncs say. The clouds stand still - scroll is left out.

That bake is what the sky's average colour and the CPU path tracer are taken
from. What the GPU draws, unless pt_q3_sky_clouds is 0, is the far box alone:
the layers go to q3stages.c and are drawn per ray, moving (shader/q3_sky.glsl).

==============================================================================
*/

#define Q3_SKY_FACE_SIZE    512
#define Q3_SKY_RADIUS       4096.f  // R_InitSkyTexCoords' radiusWorld

// Quake II's (and Quake III's) sky box: the direction of each face's s/t, by
// the GL sky's axis index - see MakeSkyVec in refresh/gl/sky.c
static const int q3_sky_st_to_vec[6][3] = {
	{ 3, -1, 2 }, { -3, 1, 2 }, { 1, 3, 2 }, { -1, -3, 2 }, { -2, -1, 3 }, { 2, -1, -3 }
};

static inline float q3_sky_clamp(float x, float lo, float hi)
{
	return x < lo ? lo : x > hi ? hi : x;
}

typedef struct {
	image_t     *image;
	const byte  *pix;
	int         w, h;
} q3_sky_layer_t;

static image_t *q3_sky_load(const char *path)
{
	char found[MAX_QPATH];

	if (!Q3Shader_ResolveImage(path, found, sizeof(found)))
		return NULL;
	image_t *img = IMG_Find(found, IT_SKY, IF_EXACT);
	return (img == R_NOTEXTURE || !img->pix_data) ? NULL : img;
}

// as R_SetSky_RTX does with its faces: the pixels are copied out, the image
// is not wanted after
static void q3_sky_unload(image_t *img)
{
	if (!img)
		return;
	List_Remove(&img->entry);
	IMG_Unload(img);
	memset(img, 0, sizeof(*img));
}

// each image the bake loaded, once: a shader can name the same one in two
// stages (hellsky2's dimclouds), and IMG_Find hands back the same image_t
static void q3_sky_unload_all(image_t *const box[6], const q3_sky_layer_t *layers, int num_layers)
{
	image_t *all[6 + Q3S_MAX_STAGES];
	int n = 0;

	for (int f = 0; f < 6; f++)
		all[n++] = box[f];
	for (int l = 0; l < num_layers; l++)
		all[n++] = layers[l].image;

	for (int i = 0; i < n; i++) {
		if (!all[i])
			continue;
		for (int j = i + 1; j < n; j++)
			if (all[j] == all[i])
				all[j] = NULL;
		q3_sky_unload(all[i]);
	}
}

// bilinear, wrapping, 0..1
static void q3_sky_sample(const q3_sky_layer_t *L, float s, float t, float out[4])
{
	float x = s * L->w - 0.5f, y = t * L->h - 0.5f;
	float fx = floorf(x), fy = floorf(y);
	float ax = x - fx, ay = y - fy;
	int x0 = (int)fx % L->w, y0 = (int)fy % L->h;

	if (x0 < 0) x0 += L->w;
	if (y0 < 0) y0 += L->h;
	int x1 = (x0 + 1) % L->w, y1 = (y0 + 1) % L->h;

	const byte *p00 = L->pix + 4 * (y0 * L->w + x0);
	const byte *p10 = L->pix + 4 * (y0 * L->w + x1);
	const byte *p01 = L->pix + 4 * (y1 * L->w + x0);
	const byte *p11 = L->pix + 4 * (y1 * L->w + x1);

	for (int c = 0; c < 4; c++) {
		float top = p00[c] + (p10[c] - p00[c]) * ax;
		float bot = p01[c] + (p11[c] - p01[c]) * ax;
		out[c] = (top + (bot - top) * ay) * (1.f / 255.f);
	}
}

/*
=================
q3_sky_faces

The cube map of a Quake III sky shader, as six RGBA faces in R_SetSky_RTX's
face order. NULL if the shader has nothing to show.
=================
*/
static byte *q3_sky_faces(const char *shader_name, const char *const suf[6], int *out_w, int *out_h,
                          byte **out_box)
{
	// the GL sky's axis index of each face R_SetSky_RTX loads, in its order
	static const char *const gl_faces[6] = { "rt", "lf", "bk", "ft", "up", "dn" };
	const q3shader_t *sh;
	q3_sky_layer_t  layers[Q3S_MAX_STAGES];
	const q3stage_t *stages[Q3S_MAX_STAGES];
	image_t         *box[6] = { NULL };
	int             num_layers = 0, size = Q3_SKY_FACE_SIZE;
	bool            have_box = false;

	*out_box = NULL;

	Q3Shader_Load();
	sh = Q3Shader_Find(shader_name);
	if (!sh || !sh->sky) {
		Com_WPrintf("Quake III sky shader %s not found\n", shader_name);
		return NULL;
	}

	// the moving layers and the sun, for the GPU
	const bool gpu_clouds = vkpt_q3_sky_set(sh);

	// the far box, at its own size, when it has all six faces
	if (sh->sky_farbox[0]) {
		char path[MAX_QPATH];

		have_box = true;
		for (int f = 0; f < 6; f++) {
			Q_concat(path, sizeof(path), sh->sky_farbox, "_", suf[f], ".tga");
			box[f] = q3_sky_load(path);
			// square and all one size: the faces are copied as size x size
			if (!box[f] || box[f]->upload_width != box[0]->upload_width ||
				box[f]->upload_height != box[0]->upload_width) {
				have_box = false;
				break;
			}
		}
		if (have_box)
			size = box[0]->upload_width;
	}

	// the cloud layers
	for (int i = 0; i < sh->num_stages; i++) {
		const q3stage_t *st = &sh->stages[i];
		image_t *img;

		if (st->lightmap || st->white || st->video || !st->map[0])
			continue;
		img = q3_sky_load(st->map);
		if (!img)
			continue;
		layers[num_layers].image = img;
		layers[num_layers].pix = img->pix_data;
		layers[num_layers].w = img->upload_width;
		layers[num_layers].h = img->upload_height;
		stages[num_layers] = st;
		num_layers++;
	}

	if (!have_box && !num_layers) {
		q3_sky_unload_all(box, layers, 0);
		Com_WPrintf("Quake III sky shader %s: no far box or cloud layer to show\n", shader_name);
		return NULL;
	}

	size_t face_bytes = (size_t)size * size * 4;
	byte *data = Z_Malloc(face_bytes * 6);
	byte *box_data = gpu_clouds ? Z_Malloc(face_bytes * 6) : NULL;
	float height = sh->sky_cloud_height > 0 ? sh->sky_cloud_height : 512.f;
	float R = Q3_SKY_RADIUS;

	for (int f = 0; f < 6; f++) {
		int axis = 0;
		byte *out = data + face_bytes * f;

		for (int a = 0; a < 6; a++)
			if (!strcmp(gl_faces[a], suf[f]))
				axis = a;

		if (have_box)
			memcpy(out, box[f]->pix_data, face_bytes);
		else
			memset(out, 0, face_bytes);

		if (box_data)
			memcpy(box_data + face_bytes * f, out, face_bytes);

		if (!num_layers)
			continue;

		for (int y = 0; y < size; y++) {
			for (int x = 0; x < size; x++) {
				// the texel's direction, as the GL sky draws this face
				float b[3] = { 2.f * (x + 0.5f) / size - 1.f, 1.f - 2.f * (y + 0.5f) / size, 1.f };
				vec3_t d, v;

				for (int j = 0; j < 3; j++) {
					int k = q3_sky_st_to_vec[axis][j];
					d[j] = k < 0 ? -b[-k - 1] : b[k - 1];
				}
				VectorNormalize(d);

				// R_InitSkyTexCoords: where the ray meets the dome, and the
				// angles of that point from the dome's centre
				float p = -d[2] * R + sqrtf(d[2] * d[2] * R * R + 2 * R * height + height * height);
				VectorScale(d, p, v);
				v[2] += R;
				VectorNormalize(v);
				float s = acosf(q3_sky_clamp(v[0], -1, 1));
				float t = acosf(q3_sky_clamp(v[1], -1, 1));

				byte *px = out + 4 * (y * size + x);
				float acc[3] = { px[0] / 255.f, px[1] / 255.f, px[2] / 255.f };

				for (int l = 0; l < num_layers; l++) {
					const q3stage_t *st = stages[l];
					float c[4];

					q3_sky_sample(&layers[l], s * st->scale[0], t * st->scale[1], c);
					for (int ch = 0; ch < 3; ch++) {
						switch (st->blend) {
						case Q3BLEND_OPAQUE: acc[ch] = c[ch]; break;
						case Q3BLEND_ADD:    acc[ch] += c[ch]; break;
						case Q3BLEND_FILTER: acc[ch] *= c[ch]; break;
						default:             acc[ch] += (c[ch] - acc[ch]) * c[3]; break;
						}
					}
				}

				for (int ch = 0; ch < 3; ch++)
					px[ch] = (byte)(q3_sky_clamp(acc[ch], 0, 1) * 255.f + 0.5f);
				px[3] = 255;
			}
		}
	}

	q3_sky_unload_all(box, layers, num_layers);

	*out_w = *out_h = size;
	*out_box = box_data;
	return data;
}

/*
=================
q1_sky_faces

A QUAKE 1 SKY, "%<texture>" from CL_SetSky: the map's own sky texture, two
layers of clouds (images.c makes them, <texture>_q1sky0 the solid back one and
_q1sky1 the front one, see-through where Quake's colour 0 was). GLQuake drew
them on a sphere squashed flat (gl_warp.c EmitSkyPolys): for the direction d
from the eye, s and t are d.xy * 6*63 / |(d.x, d.y, 3 d.z)|, over 128-texel
tiles, and the front layer scrolls twice as fast as the back one - the
parallax. q3_sky.glsl draws them that way per ray, moving
(vkpt_q1_sky_set); this bakes them still into the cube map, which is what the
sky's average colour - its tint in the fog - and the CPU path tracer see. The
back layer is solid, so the bake is also what the GPU is given as the far box:
whatever reads the cube map alone gets the clouds, not black.

The layers blend in Quake's gamma-encoded values and the blend is then made
linear and scaled, the same as the shader does it (q3_sky.glsl says why); the
scale is worked out here, from the whole bake, and handed to vkpt_q1_sky_set.
=================
*/
// the sRGB curve, as q3_sky.glsl's q1_sky_srgb_to_linear
static inline float q1_sky_srgb_to_linear(float c)
{
	return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
}

static byte *q1_sky_faces(const char *sky, const char *const suf[6], int *out_size)
{
	static const char *const gl_faces[6] = { "rt", "lf", "bk", "ft", "up", "dn" };
	q3_sky_layer_t  layers[2];
	int             num_layers = 0;

	for (int l = 0; l < 2; l++) {
		char path[MAX_QPATH];
		image_t *img;

		Q_snprintf(path, sizeof(path), "textures/q1/%s_q1sky%d.wal", sky, l);
		img = IMG_Find(path, IT_WALL, IF_REPEAT);
		if (img == R_NOTEXTURE || !img->pix_data) {
			if (l == 0) {
				Com_WPrintf("Quake 1 sky texture %s not found in the map\n", sky);
				return NULL;
			}
			continue;
		}
		layers[num_layers].image = img;
		layers[num_layers].pix = img->pix_data;
		layers[num_layers].w = img->upload_width;
		layers[num_layers].h = img->upload_height;
		num_layers++;
	}

	const int size = 256;
	const size_t face_bytes = (size_t)size * size * 4;
	const size_t face_texels = (size_t)size * size;
	byte *data = Z_Malloc(face_bytes * 6);
	// the blend in Quake's own (gamma-encoded) values, before it is made linear
	float *blend = Z_Malloc(face_texels * 6 * 3 * sizeof(float));
	// luminance taken as it is (how the sky was lit before) and made linear
	double lum_as_is = 0, lum_linear = 0;

	for (int f = 0; f < 6; f++) {
		int axis = 0;
		byte *out = data + face_bytes * f;

		for (int a = 0; a < 6; a++)
			if (!strcmp(gl_faces[a], suf[f]))
				axis = a;

		for (int y = 0; y < size; y++) {
			for (int x = 0; x < size; x++) {
				// the texel's direction, as the GL sky draws this face
				float b[3] = { 2.f * (x + 0.5f) / size - 1.f, 1.f - 2.f * (y + 0.5f) / size, 1.f };
				vec3_t d;

				for (int j = 0; j < 3; j++) {
					int k = q3_sky_st_to_vec[axis][j];
					d[j] = k < 0 ? -b[-k - 1] : b[k - 1];
				}
				VectorNormalize(d);

				const float len = sqrtf(d[0] * d[0] + d[1] * d[1] + 9.f * d[2] * d[2]);
				const float s = d[0] * (6.f * 63.f / 128.f) / len;
				const float t = d[1] * (6.f * 63.f / 128.f) / len;
				float acc[3] = { 0 }, c[4];

				for (int l = 0; l < num_layers; l++) {
					q3_sky_sample(&layers[l], s, t, c);
					const float a = l ? c[3] : 1.f;
					for (int ch = 0; ch < 3; ch++)
						acc[ch] += (c[ch] - acc[ch]) * a;
				}

				float *bl = blend + 3 * (face_texels * f + (size_t)y * size + x);
				float lin[3];
				for (int ch = 0; ch < 3; ch++) {
					bl[ch] = q3_sky_clamp(acc[ch], 0, 1);
					lin[ch] = q1_sky_srgb_to_linear(bl[ch]);
				}
				lum_as_is  += 0.2126f * bl[0]  + 0.7152f * bl[1]  + 0.0722f * bl[2];
				lum_linear += 0.2126f * lin[0] + 0.7152f * lin[1] + 0.0722f * lin[2];
			}
		}
	}

	/* The sky is drawn as its blend made linear (q3_sky.glsl says why), times
	   this: as bright on average as its values were taken as they are, which is
	   how much light it cast before - the colours come back, the light stays. */
	const float scale = lum_linear > 0 ? q3_sky_clamp((float)(lum_as_is / lum_linear), 1.f, 64.f) : 1.f;

	for (size_t i = 0; i < face_texels * 6; i++) {
		byte *px = data + 4 * i;
		for (int ch = 0; ch < 3; ch++)
			px[ch] = (byte)(q3_sky_clamp(q1_sky_srgb_to_linear(blend[3 * i + ch]) * scale, 0, 1) * 255.f + 0.5f);
		px[3] = 255;
	}
	Z_Free(blend);

	vkpt_q1_sky_set(layers[0].image, num_layers > 1 ? layers[1].image : NULL, scale);
	q1_sky_scale = scale;
	Com_DPrintf("Quake 1 sky %s: %d layer(s), brightness %.2f\n", sky, num_layers, scale);

	*out_size = size;
	return data;
}

/*
A DOOM 3 SKY ("&<material>", CL_D3Sky): the cube map of the material's texgen
skybox stage (d3material_t sky_cube), as six RGBA faces in R_SetSky_RTX's
order, *out_size square. NULL if a face is missing or the faces' sizes differ.

Doom 3 looks its sky up with the world direction from the eye (texgen
skybox: vertex - view origin) in a GL cube map, and puts a cameraCubeMap's
six shots into GL's +x -x +y -y +z -z faces turned and flipped as it loads
them: forward, up and down transposed; back transposed, then mirrored left
to right and top to bottom; left mirrored top to bottom; right left to right.
A cubeMap's _px .. _nz go in as they are. This cube is sampled with the
direction's .xzy (env_map_seen), so rather than shuffle faces each of its
texels is filled from the Doom 3 texel its direction lands on - the two
layouts differ by a mirror, which maps texel centres onto texel centres, so
this is exact. The stage's colour is multiplied in (commoutside's .75), as
Doom 3 adds the faces to the screen at it.
*/
static byte *d3_sky_faces(const char *material, int *out_size)
{
	static const char *const camera_sides[6] = { "_forward", "_back", "_left", "_right", "_up", "_down" };
	static const char *const axis_sides[6] = { "_px", "_nx", "_py", "_ny", "_pz", "_nz" };

	const d3material_t *m = D3Material_Find(material);
	if (!m || !m->sky_cube[0]) {
		Com_WPrintf("Doom 3 sky %s: no cube map\n", material);
		return NULL;
	}

	// Doom 3's six faces, as their files have them (top row first)
	uint32_t *src[6] = { NULL };
	int N = 0;
	bool ok = true;
	for (int f = 0; f < 6 && ok; f++) {
		char pathname[MAX_QPATH];
		if (Q_concat(pathname, sizeof(pathname), m->sky_cube, m->sky_camera ? camera_sides[f] : axis_sides[f],
		             ".tga") >= sizeof(pathname)) {
			ok = false;
			break;
		}
		FS_NormalizePath(pathname);
		image_t *img = IMG_Find(pathname, IT_SKY, IF_NONE);
		if (img == R_NOTEXTURE) {
			Com_WPrintf("Doom 3 sky %s: %s not found\n", material, pathname);
			ok = false;
			break;
		}
		if (!f)
			N = img->upload_width;
		if (img->upload_width != N || img->upload_height != N || !img->pix_data) {
			Com_WPrintf("Doom 3 sky face %s is %dx%d, expected %dx%d\n", pathname,
			            img->upload_width, img->upload_height, N, N);
			ok = false;
		} else {
			src[f] = Z_Malloc((size_t)N * N * 4);
			memcpy(src[f], img->pix_data, (size_t)N * N * 4);
		}
		List_Remove(&img->entry);
		IMG_Unload(img);
		memset(img, 0, sizeof(*img));
	}

	byte *data = NULL;
	if (ok && N > 0) {
		data = Z_Malloc((size_t)N * N * 4 * 6);
		uint32_t *dst = (uint32_t *)data;
		int scale[3];
		for (int k = 0; k < 3; k++)
			scale[k] = (int)(max(0.f, min(m->sky_color[k], 4.f)) * 256.f + 0.5f);

		for (int layer = 0; layer < 6; layer++) {
			for (int y = 0; y < N; y++) {
				for (int x = 0; x < N; x++) {
					// this cube's direction at the texel (the Vulkan / GL face table)...
					const float sc = 2.f * (x + 0.5f) / N - 1.f, tc = 2.f * (y + 0.5f) / N - 1.f;
					vec3_t v;
					switch (layer) {
					case 0: VectorSet(v, 1.f, -tc, -sc); break;
					case 1: VectorSet(v, -1.f, -tc, sc); break;
					case 2: VectorSet(v, sc, 1.f, tc); break;
					case 3: VectorSet(v, sc, -1.f, -tc); break;
					case 4: VectorSet(v, sc, -tc, 1.f); break;
					default: VectorSet(v, -sc, -tc, -1.f); break;
					}
					// ...is the world's (v.x, v.z, v.y), which Doom 3's cube is looked up with
					const float w[3] = { v[0], v[2], v[1] };
					const float ax = fabsf(w[0]), ay = fabsf(w[1]), az = fabsf(w[2]);
					int face;
					float s, t, ma;
					if (ax >= ay && ax >= az) {
						face = w[0] > 0 ? 0 : 1;
						s = w[0] > 0 ? -w[2] : w[2];
						t = -w[1];
						ma = ax;
					} else if (ay >= az) {
						face = w[1] > 0 ? 2 : 3;
						s = w[0];
						t = w[1] > 0 ? w[2] : -w[2];
						ma = ay;
					} else {
						face = w[2] > 0 ? 4 : 5;
						s = w[2] > 0 ? w[0] : -w[0];
						t = -w[1];
						ma = az;
					}
					int c = (int)((s / ma + 1.f) * 0.5f * N), r = (int)((t / ma + 1.f) * 0.5f * N);
					c = max(0, min(N - 1, c));
					r = max(0, min(N - 1, r));

					// the GL face's texel (r, c) in the file Doom 3 made it from
					int fr = r, fc = c;
					if (m->sky_camera) {
						switch (face) {
						case 0: case 4: case 5: fr = c; fc = r; break;          // transposed
						case 1: fr = N - 1 - c; fc = N - 1 - r; break;         // and mirrored both ways
						case 2: fr = N - 1 - r; break;                          // mirrored top to bottom
						default: fc = N - 1 - c; break;                         // mirrored left to right
						}
					}
					uint32_t pix = src[face][fr * N + fc];
					uint32_t out = pix & 0xff000000u;
					for (int k = 0; k < 3; k++) {
						uint32_t ch = (((pix >> (8 * k)) & 0xff) * scale[k] + 128) >> 8;
						out |= min(ch, 255u) << (8 * k);
					}
					dst[((size_t)layer * N + y) * N + x] = out;
				}
			}
		}
		*out_size = N;
	}

	for (int f = 0; f < 6; f++)
		if (src[f])
			Z_Free(src[f]);
	return data;
}

void
R_SetSky_RTX(const char *name, float rotate, int autorotate, const vec3_t axis)
{
	int     i;
	char    pathname[MAX_QPATH];
	// 3dstudio environment map names
	const char *suf[6] = { "ft", "bk", "up", "dn", "rt", "lf" };

	byte *data = NULL;
	// all six faces have to load, at a matching size, for the cube map to be usable
	bool complete = name[0] != 0;

	sky_rotation = rotate;
	sky_autorotate = autorotate;
	VectorNormalize2(axis, sky_axis);

	int avg_color[3] = { 0 };
	int w_prev = 1, h_prev = 1;
	// a Quake III sky whose clouds the GPU draws: the cube map it is given
	byte *q3_box = NULL;

	// none unless this is a Quake III sky
	vkpt_q3_sky_set(NULL);
	// and not a Quake 1 one unless q1_sky_faces says so
	q1_sky_scale = 0.f;

	// a Quake III map's sky shader, baked into the six faces
	if (name[0] == '*') {
		data = q3_sky_faces(name + 1, suf, &w_prev, &h_prev, &q3_box);
		complete = data != NULL;
		if (!data)
			vkpt_q3_sky_set(NULL);
		if (data) {
			const uint32_t *pix = (const uint32_t *)data;
			for (size_t p = 0; p < (size_t)w_prev * h_prev * 6; p++) {
				avg_color[0] += pix[p] & 0xff;
				avg_color[1] += (pix[p] >> 8) & 0xff;
				avg_color[2] += (pix[p] >> 16) & 0xff;
			}
		}
		i = 6;
	} else if (name[0] == '&') {
		// a Doom 3 map's sky material's cube map
		data = d3_sky_faces(name + 1, &w_prev);
		h_prev = w_prev;
		complete = data != NULL;
		if (!data)
			w_prev = h_prev = 1;
		else {
			const uint32_t *pix = (const uint32_t *)data;
			for (size_t p = 0; p < (size_t)w_prev * h_prev * 6; p++) {
				avg_color[0] += pix[p] & 0xff;
				avg_color[1] += (pix[p] >> 8) & 0xff;
				avg_color[2] += (pix[p] >> 16) & 0xff;
			}
		}
		i = 6;
	} else if (name[0] == '%') {
		// a Quake 1 map's sky texture, its clouds baked into the six faces
		data = q1_sky_faces(name + 1, suf, &w_prev);
		h_prev = w_prev;
		complete = data != NULL;
		if (!data)
			w_prev = h_prev = 1;
		else {
			const uint32_t *pix = (const uint32_t *)data;
			for (size_t p = 0; p < (size_t)w_prev * h_prev * 6; p++) {
				avg_color[0] += pix[p] & 0xff;
				avg_color[1] += (pix[p] >> 8) & 0xff;
				avg_color[2] += (pix[p] >> 16) & 0xff;
			}
		}
		i = 6;
	} else {
		i = 0;
	}

	/* A QUAKE 1 SKYBOX IN QUAKE'S OWN ORIENTATION. The faces above put "ft" at
	   +x and "rt" at +y (this cube is sampled .xzy, see env_map_seen) - stock
	   Q2RTX's layout, a quarter turn from the one GLQuake, Quake II's GL
	   renderer and KEX draw: "rt" at +x, "bk" at +y, "lf" at -x, "ft" at -y,
	   and "up" / "dn" turned to match. Quake II's skies stay as they always
	   were here (their map cfgs' sun hours were set by eye against them), but
	   a Quake 1 rerelease sky has its sun painted where the map's _sun_mangle
	   lit it from, and its light now comes from there (vkpt_q1_sun_load) - so
	   the faces go where Quake puts them. mg3's start1: brightest spot at
	   azimuth 254, elevation 72 as Quake draws it, mangle sun 255 / 80; drawn
	   the stock way it was at 344. "up" and "dn" are turned in place below
	   (checked by the seams: 1-3 against 11-31 for the other turns). */
	static const char *const q1_suf[6] = { "rt", "lf", "up", "dn", "bk", "ft" };
	const bool q1_box = !Q_strncasecmp(name, "id1/", 4);

	for (; complete && i < 6; i++) {
		// a Quake 1 skybox names its path in full ("id1/gfx/env/map1/map1_",
		// CL_SetSky); Quake II's are in env/
		if (q1_box)
			Q_concat(pathname, sizeof(pathname), name, q1_suf[i], ".tga");
		else
			Q_concat(pathname, sizeof(pathname), "env/", name, suf[i], ".tga");
		FS_NormalizePath(pathname);
		image_t *img = IMG_Find(pathname, IT_SKY, IF_NONE);

		if(img == R_NOTEXTURE) {
			complete = false;
			break;
		}

		if(!data) {
			w_prev = img->upload_width;
			h_prev = img->upload_height;
			data = Z_Malloc((size_t)w_prev * h_prev * 4 * 6);
		} else if (img->upload_width != w_prev || img->upload_height != h_prev) {
			Com_WPrintf("Sky face %s is %dx%d, expected %dx%d\n", pathname,
				img->upload_width, img->upload_height, w_prev, h_prev);
			complete = false;
			break;
		}

		size_t s = (size_t)w_prev * h_prev * 4;

		if (q1_box && (i == 2 || i == 3) && w_prev == h_prev) {
			// Quake's up / dn face turned a quarter: up's texel (x, y) is Quake's
			// (W-1-y, x), dn's is (y, W-1-x)
			const uint32_t *src = (const uint32_t *)img->pix_data;
			uint32_t *dst = (uint32_t *)(data + s * i);
			const int W = w_prev;
			for (int y = 0; y < W; y++)
				for (int x = 0; x < W; x++)
					dst[y * W + x] = i == 2 ? src[x * W + (W - 1 - y)] : src[(W - 1 - x) * W + y];
		} else {
			memcpy(data + s * i, img->pix_data, s);
		}

		for (int p = 0; p < w_prev * h_prev; p++)
		{
			uint32_t pix = *((uint32_t*)img->pix_data + p);
			avg_color[0] += pix & 0xff;
			avg_color[1] += (pix >> 8) & 0xff;
			avg_color[2] += (pix >> 16) & 0xff;
		}

		List_Remove(&img->entry);

		IMG_Unload(img);

		memset(img, 0, sizeof(*img));
	}

	if (!complete) {
		// no usable skybox: fall back to a 1x1 magenta cube map
		if(data) {
			Z_Free(data);
		}
		data = Z_Malloc(6 * sizeof(uint32_t));
		for(int j = 0; j < 6; j++)
			((uint32_t *)data)[j] = 0xff00ffffu;
		w_prev = h_prev = 1;
		avg_color[0] = avg_color[1] = 255 * 6;
		avg_color[2] = 0;
	}

	float inv_num_pixels = 1.0f / (w_prev * h_prev * 6);

	VectorSet(avg_envmap_color,
		(float)avg_color[0] * inv_num_pixels / 255.f,
		(float)avg_color[1] * inv_num_pixels / 255.f,
		(float)avg_color[2] * inv_num_pixels / 255.f
	);

	// a Quake III sun takes on some of its sky's colour (pt_q3_sun_sky_tint)
	if (name[0] == '*' && complete)
		vkpt_q3_sky_tint(avg_envmap_color);

	// the CPU path tracer gets what the GPU gets: with the clouds drawn per ray
	// (cpu_trace.c draws them too, from the UBO), the far box alone
	vkpt_cpu_trace_set_envmap(complete ? w_prev : 0, h_prev, complete ? ((q3_box) ? q3_box : data) : NULL);
	// through vkpt_prep_backend: the D3D12 renderer runs this function too
	vkpt_prep_backend->upload_envmap(w_prev, h_prev, (complete && q3_box) ? q3_box : data);
	Z_Free(data);
	if (q3_box)
		Z_Free(q3_box);

	// Let the sky renderer know whether this map brought a skybox of its own,
	// and which game it came from - see sky_use_map_skybox. A Quake III map's
	// sky shader is as much a part of the map as a rerelease skybox, and is
	// shown under the same setting whatever game directory is running.
	// A Quake 1 map's sky - its texture's clouds or its rerelease skybox - is
	// the same, and so is a Doom 3 map's.
	const bool own_sky = name[0] == '*' || name[0] == '%' || name[0] == '&' || !Q_strncasecmp(name, "id1/", 4);
	// a Doom 3 map over Mars gets the physical Mars sky (d3_mars_sky)
	vkpt_physical_sky_set_d3_sky(name[0] == '&' ? name + 1 : NULL);
	vkpt_physical_sky_set_map_skybox(!complete ? MAP_SKYBOX_NONE :
		(Q_stricmp(cl.gamedir, "rerelease") == 0 || own_sky) ? MAP_SKYBOX_RERELEASE : MAP_SKYBOX_OTHER);
}

void R_AddDecal_RTX(decal_t *d)
{ }

/* Whether maps/<name>.bsp is a Quake III Arena map (IBSP version 46), told from
   its header: the map's cfgs run BEFORE BSP_Load, so bsp_t's q3 flag is not set
   yet when they are chosen. */
static bool map_is_quake3(const char *name)
{
	char path[MAX_QPATH];
	if (Q_concat(path, sizeof(path), "maps/", name, ".bsp") >= sizeof(path))
		return false;

	qhandle_t f = 0;
	int64_t len = FS_OpenFile(path, &f, FS_MODE_READ);
	if (!f)
		return false;

	uint32_t header[2] = { 0, 0 };
	bool q3 = len >= (int64_t)sizeof(header) &&
		FS_Read(header, sizeof(header), f) == (int)sizeof(header) &&
		LittleLong(header[0]) == IDBSPHEADER && LittleLong(header[1]) == 46;   // Q3_BSPVERSION
	FS_CloseFile(f);
	return q3;
}

void
vkpt_begin_registration(const char *name)
{
	// the bench's scene points into the map being unloaded
	vkpt_cpu_trace_stop();

	registration_sequence++;
	LOG_FUNC();
	Com_Printf("loading %s\n", name);
	if (qvk.device)
		vkpt_device_wait_idle();
	Com_LoadMark("renderer idle");

	// The blood section's base tracks this map's peak model primitive count, so
	// it must not inherit the last one's - a big map followed by a small one
	// would otherwise leave the gap open for the rest of the session.
	blood_prim_base = 0;

	// The light and bone uploads' high-water marks, likewise (WHAT THE LIGHT AND
	// IQM UPLOADS COPY, vertex_buffer.c): kept for the session, a Quake 1 or III
	// map's light lists went on being copied every frame of every map after it.
	// Both renderers; the next upload is whole, then this map's own marks.
	vkpt_upload_ranges_new_map();

	// New level - DLSS must not reproject from the previous one.
	vkpt_dlss_request_history_reset();

	vkpt_fog_reset();

	// the last map's fire and smoke must not burn on in this one
	vkpt_flow_reset();

	// Undo the previous map's "mapcvar" settings before this map's cfgs run, so a
	// per-map override lasts exactly one map and leaves the player's own value
	// behind when they move on.
	Cmd_RestoreMapCvars();

	// The sun is (re)seeded for the new map once its cfg has run - see apply_map_sun.
	vkpt_physical_sky_begin_map();

	// Name the entrance the player used before the map's cfg runs: that cfg can
	// gate sections of itself on it with the "spawnpoint" command, and the names
	// are not guessable - base3's way back into base2 is "base3b", not "base3".
	// Silent when there is none, which means a new game or a direct "map".
	const char *spawnpoint = Cvar_VariableString("map_spawnpoint");
	if (*spawnpoint)
		Com_Printf("spawnpoint \"%s\"\n", spawnpoint);

	Com_AddConfigFile("maps/default.cfg", 0);
	// Every Quake III map's settings (baseq3/maps/quake3.cfg), before the map's
	// own cfg so that can still override them. Not in default.cfg: the
	// rerelease ships its own, which a baseq3 one would be shadowed by.
	const bool quake3 = map_is_quake3(name);
	if (quake3) {
		vkpt_q3_sky_register();		// so the cfgs can mapcvar pt_q3_sun_scale etc.
		Com_AddConfigFile("maps/quake3.cfg", 0);
	}
	// Every Quake 1 map's settings (id1/maps/quake1.cfg - Quake 1's maps are
	// loaded as q1/<map>), the same way, before its own maps/q1/<map>.cfg
	if (!Q_strncasecmp(name, "q1/", 3))
		Com_AddConfigFile("maps/quake1.cfg", 0);
	Com_AddConfigFile(va("maps/%s.cfg", name), 0);

	// Quake III's quad damage look (powerups/quad) for this map, or none
	vkpt_q3_quad_register(quake3);

	if(vkpt_refdef.bsp_mesh_world_loaded) {
		vkpt_vertex_buffer_cleanup_bsp_mesh(&vkpt_refdef.bsp_mesh_world);
		bsp_mesh_destroy(&vkpt_refdef.bsp_mesh_world);
		vkpt_refdef.bsp_mesh_world_loaded = 0;
	}

	if(bsp_world_model) {
		vkpt_flow_set_bsp(NULL);
		BSP_Free(bsp_world_model);
		bsp_world_model = NULL;
		vkpt_fog_set_world(NULL);
	}

	char bsp_path[MAX_QPATH];
	Q_concat(bsp_path, sizeof(bsp_path), "maps/", name, ".bsp");
	bsp_t *bsp;
	int ret = BSP_Load(bsp_path, &bsp);
	if(!bsp) {
		Com_Error(ERR_DROP, "%s: couldn't load %s: %s", __func__, bsp_path, Q_ErrorString(ret));
	}
	if (!bsp->vis) {
		Hunk_Free(&bsp->hunk);
		Z_Free(bsp);
		Com_Error(ERR_DROP, "BSP not vis'd; this is required for Q2RTX.");
	}
	bsp_world_model = bsp;
	// overdrive puts a Quake II map under Stroggos' sky (physical_sky.c
	// OVERDRIVE'S QUAKE II SKY IS STROGGOS)
	vkpt_physical_sky_set_map_quake2(!bsp->q1 && !bsp->q3 && !bsp->d3);
	vkpt_fog_set_world(bsp);  // a Quake III map's fog brushes
	vkpt_flow_set_bsp(bsp);   // the view's PVS: Flow skips effects out of sight
	vkpt_q1_sun_load(bsp->q1 ? bsp->entitystring : NULL);  // a Quake 1 map's sun
	// Map load: the map's cfgs and BSP file, its textures (read and decoded on
	// this thread), its mesh and light lists, then the renderer's GPU side
	Com_LoadMark("BSP");
	bsp_mesh_register_textures(bsp);
	Com_LoadMark("world textures");
	bsp_mesh_create_from_bsp(&vkpt_refdef.bsp_mesh_world, bsp, name);
	Com_LoadMark("world mesh");
	vkpt_flow_set_world(&vkpt_refdef.bsp_mesh_world);
	vkpt_prep_backend->load_world(&vkpt_refdef.bsp_mesh_world, bsp);
	Com_LoadMark("world GPU");
	sharc_clear_pending = true;     // the old map's keys would light the new one
	caustics_clear_pending = true;  // and the old map's caustics

	// Blood's worst-case memory now, while the map loads, rather than on the
	// first droplet - the first monster shot used to hitch (vkpt_blood_preallocate).
	{
		const uint32_t blood_capacity = vkpt_blood_preallocate();
		if (blood_capacity && vkpt_prep_backend->reserve_blood_staging)
			vkpt_prep_backend->reserve_blood_staging(blood_capacity);
	}
	// and the renderer's CPU workers (jobs.c), which started on the first blood
	vkpt_parallel_threads();
	vkpt_profiler_level_loaded();
	vkpt_refdef.bsp_mesh_world_loaded = 1;
	bsp = NULL;
	world_anim_frame = 0;
	world_anim_steps = 0;

	Cvar_Set("sv_novis", vkpt_refdef.bsp_mesh_world.num_cameras > 0 ? "1" : "0");

	// register physical sky attributes based on map name lookup
	vkpt_physical_sky_beginRegistration();
	UpdatePhysicalSkyCVars();

	vkpt_physical_sky_latch_local_time();
	vkpt_bloom_reset();
	vkpt_tone_mapping_request_reset();
	vkpt_light_buffer_reset_counts();

	memset(cluster_debug_mask, 0, sizeof(cluster_debug_mask));
	cluster_debug_index = -1;

	drs_last_frame_world = false;
}

void
R_BeginRegistration_RTX(const char *name)
{
	vkpt_begin_registration(name);
}

void
vkpt_end_registration(void)
{
	vkpt_physical_sky_endRegistration();

	// the client's swapped-in materials (a door's screen) and every material with
	// an edit not yet saved, through a reload of the same map - asked for as it
	// draws, not as the map registers. First, so a kept base counts as
	// registered for its instances below.
	MAT_KeepD3Remaps();
	// placed models' own materials, made now that every skin is registered and
	// before a frame draws (MAT_RegisterEntityInstances) - and before the frees
	// below, so a kept instance's own textures count as used
	MAT_RegisterEntityInstances();

	IMG_FreeUnused();
	MOD_FreeUnused();
	MAT_FreeUnused();
}

void
R_EndRegistration_RTX(void)
{
	LOG_FUNC();

	vkpt_end_registration();
}

void
vkpt_unload_world(void)
{
	vkpt_q3_deform_reset();

	if (vkpt_refdef.bsp_mesh_world_loaded) {
		vkpt_vertex_buffer_cleanup_bsp_mesh(&vkpt_refdef.bsp_mesh_world);
		bsp_mesh_destroy(&vkpt_refdef.bsp_mesh_world);
		vkpt_refdef.bsp_mesh_world_loaded = 0;
	}

	if (bsp_world_model) {
		vkpt_flow_set_bsp(NULL);
		BSP_Free(bsp_world_model);
		bsp_world_model = NULL;
		vkpt_fog_set_world(NULL);
	}
}

void vkpt_image_sharing_graphics_compute(VkImageCreateInfo* info)
{
	if (qvk.async_compute_available)
	{
		info->sharingMode = VK_SHARING_MODE_CONCURRENT;
		info->queueFamilyIndexCount = 2;
		info->pQueueFamilyIndices = qvk.queue_families_graphics_compute;
	}
	else
	{
		info->sharingMode = VK_SHARING_MODE_EXCLUSIVE;
		info->queueFamilyIndexCount = 0;
		info->pQueueFamilyIndices = NULL;
	}
}

VkCommandBuffer vkpt_begin_command_buffer(cmd_buf_group_t* group)
{
	if (group->used_this_frame == group->count_per_frame)
	{
		uint32_t new_count = max(4, group->count_per_frame * 2);
		VkCommandBuffer* new_buffers = Z_Mallocz(new_count * MAX_FRAMES_IN_FLIGHT * sizeof(VkCommandBuffer));

		for (int frame = 0; frame < MAX_FRAMES_IN_FLIGHT; frame++)
		{
			if (group->count_per_frame > 0)
			{
				memcpy(new_buffers + new_count * frame, group->buffers + group->count_per_frame * frame, group->count_per_frame * sizeof(VkCommandBuffer));
			}

			VkCommandBufferAllocateInfo cmd_buf_alloc_info = {
				.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
				.commandPool = group->command_pool,
				.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
				.commandBufferCount = new_count - group->count_per_frame
			};

			_VK(vkAllocateCommandBuffers(qvk.device, &cmd_buf_alloc_info, new_buffers + new_count * frame + group->count_per_frame));
		}

#ifdef USE_DEBUG
		void** new_addrs = Z_Mallocz(new_count * MAX_FRAMES_IN_FLIGHT * sizeof(void*));

		if (group->count_per_frame > 0)
		{
			for (int frame = 0; frame < MAX_FRAMES_IN_FLIGHT; frame++)
			{
				memcpy(new_addrs + new_count * frame, group->buffer_begin_addrs + group->count_per_frame * frame, group->count_per_frame * sizeof(void*));
			}
		}

		Z_Free(group->buffer_begin_addrs);
		group->buffer_begin_addrs = new_addrs;
#endif

		Z_Free(group->buffers);
		group->buffers = new_buffers;
		group->count_per_frame = new_count;
	}

	VkCommandBuffer cmd_buf = group->buffers[group->count_per_frame * qvk.current_frame_index + group->used_this_frame];

	VkCommandBufferBeginInfo begin_info = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
		.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
		.pInheritanceInfo = NULL,
	};
	_VK(vkResetCommandBuffer(cmd_buf, 0));
	_VK(vkBeginCommandBuffer(cmd_buf, &begin_info));


#ifdef USE_DEBUG
	void** begin_addr = group->buffer_begin_addrs + group->count_per_frame * qvk.current_frame_index + group->used_this_frame;

#if (defined __GNUC__)
	*begin_addr = __builtin_return_address(0);
#elif (defined _MSC_VER)
	*begin_addr = _ReturnAddress();
#else
	*begin_addr = NULL;
#endif
#endif

	group->used_this_frame += 1;

	return cmd_buf;
}

void vkpt_free_command_buffers(cmd_buf_group_t* group)
{
	if (group->count_per_frame == 0)
		return;

	vkFreeCommandBuffers(qvk.device, group->command_pool, group->count_per_frame * MAX_FRAMES_IN_FLIGHT, group->buffers);

	Z_Free(group->buffers);
	group->buffers = NULL;

#ifdef USE_DEBUG
	Z_Free(group->buffer_begin_addrs);
	group->buffer_begin_addrs = NULL;
#endif

	group->count_per_frame = 0;
	group->used_this_frame = 0;
}

void vkpt_reset_command_buffers(cmd_buf_group_t* group)
{
	group->used_this_frame = 0;

#if 0 // defined(USE_DEBUG)
	for (int i = 0; i < group->count_per_frame; i++)
	{
		void* addr = group->buffer_begin_addrs[group->count_per_frame * qvk.current_frame_index + i];
		//seth: this seems unrelated to the raytracing changes, but skip it until raytracing is working
		//assert(addr == 0);
	}
#endif
}

void vkpt_wait_idle(VkQueue queue, cmd_buf_group_t* group)
{
	vkpt_queue_wait_idle(queue);
	vkpt_reset_command_buffers(group);
}

void vkpt_submit_command_buffer(
	VkCommandBuffer cmd_buf,
	VkQueue queue,
	uint32_t execute_device_mask,
	int wait_semaphore_count,
	VkSemaphore* wait_semaphores,
	VkPipelineStageFlags* wait_stages,
	uint32_t* wait_device_indices,
	int signal_semaphore_count,
	VkSemaphore* signal_semaphores,
	uint32_t* signal_device_indices,
	VkFence fence)
{
	_VK(vkEndCommandBuffer(cmd_buf));

	/* Ties this submission to the frame's Reflex presentID. WITHOUT this the driver
	   cannot match GPU work to a frame, so gpuRenderStart/End come back as zero and
	   the reported end-to-end latency is only the CPU span - which reads as an
	   impossibly good sub-millisecond number. */
	uint64_t reflex_submit_present_id = Reflex_CurrentPresentID();
	VkLatencySubmissionPresentIdNV reflex_submit_id = {
		.sType     = VK_STRUCTURE_TYPE_LATENCY_SUBMISSION_PRESENT_ID_NV,
		.presentID = reflex_submit_present_id,
	};

	VkSubmitInfo submit_info = {
		.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
		.pNext = (Reflex_Available() && reflex_submit_present_id)
			? &reflex_submit_id : NULL,
		.waitSemaphoreCount = wait_semaphore_count,
		.pWaitSemaphores = wait_semaphores,
		.pWaitDstStageMask = wait_stages,
		.signalSemaphoreCount = signal_semaphore_count,
		.pSignalSemaphores = signal_semaphores,
		.commandBufferCount = 1,
		.pCommandBuffers = &cmd_buf,
	};

#ifdef VKPT_DEVICE_GROUPS
	VkDeviceGroupSubmitInfo device_group_submit_info = {
		.sType = VK_STRUCTURE_TYPE_DEVICE_GROUP_SUBMIT_INFO,
		.pNext = NULL,
		.waitSemaphoreCount = wait_semaphore_count,
		.pWaitSemaphoreDeviceIndices = wait_device_indices,
		.commandBufferCount = 1,
		.pCommandBufferDeviceMasks = &execute_device_mask,
		.signalSemaphoreCount = signal_semaphore_count,
		.pSignalSemaphoreDeviceIndices = signal_device_indices,
	};

	if (qvk.device_count > 1) {
		device_group_submit_info.pNext = submit_info.pNext;
		submit_info.pNext = &device_group_submit_info;
	}
#endif

	/* The present thread calls vkQueuePresentKHR on this same queue, and the two
	   need external synchronisation. */
	FGPresent_SwapchainLock();
	_VK(vkQueueSubmit(queue, 1, &submit_info, fence));
	FGPresent_SwapchainUnlock();

#ifdef USE_DEBUG
	cmd_buf_group_t* groups[] = { &qvk.cmd_buffers_graphics, &qvk.cmd_buffers_transfer, &qvk.cmd_buffers_compute };
	for (int ngroup = 0; ngroup < LENGTH(groups); ngroup++)
	{
		cmd_buf_group_t* group = groups[ngroup];
		for (int i = 0; i < MAX_FRAMES_IN_FLIGHT * group->count_per_frame; i++)
		{
			if (group->buffers[i] == cmd_buf)
			{
				group->buffer_begin_addrs[i] = NULL;
				return;
			}
		}
	}
#endif
}

void vkpt_submit_command_buffer_simple(
	VkCommandBuffer cmd_buf,
	VkQueue queue,
	bool all_gpus)
{
	vkpt_submit_command_buffer(cmd_buf, queue, all_gpus ? (1 << qvk.device_count) - 1 : 1, 0, NULL, NULL, NULL, 0, NULL, NULL, 0);
}

#if _WIN32
	#include <windows.h>
#else
	#include <stdio.h>
#endif

void debug_output(const char* format, ...)
{
	char buffer[2048];

	va_list args;
	va_start(args, format);
	vsnprintf(buffer, sizeof(buffer), format, args);
	va_end(args);

#if _WIN32
	OutputDebugStringA(buffer);
#else
	fprintf(stderr, "%s", buffer);
#endif
}

static bool R_IsHDR_RTX(void)
{
	return qvk.surf_is_hdr;
}

void R_RegisterFunctionsRTX()
{
	R_Init = R_Init_RTX;
	R_Shutdown = R_Shutdown_RTX;
	R_BeginRegistration = R_BeginRegistration_RTX;
	R_EndRegistration = R_EndRegistration_RTX;
	R_SetSky = R_SetSky_RTX;
	R_RenderFrame = R_RenderFrame_RTX;
	R_LightPoint = R_LightPoint_RTX;
	R_ClearColor = R_ClearColor_RTX;
	R_SetAlpha = R_SetAlpha_RTX;
	R_SetAlphaScale = R_SetAlphaScale_RTX;
	R_SetColor = R_SetColor_RTX;
	R_SetClipRect = R_SetClipRect_RTX;
	R_SetScale = R_SetScale_RTX;
	R_DrawChar = R_DrawChar_RTX;
	R_DrawString = R_DrawString_RTX;
	R_DrawPic = R_DrawPic_RTX;
	R_DrawStretchPic = R_DrawStretchPic_RTX;
	R_DrawRotatedPic = R_DrawRotatedPic_RTX;
	R_DrawStretchSubPic = R_DrawStretchSubPic_RTX;
	R_DrawModel2D = R_DrawModel2D_RTX;
	R_ModelBounds = R_ModelBounds_RTX;
	R_TileClear = R_TileClear_RTX;
	R_DrawFill8 = R_DrawFill8_RTX;
	R_DrawFill32 = R_DrawFill32_RTX;
	R_BeginFrame = R_BeginFrame_RTX;
	R_EndFrame = R_EndFrame_RTX;
	R_ModeChanged = R_ModeChanged_RTX;
	R_AddDecal = R_AddDecal_RTX;
	R_InterceptKey = R_InterceptKey_RTX;
	R_IsHDR = R_IsHDR_RTX;
	R_LatencySleep = Reflex_SleepAndBeginFrame;
	R_D3GuiUpdate = vkpt_d3_gui_update;
	R_D3GuiCrt = vkpt_d3_gui_crt;
	R_D3Marquee = vkpt_d3_marquee;
	R_D3Material = vkpt_d3_material;
	R_UpdateRawImage = vkpt_update_raw_image;
	vkpt_sound_register();
	vkpt_flow_register();
	vkpt_texture_on_gpu_hook = NULL;    // Vulkan's own views (textures.c)
	IMG_Load = IMG_Load_RTX;
	IMG_Unload = IMG_Unload_RTX;
	IMG_ReadPixels = IMG_ReadPixels_RTX;
	IMG_ReadPixelsHDR = IMG_ReadPixelsHDR_RTX;
	IMG_ReadPixelsTakesHDR = false;     // IMG_ReadPixels_RTX: 8-bit swapchains only
	R_GrabView = R_GrabView_RTX;
	IMG_ReadGrabbedView = IMG_ReadGrabbedView_RTX;
	MOD_LoadMD2 = MOD_LoadMD2_RTX;
	MOD_LoadMD3 = MOD_LoadMD3_RTX;
	MOD_LoadIQM = MOD_LoadIQM_RTX;
	MOD_LoadMD5 = MOD_LoadMD5_RTX;
	MOD_LoadD3Mesh = MOD_LoadD3Mesh_RTX;
	MOD_Reference = MOD_Reference_RTX;
	MOD_TraceMesh = MOD_TraceMesh_RTX;
	MOD_BloodSkinSplat = vkpt_blood_skin_splat;
}

// vim: shiftwidth=4 noexpandtab tabstop=4 cindent
