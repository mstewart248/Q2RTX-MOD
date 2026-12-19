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

#ifndef __PHYSICAL_SKY__
#define __PHYSICAL_SKY__


#include "vkpt.h"

#include "shader/sky.h"

//
// physical sun & sky
//

// API

void vkpt_evaluate_sun_light(sun_light_t* light, const vec3_t sky_matrix[3], float time);

VkResult vkpt_physical_sky_initialize(void);
VkResult vkpt_physical_sky_destroy(void);
VkResult vkpt_physical_sky_beginRegistration(void);
VkResult vkpt_physical_sky_endRegistration(void);
VkResult vkpt_physical_sky_create_pipelines(void);
VkResult vkpt_physical_sky_destroy_pipelines(void);
VkResult vkpt_physical_sky_record_cmd_buffer(VkCommandBuffer cmd_buf);
VkResult vkpt_physical_sky_update_ubo(QVKUniformBuffer_t * ubo, const sun_light_t* light, bool render_world);
void vkpt_physical_sky_latch_local_time(void);
bool vkpt_physical_sky_needs_update(void);
void vkpt_physical_sky_set_needs_update(bool needs_update);

/* The sky's share of this frame, planned by vkpt_physical_sky_update_ubo (the
   whole sky at once, a slice of a sun drift's update spread over frames, or
   nothing - see sky_update_slices in physical_sky.c). The renderer records it,
   then says so with vkpt_physical_sky_work_done; a frame that was not drawn
   leaves the plan to be made again. */
typedef struct {
	bool  render;       // the sky pass runs this frame
	bool  begin;        // the update's first part: the terrain shadow map drawn, the sun colour's sums cleared
	bool  resolve;      // its last part: the sums resolved into the sun and sky colours
	int   first_row;    // the rows rendered, of 6 x 1024 (a slice's in the dither order, shader/sky.h)
	int   row_count;    // (whole multiples of physical_sky.comp's 16-row groups)
	int   slice, slices;    // which part of how many; 1 of 1 = the whole sky at once
	float viewproj[16];     // the terrain shadow map's, as the update's first part draws it
} vkpt_sky_work_t;
const vkpt_sky_work_t *vkpt_physical_sky_work(void);
void vkpt_physical_sky_work_done(void);
// the bytes of SunColorBuffer the sky pass sums into, cleared by its first part
// (the resolved colours after them stay readable through a sliced update)
#define SKY_SUN_COLOR_SUMS_SIZE 32
void vkpt_physical_sky_reset(void);
bool vkpt_physical_sky_space_enabled(void);
// cpu_bench: a copy of the sky cube as last rendered, RGBA half floats in layer
// order (+X -X +Y -Y +Z -Z), width * height * 6 texels; Z_Free it. Waits for
// the device - call it between frames.
uint16_t *vkpt_physical_sky_read_envmap(int *width, int *height);
void vkpt_next_sun_preset(void);
void vkpt_physical_sky_begin_map(void);
// A Quake 1 map's own sun (worldspawn _sun_mangle / _sunlight / _sunlight_color),
// read at map load; NULL for any other map. See vkpt_q1_map_sun.
void vkpt_q1_sun_load(const char *entitystring);

// Classification of the skybox the current map asks for; see map_skybox_scope
// in physical_sky.c. Passed to vkpt_physical_sky_set_map_skybox by R_SetSky_RTX.
#define MAP_SKYBOX_NONE       0
#define MAP_SKYBOX_RERELEASE  1
#define MAP_SKYBOX_OTHER      2

void vkpt_physical_sky_set_map_skybox(int scope);
// The loaded map is a Quake II one (not Quake, Quake III or Doom 3): in
// overdrive its fallback sky is Stroggos, whatever physical_sky holds.
void vkpt_physical_sky_set_map_quake2(bool quake2);
// The loaded map's Doom 3 sky material ("textures/skies/..."), NULL for any
// other sky; a Mars one gets the physical Mars sky (d3_mars_sky).
void vkpt_physical_sky_set_d3_sky(const char *material);
bool vkpt_physical_sky_uses_skybox(void);

void InitialiseSkyCVars(void);

void UpdatePhysicalSkyCVars(void);

typedef struct PhysicalSkyDesc {
    vec3_t sunColor;       // sun color
    float sunAngularDiameter; // size of sun in sky
    vec3_t groundAlbedo;   // ground albedo
    uint32_t flags;
	int preset; // SkyPreset
} PhysicalSkyDesc_t;

PhysicalSkyDesc_t const * GetSkyPreset(uint16_t index);

void CalculateDirectionToSun(float DayOfYear, float TimeOfDay, float LatitudeDegrees, vec3_t result);

#endif // __PHYSICAL_SKY__

