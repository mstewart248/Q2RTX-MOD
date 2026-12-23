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

#include "material.h"
#include "vkpt.h"
#include "q3stages.h"
#include "texture_mips.h"       // VKPT_UPLOAD_SCALE_MAX, vkpt_image_upload_scale (rough_scale & co)
#include <common/prompt.h>
#include <common/q3shader.h>
#include <common/d3material.h>
#include <common/d3model.h>         // a baked model file's triangles (baked_face_tris)
#include <format/bsp3.h>
#include <client/keys.h>        // Key_GetDest: the preview stays while the console is open
#include <system/system.h>      // Sys_Milliseconds

#include <stdlib.h>
#include <string.h>
#include <assert.h>


extern cvar_t *cvar_pt_surface_lights_fake_emissive_algo;
extern cvar_t* cvar_pt_surface_lights_threshold;
extern cvar_t *cvar_pt_enable_surface_lights;
extern cvar_t *cvar_pt_enable_surface_lights_warp;
extern cvar_t *cvar_pt_bsp_radiance_scale;

extern void CL_PrepRefresh(void);

pbr_material_t r_materials[MAX_PBR_MATERIALS];

/* The DEFINITIONS every .mat file in materials/ makes, live or not. Not bound by
   MAX_PBR_MATERIALS, which is what one frame can draw (the GPU's material
   table): baseq2.mat and rerelease.mat already define some 4,600, and
   baseq3/materials/quake3.mat stubs every Quake III texture - at 8192 shared,
   whichever file listed last lost its entries, and the files list
   alphabetically, so quake3.mat would have cut rerelease.mat short. */
#define MAX_PBR_MATERIAL_DEFS 16384
static pbr_material_t r_global_materials[MAX_PBR_MATERIAL_DEFS];
static pbr_material_t r_map_materials[MAX_PBR_MATERIALS];
static uint32_t num_global_materials = 0;
// remembered so 'mat reload' can re-read the per-map overrides
static char current_map_name[MAX_QPATH];
// this registration is the same map's again (MAT_ChangeMap): MAT_KeepD3Remaps
static bool same_map_reload;
static uint32_t num_map_materials = 0;

#define RMATERIALS_HASH 256
static list_t r_materialsHash[RMATERIALS_HASH];

#define RELOAD_MAP		1
#define RELOAD_EMISSIVE	2

static uint32_t load_material_file(const char* file_name, pbr_material_t* dest, uint32_t max_items);
static void load_global_materials(void);
static void d3_roughness_changed(cvar_t* self);
static void d3_emissive_changed(cvar_t* self);
static void d3_gui_shine_changed(cvar_t* self);
static float d3_gui_shine(void);
static const d3material_t* d3_material_for(const char* name_no_ext, imagetype_t type);
static void d3_zombie_visor_changed(cvar_t* self);
static cvar_t* cvar_pt_d3_zombie_visor; // d3_zombie_visor
static cvar_t* cvar_pt_d3_emissive;     // d3_emissive_factor
static cvar_t* cvar_pt_d3_glow_core;    // d3_glow_tint
static cvar_t* cvar_pt_d3_gui;          // d3_gui_emissive_factor
static cvar_t* cvar_pt_d3_gui_shine;    // d3_gui_shine
#define D3_EMISSIVE_DEFAULT "0.46"
// how far to a mirror a Doom 3 pane with an unmasked reflection map is
// (d3material_t.coat_even; reflect_refract.rgen pt_glass_coat scales it)
#define D3_GLASS_EVEN_COAT  0.35f
static void material_command(void);
static void material_completer(genctx_t* ctx, int argnum);
static void free_split_faces_pool(void);

static int compare_materials(const void* a, const void* b)
{
	const pbr_material_t* ma = a;
	const pbr_material_t* mb = b;

	int names = strcmp(ma->name, mb->name);
	if (names != 0)
		return names;

	int sources = strcmp(ma->source_matfile, mb->source_matfile);
	if (sources != 0)
		return sources;

	return (int)ma->source_line - (int)mb->source_line;
}

static void sort_and_deduplicate_materials(pbr_material_t* first, uint32_t* pCount)
{
	const uint32_t count = *pCount;
	
	if (count == 0)
		return;

	// sort the materials by name, then by source file, then by line number
	qsort(first, count, sizeof(pbr_material_t), compare_materials);

	// deduplicate the materials with the same name; latter entries override former ones
	uint32_t write_ptr = 0;
	
	for (uint32_t read_ptr = 0; read_ptr < count; read_ptr++) {
		// if there is a next entry and its name is the same, skip the current entry
		if ((read_ptr + 1 < count) && strcmp(first[read_ptr].name, first[read_ptr + 1].name) == 0)
			continue;

		// copy the input entry to the output entry if they are not the same
		if (read_ptr != write_ptr)
			memcpy(first + write_ptr, first + read_ptr, sizeof(pbr_material_t));

		++write_ptr;
	}

	if (write_ptr < count) {
		// if we've removed some entries, clear the garbage at the end
		memset(first + write_ptr, 0, sizeof(pbr_material_t) * (count - write_ptr));

		// return the new count
		*pCount = write_ptr;
	}
}

// Returns whether the current game is a custom game (not baseq2)
static qboolean is_game_custom(void)
{
	return fs_game->string[0] && strcmp(fs_game->string, BASEGAME) != 0;
}

void MAT_Init()
{
	cmdreg_t commands[2];
	commands[0].name = "mat";
	commands[0].function = (xcommand_t)&material_command;
	commands[0].completer = &material_completer;
	commands[1].name = NULL;
	Cmd_Register(commands);
	
	memset(r_materials, 0, sizeof(r_materials));
	memset(r_global_materials, 0, sizeof(r_global_materials));
	memset(r_map_materials, 0, sizeof(r_map_materials));
	num_global_materials = 0;
	num_map_materials = 0;
	// nothing is loaded now, so the next MAT_ChangeMap must load, not skip
	current_map_name[0] = 0;

	// initialize the hash table
	for (int i = 0; i < RMATERIALS_HASH; i++)
	{
		List_Init(r_materialsHash + i);
	}

	load_global_materials();

	IMG_D3RoughnessCvar()->changed = d3_roughness_changed;
	if (!cvar_pt_d3_emissive)
		cvar_pt_d3_emissive = Cvar_Get("pt_d3_emissive", D3_EMISSIVE_DEFAULT, CVAR_ARCHIVE);
	cvar_pt_d3_emissive->changed = d3_emissive_changed;
	// how bright the GUI screens are, times pt_d3_emissive (apply_d3_gui)
	if (!cvar_pt_d3_gui)
		cvar_pt_d3_gui = Cvar_Get("pt_d3_gui", "1", CVAR_ARCHIVE);
	cvar_pt_d3_gui->changed = d3_emissive_changed;
	// how much they shine, 0 = as Doom 3 drew them (d3_gui_shine)
	d3_gui_shine();
	cvar_pt_d3_gui_shine->changed = d3_gui_shine_changed;
	// how bright the Z-Secs' goggles glow (d3_zombie_visor); 0 as materials
	// load = as before 2026-12-02, the brightness live
	if (!cvar_pt_d3_zombie_visor)
		cvar_pt_d3_zombie_visor = Cvar_Get("pt_d3_zombie_visor", "0.00001", CVAR_ARCHIVE);
	cvar_pt_d3_zombie_visor->changed = d3_zombie_visor_changed;
}

/* pt_d3_roughness changed: every Doom 3 roughness map made again from it and
   put on the GPU now, no reload (images.c d3rough, IMG_RemakeD3Rough). */
static void d3_roughness_edited(image_t* image)
{
	IMG_PixelsEdited(image);
}

static void d3_roughness_changed(cvar_t* self)
{
	(void)self;
	int count = IMG_RemakeD3Rough(d3_roughness_edited);
	if (count)
	{
		vkpt_reset_accumulation();
		Com_Printf("pt_d3_roughness: %d Doom 3 roughness map%s made again\n", count, count == 1 ? "" : "s");
	}
}

// Parse every materials/*.mat into the global definition table. Split out of
// MAT_Init so that "mat reload" can re-read them without restarting the game.
static void load_global_materials(void)
{
	memset(r_global_materials, 0, sizeof(r_global_materials));
	num_global_materials = 0;
	vkpt_q3_stage_override_clear(Q3SS_SCOPE_GLOBAL);
	// and what was typed in the console: unsaved, it goes the way of the
	// attributes typed there (q3stages.h)
	vkpt_q3_stage_override_clear(Q3SS_SCOPE_CONSOLE);

	// find all *.mat files in the root
	int num_files;
	void** list = FS_ListFiles("materials", ".mat", 0, &num_files);
	
	for (int i = 0; i < num_files; i++) {
		char* file_name = list[i];
		char buffer[MAX_QPATH];
		Q_concat(buffer, sizeof(buffer), "materials/", file_name);
		
		int mat_slots_available = MAX_PBR_MATERIAL_DEFS - num_global_materials;
		if (mat_slots_available > 0) {
			uint32_t count = load_material_file(buffer, r_global_materials + num_global_materials,
				mat_slots_available);
			num_global_materials += count;
			
			Com_Printf("Loaded %d materials from %s\n", count, buffer);
		}
		else {
			Com_WPrintf("Coundn't load materials from %s: no free slots.\n", buffer);
		}
		
		Z_Free(file_name);
	}
	Z_Free(list);

	sort_and_deduplicate_materials(r_global_materials, &num_global_materials);
}

static void d3_image_handles_forget(void);

void MAT_Shutdown()
{
	Cmd_RemoveCommand("mat");
	// the Doom 3 screens' and the arcade sign's images go with this renderer
	d3_image_handles_forget();
	// the next renderer (GL, software) has no textures of ours to remake
	IMG_D3RoughnessCvar()->changed = NULL;
	if (cvar_pt_d3_emissive)
		cvar_pt_d3_emissive->changed = NULL;
	vkpt_q3_light_cache_clear();
	// MAT_Init clears every table that could point into it
	free_split_faces_pool();
}

static void MAT_SetIndex(pbr_material_t* mat)
{
	uint32_t mat_index = (uint32_t)(mat - r_materials);
	mat->flags = (mat->flags & ~MATERIAL_INDEX_MASK) | (mat_index & MATERIAL_INDEX_MASK);
	mat->next_frame = mat_index;
}

// Remix's default displaceIn, so a bare _height sidecar looks the way it
// does there.
#define MAT_DEFAULT_DISPLACE_IN 0.05f

// stained glass's defaults - material.h stained_glass
#define MAT_DEFAULT_STAINED_LIGHT_HEIGHT   0.5f
#define MAT_DEFAULT_STAINED_LIGHT_DISTANCE 1.0f
#define MAT_DEFAULT_STAINED_LIGHT_SIZE     2.0f
#define MAT_DEFAULT_STAINED_SCATTER        0.6f
#define MAT_DEFAULT_STAINED_SPREAD         25.0f

static void MAT_Reset(pbr_material_t * mat)
{
	memset(mat, 0, sizeof(pbr_material_t));
	mat->bump_scale = 1.0f;
	mat->displace_in = MAT_DEFAULT_DISPLACE_IN;
	mat->roughness_override = -1.0f;
	mat->metalness_factor = 1.f;
	mat->emissive_factor = 1.f;
	mat->light_factor = 1.f;
	mat->specular_factor = 1.f;
	mat->base_factor = 1.f;
	mat->tint[0] = mat->tint[1] = mat->tint[2] = 1.f;
	mat->uv_scale[0] = mat->uv_scale[1] = 1.f;
	mat->normal_uv_scale[0] = mat->normal_uv_scale[1] = 1.f;
	// the maps drawn at their own size (no nearest-neighbour upscale)
	mat->rough_scale = 1;
	mat->metal_scale = 1;
	mat->emissive_scale = 1;
	mat->light_styles = 1;
	mat->bsp_radiance = true;
	/* Treat absence of SURF_LIGHT flag as "fully emissive" by default.
	 * Typically works well with explicit emissive image. */
	mat->default_radiance = 1.f;
	mat->flags = MATERIAL_KIND_REGULAR;
	mat->num_frames = 1;
	mat->emissive_threshold = cvar_pt_surface_lights_threshold->integer;
	// negative means "not stated", so the class default in vertex_buffer.c wins
	mat->volumetric_scale = LIGHT_VOLUMETRIC_SCALE_UNSET;
	// negative means "not stated", so pt_dlss_guide_field decides
	mat->dlss_guide_field = -1;
	// negative means "not stated", so pt_bounce_albedo_power decides
	mat->albedo_strength = -1.f;
	// stained glass (off until stated): a lamp straight behind the middle of
	// the tile, one tile height back, 2 degrees across, antique glass
	mat->stained_light_height = MAT_DEFAULT_STAINED_LIGHT_HEIGHT;
	mat->stained_light_distance = MAT_DEFAULT_STAINED_LIGHT_DISTANCE;
	mat->stained_light_size = MAT_DEFAULT_STAINED_LIGHT_SIZE;
	mat->stained_scatter = MAT_DEFAULT_STAINED_SCATTER;
	mat->stained_spread = MAT_DEFAULT_STAINED_SPREAD;
}

//
// material kinds (translations between names & bit flags)
//

static struct MaterialKind {
	const char * name;
	uint32_t flag;
} materialKinds[] = {
	{"INVALID", MATERIAL_KIND_INVALID},
	{"REGULAR", MATERIAL_KIND_REGULAR},
	{"CHROME", MATERIAL_KIND_CHROME},
	{"GLASS", MATERIAL_KIND_GLASS},
	{"WATER", MATERIAL_KIND_WATER},
	{"LAVA", MATERIAL_KIND_LAVA},
	{"SKY", MATERIAL_KIND_SKY},
	{"SLIME", MATERIAL_KIND_SLIME},
	{"INVISIBLE", MATERIAL_KIND_INVISIBLE},
	{"SCREEN", MATERIAL_KIND_SCREEN},
	{"CAMERA", MATERIAL_KIND_CAMERA},
	// These three existed as kinds the renderer understands but had no name
	// here, so a .mat could not ask for them - and getMaterialKind used to
	// answer REGULAR for a name it did not know, so asking silently got you
	// a plain opaque surface with no diagnostic at all.
	{"TRANSPARENT", MATERIAL_KIND_TRANSPARENT},
	{"TRANSP_MODEL", MATERIAL_KIND_TRANSP_MODEL},
	{"CHROME_MODEL", MATERIAL_KIND_CHROME_MODEL},
};

static int nMaterialKinds = sizeof(materialKinds) / sizeof(struct MaterialKind);

// Returns MATERIAL_KIND_UNKNOWN_NAME for a name that is not in the table.
// It used to return MATERIAL_KIND_REGULAR, which is non-zero, so the caller's
// "unknown material kind" branch was unreachable and every misspelt or
// unregistered kind quietly became an ordinary opaque surface.
#define MATERIAL_KIND_UNKNOWN_NAME 0xffffffffu
static uint32_t getMaterialKind(const char * kindname)
{
	for (int i = 0; i < nMaterialKinds; ++i)
		if (Q_stricmp(kindname, materialKinds[i].name) == 0)
			return materialKinds[i].flag;
	return MATERIAL_KIND_UNKNOWN_NAME;
}

static const char * getMaterialKindName(uint32_t flag)
{
	for (int i = 0; i < nMaterialKinds; ++i)
		if ((flag & MATERIAL_KIND_MASK) == materialKinds[i].flag)
			return materialKinds[i].name;
	return NULL;
}

// ... with the kinds that are another one plus a switch of their own: BLOOD
// (material.h blood_liquid) is REGULAR in the flags
static const char* material_kind_name(const pbr_material_t* mat)
{
	if (mat->blood_liquid && MAT_IsKind(mat->flags, MATERIAL_KIND_REGULAR))
		return "BLOOD";
	return getMaterialKindName(mat->flags);
}

// (src) without its extension, cut to fit (size) - a texture path can be
// longer than a material name (MAX_IMAGE_PATH), and 'mat print' takes anything
static size_t truncate_extension(char const* src, char* dest, size_t size)
{
	size_t len = strlen(src);

	if (len > 4 && src[len - 4] == '.')
		len -= 4;

	Q_strlcpy(dest, src, min(len + 1, size));

	return len;
}

// while MAT_ForEffectQuad makes a particle system's entry: from the top, past
// the slots a surface can name (MATERIAL_INDEX_MASK) - an effect's is read on
// the CPU, never by index - so a map's own materials keep those
static bool allocate_high;

static pbr_material_t* allocate_material(void)
{
	if (allocate_high)
	{
		for (uint32_t i = MAX_PBR_MATERIALS - 1; i > MATERIAL_INDEX_MASK; i--)
			if (!r_materials[i].registration_sequence)
				return r_materials + i;
	}

	for (uint32_t i = 0; i < MAX_PBR_MATERIALS; i++)
	{
		pbr_material_t* mat = r_materials + i;
		if (!mat->registration_sequence)
			return mat;
	}

	Com_Error(ERR_FATAL, "Couldn't allocate a new material: insufficient r_materials slots.\n"
		"Increase MAX_PBR_MATERIALS and rebuild the engine.\n");
	return NULL;
}

static pbr_material_t* find_material(const char* name, uint32_t hash, pbr_material_t* first, uint32_t count)
{
	pbr_material_t* mat;
	
	LIST_FOR_EACH(pbr_material_t, mat, &r_materialsHash[hash], entry)
	{
		if (!mat->registration_sequence)
			continue;

		if (!strcmp(name, mat->name))
			return mat;
	}

	return NULL;
}

static pbr_material_t* find_material_sorted(const char* name, pbr_material_t* first, uint32_t count);
static void register_instances_of_new_base(pbr_material_t* base);

/* A QUAKE 1 MODEL'S SKIN is named for its episode - id1/rogue/progs/
   ogre_mdl_00_00 - because Dissolution of Eternity's ogre has pixels of its
   own (model_q1.c). id1/materials/quake1.mat names it once, as progs/
   ogre_mdl_00_00, for every episode. So a name with no entry of its own
   takes the bare one's: the entry applies everywhere, the pixels stay each
   episode's. An entry made for one episode, under its full name, still
   wins. (name) is lower case, as every material name is. */
static const char* q1_episode_key(const char* name)
{
	if (strncmp(name, "id1/", 4))
		return NULL;
	const char* slash = strchr(name + 4, '/');
	return (slash && slash[1]) ? slash + 1 : NULL;
}

static pbr_material_t* find_global_definition(const char* name)
{
	pbr_material_t* matdef = find_material_sorted(name, r_global_materials, num_global_materials);
	const char* key;
	if (!matdef && (key = q1_episode_key(name)) != NULL)
		matdef = find_material_sorted(key, r_global_materials, num_global_materials);
	return matdef;
}

// the name of (name)'s entry in its .mat file, as find_global_definition
// found it
static const char* definition_entry_name(const char* name)
{
	const char* key;
	if (!find_material_sorted(name, r_global_materials, num_global_materials)
		&& (key = q1_episode_key(name)) != NULL
		&& find_material_sorted(key, r_global_materials, num_global_materials))
		return key;
	return name;
}

static pbr_material_t* find_material_sorted(const char* name, pbr_material_t* first, uint32_t count)
{
	// binary search in a sorted table: global and per-map material dictionaries
	int left = 0, right = (int)count - 1;

	while (left <= right)
	{
		int middle = (left + right) / 2;
		pbr_material_t* mat = first + middle;

		int cmp = strcmp(name, mat->name);

		if (cmp < 0)
			right = middle - 1;
		else if (cmp > 0)
			left = middle + 1;
		else
			return mat;
	}

	return NULL;
}

/* Where a MATERIAL INSTANCE's suffix starts - the '#' of the "#%08x" that
   MAT_InstanceName appends - or NULL if (name) is not an instance.

   Only a '#' followed by exactly eight hex digits at the very end counts. Any
   '#' used to: the rerelease's own textures/tomf/#lava_tf1 then read as an
   instance, and its name was cut down to "textures/tomf/". */
static const char* instance_separator(const char* name)
{
	size_t len = strlen(name);

	if (len < 9 || name[len - 9] != '#')
		return NULL;

	for (size_t i = len - 8; i < len; i++)
	{
		char c = Q_tolower(name[i]);
		if (!Q_isdigit(c) && (c < 'a' || c > 'f'))
			return NULL;
	}

	return name + len - 9;
}

// the live material (name) is an instance OF, or NULL if it is not an instance
// or that material is not registered
static pbr_material_t* find_instance_base(const char* name)
{
	const char* sep = instance_separator(name);

	if (!sep)
		return NULL;

	char base_name[MAT_NAME_MAX];
	Q_strlcpy(base_name, name, min(sizeof(base_name), (size_t)(sep - name) + 1));

	return find_material(base_name, Com_HashString(base_name, RMATERIALS_HASH), r_materials, MAX_PBR_MATERIALS);
}

enum AttributeIndex
{
	MAT_BUMP_SCALE,
	MAT_ROUGHNESS_OVERRIDE,
	MAT_METALNESS_FACTOR,
	MAT_EMISSIVE_FACTOR,
	MAT_KIND,
	MAT_IS_LIGHT,
	MAT_BASE_FACTOR,
	MAT_TEXTURE_BASE,
	MAT_TEXTURE_NORMALS,
	MAT_TEXTURE_EMISSIVE,
	MAT_LIGHT_STYLES,
	MAT_BSP_RADIANCE,
	MAT_DEFAULT_RADIANCE,
	MAT_TEXTURE_MASK,
	MAT_SYNTH_EMISSIVE,
	MAT_EMISSIVE_THRESHOLD,
	MAT_SPECULAR_FACTOR,
	MAT_TEXTURE_ROUGHNESS,
	MAT_TEXTURE_METALLIC,
	MAT_VOLUMETRIC_SCALE,
	MAT_CURVED_WATER,
	MAT_DLSS_GUIDE_FIELD,
	MAT_TEXTURE_HEIGHT,
	MAT_DISPLACE_IN,
	MAT_DISPLACE_OUT,
	MAT_ALBEDO_STRENGTH,
	MAT_DOUBLE_SIDED,
	MAT_DISPLACE_CLAMP,
	MAT_ALPHA_GLASS,
	MAT_CAUSTIC,
	MAT_LIGHT_FACTOR,
	MAT_CAUSTIC_RIPPLE,
	MAT_STAINED_GLASS,
	MAT_STAINED_LIGHT_HEIGHT,
	MAT_STAINED_LIGHT_DISTANCE,
	MAT_STAINED_LIGHT_SUN,
	MAT_STAINED_LIGHT_SIZE,
	MAT_STAINED_SCATTER,
	MAT_STAINED_SPREAD,
	MAT_TEXTURE_STAINED_MASK,
	MAT_ROUGH_SCALE,
	MAT_METAL_SCALE,
	MAT_EMISSIVE_SCALE,
	MAT_TINT,
	MAT_SPLIT_FACES,
	MAT_UV_SCALE,
	MAT_NORMAL_UV_SCALE,
};
enum AttributeType { ATTR_BOOL, ATTR_FLOAT, ATTR_STRING, ATTR_INT };

static struct MaterialAttribute {
	enum AttributeIndex index;
	const char* name;
	enum AttributeType type;
} c_Attributes[] = {
	{MAT_BUMP_SCALE, "bump_scale", ATTR_FLOAT},
	{MAT_ROUGHNESS_OVERRIDE, "roughness_override", ATTR_FLOAT},
	{MAT_METALNESS_FACTOR, "metalness_factor", ATTR_FLOAT},
	{MAT_EMISSIVE_FACTOR, "emissive_factor", ATTR_FLOAT},
	{MAT_KIND, "kind", ATTR_STRING},
	{MAT_IS_LIGHT, "is_light", ATTR_BOOL},
	{MAT_BASE_FACTOR, "base_factor", ATTR_FLOAT},
	{MAT_TEXTURE_BASE, "texture_base", ATTR_STRING},
	{MAT_TEXTURE_NORMALS, "texture_normals", ATTR_STRING},
	{MAT_TEXTURE_EMISSIVE, "texture_emissive", ATTR_STRING},
	{MAT_LIGHT_STYLES, "light_styles", ATTR_INT},
	{MAT_BSP_RADIANCE, "bsp_radiance", ATTR_BOOL},
	{MAT_DEFAULT_RADIANCE, "default_radiance", ATTR_FLOAT},
	{MAT_TEXTURE_MASK, "texture_mask", ATTR_STRING},
	{MAT_SYNTH_EMISSIVE, "synth_emissive", ATTR_BOOL},
	{MAT_EMISSIVE_THRESHOLD, "emissive_threshold", ATTR_INT},
	{MAT_SPECULAR_FACTOR, "specular_factor", ATTR_FLOAT},
	{MAT_TEXTURE_ROUGHNESS, "texture_roughness", ATTR_STRING},
	{MAT_TEXTURE_METALLIC, "texture_metallic", ATTR_STRING},
	{MAT_VOLUMETRIC_SCALE, "volumetric_scale", ATTR_FLOAT},
	{MAT_CURVED_WATER, "curved_water", ATTR_BOOL},
	{MAT_DLSS_GUIDE_FIELD, "dlss_guide_field", ATTR_INT},
	{MAT_TEXTURE_HEIGHT, "texture_height", ATTR_STRING},
	{MAT_DISPLACE_IN, "displace_in", ATTR_FLOAT},
	{MAT_DISPLACE_OUT, "displace_out", ATTR_FLOAT},
	{MAT_ALBEDO_STRENGTH, "albedo_strength", ATTR_FLOAT},
	{MAT_DOUBLE_SIDED, "double_sided", ATTR_BOOL},
	{MAT_DISPLACE_CLAMP, "displace_clamp", ATTR_BOOL},
	{MAT_ALPHA_GLASS, "alpha_glass", ATTR_BOOL},
	{MAT_CAUSTIC, "caustic", ATTR_FLOAT},
	// the light the surface casts, times this; how it looks is untouched (Matt,
	// 2026-11-16: q3dm0's purple band - "I want it to cast light but I want the
	// texture to look the same"). Live: copy_light reads it every frame.
	{MAT_LIGHT_FACTOR, "light_factor", ATTR_FLOAT},
	{MAT_CAUSTIC_RIPPLE, "caustic_ripple", ATTR_FLOAT},
	// thick coloured glass with a made-up light behind it - material.h
	// stained_glass, shader stained_glass.h (Matt, 2026-11-21)
	{MAT_STAINED_GLASS, "stained_glass", ATTR_BOOL},
	{MAT_STAINED_LIGHT_HEIGHT, "stained_light_height", ATTR_FLOAT},
	{MAT_STAINED_LIGHT_DISTANCE, "stained_light_distance", ATTR_FLOAT},
	{MAT_STAINED_LIGHT_SUN, "stained_light_sun", ATTR_BOOL},
	{MAT_STAINED_LIGHT_SIZE, "stained_light_size", ATTR_FLOAT},
	{MAT_STAINED_SCATTER, "stained_scatter", ATTR_FLOAT},
	{MAT_STAINED_SPREAD, "stained_spread", ATTR_FLOAT},
	// which texels of the stained glass are glass (white) and which are an
	// ordinary surface (black) - material.h image_stained_mask (Matt, 2026-11-22)
	{MAT_TEXTURE_STAINED_MASK, "texture_stained_mask", ATTR_STRING},
	// the roughness / metallic / emissive map drawn 1..4 times its size,
	// nearest-neighbour: crisp texels up close - material.h rough_scale
	// (Matt, 2026-11-25). Live: the map is made again on the GPU next frame.
	{MAT_ROUGH_SCALE, "rough_scale", ATTR_INT},
	{MAT_METAL_SCALE, "metal_scale", ATTR_INT},
	{MAT_EMISSIVE_SCALE, "emissive_scale", ATTR_INT},
	// a Doom 3 effect's colour times this, "r,g,b" (one token: a .mat line is
	// a key and one value) or one grey number - its picture as drawn and the
	// light it casts (Matt, 2026-11-30, mc_underground's pipe fire: "I am
	// unable to edit it the material editor so it looks wrong"; transparency.c
	// EFFECT MATERIALS). Live.
	{MAT_TINT, "tint", ATTR_STRING},
	// "<model file>:<triangles>" - those triangles of a Doom 3 model file drawn
	// with this material, an instance of the one they wear, not with that one
	// (SPLIT FACES; 'mat split_face_emissive' writes it - Matt, 2026-12-01, a
	// desk lamp's underside that shares its texels with the top). One token:
	// "doom3/models/mapobjects/lamps/desklamp.lwo:0-1,5". Live: the models
	// named are made again (vkpt_d3_models_resplit).
	{MAT_SPLIT_FACES, "split_faces", ATTR_STRING},
	// "x,y" (one token) or one number for both: every map of the surface drawn
	// with its texture coordinates times this - 2 shows the picture twice as
	// often along that axis, 0.5 stretches it to twice the size. normal_uv_scale
	// the normal map's on top of that (material.h uv_scale; Matt, 2026-12-11).
	// Live: the material table is made every frame.
	{MAT_UV_SCALE, "uv_scale", ATTR_STRING},
	{MAT_NORMAL_UV_SCALE, "normal_uv_scale", ATTR_STRING},
};

static int c_NumAttributes = sizeof(c_Attributes) / sizeof(struct MaterialAttribute);

// pbr_material_t::specified_fields is one bit per entry of c_Attributes, so the
// table has to stay inside a uint64_t (widened from 32 bits for the stained
// glass attributes, 2026-11-21 - every bit test is `1ull << attr`).
static_assert(sizeof(c_Attributes) / sizeof(struct MaterialAttribute) <= 64,
	"too many material attributes for pbr_material_t::specified_fields");

// true if this material's definition stated (attr) itself, rather than leaving
// it at the default for something else to fill in
#define MAT_SPECIFIED(mat, attr) (((mat)->specified_fields & (1ull << (attr))) != 0)

/* A TEXTURE SLOT CLEARED ON PURPOSE. "texture_roughness 0", "texture_roughness"
   with nothing after it, "texture_roughness \"\"" in a .mat file (which has no
   quoting, so the two quote marks arrive as they are), or 'mat texture_roughness
   ""' in the console: no map, and nothing may fill the slot in later - not the
   <name>_rough sidecar, not a player skin's own map, not a Quake III shader's
   solid stand-in. Only "0" used to count, so an empty value was skipped as a
   line with no value (the file) or looked up as a texture called "" (the
   console), and the map that was there stayed or came back (Matt, 2026-11-17). */
static bool MAT_TextureValueClears(const char* value)
{
	return !value[0] || !strcmp(value, "0") || !strcmp(value, "\"\"");
}

// a texture_* attribute: its value is an image path, or a clear
static bool is_texture_attribute(enum AttributeIndex index)
{
	switch (index)
	{
	case MAT_TEXTURE_BASE: case MAT_TEXTURE_NORMALS: case MAT_TEXTURE_EMISSIVE: case MAT_TEXTURE_MASK:
	case MAT_TEXTURE_ROUGHNESS: case MAT_TEXTURE_METALLIC: case MAT_TEXTURE_HEIGHT:
	case MAT_TEXTURE_STAINED_MASK:
		return true;
	default:
		return false;
	}
}

// the slot (attr) that (mat) states has no texture at all: see MAT_TextureValueClears
#define MAT_CLEARED(mat, attr, filename) (MAT_SPECIFIED(mat, attr) && !(mat)->filename[0])

/* THE SOLID STAND-INS, BY NAME. A Quake III mirror or chrome with no maps of
   its own gets one-colour images made for it (apply_q3_shader, q3_solid_slot):
   "<its image>*<tag>.wal", which `mat print` shows like any other path. There
   is no such file. Typed into another entry, the '*' was taken for the
   material's own name - 'mat texture_metallic ...chrome_metal*M1.wal' on
   base_trim/pewter looked for "chrome_metalpewterM1.wal" - and nothing loaded
   (Matt, 2026-11-19). A texture value ending in one of these tags now keeps
   its '*' and is that solid colour (load_solid_by_name). */
static const struct {
	const char* tag;
	byte        r, g, b;
} c_SolidTags[] = {
	{ "W",   255, 255, 255 },  // a mirror's base
	{ "C",   230, 230, 230 },  // chrome's base
	{ "R0",  0,   0,   0   },  // a mirror's roughness
	{ "R20", 20,  20,  20  },  // chrome's roughness
	{ "M1",  255, 255, 255 },  // the metallic of both
	{ "K",   0,   0,   0   },  // a dark cut-out's base (q3shader.c dark_cutout)
};

// the c_SolidTags entry (name) ends in as "*<tag>.wal", or -1
static int solid_tag_index(const char* name)
{
	const char* star = strrchr(name, '*');
	if (!star)
		return -1;
	for (int i = 0; i < (int)q_countof(c_SolidTags); i++)
	{
		size_t len = strlen(c_SolidTags[i].tag);
		if (!Q_strncasecmp(star + 1, c_SolidTags[i].tag, len) && !Q_stricmp(star + 1 + len, ".wal"))
			return i;
	}
	return -1;
}

// (name) is a solid stand-in's: the one already made, or a new one in (mat)'s
// base picture's place. R_NOTEXTURE if (name) is no such name, or there is
// nothing to make one from yet.
static image_t* load_solid_by_name(const char* name, const pbr_material_t* mat, imagetype_t type)
{
	int tag = solid_tag_index(name);
	if (tag < 0)
		return R_NOTEXTURE;
	image_t* solid = vkpt_solid_texture_named(mat->image_base, type, name,
		c_SolidTags[tag].r, c_SolidTags[tag].g, c_SolidTags[tag].b);
	return solid ? solid : R_NOTEXTURE;
}

static void set_material_texture(pbr_material_t* mat, const char* svalue, char mat_texture_path[MAX_IMAGE_PATH],
	image_t** mat_image, imageflags_t flags, bool from_console)
{
	if (MAT_TextureValueClears(svalue)) {
		mat_texture_path[0] = 0;
		*mat_image = NULL;
	}
	else if (from_console) {
		// the file typed, not an image already loaded from its .jpg/.png twin
		// (or another material's solid stand-in, which is no file: c_SolidTags)
		image_t* image = solid_tag_index(svalue) >= 0 ? load_solid_by_name(svalue, mat, mat->image_type)
			: IMG_FindFile(svalue, mat->image_type, flags | (mat->image_flags & IF_SRC_MASK));
		if (image != R_NOTEXTURE) {
			Q_strlcpy(mat_texture_path, svalue, MAX_IMAGE_PATH);
			*mat_image = image;
		}
		else
			Com_WPrintf("Cannot load texture '%s'\n", svalue);
	}
	else {
		Q_strlcpy(mat_texture_path, svalue, MAX_IMAGE_PATH);
	}
}

/* SPLIT FACES' VALUE (split_faces; models.c SPLIT FACES): "<model file>:<triangle
   numbers>", the numbers in ranges - "doom3/models/mapobjects/lamps/
   desklamp.lwo:0-1,5". (model) gets the file, (*tris) the numbers sorted, each
   once (Z_Malloc'd; NULL for none); how many, or -1 when the value does not
   read. Either output may be NULL. A .mat line is at most 1023 characters
   (load_material_file), so the value is held under that. */
#define SPLIT_FACES_MAX_LEN   900
#define SPLIT_FACES_MAX_TRIS  65536

static int int_compare(const void* a, const void* b)
{
	const int x = *(const int*)a, y = *(const int*)b;
	return (x > y) - (x < y);
}

static int parse_split_faces(const char* value, char* model, size_t model_size, int** tris)
{
	if (tris)
		*tris = NULL;
	const char* colon = strrchr(value, ':');
	if (!colon || colon == value || !colon[1] || strlen(value) > SPLIT_FACES_MAX_LEN)
		return -1;
	if (model)
	{
		if ((size_t)(colon - value) >= model_size)
			return -1;
		Q_strlcpy(model, value, (size_t)(colon - value) + 1);
	}

	int count = 0, cap = 0;
	int* out = NULL;
	for (const char* p = colon + 1; *p; )
	{
		char* end;
		const long a = strtol(p, &end, 10);
		if (end == p || a < 0)
			goto bad;
		long b = a;
		p = end;
		if (*p == '-')
		{
			b = strtol(p + 1, &end, 10);
			if (end == p + 1 || b < a)
				goto bad;
			p = end;
		}
		if (b - a >= SPLIT_FACES_MAX_TRIS || count + (b - a + 1) > SPLIT_FACES_MAX_TRIS)
			goto bad;
		for (long t = a; t <= b; t++)
		{
			if (tris)
			{
				if (count == cap)
				{
					cap = max(16, cap * 2);
					out = Z_Realloc(out, sizeof(int) * cap);
				}
				out[count] = (int)t;
			}
			count++;
		}
		if (*p == ',')
			p++;
		else if (*p)
			goto bad;
	}

	if (tris && count)
	{
		qsort(out, count, sizeof(int), int_compare);
		int n = 1;
		for (int i = 1; i < count; i++)
			if (out[i] != out[n - 1])
				out[n++] = out[i];
		count = n;
		*tris = out;
	}
	else
		Z_Free(out);
	return count;

bad:
	Z_Free(out);
	return -1;
}

// (tris), sorted, the way split_faces states them: "0-1,5"
static void format_split_tris(const int* tris, int count, char* out, size_t size)
{
	out[0] = 0;
	for (int i = 0; i < count; )
	{
		int j = i;
		while (j + 1 < count && tris[j + 1] == tris[j] + 1)
			j++;
		char piece[32];
		if (j > i)
			Q_snprintf(piece, sizeof(piece), "%s%d-%d", i ? "," : "", tris[i], tris[j]);
		else
			Q_snprintf(piece, sizeof(piece), "%s%d", i ? "," : "", tris[i]);
		Q_strlcat(out, piece, size);
		i = j + 1;
	}
}

/* The split_faces strings, each kept once and never freed while the renderer
   is up: a definition's is memcpy'd into its live material (MAT_Find), and
   either copy may be the one left. MAT_Shutdown lets them go. */
static char** split_faces_pool;
static int split_faces_pool_count, split_faces_pool_cap;

static const char* intern_split_faces(const char* value)
{
	for (int i = 0; i < split_faces_pool_count; i++)
		if (!strcmp(split_faces_pool[i], value))
			return split_faces_pool[i];
	if (split_faces_pool_count == split_faces_pool_cap)
	{
		split_faces_pool_cap = max(16, split_faces_pool_cap * 2);
		split_faces_pool = Z_Realloc(split_faces_pool, sizeof(char*) * split_faces_pool_cap);
	}
	return split_faces_pool[split_faces_pool_count++] = Z_CopyString(value);
}

static void free_split_faces_pool(void)
{
	for (int i = 0; i < split_faces_pool_count; i++)
		Z_Free(split_faces_pool[i]);
	Z_Free(split_faces_pool);
	split_faces_pool = NULL;
	split_faces_pool_count = split_faces_pool_cap = 0;
}

static int set_material_attribute(pbr_material_t* mat, const char* attribute, const char* value,
	const char* sourceFile, uint32_t lineno, unsigned int* reload_flags)
{
	assert(mat);

	// valid attribute-value pairs

	if (attribute == NULL || value == NULL)
		return Q_ERR_FAILURE;

	struct MaterialAttribute const* t = NULL;
	for (int i = 0; i < c_NumAttributes; ++i)
	{
		if (strcmp(attribute, c_Attributes[i].name) == 0)
			t = &c_Attributes[i];
	}
	
	if (!t)
	{
		if (sourceFile)
			Com_EPrintf("%s:%d: unknown material attribute '%s'\n", sourceFile, lineno, attribute);
		else
			Com_EPrintf("Unknown material attribute '%s'\n", attribute);
		return Q_ERR_FAILURE;
	}

	// a list, longer than a texture path may be: read here, kept interned
	if (t->index == MAT_SPLIT_FACES)
	{
		const char* interned = NULL;
		if (!MAT_TextureValueClears(value))
		{
			if (parse_split_faces(value, NULL, 0, NULL) < 0)
			{
				if (sourceFile)
					Com_EPrintf("%s:%d: split_faces %s: expected <model file>:<triangles>, as "
						"doom3/models/mapobjects/lamps/desklamp.lwo:0-1,5\n", sourceFile, lineno, value);
				else
					Com_EPrintf("split_faces %s: expected <model file>:<triangles>, as "
						"doom3/models/mapobjects/lamps/desklamp.lwo:0-1,5\n", value);
				return Q_ERR(EINVAL);
			}
			if (!instance_separator(mat->name))
			{
				if (sourceFile)
					Com_WPrintf("%s:%d: split_faces on %s does nothing: it goes on an instance "
						"(<material>#<8 hex>) - 'mat split_face_emissive' makes one\n", sourceFile, lineno, mat->name);
				else
					Com_WPrintf("split_faces on %s does nothing: it goes on an instance (<material>#<8 hex>) - "
						"'mat split_face_emissive' makes one\n", mat->name);
			}
			interned = intern_split_faces(value);
		}
		mat->split_faces = interned;
		mat->specified_fields |= 1ull << t->index;
		return Q_ERR_SUCCESS;
	}

	char svalue[MAX_IMAGE_PATH];

	float fvalue = 0.f; bool bvalue = false;
	int ivalue = 0;
	switch (t->type)
	{
	case ATTR_BOOL:   bvalue = atoi(value) == 0 ? false : true; break;
	case ATTR_FLOAT:  fvalue = (float)atof(value); break;
	case ATTR_STRING: {
		char* asterisk = strchr(value, '*');

		// another material's solid stand-in, named as `mat print` shows it:
		// its '*' is part of the name, not this material's (see c_SolidTags)
		if (asterisk && is_texture_attribute(t->index) && solid_tag_index(value) >= 0)
			asterisk = NULL;

		/* A path that does not fit used to be cut short here and fail later as
		   "Invalid quake path" on a name that was never in the file - "..._light."
		   for "..._light.png". Say so, and keep what the material had. Texture
		   paths may be MAX_IMAGE_PATH (127 characters) now, not the engine's
		   MAX_QPATH (63) - materialDev/ names ran past that. */
		size_t needed = strlen(value);
		if (asterisk) {
			const char* slash = strrchr(mat->name, '/');
			needed += strlen(slash ? slash + 1 : mat->name) - 1;
		}
		if (needed >= sizeof(svalue)) {
			if (sourceFile)
				Com_EPrintf("%s:%d: %s %s: the path is %u characters, and can be %d at most - shorten the file name\n",
					sourceFile, lineno, attribute, value, (unsigned)needed, MAX_IMAGE_PATH - 1);
			else
				Com_EPrintf("%s %s: the path is %u characters, and can be %d at most - shorten the file name\n",
					attribute, value, (unsigned)needed, MAX_IMAGE_PATH - 1);
			return Q_ERR(ENAMETOOLONG);
		}

		if (asterisk) {
			// get the base name of the material, i.e. without the path
			// material names have no extensions, so no need to remove that
			char* slash = strrchr(mat->name, '/');
			char* mat_base = slash ? slash + 1 : mat->name;

			// concatenate: the value before the asterisk, material base name, the rest of the value
			Q_strlcpy(svalue, value, min(asterisk - value + 1, sizeof(svalue)));
			Q_strlcat(svalue, mat_base, sizeof(svalue));
			Q_strlcat(svalue, asterisk + 1, sizeof(svalue));
		}
		else
			Q_strlcpy(svalue, value, sizeof(svalue));
		break;
	case ATTR_INT:
		ivalue = atoi(value);
		break;
	}
	default:
		assert(!"unknown PBR MAT attribute attribute type");
	}

	// set material

	switch (t->index)
	{
	case MAT_BUMP_SCALE: mat->bump_scale = fvalue; break;
	case MAT_DISPLACE_IN: mat->displace_in = fvalue; break;
	case MAT_DISPLACE_OUT: mat->displace_out = fvalue; break;
	case MAT_DISPLACE_CLAMP: mat->displace_clamp = bvalue; break;
	// glass only where the base texture is see-through - see material.h
	case MAT_ALPHA_GLASS: mat->alpha_glass = bvalue; break;
	// light inside this glass bent by the mesh normals - see material.h
	case MAT_CAUSTIC: mat->glass_caustic = max(0.f, min(fvalue, 15.f)); break;
	// that light thrown in moving water ripples - see material.h
	case MAT_CAUSTIC_RIPPLE: mat->caustic_ripple = max(0.f, min(fvalue, 4.f)); break;
	// stained glass - see material.h. The switch decides which faces become
	// window lights (bsp_mesh.c), so changing it reloads the map; the tuning
	// is read live (the material table and copy_light, every frame).
	case MAT_STAINED_GLASS:
		mat->stained_glass = bvalue;
		if (reload_flags) *reload_flags |= RELOAD_MAP;
		break;
	case MAT_STAINED_LIGHT_HEIGHT: mat->stained_light_height = fvalue; break;
	case MAT_STAINED_LIGHT_DISTANCE: mat->stained_light_distance = max(0.01f, min(fvalue, 1000.f)); break;
	case MAT_STAINED_LIGHT_SUN: mat->stained_light_sun = bvalue; break;
	case MAT_STAINED_LIGHT_SIZE: mat->stained_light_size = max(0.05f, min(fvalue, 60.f)); break;
	case MAT_STAINED_SCATTER: mat->stained_scatter = max(0.f, min(fvalue, 1.f)); break;
	case MAT_STAINED_SPREAD: mat->stained_spread = max(1.f, min(fvalue, 90.f)); break;
	case MAT_VOLUMETRIC_SCALE: mat->volumetric_scale = fvalue; break;
	case MAT_ROUGHNESS_OVERRIDE: mat->roughness_override = fvalue; break;
	case MAT_METALNESS_FACTOR: mat->metalness_factor = fvalue; break;
	case MAT_EMISSIVE_FACTOR: mat->emissive_factor = fvalue; break;
	case MAT_LIGHT_FACTOR: mat->light_factor = fvalue; break;
	// the map drawn 1..4 times its size, nearest-neighbour (MAT_SyncUploadScales
	// makes it again on the GPU before the next frame; no reload)
	case MAT_ROUGH_SCALE:
	case MAT_METAL_SCALE:
	case MAT_EMISSIVE_SCALE: {
		const int scale = max(1, min(ivalue, VKPT_UPLOAD_SCALE_MAX));
		if (scale != ivalue)
		{
			if (sourceFile)
				Com_WPrintf("%s:%d: %s is 1 to %d, got %d - %d used\n", sourceFile, lineno, attribute,
					VKPT_UPLOAD_SCALE_MAX, ivalue, scale);
			else
				Com_WPrintf("%s is 1 to %d, got %d - %d used\n", attribute, VKPT_UPLOAD_SCALE_MAX, ivalue, scale);
		}
		if (t->index == MAT_ROUGH_SCALE) mat->rough_scale = scale;
		else if (t->index == MAT_METAL_SCALE) mat->metal_scale = scale;
		else mat->emissive_scale = scale;
	} break;
	case MAT_TINT: {
		// "r,g,b" (spaces or commas), or one grey number
		float c[3] = { 1.f, 1.f, 1.f };
		const int n = sscanf(svalue, "%f%*[ ,]%f%*[ ,]%f", &c[0], &c[1], &c[2]);
		if (n == 1)
			c[1] = c[2] = c[0];
		else if (n != 3)
		{
			if (sourceFile)
				Com_EPrintf("%s:%d: tint %s: expected r,g,b or one number\n", sourceFile, lineno, svalue);
			else
				Com_EPrintf("tint %s: expected r,g,b (as 1,0.6,0.25) or one number\n", svalue);
			return Q_ERR(EINVAL);
		}
		for (int k = 0; k < 3; k++)
			mat->tint[k] = max(0.f, min(c[k], 100.f));
	} break;
	case MAT_UV_SCALE:
	case MAT_NORMAL_UV_SCALE: {
		// "x,y" (spaces or commas), or one number for both. Positive only: a
		// mirrored axis would turn the normal map's slopes the wrong way along it
		// (the tangent frame comes from the face, not from these).
		float s[2] = { 1.f, 1.f };
		const int n = sscanf(svalue, "%f%*[ ,]%f", &s[0], &s[1]);
		if (n == 1)
			s[1] = s[0];
		if (n < 1 || s[0] <= 0.f || s[1] <= 0.f)
		{
			if (sourceFile)
				Com_EPrintf("%s:%d: %s %s: expected x,y or one number, above 0\n", sourceFile, lineno, t->name, svalue);
			else
				Com_EPrintf("%s %s: expected x,y (as 1,4) or one number, above 0\n", t->name, svalue);
			return Q_ERR(EINVAL);
		}
		float* out = (t->index == MAT_UV_SCALE) ? mat->uv_scale : mat->normal_uv_scale;
		for (int k = 0; k < 2; k++)
			out[k] = max(1.f / 256.f, min(s[k], 256.f));
	} break;
	case MAT_KIND: {
		// "kind ALPHA_GLASS": shorthand for kind GLASS + alpha_glass 1. There is
		// no kind of its own to give it - the 4-bit kind field is full - so it is
		// glass with a per-pixel test, and prints and saves as the two lines.
		// "kind GLASSCAUSTIC" likewise: GLASS + caustic 1, unless an earlier
		// line of the same entry already gave its own caustic strength.
		// "kind STAINEDGLASS": REGULAR + stained_glass 1 + is_light 1 - an
		// opaque surface that glows with the light behind it (material.h). A
		// kind other than REGULAR named after it turns stained_glass off again.
		const bool alpha_glass_kind = !Q_stricmp(svalue, "ALPHA_GLASS");
		// either word order: Matt typed "kind CAUSTIC_GLASS" (2026-12-01)
		const bool caustic_kind = !Q_stricmp(svalue, "GLASSCAUSTIC") || !Q_stricmp(svalue, "GLASS_CAUSTIC")
			|| !Q_stricmp(svalue, "CAUSTICGLASS") || !Q_stricmp(svalue, "CAUSTIC_GLASS");
		const bool stained_kind = !Q_stricmp(svalue, "STAINEDGLASS") || !Q_stricmp(svalue, "STAINED_GLASS");
		// "kind BLOOD": REGULAR + blood_liquid, a pool of thick red liquid
		// (material.h). Any other kind turns it off again.
		const bool blood_kind = !Q_stricmp(svalue, "BLOOD");
		uint32_t kind = (alpha_glass_kind || caustic_kind) ? MATERIAL_KIND_GLASS
			: (stained_kind || blood_kind) ? MATERIAL_KIND_REGULAR : getMaterialKind(svalue);
		if (alpha_glass_kind)
		{
			mat->alpha_glass = true;
			mat->specified_fields |= 1ull << MAT_ALPHA_GLASS;
		}
		if (kind != MATERIAL_KIND_UNKNOWN_NAME && (stained_kind || blood_kind || kind != MATERIAL_KIND_REGULAR)
			&& stained_kind != mat->stained_glass)
		{
			mat->stained_glass = stained_kind;
			mat->specified_fields |= 1ull << MAT_STAINED_GLASS;
		}
		if (stained_kind)
		{
			mat->flags |= MATERIAL_FLAG_LIGHT;
			mat->specified_fields |= 1ull << MAT_IS_LIGHT;
		}
		if (caustic_kind && !MAT_SPECIFIED(mat, MAT_CAUSTIC))
		{
			mat->glass_caustic = 1.f;
			mat->specified_fields |= 1ull << MAT_CAUSTIC;
		}
		if (kind != MATERIAL_KIND_UNKNOWN_NAME)
		{
			mat->flags = MAT_SetKind(mat->flags, kind);
			mat->blood_liquid = blood_kind;
		}
		else
		{
			if (sourceFile)
				Com_EPrintf("%s:%d: unknown material kind '%s'\n", sourceFile, lineno, svalue);
			else
				Com_EPrintf("Unknown material kind '%s'\n", svalue);
			return Q_ERR_FAILURE;
		}
		if (reload_flags) *reload_flags |= RELOAD_MAP;
	} break;
	case MAT_IS_LIGHT:
		mat->flags = bvalue == true ? mat->flags | MATERIAL_FLAG_LIGHT : mat->flags & ~(MATERIAL_FLAG_LIGHT);
		if (reload_flags) *reload_flags |= RELOAD_MAP;
		break;
	// Says this WATER/SLIME surface is a closed shape rather than a flat brush
	// face, so ALL of it takes the force-field (GLASS) path rather than only
	// the part whose normals face sideways - which is both uniform and the
	// only way a water surface shows its own texture.
	// See MATERIAL_FLAG_CURVED_WATER in shader/constants.h.
	case MAT_CURVED_WATER:
		mat->flags = bvalue == true ? mat->flags | MATERIAL_FLAG_CURVED_WATER : mat->flags & ~(MATERIAL_FLAG_CURVED_WATER);
		if (reload_flags) *reload_flags |= RELOAD_MAP;
		break;
	// No back-face culling for MODELS drawn with this material, for meshes that
	// are open shells which camera rays otherwise see straight through from
	// inside. The Q2RTX super shotgun pickup (g_shotg2/tris.md3, which borrows
	// v_shotg2's skin) is the case that needed it: its barrels are tubes with no
	// inner wall, built for a first-person gun nobody looks down. See
	// MAT_IsMasked for how. RELOAD_MAP because a static model sorts its meshes
	// into BLASes when it is uploaded, and only a map reload re-uploads it.
	case MAT_DOUBLE_SIDED:
		mat->flags = bvalue == true ? mat->flags | MATERIAL_FLAG_DOUBLE_SIDED : mat->flags & ~(MATERIAL_FLAG_DOUBLE_SIDED);
		if (reload_flags) *reload_flags |= RELOAD_MAP;
		break;
	// Overrides pt_dlss_guide_field for surfaces using this material. Only
	// consulted where the renderer splits a pixel into a reflection and a
	// refraction field - glass, water, slime, chrome - and ignored everywhere
	// else. Same numbering as the cvar, so whichever value looked right in the
	// console is the value to write here.
	case MAT_DLSS_GUIDE_FIELD:
		// 0..5, matching pt_dlss_guide_field. 4 is the Fresnel-weighted mix and 5 the
		// mirror split - both are per-surface answers, which is the whole reason this
		// material key exists, so neither would be reachable if the range stayed 0..3.
		if (ivalue < 0 || ivalue > 6)
		{
			if (sourceFile)
				Com_EPrintf("%s:%d: dlss_guide_field must be 0..6, got %d\n", sourceFile, lineno, ivalue);
			else
				Com_EPrintf("dlss_guide_field must be 0..6, got %d\n", ivalue);
			return Q_ERR_FAILURE;
		}
		mat->dlss_guide_field = ivalue;
		break;
	case MAT_BASE_FACTOR:
		mat->base_factor = fvalue;
		break;
	// Overrides pt_bounce_albedo_power for surfaces using this material - same
	// numbers as the "bounce light strength" slider, so whichever value looked
	// right there is the value to write here. 0 or negative hands the surface
	// back to the slider, which is also how 'mat albedo_strength -1' undoes it.
	case MAT_ALBEDO_STRENGTH:
		mat->albedo_strength = fvalue > 0.f ? fvalue : -1.f;
		break;
	case MAT_TEXTURE_BASE:
		set_material_texture(mat, svalue, mat->filename_base, &mat->image_base, IF_SRGB, !sourceFile);
		break;
	case MAT_TEXTURE_NORMALS:
		set_material_texture(mat, svalue, mat->filename_normals, &mat->image_normals, IF_NONE, !sourceFile);
		break;
	case MAT_TEXTURE_EMISSIVE:
		set_material_texture(mat, svalue, mat->filename_emissive, &mat->image_emissive, IF_SRGB, !sourceFile);
		break;
	case MAT_TEXTURE_ROUGHNESS:
		// roughness and metallic are linear data, never sRGB
		set_material_texture(mat, svalue, mat->filename_roughness, &mat->image_roughness, IF_NONE, !sourceFile);
		break;
	case MAT_TEXTURE_METALLIC:
		set_material_texture(mat, svalue, mat->filename_metallic, &mat->image_metallic, IF_NONE, !sourceFile);
		break;
	case MAT_TEXTURE_HEIGHT:
		set_material_texture(mat, svalue, mat->filename_height, &mat->image_height, IF_NONE, !sourceFile);
		break;
	case MAT_TEXTURE_STAINED_MASK:
		// data (0 or 1 per texel), never sRGB. The look and the light through
		// the glass follow it live (the material table, every frame); the fill
		// colour and the window light's box are measured through it when the
		// map loads (bsp_mesh.c). No RELOAD_MAP: `mat author` sets this on its
		// first stroke, and a map reload there would be a long hitch mid-paint.
		set_material_texture(mat, svalue, mat->filename_stained_mask, &mat->image_stained_mask, IF_NONE, !sourceFile);
		break;
	case MAT_LIGHT_STYLES:
		// 0 none, 1 the face's own, 2..63 that style (material.h LIGHT STYLES)
		if (ivalue < 0 || ivalue > MAT_LIGHT_STYLE_MAX)
		{
			Com_WPrintf("light_styles %d: 0 = none, 1 = the face's own, 2-%d = that light style\n", ivalue, MAT_LIGHT_STYLE_MAX);
			return Q_ERR(EINVAL);
		}
		mat->light_styles = ivalue;
		if (reload_flags) *reload_flags |= RELOAD_MAP;
		break;
	case MAT_BSP_RADIANCE:
		mat->bsp_radiance = bvalue;
		if (reload_flags) *reload_flags |= RELOAD_MAP;
		break;
	case MAT_DEFAULT_RADIANCE:
		mat->default_radiance = fvalue;
		if (reload_flags) *reload_flags |= RELOAD_MAP;
		break;
	case MAT_TEXTURE_MASK:
		set_material_texture(mat, svalue, mat->filename_mask, &mat->image_mask, IF_NONE, !sourceFile);
		if (reload_flags) *reload_flags |= RELOAD_MAP;
		break;
	case MAT_SYNTH_EMISSIVE:
		mat->synth_emissive = bvalue;
		if (reload_flags) *reload_flags |= RELOAD_EMISSIVE;
		break;
	case MAT_EMISSIVE_THRESHOLD:
		mat->emissive_threshold = ivalue;
		if (reload_flags) *reload_flags |= RELOAD_EMISSIVE;
		break;
	case MAT_SPECULAR_FACTOR: mat->specular_factor = fvalue; break;
	default:
		assert(!"unknown PBR MAT attribute index");
	}

	// remember that this material says this itself - see specified_fields
	mat->specified_fields |= 1ull << t->index;

	// a map or its rough_scale & co may have changed: each image's upscale is
	// worked out again before the next frame (MAT_SyncUploadScales)
	MAT_UploadScalesChanged();

	return Q_ERR_SUCCESS;
}

static uint32_t load_material_file(const char* file_name, pbr_material_t* dest, uint32_t max_items)
{
	assert(max_items >= 1);
	
	char* filebuf = NULL;
	unsigned source = IF_SRC_GAME;

	if (is_game_custom()) {
		// try the game specific path first
		FS_LoadFileEx(file_name, (void**)&filebuf, FS_PATH_GAME, TAG_FILESYSTEM);
	}

	if (!filebuf) {
		// game specific path not found, or we're playing baseq2
		source = IF_SRC_BASE;
		FS_LoadFileEx(file_name, (void**)&filebuf, FS_PATH_BASE, TAG_FILESYSTEM);
	}
	
	if (!filebuf)
		return 0;

	enum
	{
		INITIAL,
		ACCUMULATING_NAMES,
		READING_PARAMS
	} state = INITIAL;

	const char* ptr = filebuf;
	char linebuf[1024];
	uint32_t count = 0;
	uint32_t lineno = 0;
	
	const char* delimiters = " \t\r\n";
	uint32_t num_materials_in_group = 0;

	while (sgets(linebuf, sizeof(linebuf), &ptr))
	{
		++lineno;
		
		// Remove comments. A '#' only opens a comment when it is the first
		// non-whitespace character on the line: the rerelease ships textures
		// whose NAME contains '#' (textures/tomf/#lava_tf1), and truncating at
		// any '#' made those impossible to express here - the key parsed as
		// "textures/tomf/" and the loader reported "expected key and value".
		// Checked before changing this: no .mat in the tree uses a trailing
		// comment, so nothing relied on the old behaviour.
		{
			char* t = linebuf;
			while (*t == ' ' || *t == '\t')
				++t;
			if (*t == '#')
				*t = 0;
		}
		
		size_t len = strlen(linebuf);

		// remove trailing whitespace
		while (len > 0 && strchr(delimiters, linebuf[len - 1]))
			--len;
		linebuf[len] = 0;

		if (len == 0)
			continue;


		// if the line ends with a colon (:) or comma (,) it's a new material section
		char last = linebuf[len - 1];
		if (last == ':' || last == ',')
		{
			if (state == READING_PARAMS || state == ACCUMULATING_NAMES)
			{
				++dest;

				if (count > max_items)
				{
					Com_WPrintf("%s:%d: too many materials, expected up to %d.\n", file_name, lineno, max_items);
					Z_Free(filebuf);
					return count;
				}	
			}
			++count;
			
			MAT_Reset(dest);

			// copy the material name but not the colon
			linebuf[len - 1] = 0;
			Q_strlcpy(dest->name, linebuf, sizeof(dest->name));
			dest->image_flags = source;
			dest->registration_sequence = registration_sequence;

			// copy the material file name
			Q_strlcpy(dest->source_matfile, file_name, sizeof(dest->source_matfile));
			dest->source_line = lineno;

			if (state == ACCUMULATING_NAMES)
				++num_materials_in_group;
			else
				num_materials_in_group = 1;

			// state transition - same logic for all states
			state = (last == ',') ? ACCUMULATING_NAMES : READING_PARAMS;
			
			continue;
		}

		// all other lines are material parameters in the form of "key value" pairs
		
		char* key = strtok(linebuf, delimiters);
		char* value = strtok(NULL, delimiters);
		char* extra = strtok(NULL, delimiters);

		// "texture_roughness" alone clears the slot (MAT_TextureValueClears); so
		// does "stage2_texture_roughness" alone. Any other key needs its value.
		if (key && !value)
		{
			int stage_field;
			const struct MaterialAttribute* attr = NULL;
			for (int i = 0; i < c_NumAttributes; ++i)
				if (!strcmp(key, c_Attributes[i].name))
					attr = &c_Attributes[i];
			if ((attr && is_texture_attribute(attr->index))
				|| (vkpt_q3_stage_parse_key(key, &stage_field) >= 0 && stage_field >= 0 && stage_field < Q3SS_NUM_PATHS))
				value = "";
		}

		if (!key || !value)
		{
			Com_WPrintf("%s:%d: expected key and value\n", file_name, lineno);
			continue;
		}

		if (extra)
		{
			Com_WPrintf("%s:%d: unexpected extra characters after the key and value\n", file_name, lineno);
			continue;
		}

		if (state == INITIAL)
		{
			Com_WPrintf("%s:%d: expected material name section before any parameters\n", file_name, lineno);
			continue;
		}

		if (state == ACCUMULATING_NAMES)
		{
			Com_WPrintf("%s:%d: expected a final material name section ending with a colon before any parameters\n", file_name, lineno);

			// rollback the current material group
			dest -= (num_materials_in_group - 1);
			num_materials_in_group = 0;
			state = INITIAL;
			continue;
		}

		// "stage<N>_map", "stage<N>_roughness_override", ...: one stage of a
		// Quake III shader - kept beside the definitions, not in them
		// (q3stages.h STAGE SETTINGS)
		int q3_field;
		int q3_stage = vkpt_q3_stage_parse_key(key, &q3_field);
		if (q3_stage >= 0)
		{
			const bool map_scope = dest >= r_map_materials && dest < r_map_materials + MAX_PBR_MATERIALS;
			char err[256];
			for (uint32_t i = 0; i < num_materials_in_group; i++)
			{
				if (!vkpt_q3_stage_setting_add(map_scope ? Q3SS_SCOPE_MAP : Q3SS_SCOPE_GLOBAL, (dest - i)->name,
					q3_stage, q3_field, value, err, sizeof(err)))
				{
					Com_EPrintf("%s:%d: %s %s: %s\n", file_name, lineno, key, value, err);
					break;
				}
			}
			continue;
		}

		for (uint32_t i = 0; i < num_materials_in_group; i++) 
		{
			set_material_attribute(dest - i, key, value, file_name, lineno, NULL);
		}
	}

	Z_Free(filebuf);
	return count;
}

static void save_materials(const char* file_name, bool save_all, bool force)
{
	if (!force && FS_FileExistsEx(file_name, FS_TYPE_REAL))
	{
		Com_WPrintf("File '%s' already exists, add 'force' to overwrite\n", file_name);
		return;
	}

	qhandle_t file = 0;
	int err = FS_OpenFile(file_name, &file, FS_MODE_WRITE);
	
	if (err < 0 || !file)
	{
		Com_WPrintf("Cannot open file '%s' for writing: %s\n", file_name, Q_ErrorString(err));
		return;
	}

	uint32_t count = 0;

	for (uint32_t i = 0; i < MAX_PBR_MATERIALS; i++)
	{
		const pbr_material_t* mat = r_materials + i;
		
		if (!mat->registration_sequence)
			continue;

		// when save_all == false, only save auto-generated materials,
		// i.e. those without a source file
		if (!save_all && mat->source_matfile[0])
			continue;

		FS_FPrintf(file, "%s:\n", mat->name);

		// A texture that was auto-detected rather than written down is not part
		// of the definition, and baking it back in would turn a tuning-only
		// entry into one that pins today's sidecars forever. Materials with no
		// source file are the generated block, where the detected paths ARE the
		// content, so those keep being written in full.
		// A slot the entry cleared is written as cleared ("0"): left out, the
		// next load would fill it from the sidecar again.
#define WRITE_TEXTURE(attr, field, key) \
		if (mat->field[0] && (!mat->source_matfile[0] || MAT_SPECIFIED(mat, attr))) \
			FS_FPrintf(file, "\t" key " %s\n", mat->field); \
		else if (MAT_CLEARED(mat, attr, field)) \
			FS_FPrintf(file, "\t" key " 0\n")

		WRITE_TEXTURE(MAT_TEXTURE_BASE, filename_base, "texture_base");
		WRITE_TEXTURE(MAT_TEXTURE_NORMALS, filename_normals, "texture_normals");
		WRITE_TEXTURE(MAT_TEXTURE_EMISSIVE, filename_emissive, "texture_emissive");
		WRITE_TEXTURE(MAT_TEXTURE_MASK, filename_mask, "texture_mask");
		WRITE_TEXTURE(MAT_TEXTURE_ROUGHNESS, filename_roughness, "texture_roughness");
		WRITE_TEXTURE(MAT_TEXTURE_METALLIC, filename_metallic, "texture_metallic");
		WRITE_TEXTURE(MAT_TEXTURE_HEIGHT, filename_height, "texture_height");
		WRITE_TEXTURE(MAT_TEXTURE_STAINED_MASK, filename_stained_mask, "texture_stained_mask");

#undef WRITE_TEXTURE

		if (mat->bump_scale != 1.f)
			FS_FPrintf(file, "\tbump_scale %f\n", mat->bump_scale);

		if (mat->uv_scale[0] != 1.f || mat->uv_scale[1] != 1.f)
			FS_FPrintf(file, "\tuv_scale %g,%g\n", mat->uv_scale[0], mat->uv_scale[1]);

		if (mat->normal_uv_scale[0] != 1.f || mat->normal_uv_scale[1] != 1.f)
			FS_FPrintf(file, "\tnormal_uv_scale %g,%g\n", mat->normal_uv_scale[0], mat->normal_uv_scale[1]);

		if (mat->displace_in != MAT_DEFAULT_DISPLACE_IN)
			FS_FPrintf(file, "\tdisplace_in %f\n", mat->displace_in);

		if (mat->displace_out != 0.f)
			FS_FPrintf(file, "\tdisplace_out %f\n", mat->displace_out);

		if (mat->displace_clamp)
			FS_FPrintf(file, "\tdisplace_clamp 1\n");

		if (mat->alpha_glass && MAT_SPECIFIED(mat, MAT_ALPHA_GLASS))
			FS_FPrintf(file, "\talpha_glass 1\n");

		if (mat->glass_caustic > 0.f)
			FS_FPrintf(file, "\tcaustic %f\n", mat->glass_caustic);

		if (mat->caustic_ripple > 0.f)
			FS_FPrintf(file, "\tcaustic_ripple %f\n", mat->caustic_ripple);

		if (mat->stained_glass) {
			FS_FPrintf(file, "\tstained_glass 1\n");
			FS_FPrintf(file, "\tstained_light_height %f\n", mat->stained_light_height);
			FS_FPrintf(file, "\tstained_light_distance %f\n", mat->stained_light_distance);
			if (mat->stained_light_sun)
				FS_FPrintf(file, "\tstained_light_sun 1\n");
			FS_FPrintf(file, "\tstained_light_size %f\n", mat->stained_light_size);
			FS_FPrintf(file, "\tstained_scatter %f\n", mat->stained_scatter);
			FS_FPrintf(file, "\tstained_spread %f\n", mat->stained_spread);
		}

		if (mat->roughness_override > 0.f)
			FS_FPrintf(file, "\troughness_override %f\n", mat->roughness_override);
		
		if (mat->metalness_factor != 1.f)
			FS_FPrintf(file, "\tmetalness_factor %f\n", mat->metalness_factor);
		
		if (mat->emissive_factor != 1.f)
			FS_FPrintf(file, "\temissive_factor %f\n", mat->emissive_factor);

		if (mat->light_factor != 1.f)
			FS_FPrintf(file, "\tlight_factor %f\n", mat->light_factor);

		if (mat->rough_scale > 1)
			FS_FPrintf(file, "\trough_scale %d\n", mat->rough_scale);
		if (mat->metal_scale > 1)
			FS_FPrintf(file, "\tmetal_scale %d\n", mat->metal_scale);
		if (mat->emissive_scale > 1)
			FS_FPrintf(file, "\temissive_scale %d\n", mat->emissive_scale);

		if (mat->specular_factor != 1.f)
			FS_FPrintf(file, "\tspecular_factor %f\n", mat->specular_factor);

		if (mat->base_factor != 1.f)
			FS_FPrintf(file, "\tbase_factor %f\n", mat->base_factor);

		if (!MAT_IsKind(mat->flags, MATERIAL_KIND_REGULAR) || mat->blood_liquid) {
			const char* kind = material_kind_name(mat);
			FS_FPrintf(file, "\tkind %s\n", kind ? kind : "");
		}
		
		if (mat->flags & MATERIAL_FLAG_LIGHT)
			FS_FPrintf(file, "\tis_light 1\n");

		if (mat->flags & MATERIAL_FLAG_CURVED_WATER)
			FS_FPrintf(file, "\tcurved_water 1\n");

		if (mat->flags & MATERIAL_FLAG_DOUBLE_SIDED)
			FS_FPrintf(file, "\tdouble_sided 1\n");
		
		if (mat->light_styles != 1)
			FS_FPrintf(file, "\tlight_styles %d\n", mat->light_styles);
		
		if (!mat->bsp_radiance)
			FS_FPrintf(file, "\tbsp_radiance 0\n");

		if (mat->default_radiance != 1.f)
			FS_FPrintf(file, "\tdefault_radiance %f\n", mat->default_radiance);

		// only written when it was explicitly stated, so a `mat save` cannot
		// silently bake the current class default into every material
		if (mat->volumetric_scale >= 0.f)
			FS_FPrintf(file, "\tvolumetric_scale %f\n", mat->volumetric_scale);

		// likewise only written when stated - the default is "let the cvar decide"
		if (mat->dlss_guide_field >= 0)
			FS_FPrintf(file, "\tdlss_guide_field %d\n", mat->dlss_guide_field);

		// likewise - the default is "let the slider decide"
		if (mat->albedo_strength > 0.f)
			FS_FPrintf(file, "\talbedo_strength %f\n", mat->albedo_strength);

		if (mat->synth_emissive)
			FS_FPrintf(file, "\tsynth_emissive 1\n");

		if (mat->emissive_threshold != cvar_pt_surface_lights_threshold->integer)
			FS_FPrintf(file, "\temissive_threshold %d\n", mat->emissive_threshold);
		
		FS_FPrintf(file, "\n");
		
		++count;
	}

	FS_CloseFile(file);

	Com_Printf("saved %d materials\n", count);
}

/*
=================
'mat save' with no file name: what was changed in the console, written back
into the .mat entries those materials came from (Matt, 2026-11-16: "it should
save it into the associated material file and not prompt me to provide a file
name").

Only what 'mat <attribute> <value>' changed since the material was loaded is
written (pbr_material_t::console_fields), and only inside the material's own
entry: the rest of the file, its comments and its line endings stay exactly as
they were. A changed attribute replaces the entry's line for it; failing that, a
commented-out line for it among the entry's own lines ("#\tkey value", the way
the generated stubs list what can be set) is uncommented in place; failing that,
a line is added after the entry's last setting.

The file is the one load_material_file read, wherever that is - rerelease/,
baseq2/ or baseq3/ (FS_RealPath) - replaced whole through a .tmp, with the
version it replaces kept as .bak.
=================
*/

// the .mat attribute called (name), or NULL
static struct MaterialAttribute const* find_attribute(const char* name)
{
	for (int i = 0; i < c_NumAttributes; ++i)
	{
		if (strcmp(name, c_Attributes[i].name) == 0)
			return &c_Attributes[i];
	}
	return NULL;
}

// Where the .mat file a definition was read from is, found the way
// load_material_file found it: the game directory first when there is one, then
// baseq2 and Quake III's baseq3. FS_REALPATH_* (files.h).
static int material_file_real_path(const char* file_name, char* out, size_t size)
{
	int where = FS_REALPATH_NONE;
	if (is_game_custom())
		where = FS_RealPath(file_name, FS_PATH_GAME, out, size);
	if (where == FS_REALPATH_NONE)
		where = FS_RealPath(file_name, FS_PATH_BASE, out, size);
	return where;
}

// (game_path), found at (real) with FS_RealPath's (where), comes out of Quake
// III's own data - <basedir>/baseq3, its packs or its loose files: a "baseq3/"
// read finds that same file first (files.c FS_SEARCH_QUAKE3)
static bool found_in_quake3(const char* game_path, int where, const char* real)
{
	char q3[MAX_OSPATH];
	return where != FS_REALPATH_NONE
		&& FS_RealPath(va("baseq3/%s", game_path), 0, q3, sizeof(q3)) == where
		&& !Q_stricmp(q3, real);
}

/* Whether (mat) is a Quake III Arena material: its .mat entry is in baseq3/
   (quake3.mat, a Quake III map's own), or, with none, it is a Quake III shader
   or its texture came out of Quake III's data. The mat author's new maps go
   into baseq3/materialDev for these and into the game directory for the rest
   (Matt, 2026-11-21: "rerelease should be for quake2 textures in the rerelease
   game"). */
bool MAT_IsQuake3(const pbr_material_t* mat)
{
	char real[MAX_OSPATH];
	if (!mat)
		return false;
	if (mat->source_matfile[0])
	{
		const int where = material_file_real_path(mat->source_matfile, real, sizeof(real));
		if (where != FS_REALPATH_NONE)
			return found_in_quake3(mat->source_matfile, where, real);
	}
	if (MAT_Q3Shader(mat))
		return true;
	const image_t* base = mat->image_base;
	if (!base)
		return false;
	const char* path = base->filepath[0] ? base->filepath : base->name;
	return path[0] && found_in_quake3(path, FS_RealPath(path, 0, real, sizeof(real)), real);
}

// the same for Quake 1's data: an "id1/" read (files.c FS_SEARCH_QUAKE1) finds
// that same file first
static bool found_in_quake1(const char* game_path, int where, const char* real)
{
	char q1[MAX_OSPATH];
	return where != FS_REALPATH_NONE
		&& FS_RealPath(va("id1/%s", game_path), 0, q1, sizeof(q1)) == where
		&& !Q_stricmp(q1, real);
}

/* Whether (mat) is a Quake 1 material: one of the names images.c's Quake 1
   loaders answer to (textures/q1/, progs/, id1/ - an instance's too), or its .mat
   entry is in Quake 1's data (quake1.mat, a map's maps/q1/<map>.mat or its
   instances' materials/<map>.mat, all in <basedir>/id1). The mat author's new
   maps go into id1/materialDev for these, beside quake1.mat: the rerelease's
   directory is searched only when the game is "rerelease", and the release
   starts Quake 1 from the default game (Matt, 2026-12-12: a user's shots without
   his weapon maps and glows - they were all under rerelease/). */
bool MAT_IsQuake1(const pbr_material_t* mat)
{
	if (!mat)
		return false;
	if (!Q_strncasecmp(mat->name, "textures/q1/", 12) || !Q_strncasecmp(mat->name, "progs/", 6)
		|| !Q_strncasecmp(mat->name, "id1/", 4))
		return true;
	char real[MAX_OSPATH];
	if (mat->source_matfile[0])
	{
		const int where = material_file_real_path(mat->source_matfile, real, sizeof(real));
		if (where != FS_REALPATH_NONE)
			return found_in_quake1(mat->source_matfile, where, real);
	}
	return false;
}

// (path) from the install folder down - "baseq3/materials/quake3.mat" - for
// messages; the full path when it is somewhere else (a home directory)
static const char* material_short_path(const char* path)
{
	const char* basedir = Cvar_VariableString("basedir");
	size_t n = strlen(basedir);
	if (n && !Q_strncasecmp(path, basedir, n) && (path[n] == '/' || path[n] == '\\'))
		return path + n + 1;
	return path;
}

// The value of attribute (index) as (mat) has it now, the way a .mat file
// states it. False when there is nothing to write (a kind with no name).
static bool format_attribute_value(const pbr_material_t* mat, enum AttributeIndex index, char* out, size_t size)
{
#define FLOAT_VALUE(v)   Q_snprintf(out, size, "%g", (v)); return true
#define INT_VALUE(v)     Q_snprintf(out, size, "%d", (int)(v)); return true
#define TEXTURE_VALUE(f) Q_strlcpy(out, mat->f[0] ? mat->f : "0", size); return true

	switch (index)
	{
	case MAT_BUMP_SCALE:         FLOAT_VALUE(mat->bump_scale);
	case MAT_ROUGHNESS_OVERRIDE: FLOAT_VALUE(mat->roughness_override);
	case MAT_METALNESS_FACTOR:   FLOAT_VALUE(mat->metalness_factor);
	case MAT_EMISSIVE_FACTOR:    FLOAT_VALUE(mat->emissive_factor);
	case MAT_LIGHT_FACTOR:       FLOAT_VALUE(mat->light_factor);
	case MAT_BASE_FACTOR:        FLOAT_VALUE(mat->base_factor);
	case MAT_SPECULAR_FACTOR:    FLOAT_VALUE(mat->specular_factor);
	case MAT_DEFAULT_RADIANCE:   FLOAT_VALUE(mat->default_radiance);
	case MAT_DISPLACE_IN:        FLOAT_VALUE(mat->displace_in);
	case MAT_DISPLACE_OUT:       FLOAT_VALUE(mat->displace_out);
	case MAT_CAUSTIC:            FLOAT_VALUE(mat->glass_caustic);
	case MAT_CAUSTIC_RIPPLE:     FLOAT_VALUE(mat->caustic_ripple);
	case MAT_STAINED_LIGHT_HEIGHT:   FLOAT_VALUE(mat->stained_light_height);
	case MAT_STAINED_LIGHT_DISTANCE: FLOAT_VALUE(mat->stained_light_distance);
	case MAT_STAINED_LIGHT_SIZE:     FLOAT_VALUE(mat->stained_light_size);
	case MAT_STAINED_SCATTER:        FLOAT_VALUE(mat->stained_scatter);
	case MAT_STAINED_SPREAD:         FLOAT_VALUE(mat->stained_spread);
	case MAT_STAINED_GLASS:          INT_VALUE(mat->stained_glass ? 1 : 0);
	case MAT_STAINED_LIGHT_SUN:      INT_VALUE(mat->stained_light_sun ? 1 : 0);
	case MAT_VOLUMETRIC_SCALE:   FLOAT_VALUE(mat->volumetric_scale);
	case MAT_ALBEDO_STRENGTH:    FLOAT_VALUE(mat->albedo_strength);
	case MAT_EMISSIVE_THRESHOLD: INT_VALUE(mat->emissive_threshold);
	case MAT_DLSS_GUIDE_FIELD:   INT_VALUE(mat->dlss_guide_field);
	case MAT_ROUGH_SCALE:        INT_VALUE(mat->rough_scale);
	case MAT_METAL_SCALE:        INT_VALUE(mat->metal_scale);
	case MAT_EMISSIVE_SCALE:     INT_VALUE(mat->emissive_scale);
	case MAT_TINT:
		Q_snprintf(out, size, "%g,%g,%g", mat->tint[0], mat->tint[1], mat->tint[2]);
		return true;
	case MAT_UV_SCALE:
		Q_snprintf(out, size, "%g,%g", mat->uv_scale[0], mat->uv_scale[1]);
		return true;
	case MAT_NORMAL_UV_SCALE:
		Q_snprintf(out, size, "%g,%g", mat->normal_uv_scale[0], mat->normal_uv_scale[1]);
		return true;
	case MAT_SPLIT_FACES:
		Q_strlcpy(out, mat->split_faces ? mat->split_faces : "0", size);
		return true;
	case MAT_LIGHT_STYLES:       INT_VALUE(mat->light_styles);
	case MAT_BSP_RADIANCE:       INT_VALUE(mat->bsp_radiance ? 1 : 0);
	case MAT_SYNTH_EMISSIVE:     INT_VALUE(mat->synth_emissive ? 1 : 0);
	case MAT_DISPLACE_CLAMP:     INT_VALUE(mat->displace_clamp ? 1 : 0);
	case MAT_ALPHA_GLASS:        INT_VALUE(mat->alpha_glass ? 1 : 0);
	case MAT_IS_LIGHT:           INT_VALUE((mat->flags & MATERIAL_FLAG_LIGHT) ? 1 : 0);
	case MAT_CURVED_WATER:       INT_VALUE((mat->flags & MATERIAL_FLAG_CURVED_WATER) ? 1 : 0);
	case MAT_DOUBLE_SIDED:       INT_VALUE((mat->flags & MATERIAL_FLAG_DOUBLE_SIDED) ? 1 : 0);
	case MAT_TEXTURE_BASE:       TEXTURE_VALUE(filename_base);
	case MAT_TEXTURE_NORMALS:    TEXTURE_VALUE(filename_normals);
	case MAT_TEXTURE_EMISSIVE:   TEXTURE_VALUE(filename_emissive);
	case MAT_TEXTURE_MASK:       TEXTURE_VALUE(filename_mask);
	case MAT_TEXTURE_ROUGHNESS:  TEXTURE_VALUE(filename_roughness);
	case MAT_TEXTURE_METALLIC:   TEXTURE_VALUE(filename_metallic);
	case MAT_TEXTURE_HEIGHT:     TEXTURE_VALUE(filename_height);
	case MAT_TEXTURE_STAINED_MASK: TEXTURE_VALUE(filename_stained_mask);
	case MAT_KIND: {
		const char* kind = material_kind_name(mat);
		if (!kind)
			return false;
		Q_strlcpy(out, kind, size);
		return true;
	}
	}

#undef FLOAT_VALUE
#undef INT_VALUE
#undef TEXTURE_VALUE

	return false;
}

// A .mat file as lines, each kept byte for byte with its own line ending, so
// that what 'mat save' does not change it writes back unchanged.
typedef struct {
	const char* text;   // without the line ending: in the file's buffer, or owned
	size_t      len;
	const char* eol;    // "\r\n", "\n", or "" for an unterminated last line
	bool        owned;  // text was allocated here
} mat_line_t;

typedef struct {
	mat_line_t* lines;
	int         count;
	int         alloc;
	const char* eol;    // the file's own line ending, for lines added to it
} mat_text_t;

static void mat_text_insert(mat_text_t* t, int at, const char* text, size_t len, const char* eol, bool owned)
{
	if (t->count == t->alloc)
	{
		t->alloc = t->alloc ? t->alloc * 2 : 1024;
		t->lines = Z_Realloc(t->lines, sizeof(mat_line_t) * t->alloc);
	}
	memmove(t->lines + at + 1, t->lines + at, sizeof(mat_line_t) * (t->count - at));
	t->lines[at].text = text;
	t->lines[at].len = len;
	t->lines[at].eol = eol;
	t->lines[at].owned = owned;
	t->count++;
}

static void mat_text_parse(mat_text_t* t, const char* buf, size_t size)
{
	memset(t, 0, sizeof(*t));
	t->eol = "\n";
	bool eol_seen = false;

	size_t pos = 0;
	while (pos < size)
	{
		size_t start = pos;
		while (pos < size && buf[pos] != '\n')
			pos++;
		size_t end = pos;
		const char* eol = "";
		if (pos < size)
		{
			pos++;
			if (end > start && buf[end - 1] == '\r')
			{
				end--;
				eol = "\r\n";
			}
			else
				eol = "\n";
			if (!eol_seen)
			{
				t->eol = eol;
				eol_seen = true;
			}
		}
		mat_text_insert(t, t->count, buf + start, end - start, eol, false);
	}
}

static void mat_text_free(mat_text_t* t)
{
	for (int i = 0; i < t->count; i++)
	{
		if (t->lines[i].owned)
			Z_Free((void*)t->lines[i].text);
	}
	Z_Free(t->lines);
	memset(t, 0, sizeof(*t));
}

// line (i) becomes (text), a copy
static void mat_text_set(mat_text_t* t, int i, const char* text)
{
	mat_line_t* l = t->lines + i;
	if (l->owned)
		Z_Free((void*)l->text);
	l->text = Z_CopyString(text);
	l->len = strlen(text);
	l->owned = true;
}

enum { MATLINE_BLANK, MATLINE_COMMENT, MATLINE_HEADER, MATLINE_SETTING };

// What load_material_file makes of a line, by its rules: for a header, the
// name it declares in (*first) and its last character - ':' closes a group of
// names, ',' continues one; for a setting, its key and value. (line) is the
// scratch copy they point into.
static int mat_line_kind(const mat_line_t* l, char line[1024], char** first, char** second, char* header_end)
{
	size_t len = min(l->len, (size_t)1023);
	memcpy(line, l->text, len);
	line[len] = 0;
	*first = *second = NULL;

	const char* t = line;
	while (*t == ' ' || *t == '\t')
		++t;
	if (*t == '#')
		return MATLINE_COMMENT;

	while (len > 0 && strchr(" \t\r\n", line[len - 1]))
		--len;
	line[len] = 0;
	if (len == 0)
		return MATLINE_BLANK;

	char last = line[len - 1];
	if (last == ':' || last == ',')
	{
		line[len - 1] = 0;
		*first = line;  // the loader keeps any leading whitespace in the name too
		if (header_end)
			*header_end = last;
		return MATLINE_HEADER;
	}

	*first = strtok(line, " \t\r\n");
	*second = strtok(NULL, " \t\r\n");
	return MATLINE_SETTING;
}

// The key of a commented-out setting, "#\tkey value" - a comment of exactly two
// words - or NULL
static const char* mat_line_commented_key(const mat_line_t* l, char line[1024])
{
	size_t len = min(l->len, (size_t)1023);
	memcpy(line, l->text, len);
	line[len] = 0;

	char* t = line;
	while (*t == ' ' || *t == '\t')
		++t;
	if (*t != '#')
		return NULL;

	char* key = strtok(t + 1, " \t\r\n");
	char* value = strtok(NULL, " \t\r\n");
	char* extra = strtok(NULL, " \t\r\n");
	return (key && value && !extra) ? key : NULL;
}

// The entry for (name): the header line declaring it - the one nearest
// (near_line), counted from 1, if there are several - the first line of the
// settings after its group's last header and the line after them (the next
// header, or the end), and how many names share those settings.
static bool mat_text_find_entry(const mat_text_t* t, const char* name, uint32_t near_line,
	int* header, int* first, int* end, int* group_size)
{
	char line[1024];
	char *a, *b;
	char last = 0;

	int best = -1;
	for (int i = 0; i < t->count; i++)
	{
		if (mat_line_kind(t->lines + i, line, &a, &b, &last) == MATLINE_HEADER && !Q_stricmp(a, name))
		{
			if (best < 0 || abs(i + 1 - (int)near_line) < abs(best + 1 - (int)near_line))
				best = i;
		}
	}
	if (best < 0)
		return false;

	// "a," "b," "c:" - the three share the settings after "c:"
	int group_first = best;
	for (int i = best - 1; i >= 0; i--)
	{
		int kind = mat_line_kind(t->lines + i, line, &a, &b, &last);
		if (kind == MATLINE_BLANK || kind == MATLINE_COMMENT)
			continue;
		if (kind == MATLINE_HEADER && last == ',')
		{
			group_first = i;
			continue;
		}
		break;
	}

	int colon = -1;
	for (int i = best; i < t->count; i++)
	{
		int kind = mat_line_kind(t->lines + i, line, &a, &b, &last);
		if (kind == MATLINE_BLANK || kind == MATLINE_COMMENT)
			continue;
		if (kind == MATLINE_HEADER)
		{
			if (last == ':')
			{
				colon = i;
				break;
			}
			continue;
		}
		break;  // a setting before the group closed: the loader drops the group
	}
	if (colon < 0)
		return false;

	int names = 0;
	for (int i = group_first; i <= colon; i++)
	{
		if (mat_line_kind(t->lines + i, line, &a, &b, &last) == MATLINE_HEADER)
			names++;
	}

	int e = colon + 1;
	while (e < t->count && mat_line_kind(t->lines + e, line, &a, &b, &last) != MATLINE_HEADER)
		e++;

	*header = best;
	*first = colon + 1;
	*end = e;
	*group_size = names;
	return true;
}

// (key) set to (value) in the entry whose settings are lines [first, *end) - see
// the block comment above for where. (*insert_at) is where a new line goes.
static void mat_text_set_setting(mat_text_t* t, int first, int* end, int* insert_at,
	const char* key, const char* value)
{
	char line[1024], text[1024];
	char *a, *b;
	bool replaced = false;

	for (int i = first; i < *end; i++)
	{
		if (mat_line_kind(t->lines + i, line, &a, &b, NULL) != MATLINE_SETTING || strcmp(a, key) != 0)
			continue;

		// keep the line's indent and the gap between key and value
		const char* src = t->lines[i].text;
		size_t len = t->lines[i].len;
		size_t p = 0;
		while (p < len && (src[p] == ' ' || src[p] == '\t'))
			p++;
		p += strlen(key);
		while (p < len && (src[p] == ' ' || src[p] == '\t'))
			p++;
		Q_snprintf(text, sizeof(text), "%.*s%s", (int)p, src, value);
		mat_text_set(t, i, text);
		replaced = true;
	}
	if (replaced)
		return;

	// a commented-out line for it among the entry's own lines - the unbroken
	// run after its header, so never one heading the entry after it
	int body_end = first;
	while (body_end < *end && mat_line_kind(t->lines + body_end, line, &a, &b, NULL) != MATLINE_BLANK)
		body_end++;
	for (int i = body_end - 1; i >= first; i--)
	{
		const char* commented = mat_line_commented_key(t->lines + i, line);
		if (!commented || strcmp(commented, key) != 0)
			continue;

		// "#\tkey  old" -> "\tkey  new": what followed the '#' is the indent
		const char* src = t->lines[i].text;
		size_t len = t->lines[i].len;
		size_t p = 0;
		while (p < len && src[p] != '#')
			p++;
		p++;
		size_t q = p;
		while (q < len && (src[q] == ' ' || src[q] == '\t'))
			q++;
		size_t g = q + strlen(key);
		while (g < len && (src[g] == ' ' || src[g] == '\t'))
			g++;
		if (q > p)
			Q_snprintf(text, sizeof(text), "%.*s%s", (int)(g - p), src + p, value);
		else
			Q_snprintf(text, sizeof(text), "\t%.*s%s", (int)(g - q), src + q, value);
		mat_text_set(t, i, text);
		return;
	}

	// a new line after the entry's last setting
	Q_snprintf(text, sizeof(text), "\t%s %s", key, value);
	if (*insert_at > 0 && t->lines[*insert_at - 1].eol[0] == 0)
		t->lines[*insert_at - 1].eol = t->eol;  // the file's last line had no ending
	mat_text_insert(t, *insert_at, Z_CopyString(text), strlen(text), t->eol, true);
	(*insert_at)++;
	(*end)++;
}

// (t) over (path), through path.tmp, keeping the version it replaces as path.bak
static bool mat_text_write(const mat_text_t* t, const char* path)
{
	char tmp[MAX_OSPATH], bak[MAX_OSPATH];
	if (Q_concat(tmp, sizeof(tmp), path, ".tmp") >= sizeof(tmp)
		|| Q_concat(bak, sizeof(bak), path, ".bak") >= sizeof(bak))
		return false;

	FILE* f = fopen(tmp, "wb");
	if (!f)
	{
		Com_WPrintf("Cannot write '%s': %s\n", tmp, Q_ErrorString(Q_ERRNO));
		return false;
	}

	bool ok = true;
	for (int i = 0; i < t->count && ok; i++)
	{
		const mat_line_t* l = t->lines + i;
		size_t eol_len = strlen(l->eol);
		if (l->len && fwrite(l->text, 1, l->len, f) != l->len)
			ok = false;
		if (eol_len && fwrite(l->eol, 1, eol_len, f) != eol_len)
			ok = false;
	}
	if (fclose(f) != 0)
		ok = false;
	if (!ok)
	{
		Com_WPrintf("Cannot write '%s'\n", tmp);
		remove(tmp);
		return false;
	}

	remove(bak);
	if (rename(path, bak) != 0)
	{
		Com_WPrintf("Cannot replace '%s' (is it open in another program?): %s\n", path, Q_ErrorString(Q_ERRNO));
		remove(tmp);
		return false;
	}
	if (rename(tmp, path) != 0)
	{
		Com_WPrintf("Cannot replace '%s': %s\n", path, Q_ErrorString(Q_ERRNO));
		rename(bak, path);
		return false;
	}
	return true;
}

// The definition a live material was made from, the way MAT_Find and
// 'mat reload' pick it: a wall takes its map's .mat first
static pbr_material_t* live_material_definition(const pbr_material_t* mat)
{
	pbr_material_t* matdef = NULL;
	if (mat->image_type == IT_WALL)
		matdef = find_material_sorted(mat->name, r_map_materials, num_map_materials);
	if (!matdef)
		matdef = find_global_definition(mat->name);
	return matdef;
}

/* A MATERIAL WITH NO .mat ENTRY GETS ONE WHEN IT IS SAVED. It was generated from
   its texture and sidecars, and 'mat save' used to skip it with one console
   line while mat author's status read "saved 2 map(s)": the painted PNGs were on
   disk, nothing named them, and the next start drew the material without them.
   Matt, 2026-11-26: the Team Arena nailgun painted and saved twice, gone both
   times - quake3.mat was written from the retail paks only, so no Team Arena
   texture has an entry.
   The entry goes at the end of its game's main file, the way load_material_file
   finds it: quake3.mat (baseq3) for Quake III and Team Arena, quake1.mat (id1)
   for Quake 1 - the names images.c's Quake 1 loaders answer to - doom3.mat (the
   rerelease's materials/) for Doom 3, and otherwise
   rerelease.mat, or baseq2.mat outside the rerelease. NULL when none of them is a
   loose file, or (mat) is an instance (create_instance always writes its entry). */
static const char* new_entry_matfile(const pbr_material_t* mat)
{
	static const char* const quake3[] = { "materials/quake3.mat", NULL };
	static const char* const quake1[] = { "materials/quake1.mat", NULL };
	static const char* const quake2[] = { "materials/rerelease.mat", "materials/baseq2.mat", NULL };
	// Doom 3's (images.c names them doom3/... and d3xp/...): their own file in
	// the rerelease's materials/, else with Quake II's
	static const char* const doom3[] = { "materials/doom3.mat", "materials/rerelease.mat", "materials/baseq2.mat", NULL };

	if (instance_separator(mat->name))
		return NULL;

	const char* const* list = quake2;
	if (MAT_IsQuake3(mat))
		list = quake3;
	else if (!Q_strncasecmp(mat->name, "doom3/", 6) || !Q_strncasecmp(mat->name, "d3xp/", 5))
		list = doom3;
	else if (!Q_strncasecmp(mat->name, "textures/q1/", 12) || !Q_strncasecmp(mat->name, "progs/", 6)
		|| !Q_strncasecmp(mat->name, "id1/", 4))
		list = quake1;

	for (; *list; list++)
	{
		char path[MAX_OSPATH];
		if (material_file_real_path(*list, path, sizeof(path)) == FS_REALPATH_DISK)
			return *list;
	}
	return NULL;
}

// a new, empty entry for (name) at the end of (t): its header line, the first
// line of its settings and the line after them, as mat_text_find_entry gives them
static void mat_text_append_entry(mat_text_t* t, const char* name, int* header, int* first, int* end)
{
	if (t->count > 0 && t->lines[t->count - 1].eol[0] == 0)
		t->lines[t->count - 1].eol = t->eol;  // the file's last line had no ending

	char text[MAX_QPATH + 128];
	mat_text_insert(t, t->count, Z_CopyString(""), 0, t->eol, true);
	Q_snprintf(text, sizeof(text), "# %s had no entry: written by 'mat save' / mat author", name);
	mat_text_insert(t, t->count, Z_CopyString(text), strlen(text), t->eol, true);
	Q_snprintf(text, sizeof(text), "%s:", name);
	mat_text_insert(t, t->count, Z_CopyString(text), strlen(text), t->eol, true);

	*header = t->count - 1;
	*first = *end = t->count;
}

// something typed in the console that 'mat save' has not written: an attribute,
// or one of its Quake III stages' settings (q3stages.h)
static bool material_unsaved(const pbr_material_t* mat)
{
	return mat->console_fields || vkpt_q3_stage_unsaved(mat->name);
}

// " texture_metallic metalness_factor": the attributes typed in the console
// and not yet saved (console_fields), each with a leading space
static void material_console_field_names(const pbr_material_t* mat, char* out, size_t size)
{
	out[0] = 0;
	for (int i = 0; i < c_NumAttributes; i++)
	{
		if (mat->console_fields & (1ull << c_Attributes[i].index))
		{
			Q_strlcat(out, " ", size);
			Q_strlcat(out, c_Attributes[i].name, size);
		}
	}
}

// Every changed material defined in (source_matfile), written into it in one go.
// (tried) marks the materials dealt with, saved or not; (new_entry) the ones with
// no entry before, which get one at the end of the file (new_entry_matfile).
static int save_changes_to_file(const char* source_matfile, uint8_t* tried, const uint8_t* new_entry)
{
	char path[MAX_OSPATH];
	int where = material_file_real_path(source_matfile, path, sizeof(path));

	if (where != FS_REALPATH_DISK)
	{
		for (int i = 0; i < MAX_PBR_MATERIALS; i++)
		{
			pbr_material_t* mat = r_materials + i;
			if (!mat->registration_sequence || !material_unsaved(mat) || tried[i] || strcmp(mat->source_matfile, source_matfile) != 0)
				continue;
			tried[i] = 1;
			if (where == FS_REALPATH_PACK)
				Com_WPrintf("%s: not saved - %s is inside %s. Copy it out of the pack first.\n",
					mat->name, source_matfile, material_short_path(path));
			else
				Com_WPrintf("%s: not saved - %s is no longer on disk.\n", mat->name, source_matfile);
		}
		return 0;
	}

	const char* shown = material_short_path(path);

	FILE* f = fopen(path, "rb");
	if (!f)
	{
		Com_WPrintf("Cannot read '%s': %s\n", shown, Q_ErrorString(Q_ERRNO));
		return 0;
	}
	fseek(f, 0, SEEK_END);
	long size = ftell(f);
	fseek(f, 0, SEEK_SET);
	char* buf = Z_Malloc(size > 0 ? (size_t)size : 1);
	size_t got = size > 0 ? fread(buf, 1, (size_t)size, f) : 0;
	fclose(f);
	if (size < 0 || got != (size_t)size)
	{
		Com_WPrintf("Cannot read '%s'\n", shown);
		Z_Free(buf);
		return 0;
	}

	mat_text_t text;
	mat_text_parse(&text, buf, got);

	// the materials written into (text), to finish off once it is on disk
	static int pending[MAX_PBR_MATERIALS];
	int num_pending = 0;

	Com_Printf("%s:\n", shown);

	for (int i = 0; i < MAX_PBR_MATERIALS; i++)
	{
		pbr_material_t* mat = r_materials + i;
		if (!mat->registration_sequence || !material_unsaved(mat) || tried[i] || strcmp(mat->source_matfile, source_matfile) != 0)
			continue;
		tried[i] = 1;

		int header, first, end, group_size;
		if (!mat_text_find_entry(&text, definition_entry_name(mat->name), mat->source_line, &header, &first, &end, &group_size))
		{
			if (!new_entry[i])
			{
				Com_WPrintf("  %s: not saved - its entry is not in the file any more. 'mat save <file>' "
					"writes it to a file of its own.\n", mat->name);
				continue;
			}
			mat_text_append_entry(&text, mat->name, &header, &first, &end);
			group_size = 1;
			Com_Printf("  %s: had no entry - a new one at the end\n", mat->name);
		}

		// a new line goes after the entry's last setting, or else after the
		// comments and stage lines right under its header
		int insert_at = -1;
		char line[1024];
		char *a, *b;
		for (int l = first; l < end; l++)
		{
			if (mat_line_kind(text.lines + l, line, &a, &b, NULL) == MATLINE_SETTING)
				insert_at = l + 1;
		}
		if (insert_at < 0)
		{
			insert_at = first;
			while (insert_at < end && mat_line_kind(text.lines + insert_at, line, &a, &b, NULL) != MATLINE_BLANK)
				insert_at++;
		}

		char list[512] = "";
		for (int k = 0; k < c_NumAttributes; k++)
		{
			const struct MaterialAttribute* attr = c_Attributes + k;
			if (!(mat->console_fields & (1ull << attr->index)))
				continue;

			char value[1024];   // a texture path, or split_faces' list
			if (!format_attribute_value(mat, attr->index, value, sizeof(value)))
				continue;

			mat_text_set_setting(&text, first, &end, &insert_at, attr->name, value);
			Q_strlcat(list, list[0] ? ", " : "", sizeof(list));
			Q_strlcat(list, attr->name, sizeof(list));
			Q_strlcat(list, " ", sizeof(list));
			Q_strlcat(list, value, sizeof(list));
		}

		// its Quake III stages' settings, "stage2_roughness_override 0.8"
		char stage_key[64], stage_value[MAX_IMAGE_PATH];
		for (int k = 0; vkpt_q3_stage_unsaved_get(mat->name, k, stage_key, sizeof(stage_key),
			stage_value, sizeof(stage_value)); k++)
		{
			mat_text_set_setting(&text, first, &end, &insert_at, stage_key, stage_value);
			Q_strlcat(list, list[0] ? ", " : "", sizeof(list));
			Q_strlcat(list, stage_key, sizeof(list));
			Q_strlcat(list, " ", sizeof(list));
			Q_strlcat(list, stage_value, sizeof(list));
		}

		Com_Printf("  %s (line %d): %s\n", mat->name, header + 1, list);
		if (group_size > 1)
			Com_Printf("    that entry is shared by %d materials: it changes for all of them ('mat reload' shows them now)\n",
				group_size);

		pending[num_pending++] = i;
	}

	int saved = 0;
	uint32_t defs_added = 0;
	if (num_pending > 0 && mat_text_write(&text, path))
	{
		for (int p = 0; p < num_pending; p++)
		{
			pbr_material_t* mat = r_materials + pending[p];

			/* The definition too, which is where the next map, or this material's
			   next registration, takes its values from - the global table is
			   only re-read by 'mat reload', so without this a saved change
			   would seem to come undone on a map change. */
			pbr_material_t* matdef = live_material_definition(mat);
			int header, first, end, group_size;
			uint32_t line = mat->source_line;
			if (mat_text_find_entry(&text, mat->name, mat->source_line, &header, &first, &end, &group_size))
				line = (uint32_t)header + 1;  // lines added above it moved it down

			/* A new entry: a new definition, as load_material_file would read it -
			   a tuning-only one (no texture_base), so what it leaves unsaid still
			   comes from the texture, its sidecars and its shader. Built past the
			   table's end, out of the binary searches' sight, and sorted in
			   once the file is done. */
			if (!matdef && new_entry[pending[p]] && num_global_materials + defs_added < MAX_PBR_MATERIAL_DEFS)
			{
				matdef = r_global_materials + num_global_materials + defs_added++;
				MAT_Reset(matdef);
				Q_strlcpy(matdef->name, mat->name, sizeof(matdef->name));
				char game_path[MAX_OSPATH];
				matdef->image_flags = (is_game_custom()
					&& FS_RealPath(source_matfile, FS_PATH_GAME, game_path, sizeof(game_path)) != FS_REALPATH_NONE)
					? IF_SRC_GAME : IF_SRC_BASE;
				matdef->registration_sequence = registration_sequence;
				Q_strlcpy(matdef->source_matfile, source_matfile, sizeof(matdef->source_matfile));
				matdef->source_line = line;
			}

			for (int k = 0; k < c_NumAttributes; k++)
			{
				const struct MaterialAttribute* attr = c_Attributes + k;
				char value[1024];   // a texture path, or split_faces' list
				if (!(mat->console_fields & (1ull << attr->index)) || !format_attribute_value(mat, attr->index, value, sizeof(value)))
					continue;
				if (matdef && !strcmp(matdef->source_matfile, source_matfile))
					set_material_attribute(matdef, attr->name, value, source_matfile, line, NULL);
			}

			mat->source_line = line;
			if (matdef && !strcmp(matdef->source_matfile, source_matfile) && !strcmp(matdef->name, mat->name))
				matdef->source_line = line;
			mat->console_fields = 0;

			// the stage settings into the scope of the file they went to, so a
			// map change keeps them before the next 'mat reload' reads them
			vkpt_q3_stage_saved(mat->name,
				matdef && matdef >= r_map_materials && matdef < r_map_materials + MAX_PBR_MATERIALS);
			saved++;
		}

		if (defs_added)
		{
			num_global_materials += defs_added;
			sort_and_deduplicate_materials(r_global_materials, &num_global_materials);
		}
	}

	mat_text_free(&text);
	Z_Free(buf);
	return saved;
}

// The changed materials written into their .mat files; how many were not
static int save_to_source_files(void)
{
	static uint8_t tried[MAX_PBR_MATERIALS], new_entry[MAX_PBR_MATERIALS];
	memset(tried, 0, sizeof(tried));
	memset(new_entry, 0, sizeof(new_entry));

	int saved = 0, changed = 0;
	char no_entry[512] = "";
	int num_no_entry = 0;

	/* Counted before anything is written: a save writes every changed material
	   of that file and marks them saved, so counting in the loop below missed
	   the ones a save had already done - "Saved 2 of 1 changed material"
	   (Matt, 2026-11-18: m_shell and medkit_sphere, both in quake3.mat). */
	for (int i = 0; i < MAX_PBR_MATERIALS; i++)
		if (r_materials[i].registration_sequence && material_unsaved(r_materials + i))
			changed++;

	/* The ones with no entry are given their file first (new_entry_matfile), so
	   each file is written once, its .bak the version from before this save. */
	for (int i = 0; i < MAX_PBR_MATERIALS; i++)
	{
		pbr_material_t* mat = r_materials + i;
		if (!mat->registration_sequence || !material_unsaved(mat) || mat->source_matfile[0])
			continue;
		const char* file = new_entry_matfile(mat);
		if (!file)
			continue;
		Q_strlcpy(mat->source_matfile, file, sizeof(mat->source_matfile));
		mat->source_line = 0;
		new_entry[i] = 1;
	}

	for (int i = 0; i < MAX_PBR_MATERIALS; i++)
	{
		pbr_material_t* mat = r_materials + i;
		if (!mat->registration_sequence || !material_unsaved(mat))
			continue;
		if (tried[i])
			continue;

		if (!mat->source_matfile[0])
		{
			tried[i] = 1;
			if (num_no_entry++ < 6)
			{
				Q_strlcat(no_entry, no_entry[0] ? ", " : "", sizeof(no_entry));
				Q_strlcat(no_entry, mat->name, sizeof(no_entry));
			}
			continue;
		}

		saved += save_changes_to_file(mat->source_matfile, tried, new_entry);
	}

	// a new entry that could not be written: no entry still, as before the save
	for (int i = 0; i < MAX_PBR_MATERIALS; i++)
	{
		pbr_material_t* mat = r_materials + i;
		if (new_entry[i] && material_unsaved(mat))
		{
			mat->source_matfile[0] = 0;
			mat->source_line = 0;
		}
	}

	if (changed == 0)
	{
		Com_Printf("Nothing to save: no material was changed with 'mat <attribute> <value>' since it was loaded.\n");
		return 0;
	}

	if (num_no_entry > 0)
		Com_WPrintf("%d changed material%s with no .mat entry and no .mat file to give it one, not saved: %s%s - "
			"'mat save <file>' writes those.\n",
			num_no_entry, num_no_entry == 1 ? "" : "s", no_entry, num_no_entry > 6 ? ", ..." : "");

	Com_Printf("Saved %d of %d changed material%s (each file's old version is kept as .bak).\n",
		saved, changed, changed == 1 ? "" : "s");
	return changed - saved;
}

void MAT_ChangeMap(const char* map_name)
{
	/* THE SAME MAP RELOADING IS NOT A MAP CHANGE. Every CL_PrepRefresh rebuilds
	   the world and lands here - including the one 'mat <attr>' triggers for
	   RELOAD_MAP attributes (is_light, kind, curved_water) so the light list and
	   BLAS pick the edit up. On a map with its own .mat the reset below then
	   re-created every wall material from disk and threw that very edit away,
	   so 'mat is_light 1' appeared to do nothing. Re-reading the files on
	   request is 'mat reload', which reloads them itself. */
	if (map_name && current_map_name[0] && !Q_stricmp(map_name, current_map_name))
	{
		same_map_reload = true;     // MAT_KeepD3Remaps
		return;
	}
	same_map_reload = false;

	Q_strlcpy(current_map_name, map_name ? map_name : "", sizeof(current_map_name));

	// clear the old map-specific materials
	uint32_t old_map_materails = num_map_materials;
	if (num_map_materials > 0) {
		memset(r_map_materials, 0, sizeof(pbr_material_t) * num_map_materials);
	}

	// load the new materials
	vkpt_q3_stage_override_clear(Q3SS_SCOPE_MAP);
	vkpt_q3_light_cache_clear();
	char map_name_no_ext[MAX_QPATH];
	truncate_extension(map_name, map_name_no_ext, sizeof(map_name_no_ext));
	char file_name[MAX_QPATH];
	Q_snprintf(file_name, sizeof(file_name), "%s.mat", map_name_no_ext);
	num_map_materials = load_material_file(file_name, r_map_materials, MAX_PBR_MATERIALS);
	if (num_map_materials > 0) {
		// find_material_sorted binary-searches this table. Unsorted, an entry
		// that comes after one with a larger name was never found.
		sort_and_deduplicate_materials(r_map_materials, &num_map_materials);
		Com_Printf("Loaded %d materials from %s\n", num_map_materials, file_name);
	}

	// if there are any overrides now or there were some overrides before,
	// unload all wall materials to re-initialize them with the overrides
	if (old_map_materails > 0 || num_map_materials > 0)
	{
		for (uint32_t i = 0; i < MAX_PBR_MATERIALS; i++)
		{
			pbr_material_t* mat = r_materials + i;

			if (mat->registration_sequence && mat->image_type == IT_WALL)
			{
				// remove the material from the hash table
				List_Remove(&mat->entry);

				// invalidate the material entry
				MAT_Reset(mat);
			}
		}
	}
}

static void load_material_image(image_t** image, const char* filename, pbr_material_t* mat, imagetype_t type, imageflags_t flags)
{
	// another material's solid stand-in, "...chrome_metal*M1.wal": no file
	if (solid_tag_index(filename) >= 0) {
		*image = load_solid_by_name(filename, mat, type);
		return;
	}

	*image = IMG_Find(filename, type, flags | IF_EXACT | (mat->image_flags & IF_SRC_MASK));
	if (*image == R_NOTEXTURE) {
		/* Also try inexact loading in case of an override texture.
		 * Useful for games that ship a texture in a different directory
		 * (compared to the baseq2 location): the override is still picked
		 * up, but if the same path is written to a materials file, a
		 * warning is emitted, since overrides are in generally in baseq2. */
		if(strncmp(filename, "overrides/", 10) == 0)
			*image = IMG_Find(filename, type, flags | IF_EXACT);
	}

	/* A path into materialDev/ names a copy of a pak file at the pak's own path
	   (quake3.mat names one for every Quake III texture). Only the edited copies
	   are in git, so with the copy missing, the pak file it was made from is the
	   same picture - the health crosses' texture_emissive envmap*.jpg, which the
	   material has no other glow to fall back on for. Nothing else missing
	   changes here: the callers leave the material as it is without the line. */
	if (*image == R_NOTEXTURE && !Q_strncasecmp(filename, "materialDev/", 12) && filename[12]) {
		const char* pak_name = filename + 12;

		load_material_image(image, pak_name, mat, type, flags);

		/* A QUAKE 1 PICTURE HAS NO FILE AT THAT PATH: the engine cuts it out of
		   the user's paks (images.c load_q1_texture, load_q1_model_image) -
		   a wall from its map, a skin from its .mdl or rerelease .lmp, and
		   <name>_light from their fullbright colours. id1/materials/quake1.mat
		   names materialDev copies of those, which tools/q1matdev.py extracts
		   from the paks and git does not carry (id's pixels; the release
		   ships only the edited ones). The exact search above never reaches
		   the pak loaders, so without the copies every skin's named glow -
		   eyes, flames, a Quad's shine - was lost. Not exact here: the
		   loaders make the same picture the copy holds. */
		if (*image == R_NOTEXTURE && (!Q_strncasecmp(pak_name, "textures/q1/", 12) ||
		                              !Q_strncasecmp(pak_name, "progs/", 6) ||
		                              !Q_strncasecmp(pak_name, "id1/", 4)))
			*image = IMG_Find(pak_name, type, flags & ~IF_EXACT);
	}
}

/*
=================
player_skin_map

PLAYER SKINS SHARE ONE SET OF SURFACE MAPS PER MODEL, AND ANY SKIN MAY REPLACE
ONE OF THEM.

Every skin of a player model wears the same UV layout, so rerelease.mat points
all of a model's skin entries at one body_n / body_rough / body_metallic in
materialDev/players/<model>/. A skin that needs its own map - one variant that
is metal where the others are cloth - drops it beside its own base texture,
named after it (grunt_metallic.tga next to grunt.tga), and that file is used
instead of the shared one with no .mat edit. Players only: every other entry
that names a texture_base still describes its textures exactly as written.

Returns (shared) unless (mat_name) is players/<model>/<skin>, and
<base_file without extension><suffix>.tga exists.
=================
*/
static const char* player_skin_map(const char* mat_name, const char* base_file,
	const char* shared, const char* suffix, char* buffer, size_t size)
{
	const char* slash;
	char stem[MAX_IMAGE_PATH];

	if (strncmp(mat_name, "players/", 8) || !base_file[0])
		return shared;

	slash = strchr(mat_name + 8, '/');
	if (!slash || slash == mat_name + 8 || strchr(slash + 1, '/'))
		return shared;

	truncate_extension(base_file, stem, sizeof(stem));
	if (Q_snprintf(buffer, size, "%s%s.tga", stem, suffix) >= size || !FS_FileExists(buffer))
		return shared;

	return buffer;
}

static qboolean game_image_identical_to_base(const char* name)
{
	/* Check if a game image is actually different from the base version,
	   as some games (eg rogue) ship image assets that are identical to the
	   baseq2 version.
	   If that is the case, ignore the game image, and just use everything
	   from baseq2, especially overides/other images. */
	qboolean result = false;

	qhandle_t base_file = -1, game_file = -1;
	if((FS_OpenFile(name, &base_file, FS_MODE_READ | FS_PATH_BASE | FS_BUF_NONE) >= 0)
		&& (FS_OpenFile(name, &game_file, FS_MODE_READ | FS_PATH_GAME | FS_BUF_NONE) >= 0))
	{
		int64_t base_len = FS_Length(base_file), game_len = FS_Length(game_file);
		if(base_len == game_len)
		{
			char *base_data = FS_Malloc(base_len);
			char *game_data = FS_Malloc(game_len);
			if(FS_Read(base_data, base_len, base_file) >= 0
				&& FS_Read(game_data, game_len, game_file) >= 0)
			{
				result = memcmp(base_data, game_data, base_len) == 0;
			}
			Z_Free(base_data);
			Z_Free(game_data);
		}
	}
	if (base_file >= 0)
		FS_CloseFile(base_file);
	if (game_file >= 0)
		FS_CloseFile(game_file);

	return result;
}

/* QUAKE 1 FENCES ARE CUT OUT (pt_q1_fence_mask, as a material loads). A '{'
   texture's palette index 255 is see-through - images.c q1_expand_pixels gives
   it alpha 0 and a solid neighbour's colour, palette 0 (black) where there is
   none - but the path tracer cuts a surface out only where its material has a
   mask image (bsp_mesh.c filter_static_masked), and a fence's had none: every
   fence was drawn solid. Matt, 2026-12-10, Call of the Machine's map5: "I am
   not sure this is working correctly" - the gallery grates ({galler1_1, 88%
   see-through) black between the bars - and "Also this decal": the rune
   scribble ({mg_scrib1, 71%) a black square on the wall. The mask is made from
   the colour image's alpha, as a Quake III alphaFunc's is - the engine's own
   copy, or an entry's texture_base PNG when that has alpha. Not over a mask the
   entry names. 0 = solid, as before (at the material's next load). */
static void q1_fence_mask(pbr_material_t* mat)
{
	if (MAT_SPECIFIED(mat, MAT_TEXTURE_MASK) || mat->image_mask || !mat->image_base)
		return;
	if (Q_strncasecmp(mat->name, "textures/q1/{", 13))
		return;
	if (!(mat->image_base->flags & IF_TRANSPARENT))
		return;
	if (!Cvar_Get("pt_q1_fence_mask", "1", 0)->integer)
		return;
	mat->image_mask = vkpt_alpha_mask_texture(mat->image_base, Q3ALPHA_GE128);
	if (mat->image_mask)
		Q_strlcpy(mat->filename_mask, mat->image_mask->name, sizeof(mat->filename_mask));
}

/*
=================
autodetect_material_textures

Fills the texture slots of (mat) from files sitting next to the base texture -
<name>_n, <name>_rough, <name>_metallic, <name>_light, and <name>_glow for the
rerelease's md5 skins. This is what makes a texture with no material definition
at all still render with its normal and PBR maps.

It also runs for a definition that does not name a texture_base, i.e. one that
only tunes scalars (see MAT_Find), so a slot is only ever filled when the
definition did not state it. A NULL (name) means the caller already has the
base image and wants only the sidecars re-detected - 'mat reload' does that,
because IMG_Find needs the name WITH its extension and only the registration
path still has it. That keeps an explicit texture_normals - and an
explicit "texture_normals 0", which means "this material has none" - winning
over whatever happens to be lying beside the texture.
=================
*/
/* A slot no sidecar fills is EMPTY - its name too. On 'mat reload' the slot can
   still carry a path typed in the console and dropped with the rest of the
   unsaved changes; clearing only the image left 'mat print' showing that path
   as "(NOT LOADED)", which reads as a broken file rather than a lost edit
   (Matt's anarki_g_metal.png, a fine 16-bit PNG, 2026-11-18). */
static void clear_detected_slot(image_t** image, char* filename)
{
	*image = NULL;
	filename[0] = 0;
}

// Whether a stage of `material` names a surface map of its own (mat
// stage<N>_texture_roughness / _metallic / _normals, from any scope): the
// "basic diffuse" rule below counts those as the material's own maps. Sets
// *metallic for a metallic one.
static bool q3_stages_name_maps(const char* material, bool* metallic)
{
	bool any = false;

	*metallic = false;
	for (int i = 0; i < Q3P_MAX_STAGES; i++)
	{
		q3stagesettings_t s;
		if (!vkpt_q3_stage_settings(material, i, &s))
			continue;
		if (s.set & (1u << Q3SS_TEXTURE_METALLIC))
			*metallic = any = true;
		if (s.set & ((1u << Q3SS_TEXTURE_ROUGHNESS) | (1u << Q3SS_TEXTURE_NORMALS)))
			any = true;
	}
	return any;
}

/* A MAP TYPED IN TAKES A SURFACE OFF "BASIC DIFFUSE". The rule at the end of
   autodetect_material_textures runs when the material loads: no normal,
   roughness or metallic map, so specular_factor 0 (and metalness_factor 0). A
   map typed in afterwards loaded and changed nothing, because the zero stayed.
   That was Matt's BFG (models/weapons2/bfg/bfg) given bfg_rough.tga, as
   texture_roughness and as stage1's own, 2026-11-18: specular 0, so no
   reflection for the roughness to act on. The next load, with the map in the
   entry, keeps specular 1; this does the same now. Not over a value the entry
   or the console states, and metalness only for a metallic map. */
static void material_revive_specular(pbr_material_t* mat, bool metallic_map)
{
	if (!MAT_SPECIFIED(mat, MAT_SPECULAR_FACTOR) && mat->specular_factor == 0.f)
	{
		mat->specular_factor = 1.f;
		Com_Printf("  specular_factor 0 -> 1: it had been zeroed at load for having no maps\n");
	}
	if (metallic_map && !MAT_SPECIFIED(mat, MAT_METALNESS_FACTOR) && mat->metalness_factor == 0.f)
	{
		mat->metalness_factor = 1.f;
		Com_Printf("  metalness_factor 0 -> 1: it had been zeroed at load for having no maps\n");
	}
}

static void autodetect_material_textures(pbr_material_t* mat, const char* name, const char* mat_name_no_ext,
	imagetype_t type, imageflags_t flags)
{
	char file_name[MAX_IMAGE_PATH];

	if (name && !MAT_SPECIFIED(mat, MAT_TEXTURE_BASE))
	{
		mat->image_base = IMG_Find(name, type, flags | IF_SRGB);
		mat->original_width = mat->image_base->width;
		mat->original_height = mat->image_base->height;
		if (mat->image_base == R_NOTEXTURE)
			mat->image_base = NULL;
		else
			Q_strlcpy(mat->filename_base, mat->image_base->filepath, sizeof(mat->filename_base));
	}

	if (!MAT_SPECIFIED(mat, MAT_TEXTURE_NORMALS))
	{
		Q_snprintf(file_name, sizeof(file_name), "%s_n.tga", mat_name_no_ext);
		mat->image_normals = IMG_Find(file_name, type, flags);
		if (mat->image_normals == R_NOTEXTURE)
			clear_detected_slot(&mat->image_normals, mat->filename_normals);
		else
			Q_strlcpy(mat->filename_normals, mat->image_normals->filepath, sizeof(mat->filename_normals));
	}

	// RTX-Remix style sidecars: drop <name>_rough / <name>_metallic next to
	// the base texture and they are picked up with no .mat entry at all
	if (!MAT_SPECIFIED(mat, MAT_TEXTURE_ROUGHNESS))
	{
		Q_snprintf(file_name, sizeof(file_name), "%s_rough.tga", mat_name_no_ext);
		mat->image_roughness = IMG_Find(file_name, type, flags);
		if (mat->image_roughness == R_NOTEXTURE)
			clear_detected_slot(&mat->image_roughness, mat->filename_roughness);
		else
			Q_strlcpy(mat->filename_roughness, mat->image_roughness->filepath, sizeof(mat->filename_roughness));
	}

	if (!MAT_SPECIFIED(mat, MAT_TEXTURE_METALLIC))
	{
		Q_snprintf(file_name, sizeof(file_name), "%s_metallic.tga", mat_name_no_ext);
		mat->image_metallic = IMG_Find(file_name, type, flags);
		if (mat->image_metallic == R_NOTEXTURE)
			clear_detected_slot(&mat->image_metallic, mat->filename_metallic);
		else
			Q_strlcpy(mat->filename_metallic, mat->image_metallic->filepath, sizeof(mat->filename_metallic));
	}

	if (!MAT_SPECIFIED(mat, MAT_TEXTURE_HEIGHT))
	{
		Q_snprintf(file_name, sizeof(file_name), "%s_height.tga", mat_name_no_ext);
		mat->image_height = IMG_Find(file_name, type, flags);
		if (mat->image_height == R_NOTEXTURE)
			clear_detected_slot(&mat->image_height, mat->filename_height);
		else
			Q_strlcpy(mat->filename_height, mat->image_height->filepath, sizeof(mat->filename_height));
	}

	if (!MAT_SPECIFIED(mat, MAT_TEXTURE_EMISSIVE))
	{
		Q_snprintf(file_name, sizeof(file_name), "%s_light.tga", mat_name_no_ext);
		mat->image_emissive = IMG_Find(file_name, type, flags | IF_SRGB);
		if (mat->image_emissive == R_NOTEXTURE)
			clear_detected_slot(&mat->image_emissive, mat->filename_emissive);
		else
			Q_strlcpy(mat->filename_emissive, mat->image_emissive->filepath, sizeof(mat->filename_emissive));

		// The rerelease calls its emissive maps "_glow" rather than "_light" and
		// ships one beside nearly every md5/ skin.
		//
		// This is deliberately NOT a general fallback. 1571 _glow.png files
		// exist under rerelease/ + baseq2/ and only 143 are under md5/; of the
		// rest, 509 have no material definition and are mostly textures/e1u1
		// wall lights. Accepting the suffix everywhere would silently turn all
		// of them into light sources and relight every map - see
		// [[q2rtx-material-defs]]: a material change is never neutral.
		if (!mat->image_emissive && strstr(mat_name_no_ext, "/md5/"))
		{
			Q_snprintf(file_name, sizeof(file_name), "%s_glow.png", mat_name_no_ext);
			mat->image_emissive = IMG_Find(file_name, type, flags | IF_SRGB);
			if (mat->image_emissive == R_NOTEXTURE)
				mat->image_emissive = NULL;
			else
			{
				// a _glow map masks with alpha; Q2RTX masks with RGB
				vkpt_fold_emissive_alpha(mat->image_emissive);
				Q_strlcpy(mat->filename_emissive, mat->image_emissive->filepath, sizeof(mat->filename_emissive));
			}
		}
	}

	// If there is no normals/metalness image, assume that the material is a
	// basic diffuse one - unless the definition asked for these itself, in
	// which case zeroing them throws away the only thing it said.
	//
	// A dedicated _metallic / _rough map counts as asking: the shader reads
	// metallic = sample * metalness_factor, so zeroing the factor here threw a
	// metallic map away whenever the texture had no normal map beside it.
	//
	// "Has a map" has to include one the entry only NAMES. On a cold load
	// MAT_Find runs this before it loads the entry's texture_roughness /
	// texture_metallic, so the images are still NULL here and a tuning-only
	// md5 entry with both maps came up specular 0 / metalness 0 - and
	// MAT_InheritScalars then (rightly) refused to inherit over its own maps.
	// 'mat reload' loads the named maps first, which is why it looked right
	// while being tuned and wrong from the next map load on.
	// (Only a name the definition states: a reload refreshes specified_fields
	// but leaves the old filename in a slot the entry has stopped naming.)
	//
	// A Quake III stage's own map counts too (q3_stages_name_maps): the BFG
	// with stage1_texture_roughness alone came up specular 0 every load.
	bool stage_metallic;
	const bool stage_maps = q3_stages_name_maps(mat->name, &stage_metallic);
	const bool has_roughness = mat->image_roughness
		|| (MAT_SPECIFIED(mat, MAT_TEXTURE_ROUGHNESS) && mat->filename_roughness[0]) || stage_maps;
	const bool has_metallic = mat->image_metallic
		|| (MAT_SPECIFIED(mat, MAT_TEXTURE_METALLIC) && mat->filename_metallic[0]) || stage_metallic;

	if (!mat->image_normals)
	{
		if (!MAT_SPECIFIED(mat, MAT_SPECULAR_FACTOR) && !has_roughness && !has_metallic)
			mat->specular_factor = 0.f;
		if (!MAT_SPECIFIED(mat, MAT_METALNESS_FACTOR) && !has_metallic)
			mat->metalness_factor = 0.f;
	}
}

/*
=================
MAT_InheritScalars

Copies the layout-INDEPENDENT tuning of one material definition onto another
material.

This exists for the rerelease's MD5 models. Their meshes are re-unwrapped, so
none of Q2RTX's hand-authored PBR *textures* can be reused - measured across
seven models, the MD5 and MD2 texture coordinates for the same surface point
disagree by ~0.6 of the UV range, which is the same as two unrelated layouts.
What survives a re-unwrap is everything that is not a texture lookup: how bright
the base is, how rough the surface is, how much its emissive counts. Without
this an MD5 model renders at base_factor 1.0 against the classic model's 1.5 to
2.5, i.e. visibly darker than the MD2 it replaces.

Textures, and anything that names one, are deliberately NOT copied.

EXCEPT that roughness_override and specular_factor are not really tuning when
the classic material has no PBR maps to tune. Every one of the 140 .mat entries
carrying "roughness_override 1" pairs it with "specular_factor 0", and it means
"this MD2 has no roughness map, render it fully diffuse" - the MD2 UVs cannot
address one, so there was never anything else to say. Inheriting that pair onto
an MD5 material that DOES have its own _rough.tga sidecar pins
roughness = max(sampled, 1) = 1 in get_material() and zeroes the specular lobe,
which silently discarded all 55 baked MD5 roughness maps in the tree: the image
loaded, bound, and sampled, and the result was thrown away. So skip those two
when this material brought its own roughness map. A material with no sidecar
inherits exactly as before.
=================
*/
void MAT_InheritScalars(pbr_material_t* mat, const char* source_name)
{
	char source_no_ext[MAX_QPATH];
	const pbr_material_t* src;

	if (!mat || !source_name || !*source_name)
		return;

	truncate_extension(source_name, source_no_ext, sizeof(source_no_ext));
	Q_strlwr(source_no_ext);

	// remembered so that 'mat reload' can re-apply this - see
	// material_reapply_definition. Safe when source_name IS inherit_source.
	Q_strlcpy(mat->inherit_source, source_no_ext, sizeof(mat->inherit_source));

	src = find_material_sorted(source_no_ext, r_global_materials, num_global_materials);
	if (!src)
		return;

	// MAT_Find has already run the sidecar lookup, so these are set by now
	const bool has_own_roughness = (mat->image_roughness != NULL);
	const bool has_own_metallic = (mat->image_metallic != NULL);

	// Anything the MD5 skin's own definition states wins over the classic
	// material: writing "specular_factor 3" against the md5 skin is a
	// deliberate statement about that skin, and inheriting over it made the
	// entry look like it did nothing.
#define INHERIT(attr, field) do { if (!MAT_SPECIFIED(mat, attr)) mat->field = src->field; } while (0)

	INHERIT(MAT_BUMP_SCALE, bump_scale);
	if (!has_own_roughness) {
		INHERIT(MAT_ROUGHNESS_OVERRIDE, roughness_override);
		INHERIT(MAT_SPECULAR_FACTOR, specular_factor);
	}
	// same trap on the metallic side: get_material() computes
	// metallic = sampled * metalness_factor, so inheriting the classic
	// "metalness_factor 0" (1911 .mat entries say it, meaning "the MD2 has no
	// metallic map, ignore the normal map's alpha") multiplies an MD5's own
	// baked _metallic.tga away to nothing. Affects 6 of the 72 MD5 sidecars.
	if (!has_own_metallic)
		INHERIT(MAT_METALNESS_FACTOR, metalness_factor);
	INHERIT(MAT_EMISSIVE_FACTOR, emissive_factor);
	INHERIT(MAT_LIGHT_FACTOR, light_factor);
	INHERIT(MAT_BASE_FACTOR, base_factor);
	INHERIT(MAT_LIGHT_STYLES, light_styles);
	INHERIT(MAT_BSP_RADIANCE, bsp_radiance);
	INHERIT(MAT_DEFAULT_RADIANCE, default_radiance);
	INHERIT(MAT_EMISSIVE_THRESHOLD, emissive_threshold);
	INHERIT(MAT_VOLUMETRIC_SCALE, volumetric_scale);
	INHERIT(MAT_DLSS_GUIDE_FIELD, dlss_guide_field);
	INHERIT(MAT_ALBEDO_STRENGTH, albedo_strength);

#undef INHERIT

	// the material kind (chrome, glass, ...) describes the surface, not its
	// texture, so it carries over too - and so does the curved-water bit, which
	// is a statement about that same geometry
	uint32_t inherited_flags = 0;
	if (!MAT_SPECIFIED(mat, MAT_KIND))
	{
		inherited_flags |= MATERIAL_KIND_MASK;
		mat->blood_liquid = src->blood_liquid;
	}
	if (!MAT_SPECIFIED(mat, MAT_CURVED_WATER))
		inherited_flags |= MATERIAL_FLAG_CURVED_WATER;

	mat->flags = (mat->flags & ~inherited_flags) | (src->flags & inherited_flags);
}

/*
=================
material_inherit_instance

A MATERIAL INSTANCE starts as an exact copy of its base - the live material, as
its own .mat entry, sidecars and any synthesized emissive left it - and every
line in the instance's own section overrides just that one thing. An empty
section looks exactly like the texture does everywhere else; "texture_height 0"
and the like drop a map the base has.

It used to start from the texture with NO .mat entry instead, re-detecting the
images from the instance's name. That name has no extension, which IMG_Find
needs, so the base image was never found and the surface rendered white - and a
base whose maps live in materialDev/ or are .png would have lost them anyway,
along with every scalar its entry set (base_factor, metalness_factor, ...).
=================
*/
static const q3shader_t* q3_shader_for(const char* name_no_ext, imagetype_t type);

static void material_inherit_instance(pbr_material_t* mat, const pbr_material_t* base)
{
	// The surface's UVs come from its texinfo and the base .wal's size, which
	// are the same whatever image this instance draws with.
	mat->original_width = base->original_width;
	mat->original_height = base->original_height;

#define INHERIT(attr, field) do { if (!MAT_SPECIFIED(mat, attr)) mat->field = base->field; } while (0)
#define INHERIT_TEXTURE(attr, image, filename) do { if (!MAT_SPECIFIED(mat, attr)) { \
		mat->image = base->image; \
		Q_strlcpy(mat->filename, base->filename, sizeof(mat->filename)); } } while (0)

	INHERIT_TEXTURE(MAT_TEXTURE_BASE,      image_base,      filename_base);
	INHERIT_TEXTURE(MAT_TEXTURE_NORMALS,   image_normals,   filename_normals);
	INHERIT_TEXTURE(MAT_TEXTURE_ROUGHNESS, image_roughness, filename_roughness);
	INHERIT_TEXTURE(MAT_TEXTURE_METALLIC,  image_metallic,  filename_metallic);
	INHERIT_TEXTURE(MAT_TEXTURE_HEIGHT,    image_height,    filename_height);
	INHERIT_TEXTURE(MAT_TEXTURE_MASK,      image_mask,      filename_mask);
	INHERIT_TEXTURE(MAT_TEXTURE_STAINED_MASK, image_stained_mask, filename_stained_mask);

	INHERIT(MAT_SYNTH_EMISSIVE, synth_emissive);
	INHERIT(MAT_EMISSIVE_THRESHOLD, emissive_threshold);

	/* A Quake III shader's stages: the instance draws a program of its own,
	   built from the same shader - so its stage<N>_* settings can differ from
	   the material it is one of, whose settings it takes for what it does not
	   state (q3stages.h STAGE SETTINGS). Shared, the program was built from the
	   base's name, and an instance's settings did nothing (Matt's q3dm2 floor,
	   2026-11-16, is an instance). The base's own images count as the
	   instance's, as they do everywhere else here. */
	mat->q3_program = base->q3_program;
	mat->q3_additive = base->q3_additive;
	mat->q3_cutout = base->q3_cutout;
	if (base->q3_program && MAT_IndexOf(mat) >= 0)
	{
		const q3shader_t* q3 = q3_shader_for(base->name, base->image_type);
		if (q3)
			vkpt_q3_build_program(mat, q3, base->image_type, base->image_flags & ~IF_SRC_MASK,
				MAT_SPECIFIED(mat, MAT_TEXTURE_BASE) || MAT_SPECIFIED(base, MAT_TEXTURE_BASE),
				MAT_SPECIFIED(mat, MAT_TEXTURE_EMISSIVE) || MAT_SPECIFIED(base, MAT_TEXTURE_EMISSIVE));
	}

	// A synthesized emissive ('*E') is the base image's bright texels at the
	// base's threshold. An instance that changes either needs one of its own, so
	// the slot is left empty for MAT_SynthesizeEmissive - which also covers a BSP
	// surface light, synthesized by bsp_mesh_register_textures with no
	// synth_emissive saying so.
	if (!MAT_SPECIFIED(mat, MAT_TEXTURE_EMISSIVE))
	{
		const bool synthesized = base->image_emissive && strstr(base->image_emissive->name, "*E");

		if (synthesized && (MAT_SPECIFIED(mat, MAT_TEXTURE_BASE) || MAT_SPECIFIED(mat, MAT_EMISSIVE_THRESHOLD)))
		{
			mat->image_emissive = NULL;
			mat->filename_emissive[0] = 0;
			if (!MAT_SPECIFIED(mat, MAT_SYNTH_EMISSIVE))
				mat->synth_emissive = true;
		}
		else
			INHERIT_TEXTURE(MAT_TEXTURE_EMISSIVE, image_emissive, filename_emissive);
	}

	INHERIT(MAT_BUMP_SCALE, bump_scale);
	if (!MAT_SPECIFIED(mat, MAT_UV_SCALE))
		memcpy(mat->uv_scale, base->uv_scale, sizeof(mat->uv_scale));
	if (!MAT_SPECIFIED(mat, MAT_NORMAL_UV_SCALE))
		memcpy(mat->normal_uv_scale, base->normal_uv_scale, sizeof(mat->normal_uv_scale));
	INHERIT(MAT_DISPLACE_IN, displace_in);
	INHERIT(MAT_DISPLACE_OUT, displace_out);
	INHERIT(MAT_DISPLACE_CLAMP, displace_clamp);
	INHERIT(MAT_ALPHA_GLASS, alpha_glass);
	INHERIT(MAT_CAUSTIC, glass_caustic);
	INHERIT(MAT_CAUSTIC_RIPPLE, caustic_ripple);
	INHERIT(MAT_STAINED_GLASS, stained_glass);
	INHERIT(MAT_STAINED_LIGHT_HEIGHT, stained_light_height);
	INHERIT(MAT_STAINED_LIGHT_DISTANCE, stained_light_distance);
	INHERIT(MAT_STAINED_LIGHT_SUN, stained_light_sun);
	INHERIT(MAT_STAINED_LIGHT_SIZE, stained_light_size);
	INHERIT(MAT_STAINED_SCATTER, stained_scatter);
	INHERIT(MAT_STAINED_SPREAD, stained_spread);
	INHERIT(MAT_LIGHT_FACTOR, light_factor);
	INHERIT(MAT_ROUGHNESS_OVERRIDE, roughness_override);
	INHERIT(MAT_METALNESS_FACTOR, metalness_factor);
	INHERIT(MAT_EMISSIVE_FACTOR, emissive_factor);
	INHERIT(MAT_SPECULAR_FACTOR, specular_factor);
	INHERIT(MAT_BASE_FACTOR, base_factor);
	INHERIT(MAT_LIGHT_STYLES, light_styles);
	INHERIT(MAT_BSP_RADIANCE, bsp_radiance);
	INHERIT(MAT_DEFAULT_RADIANCE, default_radiance);
	INHERIT(MAT_VOLUMETRIC_SCALE, volumetric_scale);
	INHERIT(MAT_DLSS_GUIDE_FIELD, dlss_guide_field);
	INHERIT(MAT_ALBEDO_STRENGTH, albedo_strength);
	// the same maps as the base unless it states its own, so the same upscale
	INHERIT(MAT_ROUGH_SCALE, rough_scale);
	INHERIT(MAT_METAL_SCALE, metal_scale);
	INHERIT(MAT_EMISSIVE_SCALE, emissive_scale);

#undef INHERIT_TEXTURE
#undef INHERIT

	/* What the Doom 3 material says about the surface (apply_d3_material), which
	   no .mat line states and an instance skips - it is the same surface. Without
	   d3_colored a brush entity's lamp stopped following its light the moment
	   'mat emissive_factor' made it an instance (mc_underground *155's
	   striplight2_dirty_break, Matt 2026-11-30): the entity's colour now, its
	   flicker, is drawn on "colored" glows only (d3_light_level). A screen's
	   picture is its emissive, so it stays a screen unless the instance names
	   another. */
	mat->d3_colored = base->d3_colored;
	mat->no_shadow = base->no_shadow;
	mat->multiply_decal = base->multiply_decal;
	mat->decal_glow = base->decal_glow;
	if (!MAT_SPECIFIED(mat, MAT_TEXTURE_EMISSIVE))
	{
		mat->live_picture = base->live_picture;
		mat->d3_gui_slot1 = base->d3_gui_slot1;
	}

	uint32_t inherited_flags = 0;
	if (!MAT_SPECIFIED(mat, MAT_KIND))
	{
		inherited_flags |= MATERIAL_KIND_MASK;
		mat->blood_liquid = base->blood_liquid;
	}
	if (!MAT_SPECIFIED(mat, MAT_IS_LIGHT))
		inherited_flags |= MATERIAL_FLAG_LIGHT;
	if (!MAT_SPECIFIED(mat, MAT_CURVED_WATER))
		inherited_flags |= MATERIAL_FLAG_CURVED_WATER;
	if (!MAT_SPECIFIED(mat, MAT_DOUBLE_SIDED))
		inherited_flags |= MATERIAL_FLAG_DOUBLE_SIDED;

	mat->flags = (mat->flags & ~inherited_flags) | (base->flags & inherited_flags);
}

/*
=================
QUAKE III SHADERS AS MATERIAL DEFAULTS

A Quake III surface is named by a shader (scripts/*.shader), not an image: the
name "textures/base_light/ceil1_22a" may draw from ceil1_22a.tga under a
lightmap with ceil1_22a.blend.tga added on top as the glow. When a material is
asked for by a name some script defines, the shader's facts fill whatever the
.mat definition (if any) did not state - base, glow, cut-out mask, kind,
is_light - so a Quake III map lights and looks roughly right with no
materials written, and a .mat entry in baseq3/materials still overrides any
of it one field at a time, the same way a tuning-only entry does for a
Quake II texture.

A name no script defines is an "implicit" shader in Quake III - just the image
of that name - and is left to the usual lookup, which finds the .tga or .jpg.
=================
*/
static const q3shader_t* q3_shader_for(const char* name_no_ext, imagetype_t type)
{
	if (type != IT_WALL && type != IT_SKIN)
		return NULL;
	Q3Shader_Load();    // once; indexes the scripts if there are any
	return Q3Shader_Find(name_no_ext);
}

// The Quake III shader a live material draws - an instance's is the one of the
// material it is one of ("name#1a2b3c4d" is no shader's name).
static const q3shader_t* q3_shader_of(const pbr_material_t* mat)
{
	char name[MAT_NAME_MAX];
	Q_strlcpy(name, mat->name, sizeof(name));
	const char* sep = instance_separator(name);
	if (sep)
		name[sep - name] = 0;
	return q3_shader_for(name, mat->image_type);
}

const struct q3shader_s* MAT_Q3Shader(const pbr_material_t* mat)
{
	return mat ? q3_shader_of(mat) : NULL;
}

// Rebuilds a live material's stage program the way a load builds it (an
// instance's as material_inherit_instance does), after a console change - and
// then its instances', whose programs take what they do not state from it.
static void material_rebuild_program(pbr_material_t* mat, const q3shader_t* q3)
{
	const pbr_material_t* base = find_instance_base(mat->name);
	vkpt_q3_build_program(mat, q3, base ? base->image_type : mat->image_type,
		(base ? base->image_flags : mat->image_flags) & ~IF_SRC_MASK,
		MAT_SPECIFIED(mat, MAT_TEXTURE_BASE) || (base && MAT_SPECIFIED(base, MAT_TEXTURE_BASE)),
		MAT_SPECIFIED(mat, MAT_TEXTURE_EMISSIVE) || (base && MAT_SPECIFIED(base, MAT_TEXTURE_EMISSIVE)));

	if (base)
		return;
	for (int i = 0; i < MAX_PBR_MATERIALS; i++)
	{
		pbr_material_t* m = r_materials + i;
		if (m != mat && m->registration_sequence && m->q3_program && instance_separator(m->name)
			&& find_instance_base(m->name) == mat)
			material_rebuild_program(m, q3);
	}
}

// The image stage `index` of `q3` draws from - or the one a .mat
// "stage<N>_map" line puts there instead (q3stages.h).
static image_t* q3_stage_image(const pbr_material_t* mat, const q3shader_t* q3, int index, imagetype_t type, imageflags_t flags)
{
	char path[MAX_IMAGE_PATH];

	if (index < 0 || index >= q3->num_stages)
		return NULL;

	const q3stage_t* stage = &q3->stages[index];
	// "stage<N>_map off": the stage gives the material nothing
	if (mat && vkpt_q3_stage_off(mat->name, index))
		return NULL;
	const char* override = mat ? vkpt_q3_stage_override(mat->name, index) : NULL;

	// IMG_FindFile: the file named, not its .jpg/.png twin already loaded (as
	// q3stages.c load_stage_image)
	if (override)
	{
		image_t* image = IMG_FindFile(override, type, flags);
		if (image != R_NOTEXTURE)
			return image;
		if (Q3Shader_ResolveImage(override, path, sizeof(path)))
		{
			image = IMG_FindFile(path, type, flags);
			if (image != R_NOTEXTURE)
				return image;
		}
		// the file is missing: the stage as it is without the line (q3stages.c)
	}

	if (!stage->map[0] || stage->lightmap || stage->white)
		return NULL;
	if (!Q3Shader_ResolveImage(stage->map, path, sizeof(path)))
		return NULL;

	image_t* image = IMG_FindFile(path, type, flags);
	return image == R_NOTEXTURE ? NULL : image;
}

// The stage a shader's surface colour comes from: its colour stage, or for a
// glow-only effect the glow, or failing both the first image it draws at all
// (a chrome powerup that is nothing but an environment map). -1 for none.
// Not a stage `mat`'s entry turns off (stage<N>_map off); mat may be NULL.
static int q3_base_stage_index(const pbr_material_t* mat, const q3shader_t* q3)
{
#define STAGE_ON(i) (!mat || !vkpt_q3_stage_off(mat->name, (i)))
	if (q3->diffuse_stage >= 0 && STAGE_ON(q3->diffuse_stage))
		return q3->diffuse_stage;
	if (q3->emissive_stage >= 0 && STAGE_ON(q3->emissive_stage))
		return q3->emissive_stage;
	for (int i = 0; i < q3->num_stages; i++)
	{
		const q3stage_t* st = &q3->stages[i];
		if (st->map[0] && !st->lightmap && !st->white && !st->video && STAGE_ON(i))
			return i;
	}
	return -1;
#undef STAGE_ON
}

static const q3stage_t* q3_base_stage(const q3shader_t* q3)
{
	int index = q3_base_stage_index(NULL, q3);
	return index >= 0 ? &q3->stages[index] : NULL;
}

/* The solid stand-ins q3_solid_slot makes (vkpt_solid_texture: "<image>*W.wal"
   and the rest), which apply_q3_shader puts in for glass, mirrors and chrome. */
static bool q3_is_solid_clone(const image_t* image)
{
	return image && solid_tag_index(image->name) >= 0;
}

static void q3_drop_solid_slot(pbr_material_t* mat, int attr, image_t** slot, char* filename)
{
	if (MAT_SPECIFIED(mat, attr) || !q3_is_solid_clone(*slot))
		return;
	*slot = NULL;
	filename[0] = 0;
}

/* Glass in Quake III is a reflection map added over what is behind it and
   nothing else (glass01, the globe of kmlamp_white): a see-through surface
   whose only stages are environment maps that add. */
// every stage but the lightmap a reflection map added over what is there
static bool q3_env_add_only(const q3shader_t* q3)
{
	bool any_env = false;
	for (int i = 0; i < q3->num_stages; i++)
	{
		const q3stage_t* st = &q3->stages[i];
		if (st->lightmap || st->white)
			continue;
		if (!st->env_map || st->blend != Q3BLEND_ADD)
			return false;
		any_env = true;
	}
	return any_env;
}

// a see-through surface drawn only from reflection maps: Quake III's glass
static bool q3_is_env_glass(const q3shader_t* q3, imagetype_t type)
{
	// moving (the electric tube round q3dm0's tesla coil) is a glow, drawn by
	// its program; a lamp globe (q3map_surfacelight) glows, see env_light
	if (!q3->translucent || q3->animated || q3->surface_light > 0)
		return false;
	// A map's own surface needs no "surfaceparm trans": Quake III added the
	// reflection over what was behind it all the same (the console pane in
	// q3dm0, models/mapobjects/console/jacobs). A model's does - the item
	// shaders made of reflection maps are not all glass.
	if (type != IT_WALL && !(q3->trans || (q3->content_flags & Q3_CONTENTS_TRANSLUCENT)))
		return false;
	return q3_env_add_only(q3);
}

// solid images standing in for maps the shader never had (vkpt_solid_texture)
static void q3_solid_slot(pbr_material_t* mat, image_t* like, int attr, image_t** slot, char* filename,
                          const char* tag, byte r, byte g, byte b)
{
	if (MAT_SPECIFIED(mat, attr) || !like)
		return;
	image_t* solid = vkpt_solid_texture(like, tag, r, g, b);
	if (!solid)
		return;
	*slot = solid;
	Q_strlcpy(filename, solid->name, MAX_IMAGE_PATH);
}

static void apply_q3_shader(pbr_material_t* mat, const q3shader_t* q3, imagetype_t type, imageflags_t flags)
{
	const int base_index = q3_base_stage_index(mat, q3);

	/* A KIND TAKEN BACK. Glass, a mirror and chrome swap the base (and the
	   roughness and metallic) for solid stand-ins below, and the image found
	   for a slot is only ever looked for while the slot is EMPTY - so after one
	   'mat reload' as GLASS, the white base stayed through every reload after:
	   Matt's slamp2 lamp shade, put back to REGULAR, printed texture_base
	   slamp2*W.wal and its pink was gone (2026-11-17). The stand-ins are this
	   function's own doing, so it starts without them; what the kind wants now
	   puts them back. Not a slot the entry names. */
	q3_drop_solid_slot(mat, MAT_TEXTURE_BASE, &mat->image_base, mat->filename_base);
	q3_drop_solid_slot(mat, MAT_TEXTURE_ROUGHNESS, &mat->image_roughness, mat->filename_roughness);
	q3_drop_solid_slot(mat, MAT_TEXTURE_METALLIC, &mat->image_metallic, mat->filename_metallic);

	/* The entry's own glow, loaded NOW: the program below draws it in place of
	   the shader's glow stage, and the light list samples the program. A
	   tuning-only entry (no texture_base) reached here from MAT_Find before its
	   texture_emissive was loaded - that load comes after this call - so the
	   program found no image and drew the shader's glow after all: Matt's
	   shinymetaldoor_outside3a2_light.png listed in 'mat print', and the door
	   still showed shinymetaldoor_outside3glow (2026-11-16). 'mat reload' loads
	   before calling this, which is why only a fresh map load showed it. */
	if (MAT_SPECIFIED(mat, MAT_TEXTURE_EMISSIVE) && mat->filename_emissive[0] && !mat->image_emissive)
	{
		load_material_image(&mat->image_emissive, mat->filename_emissive, mat, type, flags | IF_SRGB);
		if (mat->image_emissive == R_NOTEXTURE)
			mat->image_emissive = NULL;
	}

	/* What the shader gives a slot the entry leaves unsaid - or names a file
	   for that is missing, which leaves the material as it is without the line
	   (only the edited materialDev copies are in git). The entry's name stays
	   in the slot, so 'mat print' shows what it asked for. */
	const bool base_named = MAT_SPECIFIED(mat, MAT_TEXTURE_BASE) && mat->filename_base[0];
	if ((!MAT_SPECIFIED(mat, MAT_TEXTURE_BASE) || base_named) && !mat->image_base && base_index >= 0)
	{
		mat->image_base = q3_stage_image(mat, q3, base_index, type, flags | IF_SRGB);
		if (mat->image_base)
		{
			if (!base_named)
				Q_strlcpy(mat->filename_base, mat->image_base->filepath, sizeof(mat->filename_base));
			mat->original_width = mat->image_base->width;
			mat->original_height = mat->image_base->height;
		}
	}

	const bool emissive_named = MAT_SPECIFIED(mat, MAT_TEXTURE_EMISSIVE) && mat->filename_emissive[0];
	if ((!MAT_SPECIFIED(mat, MAT_TEXTURE_EMISSIVE) || emissive_named) && !mat->image_emissive && q3->emissive_stage >= 0)
	{
		mat->image_emissive = q3_stage_image(mat, q3, q3->emissive_stage, type, flags | IF_SRGB);
		if (mat->image_emissive && !emissive_named)
			Q_strlcpy(mat->filename_emissive, mat->image_emissive->filepath, sizeof(mat->filename_emissive));
	}

	// Animated or layered: drawn stage by stage (q3stages.c). The material's
	// images above stay as the still picture everything else sees.
	const bool program = vkpt_q3_wants_program(q3);
	const bool env_glass = q3_is_env_glass(q3, type);

	/* A lamp globe drawn only from a reflection map (models/mapobjects/
	   lamplight_y, q3dm7): q3map_surfacelight made it the lamp, and the map
	   added over what was behind it is all Quake III showed of it. So the map
	   is its glow - an additive effect, like a flame - and the light it sheds
	   (MATERIAL_FLAG_LIGHT below). */
	const bool env_light = !program && q3->translucent && q3->surface_light > 0 &&
		!q3->sky && !q3->portal && q3_env_add_only(q3);
	if (env_light && !MAT_SPECIFIED(mat, MAT_TEXTURE_EMISSIVE) && !mat->image_emissive && mat->image_base)
	{
		mat->image_emissive = mat->image_base;
		Q_strlcpy(mat->filename_emissive, mat->image_base->filepath, sizeof(mat->filename_emissive));
	}

	// Alpha-tested: cut out where the colour texture's alpha says. Not for a
	// see-through program: its cut-out stage is one layer of several, and the
	// glows around it (the spinning logo's halo) must not be cut with it.
	if (!MAT_SPECIFIED(mat, MAT_TEXTURE_MASK) && !mat->image_mask && q3->alpha_test && mat->image_base
		&& !(program && q3->translucent))
	{
		int func = q3->stages[q3->diffuse_stage].alpha_func;
		mat->image_mask = vkpt_alpha_mask_texture(mat->image_base, func ? func : Q3ALPHA_GE128);
		if (mat->image_mask)
			Q_strlcpy(mat->filename_mask, mat->image_mask->name, sizeof(mat->filename_mask));
	}

	/* A DARK CUT-OUT (q3shader.c dark_cutout): one image that darkens what is
	   behind it by its own colour - Team Arena's trees, models/mapobjects/
	   tree2/branch2, white twigs on black under blendFunc GL_ZERO
	   GL_ONE_MINUS_SRC_COLOR. Quake III showed black twigs against the sky.
	   Drawn as the image they came out white twigs on dark 66% see-through
	   cards, and kind TRANSPARENT or the image fed back as its own mask did not
	   help (Matt, 2026-11-26). So: cut out where the image is dark - kept from
	   a quarter of full colour up, as 128 lost the fine twigs Quake III still
	   darkened - and black where it is kept. The mask is made from the image
	   before the black base takes its place. bsp_mesh.c keeps the faces solid
	   (q3_cutout) rather than see-through. */
	const bool dark_cutout = q3->dark_cutout && !program && mat->image_base != NULL;
	if (dark_cutout && !MAT_SPECIFIED(mat, MAT_TEXTURE_MASK) && !mat->image_mask)
	{
		mat->image_mask = vkpt_colour_mask_texture(mat->image_base, 64);
		if (mat->image_mask)
			Q_strlcpy(mat->filename_mask, mat->image_mask->name, sizeof(mat->filename_mask));
	}
	if (dark_cutout)
		q3_solid_slot(mat, mat->image_base, MAT_TEXTURE_BASE, &mat->image_base, mat->filename_base, "K", 0, 0, 0);
	mat->q3_cutout = dark_cutout && mat->image_mask != NULL;

	/* An alpha test that no pixel passes: Quake III never drew the surface.
	   models/mapobjects/console/under (q3dm0, the stand under the console) cuts
	   its image at alpha 128, and under.tga's alpha is 0 all over - the artist's
	   cables never showed. Drawn anyway it came out a white post (Matt,
	   2026-11-16). INVISIBLE leaves it out of the world (bsp_mesh.c); a .mat
	   'kind' brings it back. */
	const bool never_drawn = q3->alpha_test && !(program && q3->translucent)
		&& mat->image_mask && mat->image_mask->alpha_mask_empty
		&& !MAT_SPECIFIED(mat, MAT_TEXTURE_MASK);

	if (!MAT_SPECIFIED(mat, MAT_KIND))
	{
		uint32_t kind = MATERIAL_KIND_REGULAR;
		int contents = q3->content_flags;

		if (never_drawn)
			kind = MATERIAL_KIND_INVISIBLE;
		/* A model's surface whose shader draws nothing - "surfaceparm nodraw", or
		   no stages at all - is not there. Hunter's harpy skin puts its feathers
		   on harpy_f, which is only that: with no image they came out a white
		   spiky hood over her head (Matt, 2026-11-17). compute_mesh_material_flags
		   skips an INVISIBLE mesh. Not the world's: a hidden face there can still
		   be a q3map_surfacelight lamp, and bsp_mesh.c has its own nodraw rules. */
		else if (q3->no_draw && type == IT_SKIN)
			kind = MATERIAL_KIND_INVISIBLE;
		else if (q3->sky || (q3->surface_flags & Q3_SURF_SKY))
			kind = MATERIAL_KIND_SKY;
		else if (contents & Q3_CONTENTS_LAVA)
			kind = MATERIAL_KIND_LAVA;
		else if (contents & Q3_CONTENTS_SLIME)
			kind = MATERIAL_KIND_SLIME;
		else if (contents & Q3_CONTENTS_WATER)
			kind = MATERIAL_KIND_WATER;
		// "portal": a mirror, or a window onto a misc_portal_camera's view
		// (cameras.c) - which bsp_mesh.c makes a mirror after all on a face no
		// portal camera owns, as Quake III does
		else if (q3->portal)
			kind = Q_strHas(q3->name, "mirror") ? MATERIAL_KIND_CHROME : MATERIAL_KIND_CAMERA;
		else if (env_glass || (q3->translucent && Q_strHas(q3->name, "glass")))
			kind = MATERIAL_KIND_GLASS;
		else if (q3->chrome)
			kind = MATERIAL_KIND_CHROME;
		// see-through: an effect that only adds light, or a layered program
		// whose stages leave some of what is behind it showing (per pixel, in
		// the program's alpha)
		else if (q3->additive || env_light || (program && q3->translucent))
			kind = MATERIAL_KIND_TRANSPARENT;

		mat->flags = MAT_SetKind(mat->flags, kind);
	}

	const bool is_glass = MAT_IsKind(mat->flags, MATERIAL_KIND_GLASS);
	const bool is_chrome = MAT_IsKind(mat->flags, MATERIAL_KIND_CHROME) && !q3->portal;

	/* ALPHA GLASS. A glass shader whose colour stage is cut out by its alpha
	   (alphaFunc) is a pane with its frame painted round it on the same face -
	   textures/base_wall/glass_frame, q3dm0's column: a reflection map added,
	   then the frame image alpha-tested over it. Quake III drew the frame solid
	   and the cut-out as only the reflection. Made all glass, the frame's dark
	   pixels tinted the whole column black (Matt, 2026-11-16). So: glass only
	   where the image is see-through, an ordinary surface elsewhere (the
	   shaders' alpha_glass_solid), and NO mask - that would cut the pane out
	   altogether, leaving nothing to be glass. */
	if (!MAT_SPECIFIED(mat, MAT_ALPHA_GLASS))
		mat->alpha_glass = is_glass && q3->alpha_test && mat->image_base != NULL;
	if (mat->alpha_glass && !MAT_SPECIFIED(mat, MAT_TEXTURE_MASK))
	{
		mat->image_mask = NULL;
		mat->filename_mask[0] = 0;
	}

	// An effect that only adds light: none of the surface shows, only its glow
	// over what is behind it (bsp_mesh.c gives its faces alpha 0). A program
	// works out its own alpha per pixel.
	mat->q3_additive = (q3->additive || env_light) && !program && MAT_IsKind(mat->flags, MATERIAL_KIND_TRANSPARENT);

	/* Glass drawn from a reflection map: the map is Quake III's fake of what
	   the glass reflects, and as the base colour it TINTS what is seen through
	   it (glass-base-tints-transmission) - tinfx.tga made a vial of dark smoked
	   glass. Clear glass, a white base; the path tracer does the reflection.
	   The same for a shader of reflection maps alone that a .mat entry calls
	   glass - Quake III's health spheres, which no "surfaceparm trans" marks. */
	if (is_glass && (env_glass || q3_env_add_only(q3)) && mat->image_base)
	{
		q3_solid_slot(mat, mat->image_base, MAT_TEXTURE_BASE, &mat->image_base, mat->filename_base, "W", 255, 255, 255);
		if (!MAT_SPECIFIED(mat, MAT_TEXTURE_EMISSIVE))
		{
			mat->image_emissive = NULL;
			mat->filename_emissive[0] = 0;
		}
	}

	/* A mirror or portal: Matt's call - fully white, roughness 0 - which is also
	   what the path tracer needs to treat it as one at all (a surface at or over
	   MAX_MIRROR_ROUGHNESS is drawn as an ordinary one, and with no maps a
	   material is pinned at roughness 1). Solid clones of the shader's own image
	   (textures.c, vkpt_solid_texture), unless the .mat entry names its own. No
	   glow: what shows is the reflection or the view. */
	if (q3->portal && mat->image_base)
	{
		image_t* image = mat->image_base;
		q3_solid_slot(mat, image, MAT_TEXTURE_BASE, &mat->image_base, mat->filename_base, "W", 255, 255, 255);
		if (!mat->image_roughness)
			q3_solid_slot(mat, image, MAT_TEXTURE_ROUGHNESS, &mat->image_roughness, mat->filename_roughness, "R0", 0, 0, 0);
		if (!mat->image_metallic)
			q3_solid_slot(mat, image, MAT_TEXTURE_METALLIC, &mat->image_metallic, mat->filename_metallic, "M1", 255, 255, 255);
		if (!MAT_SPECIFIED(mat, MAT_TEXTURE_EMISSIVE))
		{
			mat->image_emissive = NULL;
			mat->filename_emissive[0] = 0;
		}
	}
	/* Chrome (chrome_metal): Quake III's reflection map faked a polished metal,
	   so draw polished metal - a bright base, glossy, fully metallic. Not a
	   perfect mirror (roughness over MAX_MIRROR_ROUGHNESS): a pillar reads as
	   chrome with a little blur. The .mat entry can name real maps. */
	else if (is_chrome && mat->image_base)
	{
		image_t* image = mat->image_base;
		q3_solid_slot(mat, image, MAT_TEXTURE_BASE, &mat->image_base, mat->filename_base, "C", 230, 230, 230);
		if (!mat->image_roughness)
			q3_solid_slot(mat, image, MAT_TEXTURE_ROUGHNESS, &mat->image_roughness, mat->filename_roughness, "R20", 20, 20, 20);
		if (!mat->image_metallic)
			q3_solid_slot(mat, image, MAT_TEXTURE_METALLIC, &mat->image_metallic, mat->filename_metallic, "M1", 255, 255, 255);
		if (!MAT_SPECIFIED(mat, MAT_TEXTURE_EMISSIVE))
		{
			mat->image_emissive = NULL;
			mat->filename_emissive[0] = 0;
		}
	}

	/* ...AND METAL IT IS. The metallic map above is read times metalness_factor,
	   and autodetect_material_textures - which runs before this, when the
	   material had no maps at all - took it for a "basic diffuse" surface and
	   set metalness_factor and specular_factor to 0. So every Quake III chrome
	   came out metallic 0, specular 0: matte grey at R20, and the instances
	   made of it inherited the zeros (Matt's q3dm12 chrome_metal instance,
	   2026-11-17, still fully rough with roughness_override 0.005). Not over
	   what the entry states. */
	if ((q3->portal || is_chrome) && mat->image_base
		&& (mat->image_metallic || (MAT_SPECIFIED(mat, MAT_TEXTURE_METALLIC) && mat->filename_metallic[0])))
	{
		if (!MAT_SPECIFIED(mat, MAT_METALNESS_FACTOR))
			mat->metalness_factor = 1.f;
		if (!MAT_SPECIFIED(mat, MAT_SPECULAR_FACTOR))
			mat->specular_factor = 1.f;
	}

	/* GLASS THAT MOVES. A .mat entry that makes a stage program glass keeps the
	   program for its GLOW, which is the part that animates. That is Matt's
	   textures/sfx/teslacoil, the electric tube round q3dm0's tesla coil, set
	   to kind GLASS. Glass used to get no program at all: a live 'mat kind GLASS'
	   kept the one built at load, so the glass animated until the next restart
	   and then stood still (Matt, 2026-11-16).

	   The program's COLOUR does not tint the glass. Matt: "it should just be
	   flat surface with white albedo and zero roughness". So the base is white
	   unless the entry names its own texture_base, and path_tracer_rgen.h leaves
	   a glass base alone.

	   Glass that Quake III drew from reflection maps keeps its old rules: no
	   program, white base. That covers env_glass and env-only shaders such as
	   the health spheres.

	   ALPHA glass keeps its program too, but not the white base. The base's
	   alpha is the frame (alpha_glass_solid), and the white clone is opaque all
	   over, so the whole face would be frame. The teslacoil entry with
	   alpha_glass 1: the cables (stage3 cabletest2) are the solid frame, the
	   rest is clear glass, and the electric glow animates. Alpha glass used to
	   get no program, so a live 'mat alpha_glass 1' animated until the next
	   restart and then stood still (Matt, 2026-11-17). */
	const bool glass_program = program && is_glass && MAT_SPECIFIED(mat, MAT_KIND)
		&& !env_glass && !q3_env_add_only(q3);
	if (glass_program && !mat->alpha_glass && mat->image_base)
		q3_solid_slot(mat, mat->image_base, MAT_TEXTURE_BASE, &mat->image_base, mat->filename_base, "W", 255, 255, 255);

	if (program && (!is_glass || glass_program) && !is_chrome)
		vkpt_q3_build_program(mat, q3, type, flags,
			MAT_SPECIFIED(mat, MAT_TEXTURE_BASE), MAT_SPECIFIED(mat, MAT_TEXTURE_EMISSIVE));
	else
		mat->q3_program = 0;

	/* pt_q3_env_shine (q3stages.c): a reflection map that stood in for a shine is
	   not drawn; the surface reflects the scene instead. Its starting values go
	   on the material itself, where 'mat print' shows them and the entry or
	   'mat roughness_override' / 'mat metalness_factor' tune them (Matt,
	   2026-11-16). A metal shader: glossy metal all over. Any other: glossy
	   where the reflection map showed (the shaders' q3_shine). Specular 1, which
	   a material with no normal map would otherwise be denied (the "basic
	   diffuse" rule above). Not over the entry's own roughness or metallic map:
	   roughness_override is a floor under one, metalness_factor scales the other. */
	bool shine_metal;
	if (vkpt_q3_program_shines(mat, &shine_metal))
	{
		const bool has_roughness = mat->image_roughness
			|| (MAT_SPECIFIED(mat, MAT_TEXTURE_ROUGHNESS) && mat->filename_roughness[0]);
		const bool has_metallic = mat->image_metallic
			|| (MAT_SPECIFIED(mat, MAT_TEXTURE_METALLIC) && mat->filename_metallic[0]);

		if (!MAT_SPECIFIED(mat, MAT_ROUGHNESS_OVERRIDE) && !has_roughness)
			mat->roughness_override = (float)(shine_metal ? Q3_SHINE_ROUGHNESS_METAL : Q3_SHINE_ROUGHNESS);
		if (!MAT_SPECIFIED(mat, MAT_METALNESS_FACTOR) && !has_metallic && shine_metal)
			mat->metalness_factor = (float)Q3_SHINE_METALLIC;
		if (!MAT_SPECIFIED(mat, MAT_SPECULAR_FACTOR))
			mat->specular_factor = 1.f;
	}

	// q3map_surfacelight is the map author saying "this lights the room"
	if (!MAT_SPECIFIED(mat, MAT_IS_LIGHT) && q3->surface_light > 0 && !q3->sky && !q3->portal)
		mat->flags |= MATERIAL_FLAG_LIGHT;

	/* EVERY GLOW IS A LIGHT (Matt, 2026-11-16: "Every emissive should be a real
	   light source", with "an emissive_factor and default_radiance that I can
	   change and tweak or override with a different emissive map").

	   A map surface with a glow stage sheds the light it shows. One the author
	   marked q3map_surfacelight that has no glow stage gets a glow made from its
	   colour image's bright pixels (synth_emissive), as Quake II's SURF_LIGHT
	   textures do - a program surface still DRAWS its own stages, so there the
	   made-up image only feeds the light list.

	   The brightness lives on the material, where 'mat print' shows it and the
	   entry, 'mat default_radiance' or 'mat emissive_factor' tune it, and
	   'texture_emissive' swaps the glow: q3map_surfacelight's value at
	   pt_bsp_radiance_scale - the very number bsp_radiance gave these faces
	   before, so nothing looks different - and 1, the default, for a glow the
	   author gave no value.

	   Not a sky, portal, glass, chrome or anything never drawn. Not a model's
	   (IT_SKIN): an item would shed a light per triangle - 'is_light 1' on its
	   entry still makes it one. Not a liquid unless pt_enable_surface_lights_warp
	   says so, as for Quake II. Not a see-through surface left REGULAR here,
	   which bsp_mesh.c turns TRANSPARENT only while it is not a light. */
	if (type == IT_WALL && q3->surface_light > 0 && !q3->sky && !q3->portal
		&& !MAT_SPECIFIED(mat, MAT_BSP_RADIANCE) && !MAT_SPECIFIED(mat, MAT_DEFAULT_RADIANCE))
	{
		mat->bsp_radiance = false;
		mat->default_radiance = q3->surface_light * cvar_pt_bsp_radiance_scale->value;

		/* SEEN AT ITS OWN COLOUR. q3map_surfacelight says how much light the
		   surface SHEDS - flame2 5500, the proto_light_2k fixtures 2000 - and at
		   pt_bsp_radiance_scale that is 5.5 and 2 times the glow. Quake III drew
		   the surface itself at its stages' colour, 1, whatever light it gave
		   off; drawn 5.5 times over, the torch flames burned out to a red rim
		   round a white core and the fixtures to white blobs (Matt, 2026-11-16).
		   So the surface shows at 1 and the light it casts stays what it was:
		   emissive_factor 1/R scales both, light_factor R puts the light back
		   (copy_light: R x 1/R x R). Only while the entry states neither -
		   'mat print' shows the two, and either one in the entry takes over. */
		if (mat->default_radiance > 1.f
			&& !MAT_SPECIFIED(mat, MAT_EMISSIVE_FACTOR) && !MAT_SPECIFIED(mat, MAT_LIGHT_FACTOR))
		{
			mat->emissive_factor = 1.f / mat->default_radiance;
			mat->light_factor = mat->default_radiance;
		}
	}

	/* Not a glow that travels with its lamp (Q3Shader_IsTravellingGlow: the
	   flying skull lamp's jets, bot_flare2). It is drawn as a q3deform model,
	   which a light material can be only when its shader just moves - the jets
	   also wave - so its light polys would hang where the map put it while the
	   jets bob away. The lamp's light is the spot the
	   client puts in place of its flare (client q3lamps.c). 'is_light 1' in the
	   entry still makes it one - then it stays still in the world. */
	const bool travelling_glow = Q3Shader_IsTravellingGlow(q3);

	const bool liquid =MAT_IsKind(mat->flags, MATERIAL_KIND_WATER) || MAT_IsKind(mat->flags, MATERIAL_KIND_SLIME);
	if (type == IT_WALL && !q3->sky && !q3->portal && !q3->no_draw && !is_glass && !is_chrome && !travelling_glow
		&& !(q3->translucent && MAT_IsKind(mat->flags, MATERIAL_KIND_REGULAR))
		&& (!liquid || cvar_pt_enable_surface_lights_warp->integer))
	{
		if (mat->image_emissive)
		{
			if (!MAT_SPECIFIED(mat, MAT_IS_LIGHT))
				mat->flags |= MATERIAL_FLAG_LIGHT;
		}
		else if (q3->surface_light > 0 && mat->image_base && (mat->flags & MATERIAL_FLAG_LIGHT)
			&& cvar_pt_enable_surface_lights->integer
			&& !MAT_SPECIFIED(mat, MAT_SYNTH_EMISSIVE) && !MAT_SPECIFIED(mat, MAT_TEXTURE_EMISSIVE))
		{
			// MAT_Find / material_reapply_definition make it (MAT_SynthesizeEmissive)
			mat->synth_emissive = true;
		}
	}

	// "cull none": seen, and hit, from both sides - foliage, banners, grates
	if (!MAT_SPECIFIED(mat, MAT_DOUBLE_SIDED) && q3->cull == Q3CULL_NONE)
		mat->flags |= MATERIAL_FLAG_DOUBLE_SIDED;
}

/*
=================
apply_d3_material

A Doom 3 material (common/d3material.c), as a path-traced one. Doom 3 lit its
world with projected lights and drew every surface once per light from three
images - the colour (diffusemap), a normal map (bumpmap) and how much it
shines (specularmap) - and a fixture's glow was one more stage added on top.
Matt's call (2026-11-27): Doom 3's lights are not used at all, the glows are
the lights. So:

  * the colour, the normal map, and a roughness made from the specular map
    (images.c d3rough); metallic 0 - Doom 3 has no such thing, and with no
    metallic map the path tracer would read it from the normal map's alpha;
  * the glow stage is the emissive image, and a light (MATERIAL_FLAG_LIGHT);
  * see-through glass is GLASS, a mirror a mirror, an alpha-tested colour cut
    out, two-sided seen from both sides;
  * what the path tracer cannot draw yet - camera-facing cards (deform),
    GUI screens with nothing under them, decals that only darken - is left
    out (d3->no_draw).

Only what the .mat entry leaves unsaid; tuning (mat print, mat save) works as
for any material. The names in the slots are images.c's - a file under doom3/
or d3xp/, or "d3prog/<hash>.tga" for one Doom 3 computes (d3mat_print shows
which program).
=================
*/
static image_t* d3_load(pbr_material_t* mat, int attr, image_t** slot, char* filename, const char* image,
                        imagetype_t type, imageflags_t flags)
{
	if (MAT_SPECIFIED(mat, attr) || *slot || !image[0])
		return *slot;
	image_t* found = IMG_Find(image, type, flags);
	if (found == R_NOTEXTURE)
		return NULL;
	*slot = found;
	Q_strlcpy(filename, found->filepath[0] ? found->filepath : found->name, MAX_IMAGE_PATH);
	return found;
}

/* A DOOM 3 NORMAL MAP'S ALPHA. Doom 3 reads a normal map's RGB and nothing else,
   but here a normal map's alpha is the METAL MASK (path_tracer_rgen.h: metallic =
   normals.a * metalness_factor, where there is no metal map). Doom 3's own surfaces
   are not metal (metalness_factor 0), so it never showed - until an entry gives one
   a metalness_factor: lab/vent_spiral (Matt's doom3.mat, metalness_factor 1) has a
   normal map with a stray border, its left column alpha 191 and its top row 127,
   and at the stage's scale 8,1 every repeat's edge was a thin stripe of 75% metal,
   a bright line round the polished duct (Matt, 2026-11-28: "some weird seams on
   the pipe that aren't on doom3 it's self"; measured: the RR albedo guide lit only
   along them, the base colour without). Made opaque as it loads, before the upload,
   so an entry's metalness_factor is the surface's metal all over; a metal map in
   the entry (texture_metallic) still says where. Only the image Doom 3's material
   named - an entry's own normal map keeps its alpha. pt_d3_normal_alpha 1 at
   launch = the alpha kept (as before). */
static void d3_normals_opaque(image_t* image)
{
	static cvar_t* cvar_pt_d3_normal_alpha;
	if (!cvar_pt_d3_normal_alpha)
		cvar_pt_d3_normal_alpha = Cvar_Get("pt_d3_normal_alpha", "0", 0);
	if (cvar_pt_d3_normal_alpha->integer || !image || !image->pix_data || image->pixel_format != PF_R8G8B8A8_UNORM)
		return;
	byte* pixel = image->pix_data;
	const size_t count = (size_t)image->upload_width * image->upload_height;
	for (size_t i = 0; i < count; i++)
		pixel[i * 4 + 3] = 255;
}

/* DOOM 3 DECALS (d3->overlay, common/d3material.c), pt_d3_decal_cutout:

   1 (default) - an ADD decal (a translucent diffusemap, which Doom 3 ADDS over
   what is behind it: sentry_spot, lettering, logos) is cut out where its colour
   is dark (D3_ADD_CUT), a BLEND decal where its alpha is under a half, and what
   is left is an ordinary surface. Black added nothing in Doom 3, so cut away it
   is the floor itself - the floor beside the decal, lit the same.

   0 - every decal see-through, by its program (q3stages.c
   vkpt_q3_build_overlay_program), as built on 2026-11-27. Through sentry_spot's
   black (coverage exactly 0: the pixel passes straight through to the floor
   0.2 units under it) the floor came out dark and blotchy, not as the floor
   beside it, with a hard edge at the decal's square (Matt, 2026-11-27). Why is
   not known: the program, the BLAS masks and the through-ray all read right.

   A FILTER decal (dirt, stains) multiplies what is behind it, which only the
   program does, so it stays see-through either way. Read when the material
   loads: a map reload switches it. */
#define D3_ADD_CUT  48      // kept from this brightest channel up, of 255

/* A DOOM 3 GHOST (d3material_t.ghost): a translucent colour with a glow of
   its own - the hell skulls' ghostskull3, the plasma and BFG cells. Doom 3
   drew its colour lit by the lights round it and ADDED over what is behind
   (translucent surfaces have no depth and get their light added, draw_arb2's
   translucentInteractions), and the glow added on top: the flying skull is a
   see-through skull lit orange by the fire in it. Drawn opaque here, it was a
   solid pale skull (Matt, 2026-11-29: "The flying skull should look like it's
   on fire"). pt_d3_ghost 1: see-through, by its program - the ADD overlay
   (never cut out: pt_d3_decal_cutout is for decals on walls) with the glow
   as a second stage, unlit; 0: opaque, as before. Read when the material
   loads: a map reload switches it. */
static bool d3_ghost(const d3material_t* d3)
{
	static cvar_t* cvar_pt_d3_ghost;
	if (!cvar_pt_d3_ghost)
		cvar_pt_d3_ghost = Cvar_Get("pt_d3_ghost", "1", 0);
	return d3->ghost && d3->overlay == D3OVERLAY_ADD && cvar_pt_d3_ghost->integer != 0;
}

static bool d3_decal_cutout(const d3material_t* d3)
{
	static cvar_t* cvar_pt_d3_decal_cutout;
	if (!cvar_pt_d3_decal_cutout)
		cvar_pt_d3_decal_cutout = Cvar_Get("pt_d3_decal_cutout", "1", 0);
	return cvar_pt_d3_decal_cutout->integer != 0
		&& (d3->overlay == D3OVERLAY_ADD || d3->overlay == D3OVERLAY_BLEND);
}

/* A DOOM 3 GLOW'S BRIGHTNESS: its own colour (red parm0 * 2: twice the entity's
   red; the entity's colour itself is not known here) times pt_d3_emissive.

   pt_d3_emissive 0.46 (default). Lit by its glows alone, a Doom 3 map came
   out "a tad too bright" (Matt, 2026-11-27: "Lets just turn down the emissive
   factor on the materials ... maybe cut them in half"), then 0.5 was "better"
   and "maybe we should just come down another 5 - 10 percent". Doom 3 had no
   bounce light; the path tracer's fills every room. 1 = full. Live
   (d3_emissive_changed). */
static float d3_emissive_factor(const d3material_t* d3)
{
	if (!cvar_pt_d3_emissive)
		cvar_pt_d3_emissive = Cvar_Get("pt_d3_emissive", D3_EMISSIVE_DEFAULT, CVAR_ARCHIVE);
	float brightness = max(d3->glow_color[0], max(d3->glow_color[1], d3->glow_color[2]));
	return (brightness > 0 ? brightness : 1.f) * max(0.f, cvar_pt_d3_emissive->value);
}

/* A GLOW'S COLOUR (Matt 2026-11-28: "the emissive lights are the wrong colors
   in a lot of areas"). Two colours Doom 3 had that the glow image alone lost:
   its stage's own (red 1, green .6, blue .2 - d3->glow_color, of which only the
   brightest was kept, as emissive_factor), and, for a light's fixture, the
   light's _color ("<material>#rrggbb", common/bsp_d3.c tint_material) - and so
   the light it casts, which is drawn from the image's texels. Brightness stays
   emissive_factor's.

   THE STAGE'S colour is Doom 3's own and multiplies the image, as Doom 3 did
   on the screen (vkpt_tinted_texture, as stored: sRGB). Where it gives one, no
   light's colour goes over it: a door's lock light (doorlocklightg: red 1,
   green .1, blue .1) whose two triangles each found a different room light
   came out half green, half red (Matt 2026-11-28: "This light on the door is
   half green and half red"). Its colour in another mode is its own material
   (common/d3material.h D3_MODE). So does a "colored" stage's entity colour:
   Doom 3 multiplied that too.

   THE LIGHT'S colour, the guess, goes onto a LAMP only (d3_image_lampness):
   an image of one colour, white or a pale tint. A strip lamp takes the colour
   of the room it lights, which is what Matt asked for - but a picture keeps
   its own: the soda machines' adverts came out all red in their red light's
   colour, white letters and yellow eyes gone ("It looks like it's all red ...
   There should be more contrast"); monitors, kiosks and the bioscanner the
   same. And it RECOLOURS the lamp - the image's brightness in the light's
   colour (vkpt_recoloured_texture) - rather than multiplying, which took the
   yellow-white door lamp (mcitydoorframeglow) under its cyan light to green
   ("the light above the door shouldn't be green it should be more of
   blue/green"). */

/* How much of a lamp an image is, 0..1: its lit texels' (max >= 24 of 255)
   chroma - (max - min) / max - and the spread of their chromaticity (r, g, b)
   / (r + g + b), both weighted by max, as stored; sampled at most 65536
   texels. Measured over mars_city1's glows (scratchpad glowspread.py): lamps
   chroma <= 0.38 and spread <= 0.062 (mcitydoorframeglow 0.38 / 0.051,
   striplight6 0.31 / 0.062, the strips 0); pictures spread >= 0.073 or
   chroma >= 0.45 (soda 0.45 / 0.24, kiosk 0.54 / 0.073, bioscanner 1 / 0).
   -1 with no pixels. */
#define D3_LAMP_CHROMA_FULL     0.40f
#define D3_LAMP_CHROMA_NONE     0.45f
#define D3_LAMP_SPREAD_FULL     0.065f
#define D3_LAMP_SPREAD_NONE     0.075f

static float d3_image_lampness(const image_t* image)
{
	if (!image || !image->pix_data || image->upload_width <= 0 || image->upload_height <= 0)
		return -1.f;
	const int count = image->upload_width * image->upload_height;
	const int step = max(1, count / 65536);
	double w_sum = 0, spread_sum = 0, c_sum[3] = { 0, 0, 0 }, c2_sum = 0;
	for (int i = 0; i < count; i += step) {
		const byte* p = image->pix_data + i * 4;
		const int hi = max(p[0], max(p[1], p[2]));
		const int lo = min(p[0], min(p[1], p[2]));
		if (hi < 24)
			continue;
		const double sum = (double)p[0] + p[1] + p[2];
		w_sum += hi;
		spread_sum += hi - lo;
		for (int k = 0; k < 3; k++) {
			const double c = p[k] / sum;
			c_sum[k] += c * hi;
			c2_sum += c * c * hi;
		}
	}
	if (w_sum <= 0)
		return 1.f;     // nothing lit: nothing to lose
	const float chroma = (float)(spread_sum / w_sum);
	double var = c2_sum / w_sum;
	for (int k = 0; k < 3; k++)
		var -= (c_sum[k] / w_sum) * (c_sum[k] / w_sum);
	const float spread = (float)sqrt(max(var, 0.0));
	float by_chroma = (D3_LAMP_CHROMA_NONE - chroma) / (D3_LAMP_CHROMA_NONE - D3_LAMP_CHROMA_FULL);
	float by_spread = (D3_LAMP_SPREAD_NONE - spread) / (D3_LAMP_SPREAD_NONE - D3_LAMP_SPREAD_FULL);
	by_chroma = min(max(by_chroma, 0.f), 1.f);
	by_spread = min(max(by_spread, 0.f), 1.f);
	return min(by_chroma, by_spread);
}

// (colour) scaled to its brightest channel, as bytes; false if it is white
// enough (all >= 242) or black
static bool d3_tint_bytes(const vec3_t colour, byte out[3])
{
	const float top = max(colour[0], max(colour[1], colour[2]));
	if (top <= 0)
		return false;
	for (int k = 0; k < 3; k++)
		out[k] = (byte)Q_rint(min(max(colour[k] / top, 0.f), 1.f) * 255);
	return min(out[0], min(out[1], out[2])) < 242;
}

static void d3_glow_tint(pbr_material_t* mat, const d3material_t* d3)
{
	if (!mat->image_emissive || MAT_SPECIFIED(mat, MAT_TEXTURE_EMISSIVE) ||
		strstr(mat->image_emissive->name, "*C") || strstr(mat->image_emissive->name, "*R") ||
		strstr(mat->image_emissive->name, "*G"))
		return;

	byte c[3];
	image_t* tinted = NULL;
	vec3_t light;
	const bool has_light = D3Material_Tint(mat->name, light);
	// how much of a lamp the glow is, as Doom 3 drew it (before any cut below)
	const float lamp = has_light ? d3_image_lampness(mat->image_emissive) : -1.f;

	/* A LIGHT'S FIXTURE GLOWS ONLY WHERE ITS LAMP IS (pt_d3_glow_core, percent
	   of the glow image's brightness; 0 = all of the image, as Doom 3 added it).
	   Doom 3 soft-edged a fixture's glow past the lamp to look like bloom, and
	   as an emissive that edge lit a square round it (Matt, 2026-11-28, the
	   mcitya12_2 strips: "Only the oval part of this should be emissive"). The
	   halo's light goes with it: the map's light polys are made from what is
	   left. Read as a material loads: a map reload switches it.

	   A LAMP only, by as much as it is one (d3_image_lampness, as the recolour
	   below): a picture beside a light is all content, no halo. Cut to its
	   brightest texels the soda machines' adverts lost their red and kept
	   blocky white scraps of the letters and face (Matt, 2026-11-28: "This soda
	   machine was working correctly before but it looks broken again"). */
	if (has_light && lamp > 0)
	{
		if (!cvar_pt_d3_glow_core)
			cvar_pt_d3_glow_core = Cvar_Get("pt_d3_glow_core", "80", 0);
		const int percent = (int)Q_rint(max(0, min(100, cvar_pt_d3_glow_core->integer)) * min(lamp, 1.f));
		image_t* core = percent ? vkpt_glow_core_texture(mat->image_emissive, (byte)percent) : NULL;
		if (core)
		{
			mat->image_emissive = core;
			Q_strlcpy(mat->filename_emissive, core->name, sizeof(mat->filename_emissive));
		}
	}
	if (d3_tint_bytes(d3->glow_color, c)) {
		// the stage's own colour, and no light's over it
		tinted = vkpt_tinted_texture(mat->image_emissive, c[0], c[1], c[2]);
	} else if (has_light && d3->glow_colored) {
		// a "colored" stage: Doom 3 multiplied it by its entity's colour
		if (d3_tint_bytes(light, c))
			tinted = vkpt_tinted_texture(mat->image_emissive, c[0], c[1], c[2]);
	} else if (has_light && d3_tint_bytes(light, c)) {
		// a fixture in its light's colour, if it is a lamp
		const int share = lamp > 0 ? (int)Q_rint(lamp * 255) : 0;
		if (share > 0)
			tinted = vkpt_recoloured_texture(mat->image_emissive, c[0], c[1], c[2], (byte)share);
	}
	if (!tinted)
		return;
	mat->image_emissive = tinted;
	Q_strlcpy(mat->filename_emissive, tinted->name, sizeof(mat->filename_emissive));
}

/* A DOOM 3 GLOW IN ANOTHER COLOUR: 'tint r,g,b' on a surface's or a model's
   material (Matt, 2026-12-01, mc_underground's hell skulls, whose
   ghostskull3_add glow is teal: "It's still glowing blue. I think if you
   changed the blue color to orange it would look fine"). Its glow picture
   recoloured - each texel's brightness as stored, in the tint's colour taken
   to its brightest channel (vkpt_recoloured_texture) - so the pattern and the
   brightness stay and only the hue changes; emissive_factor is still how
   bright. A grey tint changes nothing. Not a glow the entry names itself
   (texture_emissive). An effect picture's tint is a multiply, read every frame
   (transparency.c EFFECT MATERIALS). Live: 'mat tint' (d3_glow_retint). */
static void d3_glow_recolour(pbr_material_t* mat)
{
	byte c[3];
	if (mat->effect || !mat->image_emissive || MAT_SPECIFIED(mat, MAT_TEXTURE_EMISSIVE)
		|| !d3_tint_bytes(mat->tint, c))
		return;
	// already this colour (apply_d3_material run again on the same picture)
	char done[20];
	Q_snprintf(done, sizeof(done), "*R%02x%02x%02xff", c[0], c[1], c[2]);
	if (strstr(mat->image_emissive->name, done))
		return;
	image_t* recoloured = vkpt_recoloured_texture(mat->image_emissive, c[0], c[1], c[2], 255);
	if (!recoloured)
		return;
	// its light's colour is measured again from the new picture
	recoloured->processing_complete = false;
	mat->image_emissive = recoloured;
	Q_strlcpy(mat->filename_emissive, recoloured->name, sizeof(mat->filename_emissive));
}

/* DOOM 3 GUI SCREENS (common/bsp_d3.c gui_pass): a surface the engine draws a
   GUI on has a material of its own, "<material>@<slot>", drawn with an image of
   its own that client/doom3.c fills with what the engine drew there
   (vkpt_d3_gui_update) - black until it does, a screen that is off. Doom 3
   drew a GUI unlit, at its own colours: so it is the emissive image, over
   black, as bright as Doom 3's glows (pt_d3_emissive) times pt_d3_gui. Not a
   light unless made one ('mat is_light 1'): SCREENS AS LIGHTS below. */
// D3_GUI_SLOTS (refresh.h): the map's, then those client/doom3.c gives models
static qhandle_t d3_gui_handles[2][D3_GUI_SLOTS];

// a kept handle that is still one of this renderer's images (d3_image_handles_forget)
static bool d3_handle_valid(qhandle_t h)
{
	return h > 0 && h < r_numImages;
}

/* SCREENS AS LIGHTS (Matt, 2026-11-29: "is_light is not working on any of
   screens/panels"). A light poly's colour was measured once, from its emissive
   map, as the map loaded - and a screen is black then (d3_gui_image), its
   pictures coming every frame after: no light poly at all. Now a screen made a
   light is a light over its whole face (bsp_mesh.c; main.c
   d3_screen_model_lights for a door's or the crane's), and copy_light shines
   the mean of its picture now, measured here as each picture comes (every 8th
   texel each way - 80 x 60 of 640 x 480), as an emissive map's light_color is:
   sRGB decoded, plus EMISSIVE_TRANSFORM_BIAS. */
#define D3_GUI_MEAN_STEP    8
static vec3_t d3_gui_means[D3_GUI_SLOTS];

static void d3_gui_measure(int slot, const byte* rgba, int width, int height)
{
	static float linear[256];
	if (linear[255] == 0.f)
	{
		for (int i = 0; i < 256; i++)
		{
			const float x = (float)i / 255.f;
			linear[i] = x < 0.04045f ? x / 12.92f : powf((x + 0.055f) / 1.055f, 2.4f);
		}
	}
	double sum[3] = { 0, 0, 0 };
	int count = 0;
	for (int y = D3_GUI_MEAN_STEP / 2; y < height; y += D3_GUI_MEAN_STEP)
	{
		const byte* row = rgba + (size_t)y * width * 4;
		for (int x = D3_GUI_MEAN_STEP / 2; x < width; x += D3_GUI_MEAN_STEP, count++)
			for (int c = 0; c < 3; c++)
				sum[c] += max(0.f, linear[row[x * 4 + c]] + (float)EMISSIVE_TRANSFORM_BIAS);
	}
	for (int c = 0; c < 3; c++)
		d3_gui_means[slot][c] = count ? (float)(sum[c] / count) : 0.f;
}

const float* vkpt_d3_gui_light(int slot)
{
	static const vec3_t black = { 0.f, 0.f, 0.f };
	return slot >= 0 && slot < D3_GUI_SLOTS ? d3_gui_means[slot] : black;
}

/* THE SCREEN'S CUT-OUT (2026-11-28). Almost no Doom 3 GUI material has
   anything of its own under the GUI (textures/common/entitygui: a guiSurf and
   nothing else), so where the GUI drew nothing Doom 3 showed what was behind
   the surface - a round screen floats on its box - and the black base here was
   a black square round it (Matt). The GUI image's alpha is how much the GUI
   covered (the engine's d3e_gui.cpp DrawSpan); a mask a quarter of its size
   cuts the surface out where that is under pt_d3_gui_cut (vkpt_d3_gui_update),
   sent again only when the shape changes. */
#define D3_GUI_MASK_STEP    4
#define D3_GUI_MASK_W       (D3_GUI_WIDTH / D3_GUI_MASK_STEP)
#define D3_GUI_MASK_H       (D3_GUI_HEIGHT / D3_GUI_MASK_STEP)

static float d3_gui_emissive_factor(const d3material_t* d3);

/* THE SCREEN'S SHINE (pt_d3_gui_shine, its specular factor; 0 = none, as Doom
   3 drew a GUI). Matt, 2026-11-28, the machine gun's ammo display in a bright
   white room: "the colors don't look right" - the engine's own picture of it
   has a dark teal inside and, at 10 in the clip (lowAmmo), an orange number
   (d3host -guis), while on the gun the inside was bright cyan and the number
   pale. The display faces up into the room's ceiling lights at a glancing
   angle, where this shine is strongest - the cause to be confirmed by this
   cvar's A/B there. Live (d3_gui_shine_changed). */
static float d3_gui_shine(void)
{
	if (!cvar_pt_d3_gui_shine)
		cvar_pt_d3_gui_shine = Cvar_Get("pt_d3_gui_shine", "1", CVAR_ARCHIVE);
	return min(max(cvar_pt_d3_gui_shine->value, 0.f), 1.f);
}

static void d3_gui_shine_changed(cvar_t* self)
{
	(void)self;
	int count = 0;
	for (uint32_t i = 0; i < MAX_PBR_MATERIALS; i++)
	{
		pbr_material_t* mat = r_materials + i;
		if (!mat->registration_sequence || MAT_SPECIFIED(mat, MAT_SPECULAR_FACTOR)
			|| D3Material_GuiSlot(mat->name) < 0)
			continue;
		mat->specular_factor = d3_gui_shine();
		count++;
	}
	if (count)
	{
		vkpt_reset_accumulation();
		Com_Printf("pt_d3_gui_shine: %d Doom 3 screen%s\n", count, count == 1 ? "" : "s");
	}
}

static void d3_gui_image_name(int slot, bool mask, char* name, size_t size)
{
	Q_snprintf(name, size, mask ? "**d3guimask_%d**" : "**d3gui_%d**", slot);
}

// the slot's image (or its mask) if it is loaded, NULL if not
static image_t* d3_gui_image_live(int slot, bool mask)
{
	if (slot < 0 || slot >= D3_GUI_SLOTS || !d3_handle_valid(d3_gui_handles[mask][slot]))
		return NULL;
	image_t* image = IMG_ForHandle(d3_gui_handles[mask][slot]);
	char name[MAX_QPATH];
	d3_gui_image_name(slot, mask, name, sizeof(name));
	if (!image || image == R_NOTEXTURE || !image->registration_sequence || strcmp(image->name, name) || !image->pix_data)
		return NULL;
	return image;
}

// black (a screen that is off); its mask: nothing covered yet
static image_t* d3_gui_image(int slot, bool mask)
{
	if (slot < 0 || slot >= D3_GUI_SLOTS)
		return NULL;
	char name[MAX_QPATH];
	d3_gui_image_name(slot, mask, name, sizeof(name));
	const int w = mask ? D3_GUI_MASK_W : D3_GUI_WIDTH, h = mask ? D3_GUI_MASK_H : D3_GUI_HEIGHT;
	byte* pixels = Z_Malloc(w * h * 4);
	for (int i = 0; i < w * h; i++)
	{
		pixels[i * 4 + 0] = pixels[i * 4 + 1] = pixels[i * 4 + 2] = 0;
		pixels[i * 4 + 3] = 255;
	}
	// one made at an earlier load is found again, and keeps its own pixels
	d3_gui_handles[mask][slot] = R_RegisterRawImage(name, w, h, pixels, IT_WALL, mask ? IF_NONE : IF_SRGB);
	image_t* image = d3_gui_handles[mask][slot] ? IMG_ForHandle(d3_gui_handles[mask][slot]) : NULL;
	if (!image || image->pix_data != pixels)
		Z_Free(pixels);
	return image && image != R_NOTEXTURE ? image : NULL;
}

void vkpt_d3_gui_update(int slot, const byte* rgba, int width, int height)
{
	image_t* image = d3_gui_image_live(slot, false);
	if (!image || !rgba || width != image->upload_width || height != image->upload_height)
		return;
	memcpy(image->pix_data, rgba, (size_t)width * height * 4);
	IMG_PixelsEdited(image);
	d3_gui_measure(slot, rgba, width, height);   // SCREENS AS LIGHTS

	image_t* mask = d3_gui_image_live(slot, true);
	if (!mask || mask->upload_width != D3_GUI_MASK_W || mask->upload_height != D3_GUI_MASK_H
		|| width != D3_GUI_WIDTH || height != D3_GUI_HEIGHT)
		return;
	/* WHERE THE SCREEN IS CUT (Matt, 2026-11-28: "Machinegun UI still looks
	   wrong", his #74 stock: the whole display glows teal). The machine gun's
	   panel is an ADDED layer (gui/weapons/machinegun/background, blend add of
	   bg2.tga), and an added layer covers by its brightest channel: the dim
	   teal fill covers 0.13 at the median. Cut at a half, 84% of the panel was
	   cut away and the gun's metal showed through, lit red by the room, with
	   only the numbers and the frame's corners left. Outside the frame the GUI
	   covers nothing (0.008 at the 99th percentile), so the cut is
	   pt_d3_gui_cut of coverage (0.02: 89% of the panel kept, 1% outside the
	   frame - the frame's glow); 0.5 is the cut before. The mask is that cut,
	   all or nothing per texel. */
	static cvar_t* pt_d3_gui_cut;
	if (!pt_d3_gui_cut)
		pt_d3_gui_cut = Cvar_Get("pt_d3_gui_cut", "0.02", CVAR_ARCHIVE);
	const int cut = (int)Q_rint(max(0.0f, min(1.0f, pt_d3_gui_cut->value)) * 255.0f * D3_GUI_MASK_STEP * D3_GUI_MASK_STEP);
	static byte cover[D3_GUI_MASK_W * D3_GUI_MASK_H * 4];
	for (int my = 0; my < D3_GUI_MASK_H; my++)
	{
		for (int mx = 0; mx < D3_GUI_MASK_W; mx++)
		{
			int sum = 0;
			for (int y = 0; y < D3_GUI_MASK_STEP; y++)
			{
				const byte* row = rgba + ((size_t)(my * D3_GUI_MASK_STEP + y) * width + mx * D3_GUI_MASK_STEP) * 4;
				for (int x = 0; x < D3_GUI_MASK_STEP; x++)
					sum += row[x * 4 + 3];
			}
			byte* out = cover + (my * D3_GUI_MASK_W + mx) * 4;
			out[0] = out[1] = out[2] = (sum > 0 && sum >= cut) ? 255 : 0;
			out[3] = 255;
		}
	}
	if (memcmp(cover, mask->pix_data, sizeof(cover)))
	{
		memcpy(mask->pix_data, cover, sizeof(cover));
		IMG_PixelsEdited(mask);
	}
}

/* THE ARCADE MACHINE'S TUBE (client/doom3.c d3_arcade_crt; path_tracer_rgen.h
   crt_screen): the cabinet's screen slot and its tube (0 none, 1 a TV, 2 a VGA
   monitor), as the client last said - every frame it shows Mars City, -1 and 0
   when it does not. The path tracer knows the screen by its picture's texture,
   so only while that image is the slot's live one: a map's registration that
   let it go turns the tube off. */
static int d3_crt_slot = -1, d3_crt_mode;

void vkpt_d3_gui_crt(int slot, int mode)
{
	d3_crt_slot = slot;
	d3_crt_mode = mode >= 1 && mode <= 2 ? mode : 0;
}

void vkpt_d3_gui_crt_ubo(int* texture, int* mode)
{
	image_t* image = d3_crt_mode ? d3_gui_image_live(d3_crt_slot, false) : NULL;
	*texture = image ? (int)(image - r_images) : 0;
	*mode = image ? d3_crt_mode : 0;
}

/* THE ARCADE MACHINE'S MARQUEE (client/doom3.c, client/arcade.c
   CL_Arcade_Games; Matt, 2026-12-09: "just pull the Quake logos out of the
   game pak files and put it on a black background and call it a day ... If
   they have the option set to play both just do Q1 logo plus sign Q2 logo
   centered on a black background ... you could even get away with using the
   Q1 and Q2 logos from the menus" - no glow "yet"). The sign over the
   cabinet's screen (arcade_logo, Super Turbo Turkey Puncher's 256 x 64) shows
   the games the machine plays - 1 Quake, 2 Quake II, 3 both - as their menus'
   emblems: Quake's menudot1 (16 x 24) and Quake II's m_cursor0 (22 x 29, the
   menu's own - the rerelease's green one where it has it), each cut to what it
   covers and the most whole times it fits, centred on black, a plus between
   them for both. 0 is the
   sign's own picture again. Told every frame of a Doom 3 map, and the
   material looked at each time, so one made again (a map load, a reload)
   gets the sign again. */
#define D3_MARQUEE_W		512		// the sign's 4:1, its texels square
#define D3_MARQUEE_H		128
#define D3_MARQUEE_IMAGE	"**d3marquee**"

static struct {
	int				games;			// what the image shows; 0 not made
	qhandle_t		handle;
	image_t*		stock;			// the sign's own picture, while ours is on it
	char			stock_name[MAX_QPATH];
	imagetype_t		stock_type;
	imageflags_t	stock_flags;
} d3_marquee;

/* A RENDERER SWITCH (Matt, 2026-12-10: Doom 3 running, Vulkan -> D3D12, "IMG_ForHandle:
   assertion `h >= 0 && h < r_numImages' failed" a few frames in). Both RTX renderers
   share this file, and its statics outlived the one that made the handles: the next
   renderer's image list starts again, shorter than Vulkan's, and the arcade sign's
   handle (vkpt_d3_marquee, every frame of a Doom 3 map) pointed past its end.
   MAT_Shutdown forgets them; the next renderer makes its own on first use. */
static void d3_image_handles_forget(void)
{
	memset(d3_gui_handles, 0, sizeof(d3_gui_handles));
	memset(&d3_marquee, 0, sizeof(d3_marquee));
}

// a game's emblem from its menu (1 Quake, 2 Quake II): the part of its picture
// it covers - menudot1 is 15 x 15 in its 16 x 24 - so both are of a size
typedef struct {
	const image_t*	pic;
	int				x, y, w, h;
} d3_emblem_t;

static bool d3_marquee_emblem(int game, d3_emblem_t* e)
{
	image_t* image = IMG_Find(game == 1 ? "id1/id1/gfx/menudot1.lmp" : "pics/m_cursor0.pcx", IT_PIC, IF_NONE);
	if (!image || image == R_NOTEXTURE || !image->pix_data || image->pixel_format != PF_R8G8B8A8_UNORM
		|| image->upload_width <= 0 || image->upload_height <= 0)
		return false;
	const int w = image->upload_width, h = image->upload_height;
	int x0 = w, y0 = h, x1 = -1, y1 = -1;
	for (int y = 0; y < h; y++)
	{
		for (int x = 0; x < w; x++)
		{
			if (!image->pix_data[((size_t)y * w + x) * 4 + 3])
				continue;
			x0 = min(x0, x); x1 = max(x1, x);
			y0 = min(y0, y); y1 = max(y1, y);
		}
	}
	if (x1 < 0)
		return false;
	e->pic = image;
	e->x = x0; e->y = y0;
	e->w = x1 - x0 + 1; e->h = y1 - y0 + 1;
	return true;
}

// an emblem s times its size, its left at x, centred top to bottom, over black
static void d3_marquee_blit(byte* out, const d3_emblem_t* e, int x, int s)
{
	const int y0 = (D3_MARQUEE_H - e->h * s) / 2;
	for (int y = max(0, -y0); y < e->h * s && y0 + y < D3_MARQUEE_H; y++)
	{
		const byte* row = e->pic->pix_data + ((size_t)(e->y + y / s) * e->pic->upload_width + e->x) * 4;
		byte* o = out + ((size_t)(y0 + y) * D3_MARQUEE_W) * 4;
		for (int i = max(0, -x); i < e->w * s && x + i < D3_MARQUEE_W; i++)
		{
			const byte* p = row + (i / s) * 4;
			byte* q = o + (size_t)(x + i) * 4;
			q[0] = (byte)(p[0] * p[3] / 255);
			q[1] = (byte)(p[1] * p[3] / 255);
			q[2] = (byte)(p[2] * p[3] / 255);
		}
	}
}

static void d3_marquee_compose(byte* out, int games)
{
	for (int i = 0; i < D3_MARQUEE_W * D3_MARQUEE_H; i++)
	{
		out[i * 4 + 0] = out[i * 4 + 1] = out[i * 4 + 2] = 0;
		out[i * 4 + 3] = 255;
	}
	d3_emblem_t e1, e2;
	const bool q1 = (games & 1) && d3_marquee_emblem(1, &e1);
	const bool q2 = (games & 2) && d3_marquee_emblem(2, &e2);
	const int room = D3_MARQUEE_H * 13 / 16;	// a margin above and below
	const int s1 = q1 ? max(1, room / e1.h) : 0;
	const int s2 = q2 ? max(1, room / e2.h) : 0;
	const int w1 = q1 ? e1.w * s1 : 0, w2 = q2 ? e2.w * s2 : 0;
	// the plus: nine of the emblems' pixels across, its bars three thick
	const int ps = q1 && q2 ? min(s1, s2) : 0;
	const int plus = 9 * ps, gap = 6 * ps;
	int x = (D3_MARQUEE_W - (w1 + w2 + plus + 2 * gap)) / 2;
	if (q1)
	{
		d3_marquee_blit(out, &e1, x, s1);
		x += w1 + gap;
	}
	if (ps)
	{
		const int y0 = (D3_MARQUEE_H - plus) / 2;
		for (int y = 0; y < plus; y++)
		{
			for (int i = 0; i < plus; i++)
			{
				const bool bar = (y >= 3 * ps && y < 6 * ps) || (i >= 3 * ps && i < 6 * ps);
				if (!bar || x + i < 0 || x + i >= D3_MARQUEE_W || y0 + y < 0 || y0 + y >= D3_MARQUEE_H)
					continue;
				byte* q = out + ((size_t)(y0 + y) * D3_MARQUEE_W + x + i) * 4;
				q[0] = q[1] = q[2] = 190;
			}
		}
		x += plus + gap;
	}
	if (q2)
		d3_marquee_blit(out, &e2, x, s2);
}

void vkpt_d3_marquee(int games)
{
	static const char name[] = "doom3/models/mapobjects/arcade_machine/arcade_logo";
	pbr_material_t* mat = find_material(name, Com_HashString(name, RMATERIALS_HASH), r_materials, MAX_PBR_MATERIALS);
	if (!mat)
		return;

	image_t* ours = d3_handle_valid(d3_marquee.handle) ? IMG_ForHandle(d3_marquee.handle) : NULL;
	if (ours && (ours == R_NOTEXTURE || !ours->registration_sequence || strcmp(ours->name, D3_MARQUEE_IMAGE)
		|| !ours->pix_data || ours->upload_width != D3_MARQUEE_W || ours->upload_height != D3_MARQUEE_H))
		ours = NULL;

	games &= 3;
	if (!games)
	{
		if (!ours || mat->image_base != ours)
			return;
		// the sign's own picture: the one it had if that is still loaded, else found again
		image_t* stock = d3_marquee.stock;
		if (!stock || !stock->registration_sequence || strcmp(stock->name, d3_marquee.stock_name))
			stock = d3_marquee.stock_name[0] ? IMG_Find(d3_marquee.stock_name, d3_marquee.stock_type, d3_marquee.stock_flags) : NULL;
		mat->image_base = stock && stock != R_NOTEXTURE ? stock : NULL;
		d3_marquee.stock = NULL;
		vkpt_reset_accumulation();
		return;
	}

	if (!ours || d3_marquee.games != games)
	{
		byte* pixels = Z_Malloc(D3_MARQUEE_W * D3_MARQUEE_H * 4);
		d3_marquee_compose(pixels, games);
		if (!ours)
		{
			// one made at an earlier load is found again, and keeps its own pixels
			d3_marquee.handle = R_RegisterRawImage(D3_MARQUEE_IMAGE, D3_MARQUEE_W, D3_MARQUEE_H, pixels, IT_WALL, IF_SRGB);
			ours = d3_marquee.handle ? IMG_ForHandle(d3_marquee.handle) : NULL;
			if (!ours || ours == R_NOTEXTURE || !ours->pix_data
				|| ours->upload_width != D3_MARQUEE_W || ours->upload_height != D3_MARQUEE_H)
			{
				if (!ours || ours->pix_data != pixels)
					Z_Free(pixels);
				d3_marquee.handle = 0;
				return;
			}
		}
		if (ours->pix_data != pixels)
		{
			memcpy(ours->pix_data, pixels, D3_MARQUEE_W * D3_MARQUEE_H * 4);
			IMG_PixelsEdited(ours);
			Z_Free(pixels);
		}
		d3_marquee.games = games;
		if (mat->image_base == ours)
			vkpt_reset_accumulation();
	}

	if (mat->image_base != ours)
	{
		d3_marquee.stock = mat->image_base;
		d3_marquee.stock_name[0] = 0;
		if (mat->image_base)
		{
			Q_strlcpy(d3_marquee.stock_name, mat->image_base->name, sizeof(d3_marquee.stock_name));
			d3_marquee.stock_type = mat->image_base->type;
			d3_marquee.stock_flags = mat->image_base->flags;
		}
		mat->image_base = ours;
		vkpt_reset_accumulation();
	}
}

static bool apply_d3_gui(pbr_material_t* mat, const d3material_t* d3)
{
	const int slot = D3Material_GuiSlot(mat->name);
	image_t* screen = slot >= 0 ? d3_gui_image(slot, false) : NULL;
	if (!screen)
		return false;

	// nothing of the material's own under the GUI: cut out where it draws nothing
	if (!d3->diffuse[0] && !d3->blend_image[0] && !d3->glow[0] && !d3->glass
		&& !MAT_SPECIFIED(mat, MAT_TEXTURE_MASK) && !mat->image_mask)
	{
		image_t* mask = d3_gui_image(slot, true);
		if (mask)
		{
			mat->image_mask = mask;
			Q_strlcpy(mat->filename_mask, mask->name, sizeof(mat->filename_mask));
		}
	}

	if (!MAT_SPECIFIED(mat, MAT_TEXTURE_EMISSIVE) && !mat->image_emissive)
	{
		mat->image_emissive = screen;
		Q_strlcpy(mat->filename_emissive, screen->name, sizeof(mat->filename_emissive));
	}
	// its light, made one, is its picture now (SCREENS AS LIGHTS)
	if (mat->image_emissive == screen)
		mat->d3_gui_slot1 = slot + 1;
	// black under it, one image for every screen
	if (!MAT_SPECIFIED(mat, MAT_TEXTURE_BASE) && !mat->image_base)
	{
		image_t* black = vkpt_solid_texture_named(screen, IT_WALL, "d3gui/black*K.wal", 0, 0, 0);
		if (black)
		{
			mat->image_base = black;
			Q_strlcpy(mat->filename_base, black->name, sizeof(mat->filename_base));
		}
	}
	if (!MAT_SPECIFIED(mat, MAT_KIND))
		mat->flags = MAT_SetKind(mat->flags, MATERIAL_KIND_REGULAR);
	if (!MAT_SPECIFIED(mat, MAT_METALNESS_FACTOR))
		mat->metalness_factor = 0.f;
	if (!MAT_SPECIFIED(mat, MAT_SPECULAR_FACTOR))
		mat->specular_factor = d3_gui_shine();
	// a screen behind glass: a little shine over it
	if (!mat->image_roughness && !MAT_SPECIFIED(mat, MAT_TEXTURE_ROUGHNESS) && !MAT_SPECIFIED(mat, MAT_ROUGHNESS_OVERRIDE))
		mat->roughness_override = 0.3f;
	if (!MAT_SPECIFIED(mat, MAT_EMISSIVE_FACTOR))
		mat->emissive_factor = d3_gui_emissive_factor(d3);
	if (!MAT_SPECIFIED(mat, MAT_DOUBLE_SIDED) && d3->two_sided)
		mat->flags |= MATERIAL_FLAG_DOUBLE_SIDED;
	/* redrawn in place on a surface that does not move: DLSS-RR kept the old
	   picture and smeared the text and video over each other (Matt, 2026-11-28:
	   "a little bit of bluring smearing on the doom3 computer screens I think
	   they are going to need the DLSS responsive mask") */
	mat->live_picture = true;
	return true;
}

/* A DOOM 3 EYE'S IRIS (d3material_t.eyeball; its texture coordinates are laid
   on by vkpt models.c d3_eyeball_texcoords). Doom 3 multiplied the iris image
   over the head's white (FILTER), so its white is not there: cut out where
   every channel is above D3_EYE_CUT. A zombie's eye is ADDED - a glow, cut out
   where it is dark. Wet: a sharp shine. Without it every Doom 3 character
   had white eyes (Matt, 2026-11-28). */
#define D3_EYE_CUT  200     // kept where the darkest channel is under this, of 255

static void apply_d3_eye(pbr_material_t* mat, const d3material_t* d3, imagetype_t type, imageflags_t flags)
{
	if (d3_load(mat, MAT_TEXTURE_BASE, &mat->image_base, mat->filename_base, d3->overlay_image, type, flags | IF_SRGB))
	{
		mat->original_width = mat->image_base->width;
		mat->original_height = mat->image_base->height;
	}
	const bool add = d3->overlay == D3OVERLAY_ADD;
	if (!MAT_SPECIFIED(mat, MAT_TEXTURE_MASK) && !mat->image_mask && mat->image_base)
	{
		mat->image_mask = vkpt_colour_mask_texture(mat->image_base, add ? D3_ADD_CUT : -D3_EYE_CUT);
		if (mat->image_mask)
			Q_strlcpy(mat->filename_mask, mat->image_mask->name, sizeof(mat->filename_mask));
	}
	if (add && mat->image_base && !MAT_SPECIFIED(mat, MAT_TEXTURE_EMISSIVE) && !mat->image_emissive)
	{
		mat->image_emissive = mat->image_base;
		Q_strlcpy(mat->filename_emissive, mat->image_base->name, sizeof(mat->filename_emissive));
		if (!MAT_SPECIFIED(mat, MAT_EMISSIVE_FACTOR))
			mat->emissive_factor = d3_emissive_factor(d3);
	}
	// drawn whole, the image would be a white patch over the eyelids
	if (!MAT_SPECIFIED(mat, MAT_KIND))
		mat->flags = MAT_SetKind(mat->flags, mat->image_base && mat->image_mask ? MATERIAL_KIND_REGULAR : MATERIAL_KIND_INVISIBLE);
	if (!MAT_SPECIFIED(mat, MAT_METALNESS_FACTOR))
		mat->metalness_factor = 0.f;
	if (!MAT_SPECIFIED(mat, MAT_SPECULAR_FACTOR))
		mat->specular_factor = 1.f;
	if (!mat->image_roughness && !MAT_SPECIFIED(mat, MAT_TEXTURE_ROUGHNESS) && !MAT_SPECIFIED(mat, MAT_ROUGHNESS_OVERRIDE))
		mat->roughness_override = 0.15f;
}

/* A SPECTACLE FRAME (d3material_t.metal): metal, at the Quake III spectacles'
   roughness (quake3.mat monkeyhead2). Its lens is glass (d3->glass). */
#define D3_FRAME_ROUGHNESS  89     // 0.35, of 255
#define D3_VISOR_ROUGHNESS  20     // 0.08: goggles' lens (d3material_t.visor)

/* A SPECTACLE LENS' TINT (d3material_t.lens): glass multiplies what is seen
   through it by its base colour, so the base is the mean of what Doom 3
   multiplied the eye by - over the lens itself, not the clear (white) margin
   round it. In sRGB bytes, as Doom 3 multiplied on the screen: the decode
   makes it the same darkening in linear light. head02's glasses2_fx comes to
   ~232 (~86% let through); Swann's sunglasses (swann/lense) are taken plain,
   not inverted (d3material.c SK_FILTER: the inverted ~7% was too dark).

   A SPECTACLE LENS' SHAPE (Matt, 2026-11-28: "This characters sun glasses
   aren't shaped right"). The lens is a polygon round it: the image's lens
   sits in a margin that left the eye as it was - WHITE in a plain filter
   (glasses2_fx), BLACK in Swann's inverted one (swann/lense, gl_zero,
   gl_one_minus_src_color: a rounded lens on black). As glass of one tint the
   whole polygon was the lens, and Swann's sunglasses were two dark
   rectangles; the tint was a mean taken over his black margin too. The glass
   is cut out to the lens now (pt_d3_lens_cut, read as materials load), the
   margin being whichever of black or white the image's edge is, and the tint
   is the lens' own. A see-through model mesh is only cut through the masked
   hit (main.c, transparent_masked). */
#define D3_LENS_CUT  250    // a white margin: from this darkest channel up, reached from the edge

static image_t* d3_lens_image(const d3material_t* d3, imagetype_t type, imageflags_t flags)
{
	if (!d3->tint[0])
		return NULL;
	image_t* image = IMG_Find(d3->tint, type, flags | IF_SRGB);
	if (!image || image == R_NOTEXTURE || !image->pix_data || image->upload_width < 1 || image->upload_height < 1)
		return NULL;
	return image;
}

// the margin round the lens is black (an inverted filter), by the image's edge
static bool d3_lens_black_margin(const image_t* image)
{
	const int w = image->upload_width, h = image->upload_height;
	uint64_t sum = 0, n = 0;
	for (int y = 0; y < h; y++)
	{
		const int step = (y == 0 || y == h - 1) ? 1 : max(w - 1, 1);
		for (int x = 0; x < w; x += step)
		{
			const byte* q = image->pix_data + 4 * ((size_t)y * w + x);
			sum += max(q[0], max(q[1], q[2]));
			n++;
		}
	}
	return n && sum < n * 128;
}

static image_t* d3_lens_mask(const d3material_t* d3, imagetype_t type, imageflags_t flags)
{
	static cvar_t* pt_d3_lens_cut;
	if (!pt_d3_lens_cut)
		pt_d3_lens_cut = Cvar_Get("pt_d3_lens_cut", "1", 0);
	if (!pt_d3_lens_cut->integer)
		return NULL;
	image_t* image = d3_lens_image(d3, type, flags);
	if (!image)
		return NULL;
	image_t* mask = vkpt_colour_mask_texture(image, d3_lens_black_margin(image) ? D3_ADD_CUT : -D3_LENS_CUT);
	return mask && !mask->alpha_mask_empty ? mask : NULL;
}

/* False: no tint image or no pixels, the base stays white. *sun: the margin is
   black - an inverted filter, sunglasses (Swann's). */
static bool d3_lens_tint(const d3material_t* d3, imagetype_t type, imageflags_t flags, byte out[3], bool* sun)
{
	const image_t* image = d3_lens_image(d3, type, flags);
	if (!image)
		return false;
	const bool black_margin = d3_lens_black_margin(image);
	*sun = black_margin;
	uint64_t sum[3] = { 0, 0, 0 };
	uint64_t n = 0;
	const byte* p = image->pix_data;
	const size_t count = (size_t)image->upload_width * image->upload_height;
	for (size_t i = 0; i < count; i++, p += 4)
	{
		const int top = max(p[0], max(p[1], p[2]));
		if (black_margin ? top < D3_ADD_CUT : top >= 250)
			continue;   // the clear margin
		sum[0] += p[0];
		sum[1] += p[1];
		sum[2] += p[2];
		n++;
	}
	if (!n)
		return false;
	for (int k = 0; k < 3; k++)
		out[k] = (byte)((sum[k] + n / 2) / n);
	return true;
}

static void apply_d3_frame(pbr_material_t* mat, const d3material_t* d3, imagetype_t type, imageflags_t flags)
{
	image_t* like = d3_load(mat, MAT_TEXTURE_BASE, &mat->image_base, mat->filename_base, d3->diffuse, type, flags | IF_SRGB);
	if (!like)
		return;
	if (!mat->image_roughness)
		q3_solid_slot(mat, like, MAT_TEXTURE_ROUGHNESS, &mat->image_roughness, mat->filename_roughness, "R89",
		              D3_FRAME_ROUGHNESS, D3_FRAME_ROUGHNESS, D3_FRAME_ROUGHNESS);
	if (!mat->image_metallic)
		q3_solid_slot(mat, like, MAT_TEXTURE_METALLIC, &mat->image_metallic, mat->filename_metallic, "M1", 255, 255, 255);
	if (!MAT_SPECIFIED(mat, MAT_METALNESS_FACTOR))
		mat->metalness_factor = 1.f;
}

/* ZOMBIE VISORS (d3material_t.zombie_visor). Matt, 2026-12-02: "I think these
   troops that have been turned into monsters should have red glowing
   visors/goggles". The Z-Secs' solid goggles (dgog, a visor: a polished lens
   of id's dark red, cut by its alpha) glow red: a solid red emissive (sRGB
   D3_ZOMBIE_VISOR_RGB) at emissive_factor pt_d3_zombie_visor (live;
   'mat emissive_factor' and 'mat tint' on the material too). Matt, same
   evening, at 1.5 (the lens blown out to white): "It should also be way less
   bright. It basically should just look like red glass and almost not
   emissive" - 0.00001 now, his own pick after trying 0.1 ("This should be
   the default for this"). The shotgun Z-Sec's broken zsgogs2damage glowed
   too until then ("the other one I looked at wasn't supposed to be red"): it
   is a spectacle lens again (d3material.c). A model's only, so not a light
   (EVERY GLOW IS A LIGHT is the world's). pt_d3_zombie_visor 0 as materials
   load: as before. */
#define D3_ZOMBIE_VISOR_RGB 255, 40, 16

static bool d3_zombie_visor_on(const d3material_t* d3)
{
	return d3->zombie_visor && cvar_pt_d3_zombie_visor && cvar_pt_d3_zombie_visor->value > 0.f;
}

static void d3_zombie_visor(pbr_material_t* mat, image_t* like)
{
	if (!mat->image_emissive)
		q3_solid_slot(mat, like, MAT_TEXTURE_EMISSIVE, &mat->image_emissive, mat->filename_emissive, "ZV",
		              D3_ZOMBIE_VISOR_RGB);
	if (mat->image_emissive && !MAT_SPECIFIED(mat, MAT_EMISSIVE_FACTOR))
		mat->emissive_factor = max(cvar_pt_d3_zombie_visor->value, 0.f);
}

/* A see-through glow in the air, not on a surface: Doom 3's fake of light in
   fog and dust - a beam, a spotlight's cone, a flare, sheets of dust and smoke.
   The path tracer makes the real light, so these are not drawn. */
static bool d3_fake_volume(const d3material_t* d3)
{
	static const char* const words[] = {
		"beam", "fog", "dust", "smoke", "spotlight", "flare", "glare", "halo", "shaft", "lightray", "/particles/"
	};
	for (int i = 0; i < (int)q_countof(words); i++)
		if (strstr(d3->name, words[i]))
			return true;
	return false;
}

// pt_d3_glow_motion: a Doom 3 glow that turns or grows moves (apply_d3_material)
static bool d3_glow_motion_on(void)
{
	static cvar_t* cvar_pt_d3_glow_motion;
	if (!cvar_pt_d3_glow_motion)
		cvar_pt_d3_glow_motion = Cvar_Get("pt_d3_glow_motion", "1", 0);
	return cvar_pt_d3_glow_motion->integer != 0;
}

static void apply_d3_material(pbr_material_t* mat, const d3material_t* d3, imagetype_t type, imageflags_t flags)
{
	mat->live_picture = false;
	mat->multiply_decal = false;
	mat->decal_glow = false;
	mat->no_shadow = d3->no_shadows;
	mat->d3_colored = d3->glow[0] && d3->glow_colored;
	// THE BURN AWAY (d3material_t.burn_image): a model's skin that a dead
	// monster burns away by - its picture, colour and all (main.c
	// d3_burn_instance). Its alpha is the order, never sRGB.
	mat->image_burn = NULL;
	mat->burn_cuts = mat->burn_fire = false;
	if (type == IT_SKIN && d3->burn_image[0] && (d3->burn_cuts || d3->burn_fire))
	{
		image_t* burn = IMG_Find(d3->burn_image, type, flags | IF_SRGB);
		if (burn && burn != R_NOTEXTURE)
		{
			mat->image_burn = burn;
			mat->burn_cut = d3->burn_cut;
			mat->burn_edge = d3->burn_edge;
			mat->burn_rate = d3->burn_rate;
			mat->burn_cuts = d3->burn_cuts;
			mat->burn_fire = d3->burn_fire;
		}
	}
	// a GUI screen's own material (above): the map's, or a model's (a skin)
	if (d3->gui && (type == IT_WALL || type == IT_SKIN) && apply_d3_gui(mat, d3))
		return;
	if (d3->eyeball)
	{
		apply_d3_eye(mat, d3, type, flags);
		return;
	}
	/* A KIND TAKEN BACK, as apply_q3_shader's. The solid stand-ins below - a
	   glow-only surface's black base (*K), glass's white, a mirror's and a
	   visor's roughness and metal - are this function's own doing, but a slot
	   is only ever filled while EMPTY, and 'mat reload' (and 'mat
	   create_instance', which reloads) keeps the slots a tuning-only entry
	   leaves unsaid. So the second time through, admin's pentagram
	   (pentastic1_spectrum, doom3.mat's emissive_factor-only entry) still had
	   its black pentastic1*K.wal: no longer glow_only, it came out kind
	   REGULAR - a solid black square with the glow on it, the blood under it
	   cut off - where a cold load makes it a see-through glow the camera ray
	   passes (decal_glow). Matt, 2026-12-05: "These pentagram still has a
	   black square around it", "it should be like glowing emissive decal on
	   the floor"; his 'mat print' after two create_instance reloads read
	   texture_base pentastic1*K.wal, kind REGULAR. Every glow-only Doom 3
	   surface did the same after a reload (adverts, lock lights, lettering).
	   It starts without them; what it decides now puts them back. Not a slot
	   the entry names. */
	q3_drop_solid_slot(mat, MAT_TEXTURE_BASE, &mat->image_base, mat->filename_base);
	q3_drop_solid_slot(mat, MAT_TEXTURE_ROUGHNESS, &mat->image_roughness, mat->filename_roughness);
	q3_drop_solid_slot(mat, MAT_TEXTURE_METALLIC, &mat->image_metallic, mat->filename_metallic);
	// metal: its roughness and metallic before the rest would fill them
	if (d3->metal)
		apply_d3_frame(mat, d3, type, flags);
	// a visor (d3material_t.visor): polished, a dark lens that reflects; the
	// Z-Secs' solid ones glow red (ZOMBIE VISORS)
	const bool zombie = d3_zombie_visor_on(d3);
	if (d3->visor || zombie)
	{
		image_t* like = d3_load(mat, MAT_TEXTURE_BASE, &mat->image_base, mat->filename_base,
		                        d3->diffuse[0] ? d3->diffuse : d3->tint, type, flags | IF_SRGB);
		if (like && !mat->image_roughness)
			q3_solid_slot(mat, like, MAT_TEXTURE_ROUGHNESS, &mat->image_roughness, mat->filename_roughness, "R20",
			              D3_VISOR_ROUGHNESS, D3_VISOR_ROUGHNESS, D3_VISOR_ROUGHNESS);
		if (like && zombie)
			d3_zombie_visor(mat, like);
	}

	/* A decal drawn over what is behind it by its program (see_through): its
	   overlay image is its colour - the program's one stage - and anything that
	   does not run the program sees that. Otherwise a decal's image is its
	   colour, cut out (d3_decal_cutout). */
	// a ghost: see-through, or (pt_d3_ghost 0) opaque, as before 2026-11-29
	const bool ghost = d3_ghost(d3);
	const bool ghost_off = d3->ghost && !ghost;
	bool cutout = d3_decal_cutout(d3) && !d3->ghost;
	bool see_through = d3->overlay != D3OVERLAY_NONE && !cutout && !ghost_off;
	const char* base = see_through ? d3->overlay_image : d3->diffuse[0] ? d3->diffuse : d3->blend_image;

	if (d3_load(mat, MAT_TEXTURE_BASE, &mat->image_base, mat->filename_base, base, type, flags | IF_SRGB))
	{
		mat->original_width = mat->image_base->width;
		mat->original_height = mat->image_base->height;
	}
	const bool own_normals = !MAT_SPECIFIED(mat, MAT_TEXTURE_NORMALS) && !mat->image_normals;
	d3_load(mat, MAT_TEXTURE_NORMALS, &mat->image_normals, mat->filename_normals, d3->bump, type, flags);
	if (own_normals)
		d3_normals_opaque(mat->image_normals);
	d3_load(mat, MAT_TEXTURE_ROUGHNESS, &mat->image_roughness, mat->filename_roughness, d3->roughness, type, flags);
	/* The entry's own glow, loaded NOW, as apply_q3_shader's: a tuning-only
	   entry (no texture_base) reaches here from MAT_Find before its
	   texture_emissive is loaded - that load comes after this call - and
	   d3_load leaves a slot the entry names alone, so EVERY GLOW IS A LIGHT
	   (below) saw no glow: the surface came out no light (is_light 0,
	   bsp_radiance 1), with no light polys and no style bits, and its
	   light_styles did nothing. Matt, 2026-12-02, mc_underground's
	   whiteblock#c7e7ff with his painted whiteblock_emit.png: "I set the light
	   style on this material to florcent flicker. I saw it work last night but
	   it's not working now" - he had seen it live, before the next map load.
	   'mat reload' loads before calling this, so it was only ever a fresh
	   load. d3_glow_tint and d3_glow_recolour leave an entry's glow as it is. */
	if (MAT_SPECIFIED(mat, MAT_TEXTURE_EMISSIVE) && mat->filename_emissive[0] && !mat->image_emissive)
	{
		load_material_image(&mat->image_emissive, mat->filename_emissive, mat, type, flags | IF_SRGB);
		if (mat->image_emissive == R_NOTEXTURE)
			mat->image_emissive = NULL;
	}
	d3_load(mat, MAT_TEXTURE_EMISSIVE, &mat->image_emissive, mat->filename_emissive, d3->glow, type, flags | IF_SRGB);
	d3_glow_tint(mat, d3);
	d3_glow_recolour(mat);  // 'tint r,g,b'

	if (!MAT_SPECIFIED(mat, MAT_METALNESS_FACTOR))
		mat->metalness_factor = d3->metal ? 1.f : 0.f;
	if (!MAT_SPECIFIED(mat, MAT_SPECULAR_FACTOR))
		mat->specular_factor = 1.f;

	// cut out where the colour's alpha says: the alphaTest, or a decal's blend
	// that is not drawn over what is behind it
	const bool cut = d3->alpha_test > 0 || (!d3->diffuse[0] && d3->blend_image[0] && !see_through);
	if (cut && !MAT_SPECIFIED(mat, MAT_TEXTURE_MASK) && !mat->image_mask && mat->image_base)
	{
		int func = d3->alpha_test > 0 && d3->alpha_test < 0.25f ? Q3ALPHA_GT0 : Q3ALPHA_GE128;
		mat->image_mask = vkpt_alpha_mask_texture(mat->image_base, func);
		if (mat->image_mask)
			Q_strlcpy(mat->filename_mask, mat->image_mask->name, sizeof(mat->filename_mask));
	}
	// an added decal: cut out where it is dark, which added nothing
	else if (cutout && d3->overlay == D3OVERLAY_ADD && !MAT_SPECIFIED(mat, MAT_TEXTURE_MASK) && !mat->image_mask && mat->image_base)
	{
		mat->image_mask = vkpt_colour_mask_texture(mat->image_base, D3_ADD_CUT);
		if (mat->image_mask)
			Q_strlcpy(mat->filename_mask, mat->image_mask->name, sizeof(mat->filename_mask));
	}

	/* No mask could be made (the image's pixels are gone, a reload): drawn
	   whole the decal would be a solid square over the floor, so it goes
	   see-through after all. */
	if (cutout && !mat->image_mask && mat->image_base && !MAT_SPECIFIED(mat, MAT_TEXTURE_MASK))
	{
		cutout = false;
		see_through = true;
		if (!MAT_SPECIFIED(mat, MAT_TEXTURE_BASE) && d3->overlay_image[0])
		{
			mat->image_base = NULL;
			mat->filename_base[0] = 0;
			d3_load(mat, MAT_TEXTURE_BASE, &mat->image_base, mat->filename_base, d3->overlay_image, type, flags | IF_SRGB);
		}
	}

	/* HOLES IN A SKIN SUIT (main.c d3_holes_instance; client doom3.c, the same
	   title). Matt, 2026-12-15, of the revenant: "Instead of a blood decal could
	   we just create a patch of transparency on the skin suit?" A skin suit is a
	   model's lit colour that Doom 3 drew translucent - its light added over the
	   bones under it (revenant2: translucent, diffusemap, bumpmap, specularmap) -
	   and that is drawn here as a solid surface, cut out only where it is dark.
	   Doom 3 put no wound on it (no overlays on a translucent surface without
	   forceOverlays, Material.cpp), so its wounds are on the bones under it:
	   where those are, its entity carries holes, and it is cut through them. */
	mat->d3_skin_suit = cutout && d3->overlay == D3OVERLAY_ADD && d3->translucent && d3->diffuse[0] &&
		d3->bump[0] && strstr(d3->name, "/models/") != NULL;

	const bool glow_only = !mat->image_base && mat->image_emissive;

	/* Glass is decided before "nothing to draw": Doom 3's panes have no
	   colour image (d3material.c finish_material), and were all invisible
	   until 2026-11-27 (Matt: "not seeing any of the glass surfaces"). */
	if (!MAT_SPECIFIED(mat, MAT_KIND))
	{
		uint32_t kind = MATERIAL_KIND_REGULAR;
		if (d3->no_draw)
			kind = MATERIAL_KIND_INVISIBLE;
		else if (d3->sky)
			kind = MATERIAL_KIND_SKY;
		// a Z-Sec's goggles: a solid lens, the broken one's too (ZOMBIE VISORS)
		else if (zombie && mat->image_base)
			kind = MATERIAL_KIND_REGULAR;
		// a mirror, or nothing but a reflection map (d3->chrome): a mirror finish
		else if (d3->mirror || d3->chrome)
			kind = MATERIAL_KIND_CHROME;
		else if (d3->glass)
			kind = MATERIAL_KIND_GLASS;
		else if (!mat->image_base && !mat->image_emissive)
			kind = MATERIAL_KIND_INVISIBLE;
		// a decal over what is behind it: its program says how much shows (a
		// cut-out decal is an ordinary surface where it is kept)
		else if (see_through)
			kind = MATERIAL_KIND_TRANSPARENT;
		else if (d3->surface_type == D3SURF_LIQUID && d3->translucent)
			kind = MATERIAL_KIND_WATER;
		// a see-through glow and nothing else on a surface - a soda machine's
		// lit advert, a door's lock light, glowing lettering - only adds light
		// over what is behind it (q3_additive below)
		else if (glow_only && d3->translucent)
			kind = d3_fake_volume(d3) ? MATERIAL_KIND_INVISIBLE : MATERIAL_KIND_TRANSPARENT;
		mat->flags = MAT_SetKind(mat->flags, kind);
	}

	const bool is_glass = MAT_IsKind(mat->flags, MATERIAL_KIND_GLASS);
	const bool is_mirror = MAT_IsKind(mat->flags, MATERIAL_KIND_CHROME);

	/* Matt, 2026-11-27: "these soda machines should also have screens on them".
	   Their adverts (sodamachine_add), like a door's lock light or glowing
	   lettering, are a translucent glow and nothing else: Doom 3 added it over
	   the surface behind. Until 11-28 all of these were taken for halos and not
	   drawn; now only d3_fake_volume's are. Nothing of the surface shows, only
	   its glow: alpha 0, as a Quake III additive effect (bsp_mesh.c, main.c). */
	mat->q3_additive = glow_only && d3->translucent && !see_through
		&& MAT_IsKind(mat->flags, MATERIAL_KIND_TRANSPARENT);

	/* No specular map: Doom 3 drew it with no shine at all. Decided after the
	   kind - a mirror has no specular map either, and this used to make the
	   washroom mirror fully rough: roughness_override is a floor under the
	   mirror's roughness-0 map, so it came out a grey metal panel (Matt,
	   2026-11-27: "this mirror should probably be drawn at a super low
	   roughness or as kind CHROME"). */
	if (!is_mirror && !is_glass && !mat->image_roughness && !MAT_SPECIFIED(mat, MAT_TEXTURE_ROUGHNESS)
		&& !MAT_SPECIFIED(mat, MAT_ROUGHNESS_OVERRIDE))
		mat->roughness_override = 1.f;

	// the decal's program (q3stages.c): its colour and how much of it covers
	{
		static const int modes[] = { 0, Q3_OVERLAY_FILTER, Q3_OVERLAY_BLEND, Q3_OVERLAY_PREMUL };
		if (see_through && d3->overlay < q_countof(modes) && mat->image_base
			&& MAT_IsKind(mat->flags, MATERIAL_KIND_TRANSPARENT))
		{
			vkpt_q3_build_overlay_program(mat, mat->image_base, modes[d3->overlay]);
			if (ghost)
				vkpt_q3_overlay_add_glow(mat, mat->image_emissive);
		}
		/* A GLOW THAT TURNS OR GROWS (q3stages.c vkpt_q3_build_d3_glow_program):
		   a see-through glow whose added pictures Doom 3 spins, pulses or slides -
		   the BFG's charge ring and star. pt_d3_glow_motion 0 (read as materials
		   load): its first picture standing still, as before 2026-12-14. */
		else if (mat->q3_additive && d3->num_glow_stages > 0 && d3_glow_motion_on())
		{
			vkpt_q3_build_d3_glow_program(mat, d3,
				MAT_SPECIFIED(mat, MAT_TEXTURE_EMISSIVE) ? mat->image_emissive : NULL, type, flags);
			// the program says per pixel what shows (alpha 0 where it only adds)
			if (mat->q3_program)
				mat->q3_additive = false;
		}
		else
			mat->q3_program = 0;
		// a multiply: the camera ray passes it (primary_rays.rgen
		// skip_multiply_decals) unless pt_d3_decal_multiply is 0, when the
		// program above draws it; other rays still see the program
		mat->multiply_decal = mat->q3_program && d3->overlay == D3OVERLAY_FILTER;

		/* A DECAL THAT IS ONLY A GLOW (pt_d3_decal_glow, read as the material
		   loads). Admin's pentagram (pentastic1_spectrum) lies over the hell
		   office's blood; the camera ray stopped on it - a see-through glow,
		   not a multiply decal - and went on to the floor without the decals
		   under it (reflect_refract.rgen knows none): a square of floor with
		   the blood cut off at its edges, bright from its glow's light (Matt,
		   2026-12-02, with pt_d3_spectrum_light above). Now the ray passes it as
		   it passes a multiply decal, and its glow is added to the surface it
		   lies on, under the decals in front of it (primary_rays.rgen
		   skip_multiply_decals). pt_d3_decal_glow 0: it stops the ray, as before. */
		static cvar_t* cvar_pt_d3_decal_glow;
		if (!cvar_pt_d3_decal_glow)
			cvar_pt_d3_decal_glow = Cvar_Get("pt_d3_decal_glow", "1", 0);
		mat->decal_glow = cvar_pt_d3_decal_glow->integer && d3->decal && mat->q3_additive && !mat->q3_program
			&& MAT_IsKind(mat->flags, MATERIAL_KIND_TRANSPARENT);
	}

	// glass and mirrors: white, the path tracer does what is seen in them
	// (as apply_q3_shader's). The white stand-in is cloned from an image of
	// the material's; a pane with none lends its editor image for that.
	if ((is_glass || is_mirror) && !mat->image_base && !mat->image_emissive)
		d3_load(mat, MAT_TEXTURE_BASE, &mat->image_base, mat->filename_base, d3->editor, type, flags | IF_SRGB);
	image_t* like = mat->image_base ? mat->image_base : mat->image_emissive;
	if ((is_glass || is_mirror) && like)
	{
		byte tint[3] = { 255, 255, 255 };
		char tag[16] = "W";
		// a spectacle lens: cut out to its image's lens (d3_lens_mask)
		if (is_glass && d3->lens && !MAT_SPECIFIED(mat, MAT_TEXTURE_MASK) && !mat->image_mask)
		{
			mat->image_mask = d3_lens_mask(d3, type, flags);
			if (mat->image_mask)
				Q_strlcpy(mat->filename_mask, mat->image_mask->name, sizeof(mat->filename_mask));
		}
		bool sun = false;
		if (is_glass && d3->lens && d3_lens_tint(d3, type, flags, tint, &sun))
		{
			/* CLEAR GLASSES (Matt, 2026-11-29, C. Rodgers' head h1: "On these
			   characters the glass should be less tinted"; 2026-11-30: "this
			   character shouldn't have tinted glasses ... The rest of the
			   scientist characters should have regular glasses"). head02's
			   glasses2_fx lens is a teal filter, ~(143 174 175) - 28-44% let
			   through, as Doom 3 multiplied it; mcneil/glasses_fx (RoE) and
			   glasses2_fx_burn are the same kind. Its darkening times
			   pt_d3_glasses_tint (read as materials load; 1 = Doom 3's, 0 =
			   clear, the default). Only Swann wears sunglasses (swann/lense,
			   the one black-margin lens, on swann.md5mesh alone): those are
			   pt_d3_sunglasses below. */
			/* ...but McNeil's (RoE, mcneil/glasses_fx: a teal lens, ~128 161
			   161 sRGB) a slight bluish green of its own (Matt, 2026-12-13: "The
			   glass part should have a slight bluish green tint"):
			   pt_d3_mcneil_glasses_tint of Doom 3's darkening, 0.25 - ~74% of
			   red and ~81% of green and blue let through. The other scientists'
			   stay pt_d3_glasses_tint's. Read as materials load. */
			if (!sun)
			{
				static cvar_t* pt_d3_glasses_tint;
				static cvar_t* pt_d3_mcneil_glasses_tint;
				if (!pt_d3_glasses_tint)
					pt_d3_glasses_tint = Cvar_Get("pt_d3_glasses_tint", "0", 0);
				if (!pt_d3_mcneil_glasses_tint)
					pt_d3_mcneil_glasses_tint = Cvar_Get("pt_d3_mcneil_glasses_tint", "0.25", 0);
				const bool mcneil = strstr(mat->name, "/characters/mcneil/") != NULL;
				const float k = min(max((mcneil ? pt_d3_mcneil_glasses_tint : pt_d3_glasses_tint)->value, 0.f), 1.f);
				for (int c = 0; c < 3; c++)
					tint[c] = (byte)(255.f - (255.f - tint[c]) * k + 0.5f);
			}
			Q_snprintf(tag, sizeof(tag), "T%02x%02x%02x", tint[0], tint[1], tint[2]);
		}
		/* SUNGLASSES (Matt, 2026-11-29, Swann: "make them a little bit more
		   tinted like sun glasses. They are a little too clear now"). His lens
		   taken plain lets ~49% through (swann/lense, ~185 sRGB); Doom 3's
		   inverted filter let ~6% (too dark, 11-28). The base times
		   pt_d3_sunglasses (read as materials load; 1 = the plain tint) as
		   base_factor, which `mat base_factor` changes live. 0.6 -> 0.45
		   (Matt, 2026-12-02: with the desk light working in the cutscene "you
		   almost can't tell they are sunglasses ... Not a lot, just a little
		   bit more"): ~29% -> ~22% let through, ~12% darker on screen. */
		if (sun && !MAT_SPECIFIED(mat, MAT_BASE_FACTOR))
		{
			static cvar_t* pt_d3_sunglasses;
			if (!pt_d3_sunglasses)
				pt_d3_sunglasses = Cvar_Get("pt_d3_sunglasses", "0.45", CVAR_ARCHIVE);
			mat->base_factor = min(max(pt_d3_sunglasses->value, 0.f), 1.f);
		}
		/* A pane's print and smudges (d3material_t.coat): its metallic map,
		   which glass reads as how much more it reflects (reflect_refract.rgen
		   pt_glass_coat) - Doom 3 added its reflection cube map through it. */
		if (is_glass && d3->coat[0] && !MAT_SPECIFIED(mat, MAT_TEXTURE_METALLIC)
			&& d3_load(mat, MAT_TEXTURE_METALLIC, &mat->image_metallic, mat->filename_metallic, d3->coat, type, flags)
			&& !MAT_SPECIFIED(mat, MAT_METALNESS_FACTOR))
			mat->metalness_factor = 1.f;
		/* No mask, but a cube map added over all of it (the weapons lockers'
		   chiglass1blue): evenly, D3_GLASS_EVEN_COAT of the way to a mirror.
		   A full map and the share in metalness_factor, which the shader
		   multiplies in - the stand-in is cloned from an sRGB picture. */
		else if (is_glass && d3->coat_even && !MAT_SPECIFIED(mat, MAT_TEXTURE_METALLIC) && !mat->image_metallic)
		{
			q3_solid_slot(mat, like, MAT_TEXTURE_METALLIC, &mat->image_metallic, mat->filename_metallic, "C1", 255, 255, 255);
			if (mat->image_metallic && !MAT_SPECIFIED(mat, MAT_METALNESS_FACTOR))
				mat->metalness_factor = D3_GLASS_EVEN_COAT;
		}
		q3_solid_slot(mat, like, MAT_TEXTURE_BASE, &mat->image_base, mat->filename_base, tag, tint[0], tint[1], tint[2]);
		if (is_mirror)
		{
			if (!mat->image_roughness)
				q3_solid_slot(mat, like, MAT_TEXTURE_ROUGHNESS, &mat->image_roughness, mat->filename_roughness, "R0", 0, 0, 0);
			if (!mat->image_metallic)
				q3_solid_slot(mat, like, MAT_TEXTURE_METALLIC, &mat->image_metallic, mat->filename_metallic, "M1", 255, 255, 255);
			if (!MAT_SPECIFIED(mat, MAT_METALNESS_FACTOR))
				mat->metalness_factor = 1.f;
		}
		if (!MAT_SPECIFIED(mat, MAT_TEXTURE_EMISSIVE))
		{
			mat->image_emissive = NULL;
			mat->filename_emissive[0] = 0;
		}
	}
	/* A glow drawn over nothing (no colour image, not see-through): Doom 3
	   drew the surface black and added the glow. */
	else if (glow_only && !MAT_IsKind(mat->flags, MATERIAL_KIND_INVISIBLE))
	{
		q3_solid_slot(mat, mat->image_emissive, MAT_TEXTURE_BASE, &mat->image_base, mat->filename_base, "K", 0, 0, 0);
	}

	/* EVERY GLOW IS A LIGHT - for Doom 3 the only lights there are, as bright
	   as d3_emissive_factor says.

	   BUT NOT A SPECTRUM'S (pt_d3_spectrum_light 0, read as the material
	   loads). Matt, 2026-12-02, admin's hell office: "Something is going on
	   with how these blood decales are placed" - a hard-edged orange octagon
	   over the floor's blood between the candles. It was the pentagram there
	   (textures/hell/pentastic1_spectrum: a decal 0.35 units over the floor,
	   facing down, two-sided), seen only in its spectrum's light, whose picture
	   d3material.c makes its glow: as a light it shone the mean of the texels
	   under each of its triangles down onto the floor right under it - bright
	   where the circle is, dim at the black corners, so an octagon. In Doom 3
	   it is a decal that the spectrum's light shows; it lights nothing. It
	   still glows by its spectrum's style where it is seen.
	   pt_d3_spectrum_light 1: a light, as before. */
	static cvar_t* cvar_pt_d3_spectrum_light;
	if (!cvar_pt_d3_spectrum_light)
		cvar_pt_d3_spectrum_light = Cvar_Get("pt_d3_spectrum_light", "0", 0);
	const bool dark_spectrum = d3->spectrum > 0 && !cvar_pt_d3_spectrum_light->integer;
	if (type == IT_WALL && mat->image_emissive && !is_glass && !is_mirror
		&& !MAT_IsKind(mat->flags, MATERIAL_KIND_INVISIBLE) && !MAT_IsKind(mat->flags, MATERIAL_KIND_SKY))
	{
		if (!MAT_SPECIFIED(mat, MAT_IS_LIGHT) && !dark_spectrum)
			mat->flags |= MATERIAL_FLAG_LIGHT;
		if (!MAT_SPECIFIED(mat, MAT_BSP_RADIANCE))
			mat->bsp_radiance = false;
		if (!MAT_SPECIFIED(mat, MAT_EMISSIVE_FACTOR))
			mat->emissive_factor = d3_emissive_factor(d3);
	}

	if (!MAT_SPECIFIED(mat, MAT_DOUBLE_SIDED) && d3->two_sided)
		mat->flags |= MATERIAL_FLAG_DOUBLE_SIDED;

	// a picture that spins (the fans' fanspin) or slides (the hell flesh's
	// translate): a program moves it, its maps with it (q3stages.c
	// vkpt_q3_build_move_program); Doom 3's turns, with tcMod rotate's sign,
	// its slides as tcMod scroll's (both add to the coordinates)
	if (!mat->q3_program && (d3->rotate_rate != 0 || d3->scroll_rate[0] != 0 || d3->scroll_rate[1] != 0)
		&& mat->image_base && MAT_IsKind(mat->flags, MATERIAL_KIND_REGULAR))
	{
		vkpt_q3_build_move_program(mat, -d3->rotate_rate * 360.f, d3->scroll_rate, d3->alpha_test > 0);
		// a program's glow is all it emits: one that glows keeps it (still)
		if (mat->q3_program && mat->image_emissive)
			vkpt_q3_overlay_add_glow(mat, mat->image_emissive);
	}
}

/* pt_d3_emissive changed: every loaded Doom 3 glow takes it now. The material's
   emissive_factor is read as it is drawn and as its lights are copied each
   frame (main.c copy_light), as 'mat emissive_factor' is - no reload. One a
   .mat or the console set keeps its own. */
static float d3_gui_emissive_factor(const d3material_t* d3)
{
	if (!cvar_pt_d3_gui)
		cvar_pt_d3_gui = Cvar_Get("pt_d3_gui", "1", CVAR_ARCHIVE);
	return d3_emissive_factor(d3) * max(0.f, cvar_pt_d3_gui->value);
}

static void d3_emissive_changed(cvar_t* self)
{
	(void)self;
	int count = 0;
	for (uint32_t i = 0; i < MAX_PBR_MATERIALS; i++)
	{
		pbr_material_t* mat = r_materials + i;
		if (!mat->registration_sequence || MAT_SPECIFIED(mat, MAT_EMISSIVE_FACTOR))
			continue;
		const bool screen = D3Material_GuiSlot(mat->name) >= 0;
		if (!mat->image_emissive)
			continue;
		const d3material_t* d3 = d3_material_for(mat->name, mat->image_type);
		// a spectrum's glow is no light (pt_d3_spectrum_light) but glows as the rest
		if (!d3 || (!(mat->flags & MATERIAL_FLAG_LIGHT) && !screen && d3->spectrum <= 0))
			continue;
		mat->emissive_factor = screen ? d3_gui_emissive_factor(d3) : d3_emissive_factor(d3);
		count++;
	}
	if (count)
	{
		vkpt_reset_accumulation();
		Com_Printf("pt_d3_emissive: %d Doom 3 glow%s\n", count, count == 1 ? "" : "s");
	}
}

/* pt_d3_zombie_visor changed: every loaded Z-Sec's glowing lens takes it now
   (ZOMBIE VISORS), as pt_d3_emissive does its glows. One a .mat or the
   console set keeps its own. A lens loaded at 0 has no glow to brighten:
   that takes a map reload. */
static void d3_zombie_visor_changed(cvar_t* self)
{
	int count = 0;
	for (uint32_t i = 0; i < MAX_PBR_MATERIALS; i++)
	{
		pbr_material_t* mat = r_materials + i;
		if (!mat->registration_sequence || !mat->image_emissive || MAT_SPECIFIED(mat, MAT_EMISSIVE_FACTOR)
			|| !strstr(mat->image_emissive->name, "*ZV"))
			continue;
		const d3material_t* d3 = d3_material_for(mat->name, mat->image_type);
		if (!d3 || !d3->zombie_visor)
			continue;
		mat->emissive_factor = max(self->value, 0.f);
		count++;
	}
	if (count)
	{
		vkpt_reset_accumulation();
		Com_Printf("pt_d3_zombie_visor: %d lens%s\n", count, count == 1 ? "" : "es");
	}
}

/* A DOOM 3 ENTITY'S MATERIAL SWAPS (entity_t.material_remap, client/doom3.c):
   its skin (skins/*.skin: a body's parts hidden, a dropship without its
   flare) and its GUI screens (a door's panel shows its own GUI: the mesh's
   textures/common/entitygui2 becomes the entity's "<material>@<slot>"). A
   material's number is its place in r_materials, plus one. */
int vkpt_d3_material(const char* name)
{
	if (!name || !D3Material_IsName(name))
		return 0;
	pbr_material_t* mat = MAT_Find(name, IT_SKIN, IF_NONE);
	if (mat)
		mat->d3_remap = true;   // MAT_KeepD3Remaps
	return mat ? (int)(mat - r_materials) + 1 : 0;
}

/* EFFECT MATERIALS (transparency.c): the material of a Doom 3 effect picture,
   by its name without the leading slash and extension - "doom3/textures/
   particles/pfiresmall" - made on first use as a sprite's (no Doom 3 material
   is applied: its four settings start neutral, or as its doom3.mat entry
   says). Fire, flames, sparks and embers light the room unless the entry
   says is_light. A picture whose name a surface's material already has (a
   wall wearing a particle texture) gets its own, "<name>_fx". */
static bool effect_glows_by_default(const char* name)
{
	static const char* const words[] = { "fire", "flame", "spark", "ember" };
	const char* base = strrchr(name, '/');
	base = base ? base + 1 : name;
	for (int i = 0; i < (int)q_countof(words); i++)
		if (strstr(base, words[i]))
			return true;
	return false;
}

pbr_material_t* MAT_ForEffectImage(const image_t* image)
{
	static struct { int mat1, mat_seq; int image_seq; } cache[MAX_RIMAGES];
	if (!image || !image->name[0])
		return NULL;
	const ptrdiff_t slot = image - r_images;
	if (slot < 0 || slot >= MAX_RIMAGES)
		return NULL;

	// the one found for this picture before, while neither was let go
	if (cache[slot].mat1 && cache[slot].image_seq == image->registration_sequence)
	{
		pbr_material_t* m = r_materials + cache[slot].mat1 - 1;
		if (m->effect && m->registration_sequence == cache[slot].mat_seq)
			return m;
	}

	char name[MAT_NAME_MAX];
	const char* n = image->name;
	while (*n == '/')
		n++;
	truncate_extension(n, name, sizeof(name));
	Q_strlwr(name);
	pbr_material_t* existing = find_material(name, Com_HashString(name, RMATERIALS_HASH), r_materials, MAX_PBR_MATERIALS);
	if (existing && !existing->effect && Q_strlcat(name, "_fx", sizeof(name)) >= sizeof(name))
		return NULL;

	// found by its name, made from its FILE: a picture with no Doom 3 material
	// of its own (smokepuff, drop3, fbeam, ...) is loaded by the name given,
	// and without its extension that was "Invalid quake path" in the console
	// for each one (Matt, 12-01, mc_underground)
	char file[MAT_NAME_MAX];
	if (Q_concat(file, sizeof(file), name, COM_FileExtension(n)) >= sizeof(file))
		return NULL;

	pbr_material_t* mat = MAT_Find(file, IT_SPRITE, IF_NONE);
	if (!mat)
		return NULL;
	if (!mat->effect)
	{
		mat->effect = true;
		if (!MAT_SPECIFIED(mat, MAT_IS_LIGHT) && effect_glows_by_default(name))
			mat->flags |= MATERIAL_FLAG_LIGHT;
	}
	cache[slot].mat1 = (int)(mat - r_materials) + 1;
	cache[slot].mat_seq = mat->registration_sequence;
	cache[slot].image_seq = image->registration_sequence;
	return mat;
}

/* AN EFFECT'S OWN ENTRY (r_quad_t system; client doom3.c). Matt, 2026-12-01,
   the imp's fireball - impfireball2.prt's first stage is textures/particles/
   smokepuff added in orange, the picture every other smoke puff is: "The imp
   fireball is a smoke puff re colored. lets make it it's own material or entry
   so I can make it emissive without making the smoke emisisve."

   A particle system's picture has an entry of its own, named for both:
   "doom3/particles/impfireball2/smokepuff" (the picture's game, "particles",
   the system, the picture's last name - no Doom 3 picture lives there). 'mat'
   picks it on the effect (MAT_PickEffectQuad) and 'mat save' writes it to
   doom3.mat. What it does not state - emissive_factor, tint, is_light,
   light_factor, the four an effect reads - is the picture's entry's, taken
   live, so the tuning a picture had stays on every system until one states its
   own. The game's smoke system (impact puffs, trails) has no system: the
   picture's entry. pt_d3_fx_own 0: every system the picture's entry, as before
   (live). */
/* A FIRE'S SYSTEM LIGHTS (Matt, 2026-12-10, commoutside's burning rubble):
   whether a system's own entry ("doom3/particles/hell_lavasparks/dustcloud")
   lights by default though its picture's does not - the system is a fire's or
   lava's by its name. hell_lavasparks' dust clouds lit the room as sparks until
   12-10 (client doom3.c A SPARK IS A SPARK'S PICTURE), and still do. */
static bool effect_system_glows(const char* name)
{
	static const char* const words[] = { "fire", "flame", "ember", "lava" };
	const char* p = strstr(name, "/particles/");
	if (!p)
		return false;
	p += 11;
	const char* end = strchr(p, '/');
	const size_t len = end ? (size_t)(end - p) : strlen(p);
	char system[MAT_NAME_MAX];
	if (len >= sizeof(system))
		return false;
	memcpy(system, p, len);
	system[len] = 0;
	for (int i = 0; i < (int)q_countof(words); i++)
		if (strstr(system, words[i]))
			return true;
	return false;
}

static void effect_take_unstated(pbr_material_t* mat, const pbr_material_t* base)
{
	if (!MAT_SPECIFIED(mat, MAT_TINT))
		VectorCopy(base->tint, mat->tint);
	if (!MAT_SPECIFIED(mat, MAT_EMISSIVE_FACTOR))
		mat->emissive_factor = base->emissive_factor;
	if (!MAT_SPECIFIED(mat, MAT_LIGHT_FACTOR))
		mat->light_factor = base->light_factor;
	if (!MAT_SPECIFIED(mat, MAT_IS_LIGHT))
	{
		const bool glows = (base->flags & MATERIAL_FLAG_LIGHT) || mat->effect_system_glows;
		mat->flags = (mat->flags & ~MATERIAL_FLAG_LIGHT) | (glows ? MATERIAL_FLAG_LIGHT : 0);
	}
}

pbr_material_t* MAT_ForEffectQuad(const image_t* image, const char* system)
{
	static cvar_t* pt_d3_fx_own;
	if (!pt_d3_fx_own)
		pt_d3_fx_own = Cvar_Get("pt_d3_fx_own", "1", 0);
	pbr_material_t* base = MAT_ForEffectImage(image);
	if (!base || !system || !*system || !pt_d3_fx_own->integer)
		return base;

	/* the one found for this picture and system before, while neither was let
	   go - the system's name is the client's, kept for the run, so its address
	   is its identity */
	enum { CACHE = 1024, PROBES = 8 };
	static struct { const image_t* image; const char* system; int mat1, mat_seq, image_seq; } cache[CACHE];
	const uint32_t h0 = (uint32_t)(((uintptr_t)image >> 4) * 2654435761u ^ ((uintptr_t)system >> 3) * 40503u);
	int slot = -1;
	for (int k = 0; k < PROBES; k++)
	{
		const int s = (int)((h0 + k) & (CACHE - 1));
		if (cache[s].image == image && cache[s].system == system)
		{
			if (cache[s].mat1 && cache[s].image_seq == image->registration_sequence)
			{
				pbr_material_t* m = r_materials + cache[s].mat1 - 1;
				if (m->effect && m->registration_sequence == cache[s].mat_seq)
				{
					effect_take_unstated(m, base);
					return m;
				}
			}
			slot = s;
			break;
		}
		if (slot < 0 && !cache[s].image)
			slot = s;
	}
	if (slot < 0)
		slot = (int)(h0 & (CACHE - 1));

	// "<game>/particles/<system>/<picture>"
	const char* n = image->name;
	while (*n == '/')
		n++;
	const char* game_end = strchr(n, '/');
	const char* last = strrchr(n, '/');
	if (!game_end)
		return base;
	char stem[MAT_NAME_MAX];
	truncate_extension(last + 1, stem, sizeof(stem));
	char name[MAT_NAME_MAX], file[MAT_NAME_MAX];
	if (Q_snprintf(name, sizeof(name), "%.*s/particles/%s/%s", (int)(game_end - n), n, system, stem) >= sizeof(name))
		return base;
	Q_strlwr(name);
	// made from a file name, as the picture's is (MAT_ForEffectImage): there is
	// none of this name, and its entry, if any, draws nothing of its own
	if (Q_concat(file, sizeof(file), name, COM_FileExtension(n)) >= sizeof(file))
		return base;

	allocate_high = true;
	pbr_material_t* mat = MAT_Find(file, IT_SPRITE, IF_NONE);
	allocate_high = false;
	if (!mat)
		return base;
	if (!mat->effect)
	{
		mat->effect = true;
		mat->effect_system_glows = effect_system_glows(mat->name);
		// what 'mat print' / 'mat view' show: the picture the quad draws
		if (!mat->image_base && base->image_base)
		{
			mat->image_base = base->image_base;
			Q_strlcpy(mat->filename_base, base->filename_base, sizeof(mat->filename_base));
			mat->original_width = base->original_width;
			mat->original_height = base->original_height;
		}
	}
	mat->effect_base = (int)(base - r_materials) + 1;
	effect_take_unstated(mat, base);

	cache[slot].image = image;
	cache[slot].system = system;
	cache[slot].mat1 = (int)(mat - r_materials) + 1;
	cache[slot].mat_seq = mat->registration_sequence;
	cache[slot].image_seq = image->registration_sequence;
	return mat;
}

const pbr_material_t* MAT_Remapped(const entity_t* entity, const pbr_material_t* mat)
{
	if (!entity->material_remap || !mat)
		return mat;
	// groups split by a 0 0 pair (the skin's, then the screens'): in each the
	// first pair that fits, so a skin that swaps two materials does not swap
	// them back
	int id = (int)(mat - r_materials) + 1;
	// a split face's material (SPLIT FACES) takes the swaps of the one it is an
	// instance of: a skin swapping the lamp's material swaps its face's too
	int base_id = 0;
	if (mat->split_faces)
	{
		const pbr_material_t* base = find_instance_base(mat->name);
		if (base)
			base_id = (int)(base - r_materials) + 1;
	}
	bool done = false;
	for (int i = 0; i < entity->num_material_remap; i++)
	{
		const int from = entity->material_remap[i * 2], to = entity->material_remap[i * 2 + 1];
		if (!from)
			done = false;
		else if (!done && (from == id || (base_id && from == base_id) || from == -1) && to > 0 && to <= MAX_PBR_MATERIALS)
		{
			id = to;
			done = true;
		}
	}
	return r_materials + id - 1;
}

/* SWAPPED LIGHTS (main.c instance_model_lights). A model's light polys are
   made once, from its mesh's own material, as it loads; a Doom 3 entity swaps
   another onto that mesh as it draws - a door's lock light, red while locked,
   is "doorlocklightg%1" (its green copy) once open (D3_MODE, client doom3.c
   d3_mode_swaps). The light then follows what is drawn: the swapped material
   casts if it is a light - or if its own is_light was never set and the one it
   replaced was (Matt set is_light 1 on the red one) - and has a glow, not an
   invisible one. Its colour: the triangle's share of the old glow's mean, in
   the new glow's mean (a tinted copy of the same picture: the same share).
   Matt, 2026-11-30: "This light changed to green but is still casting red
   light". */
bool MAT_RemappedLight(const pbr_material_t* from, const pbr_material_t* to, const float from_color[3],
	float out_color[3])
{
	if (!to || to == from)
	{
		VectorCopy(from_color, out_color);
		return to != NULL;
	}
	const bool light = (to->flags & MATERIAL_FLAG_LIGHT)
		|| (!MAT_SPECIFIED(to, MAT_IS_LIGHT) && from && (from->flags & MATERIAL_FLAG_LIGHT));
	if (!light || !to->image_emissive || MAT_IsKind(to->flags, MATERIAL_KIND_INVISIBLE))
		return false;

	const image_t* old_glow = from ? from->image_emissive : NULL;
	const image_t* new_glow = to->image_emissive;
	if (old_glow == new_glow)
	{
		VectorCopy(from_color, out_color);
		return true;
	}
	const float new_sum = new_glow->light_color[0] + new_glow->light_color[1] + new_glow->light_color[2];
	if (new_sum <= 0.f)
		return false;
	const float old_sum = old_glow ? old_glow->light_color[0] + old_glow->light_color[1] + old_glow->light_color[2] : 0.f;
	float share;
	if (old_sum > 0.f)
		share = (from_color[0] + from_color[1] + from_color[2]) / old_sum;
	else    // as extract_model_lights spreads a map it cannot read: its glowing box's share
		share = (new_glow->max_light_texcoord[0] - new_glow->min_light_texcoord[0]) *
		        (new_glow->max_light_texcoord[1] - new_glow->min_light_texcoord[1]);
	VectorScale(new_glow->light_color, share, out_color);
	return out_color[0] > 0.f || out_color[1] > 0.f || out_color[2] > 0.f;
}

// The Doom 3 material a texture name stands for ("doom3/textures/...",
// "d3xp/..."), NULL for any other
static const d3material_t* d3_material_for(const char* name_no_ext, imagetype_t type)
{
	if (type != IT_WALL && type != IT_SKIN)
		return NULL;
	return D3Material_Find(name_no_ext);
}

pbr_material_t* MAT_Find(const char* name, imagetype_t type, imageflags_t flags)
{
	char mat_name_no_ext[MAT_NAME_MAX];
	truncate_extension(name, mat_name_no_ext, sizeof(mat_name_no_ext));
	Q_strlwr(mat_name_no_ext);

	/* A MATERIAL INSTANCE is named <texture>#<geometry hash> - see
	   MAT_FindInstance. The suffix is part of the material's IDENTITY, which is
	   the point of it, but it is not part of any path on disk: the instance
	   still draws with its base texture unless its own .mat section says
	   otherwise.

	   So the name splits in two here. `mat_name_no_ext` stays whole and keys
	   the material; `texture_name` has the suffix cut off and is what every
	   lookup that touches the filesystem uses. What the instance's own section
	   leaves unsaid comes from the live base material - see
	   material_inherit_instance - so an empty section looks exactly like the
	   texture does everywhere else. */
	char texture_name[MAT_NAME_MAX];
	char texture_name_no_ext[MAT_NAME_MAX];
	Q_strlcpy(texture_name, name, sizeof(texture_name));
	Q_strlcpy(texture_name_no_ext, mat_name_no_ext, sizeof(texture_name_no_ext));
	{
		const char* sep = instance_separator(texture_name);
		if (sep) texture_name[sep - texture_name] = 0;
		sep = instance_separator(texture_name_no_ext);
		if (sep) texture_name_no_ext[sep - texture_name_no_ext] = 0;
	}

	const pbr_material_t* instance_base = find_instance_base(mat_name_no_ext);

	uint32_t hash = Com_HashString(mat_name_no_ext, RMATERIALS_HASH);
	
	pbr_material_t* mat = find_material(mat_name_no_ext, hash, r_materials, MAX_PBR_MATERIALS);
	
	if (mat)
	{
		MAT_UpdateRegistration(mat);
		return mat;
	}

	mat = allocate_material();

	pbr_material_t* matdef = find_global_definition(mat_name_no_ext);

	if (type == IT_WALL)
	{
		pbr_material_t* map_mat = find_material_sorted(mat_name_no_ext, r_map_materials, num_map_materials);

		if (map_mat)
			matdef = map_mat;
	}

	/* Some games override baseq2 assets without changing the name -
	   e.g. 'action' replaces models/weapons/v_blast with something
	   looking completely differently.
	   Using the material definition from baseq2 makes things look wrong.
	   So try to detect if the game is overriding an image from baseq2
	   with a different image and, if that is the case, ignore the material
	   definition (if it's from baseq2 - to allow for a game-specific material
	   definition).
	   There's also the wrinkle that some games ship with a copy of an image
	   that is identical in baseq2 (see game_image_identical_to_base()),
	   in that case, _do_ use the material definition. */
	if (matdef
		&& (matdef->image_flags & IF_SRC_MASK) == IF_SRC_BASE
		&& is_game_custom()
		&& FS_FileExistsEx(texture_name, FS_PATH_GAME) != 0
		&& !game_image_identical_to_base(texture_name))
	{
		matdef = NULL;
		/* Forcing image to load from game prevents a normal or emissive map in baseq2
		 * from being picked up. */
		flags = (flags & ~IF_SRC_MASK) | IF_SRC_GAME;
	}
	if (matdef)
	{
		memcpy(mat, matdef, sizeof(pbr_material_t));
		uint32_t index = (uint32_t)(mat - r_materials);
		mat->flags = (mat->flags & ~MATERIAL_INDEX_MASK) | index;
		mat->next_frame = index;
		// its own name, which is how it is found again: a Quake 1 skin's entry
		// may be the bare name (find_global_definition)
		Q_strlcpy(mat->name, mat_name_no_ext, sizeof(mat->name));

		// A definition that does not name a base texture is a TUNING-ONLY
		// entry: it exists to say specular_factor / emissive_factor / kind /
		// ... about a texture whose images should keep coming from where they
		// came from before anyone wrote the entry. Without this, adding three
		// lines to a .mat to brighten one rerelease md5 skin threw away its
		// base, normal, _rough, _metallic and _glow maps and rendered the model
		// white - a material definition was never neutral, and this is what
		// made it not neutral.
		//
		// Naming a texture_base still means "this entry describes every
		// texture", i.e. exactly today's behaviour, so nothing that already
		// ships changes.
		if (!MAT_SPECIFIED(mat, MAT_TEXTURE_BASE))
		{
			// an instance takes the slots it leaves unsaid from its base, below
			if (!instance_base)
			{
				const q3shader_t* q3 = q3_shader_for(texture_name_no_ext, type);
				const d3material_t* d3 = d3_material_for(texture_name_no_ext, type);
				// a Quake III shader names its own colour image; the shader's
				// name is not a file - nor a Doom 3 material's
				autodetect_material_textures(mat, ((q3 && q3_base_stage(q3)) || d3) ? NULL : texture_name,
				                             texture_name_no_ext, type, flags);
				if (q3)
					apply_q3_shader(mat, q3, type, flags);
				if (d3)
					apply_d3_material(mat, d3, type, flags);
			}
		}
		else
		{
			// a player skin's own maps beat its model's shared ones - but not a
			// slot the entry cleared on purpose
			char skin_map[MAX_IMAGE_PATH];
			struct { char* filename; const char* suffix; int attr; } slots[] = {
				{ mat->filename_normals,   "_n",        MAT_TEXTURE_NORMALS },
				{ mat->filename_roughness, "_rough",    MAT_TEXTURE_ROUGHNESS },
				{ mat->filename_metallic,  "_metallic", MAT_TEXTURE_METALLIC },
				{ mat->filename_height,    "_height",   MAT_TEXTURE_HEIGHT },
				{ mat->filename_emissive,  "_light",    MAT_TEXTURE_EMISSIVE },
			};

			for (int i = 0; i < q_countof(slots); i++)
			{
				if (MAT_SPECIFIED(mat, slots[i].attr) && !slots[i].filename[0])
					continue;
				const char* found = player_skin_map(mat->name, mat->filename_base, slots[i].filename,
				                                    slots[i].suffix, skin_map, sizeof(skin_map));
				if (found != slots[i].filename)
					Q_strlcpy(slots[i].filename, found, MAX_IMAGE_PATH);
			}
		}

		if (mat->filename_base[0] && !mat->image_base) {
			load_material_image(&mat->image_base, mat->filename_base, mat, type, flags | IF_SRGB);
			if (mat->image_base == R_NOTEXTURE) {
				/* Only worth a warning if the fallback is missing too. A .mat
				   entry naming a texture that has not been made yet - a stub
				   pointing into materialDev/ - renders with the texture it would
				   have replaced, which is the intended result, and a release
				   carrying thousands of those printed one warning each.
				   developer 1 still lists every one for whoever is authoring.
				   A scripted Quake III shader's name is no file: the texture it
				   would have replaced is the shader's colour stage, which
				   apply_q3_shader below puts in the slot. */
				const q3shader_t* q3 = instance_base ? NULL : q3_shader_for(texture_name_no_ext, type);
				const d3material_t* d3 = instance_base ? NULL : d3_material_for(texture_name_no_ext, type);
				if ((q3 && q3_base_stage(q3)) || d3) {
					Com_DPrintf("Texture '%s' specified in material '%s' could not be found. Using the shader's own.\n", mat->filename_base, mat_name_no_ext);
					mat->image_base = NULL;
				} else {
					mat->image_base = IMG_Find(texture_name, type, flags | IF_SRGB);
					mat->original_width = mat->image_base->width;
					mat->original_height = mat->image_base->height;
					if (mat->image_base == R_NOTEXTURE) {
						Com_WPrintf("Texture '%s' specified in material '%s' could not be found, and neither could '%s'.\n", mat->filename_base, mat_name_no_ext, texture_name);
						mat->image_base = NULL;
					} else {
						Com_DPrintf("Texture '%s' specified in material '%s' could not be found. Using the low-res texture.\n", mat->filename_base, mat_name_no_ext);
					}
				}
			}
			else
			{
				IMG_GetDimensions(texture_name, &mat->original_width, &mat->original_height);
			}
		}

		if (mat->filename_normals[0] && !mat->image_normals) {
			load_material_image(&mat->image_normals, mat->filename_normals, mat, type, flags);
			if (mat->image_normals == R_NOTEXTURE) {
				Com_DPrintf("Texture '%s' specified in material '%s' could not be found.\n", mat->filename_normals, mat_name_no_ext);
				mat->image_normals = NULL;
			}
		}
		
		if (mat->filename_roughness[0] && !mat->image_roughness) {
			load_material_image(&mat->image_roughness, mat->filename_roughness, mat, type, flags);
			if (mat->image_roughness == R_NOTEXTURE) {
				Com_DPrintf("Texture '%s' specified in material '%s' could not be found.\n", mat->filename_roughness, mat_name_no_ext);
				mat->image_roughness = NULL;
			}
		}

		if (mat->filename_metallic[0] && !mat->image_metallic) {
			load_material_image(&mat->image_metallic, mat->filename_metallic, mat, type, flags);
			if (mat->image_metallic == R_NOTEXTURE) {
				Com_DPrintf("Texture '%s' specified in material '%s' could not be found.\n", mat->filename_metallic, mat_name_no_ext);
				mat->image_metallic = NULL;
			}
		}

		if (mat->filename_height[0] && !mat->image_height) {
			load_material_image(&mat->image_height, mat->filename_height, mat, type, flags);
			if (mat->image_height == R_NOTEXTURE) {
				Com_DPrintf("Texture '%s' specified in material '%s' could not be found.\n", mat->filename_height, mat_name_no_ext);
				mat->image_height = NULL;
			}
		}

		if (mat->filename_stained_mask[0] && !mat->image_stained_mask) {
			load_material_image(&mat->image_stained_mask, mat->filename_stained_mask, mat, type, flags);
			if (mat->image_stained_mask == R_NOTEXTURE) {
				Com_DPrintf("Texture '%s' specified in material '%s' could not be found.\n", mat->filename_stained_mask, mat_name_no_ext);
				mat->image_stained_mask = NULL;
			}
		}

		if (mat->filename_emissive[0] && !mat->image_emissive) {
			load_material_image(&mat->image_emissive, mat->filename_emissive, mat, type, flags | IF_SRGB);
			if (mat->image_emissive == R_NOTEXTURE) {
				Com_DPrintf("Texture '%s' specified in material '%s' could not be found.\n", mat->filename_emissive, mat_name_no_ext);
				mat->image_emissive = NULL;
			}
		}
		
		if (mat->filename_mask[0] && !mat->image_mask) {
			mat->image_mask = IMG_Find(mat->filename_mask, type, flags | IF_EXACT | (mat->image_flags & IF_SRC_MASK));
			if (mat->image_mask == R_NOTEXTURE) {
				Com_DPrintf("Texture '%s' specified in material '%s' could not be found.\n", mat->filename_mask, mat_name_no_ext);
				mat->image_mask = NULL;
			}
		}

		/* A scripted Quake III shader whose entry names its own base image:
		   the shader still says what kind of surface it is, what glows and how
		   it moves - apply_q3_shader fills only what the entry left unsaid, and
		   the program draws the entry's image for the colour stage. */
		if (MAT_SPECIFIED(mat, MAT_TEXTURE_BASE) && !instance_base)
		{
			const q3shader_t* q3 = q3_shader_for(texture_name_no_ext, type);
			if (q3)
				apply_q3_shader(mat, q3, type, flags);
			// a Doom 3 material, likewise (apply_d3_material)
			const d3material_t* d3 = d3_material_for(texture_name_no_ext, type);
			if (d3)
				apply_d3_material(mat, d3, type, flags);
		}
	}
	else
	{
		MAT_Reset(mat);
		Q_strlcpy(mat->name, mat_name_no_ext, sizeof(mat->name));

		if (!instance_base)
		{
			const q3shader_t* q3 = q3_shader_for(texture_name_no_ext, type);
			const d3material_t* d3 = d3_material_for(texture_name_no_ext, type);
			autodetect_material_textures(mat, ((q3 && q3_base_stage(q3)) || d3) ? NULL : texture_name,
			                             texture_name_no_ext, type, flags);
			if (q3)
				apply_q3_shader(mat, q3, type, flags);
			if (d3)
				apply_d3_material(mat, d3, type, flags);
		}
	}

	if (instance_base)
		material_inherit_instance(mat, instance_base);
	else
		q1_fence_mask(mat);     // QUAKE 1 FENCES ARE CUT OUT

	if(mat->synth_emissive && !mat->image_emissive)
		MAT_SynthesizeEmissive(mat);

	if (mat->image_normals)
		mat->image_normals->flags |= IF_NORMAL_MAP;

	if (mat->image_height)
		mat->image_height->flags |= IF_HEIGHT_MAP;

	if (mat->image_emissive && !mat->image_emissive->processing_complete)
		vkpt_extract_emissive_texture_info(mat->image_emissive);

	mat->image_type = type;
	mat->image_flags |= flags;

	MAT_SetIndex(mat);
	MAT_UpdateRegistration(mat);

	List_Append(&r_materialsHash[hash], &mat->entry);

	// a model's skin made mid-game: its placed instances with it
	if (!instance_base && type != IT_WALL)
		register_instances_of_new_base(mat);

	return mat;
}

// every "<base>#xxxxxxxx" entry in a sorted definition table (compare_materials
// sorts by strcmp, so they are side by side right after "<base>#"), made
static int make_declared_instances(pbr_material_t* base, const pbr_material_t* defs, uint32_t count)
{
	char key[MAT_NAME_MAX];
	Q_concat(key, sizeof(key), base->name, "#");
	const size_t key_len = strlen(key);

	// the first entry not below (key)
	uint32_t lo = 0, hi = count;
	while (lo < hi)
	{
		const uint32_t mid = lo + (hi - lo) / 2;
		if (strcmp(defs[mid].name, key) < 0)
			lo = mid + 1;
		else
			hi = mid;
	}

	int made = 0;
	for (uint32_t i = lo; i < count && !strncmp(defs[i].name, key, key_len); i++)
	{
		const char* sep = instance_separator(defs[i].name);
		if (sep != defs[i].name + key_len - 1)
			continue;
		if (MAT_FindInstance(base, (uint32_t)strtoul(sep + 1, NULL, 16)))
			made++;
	}
	return made;
}

/* A MODEL REGISTERED MID-GAME GETS ITS PLACED INSTANCES WHEN ITS SKIN IS MADE.
   MAT_RegisterEntityInstances makes them at the end of the level's
   registration, for the skins registered by then. Doom 3's game registers its
   map objects as it draws (client doom3.c), after that - and again after every
   reload of the same map, which lets them go (MOD_FreeUnused). So the instance
   'mat create_instance' wrote for the klaxon on mc_underground was never
   made: the model drew its base, 'mat print' kept offering to split it off,
   and three tries left three copies of the stub in the map's .mat (Matt,
   2026-12-01). A skin made outside a registration loads its own images at the
   same point, so an instance's are no later than the base's. */
static void register_instances_of_new_base(pbr_material_t* base)
{
	if (instance_separator(base->name))
		return;
	const int made = make_declared_instances(base, r_map_materials, num_map_materials)
	               + make_declared_instances(base, r_global_materials, num_global_materials);
	if (made)
		base->has_entity_instances = true;
}

void MAT_InstanceName(const char* base_name, uint32_t instance_hash, char* out, size_t out_size)
{
	/* Lower-case hex, because every material name is lower-cased on the way in
	   and a name that does not survive that round trip would never be found. */
	Q_snprintf(out, out_size, "%s#%08x", base_name, instance_hash);
}

bool MAT_KindSpecified(const pbr_material_t* mat)
{
	return mat && MAT_SPECIFIED(mat, MAT_KIND);
}

// Only a STATED roughness_override: Doom 3's "no specular map" gives its pools
// a 1 of its own (apply_d3_material), which is what made them look like paint.
float MAT_BloodLiquidRoughness(const pbr_material_t* mat)
{
	if (MAT_SPECIFIED(mat, MAT_ROUGHNESS_OVERRIDE) && mat->roughness_override >= 0.f)
		return min(mat->roughness_override, 1.f);
	return 0.08f;
}

/* ROUGHNESS_OVERRIDE IS THE ROUGHNESS where nothing else says how rough the
   surface is (Matt, 2026-11-16: "lets have roughness override set the
   roughness of the whole texture if a roughness map is not supplied"). Where
   something does - a texture_roughness, or the roughness the stock Quake II
   RTX textures pack into the base image's alpha, which get_material reads
   when there is a normal or metallic map - it stays the floor it always was,
   so the stock entries and every one tuned against them look as they did.
   With neither, the shader pinned roughness at 1 and max(1, override) threw
   the override away: q3dm0's main_q3abanner at 0.0005 never shone.
   Not the gloss apply_q3_shader gives a Quake III reflection map by default,
   which shows only where the map did (path_tracer_rgen.h) - unless the entry
   or 'mat roughness_override' states it.

   AN ENTRY THAT CLEARED ITS ROUGHNESS MAP and states a roughness_override
   means that number, normal or metallic map or not. Matt's q3dm12 instance of
   textures/base_wall/chrome_metal, 2026-11-17: texture_roughness cleared,
   roughness_override 0.005, and still fully rough - its metallic map (the
   chrome's M1 stand-in) sent get_material to the base image's alpha for the
   roughness, and the base is the opaque solid clone, so max(1, 0.005) = 1. */
bool MAT_RoughnessIsWhole(const pbr_material_t* mat)
{
	if (!mat || mat->roughness_override < 0.f)
		return false;
	if (mat->image_roughness)
		return false;
	if (MAT_CLEARED(mat, MAT_TEXTURE_ROUGHNESS, filename_roughness) && MAT_SPECIFIED(mat, MAT_ROUGHNESS_OVERRIDE))
		return true;
	if (mat->image_normals || mat->image_metallic)
		return false;
	return MAT_SPECIFIED(mat, MAT_ROUGHNESS_OVERRIDE) || !mat->q3_program;
}

/* A DOOM 3 DECAL'S OWN SURFACE (primary_rays.rgen skip_multiply_decals,
   pt_d3_decal_surface; Matt, 2026-12-01: blood "more shiny ... like it was a
   different texture"). A multiply decal took only its colour to the floor
   under it. One whose entry or console states a surface - a map, a roughness,
   a shine - gives the floor that surface where it covers it. Stated, not just
   held: every Doom 3 decal holds the roughness_override 1 it was given at load
   for having no specular map, and with none stated the floor stays as it was. */
bool MAT_DecalHasSurface(const pbr_material_t* mat)
{
	if (!mat || !mat->multiply_decal)
		return false;
	return (MAT_SPECIFIED(mat, MAT_TEXTURE_ROUGHNESS) && mat->image_roughness)
		|| (MAT_SPECIFIED(mat, MAT_TEXTURE_METALLIC) && mat->image_metallic)
		|| (MAT_SPECIFIED(mat, MAT_TEXTURE_NORMALS) && mat->image_normals)
		|| MAT_SPECIFIED(mat, MAT_ROUGHNESS_OVERRIDE)
		|| MAT_SPECIFIED(mat, MAT_SPECULAR_FACTOR)
		|| MAT_SPECIFIED(mat, MAT_METALNESS_FACTOR)
		|| MAT_SPECIFIED(mat, MAT_BUMP_SCALE);
}

pbr_material_t* MAT_FindInstance(const pbr_material_t* base, uint32_t instance_hash)
{
	if (!base || !instance_hash)
		return NULL;

	char instance_name[MAT_NAME_MAX];
	MAT_InstanceName(base->name, instance_hash, instance_name, sizeof(instance_name));

	/* AN INSTANCE EXISTS ONLY BECAUSE A .mat SECTION DECLARES IT.

	   Without this test MAT_Find would cheerfully auto-generate a material for
	   every connected group in the map. That is not a small waste: the shader
	   carries the material index in 12 bits (MATERIAL_INDEX_MASK), so there are
	   4096 of them for the whole game, and a single level has far more surface
	   groups than that. Declared instances are rare by construction, which is
	   what keeps this affordable. */
	bool declared = find_material_sorted(instance_name, r_map_materials, num_map_materials) != NULL
		|| find_material_sorted(instance_name, r_global_materials, num_global_materials) != NULL;

	if (!declared)
		return NULL;

	/* REGISTRATION FLAGS, NOT THE BASE'S ACCUMULATED ONES.

	   base->image_flags is not what MAT_Find is normally handed. It is the
	   registration flags OR-ed with the IF_SRC_* bits recording which game
	   directory the base's definition came from, accumulated over the base's
	   own load. Passing that back in sets a source bit on every IMG_Find the
	   instance does, on top of the one load_material_image already derives from
	   the instance's OWN definition file - so an instance declared in the
	   rerelease would go looking for its textures in baseq2 as well.

	   Only IF_TURBULENT survives, because that is a property of the SURFACE
	   (SURF_WARP) that the instance shares with its base, and it is what
	   bsp_mesh_register_textures passes for the same texture. */
	imageflags_t instance_flags = base->image_flags & IF_TURBULENT;

	pbr_material_t* instance = MAT_Find(instance_name, base->image_type ? base->image_type : IT_WALL, instance_flags);

	/* The shader carries a material index in MATERIAL_INDEX_MASK bits, which is
	   fewer than r_materials has slots. A material allocated past that point
	   would have its index truncated and the surface would silently render as
	   some unrelated material - so fall back to the base, which is merely the
	   old behaviour, and say why. */
	if (instance && (uint32_t)(instance - r_materials) > MATERIAL_INDEX_MASK)
	{
		Com_WPrintf("Material instance '%s' does not fit in the renderer's material index "
		            "(%d slots); using '%s' instead.\n",
		            instance_name, MATERIAL_INDEX_MASK + 1, base->name);
		return NULL;
	}

	return instance;
}

/* ENTITY INSTANCES (Matt, 2026-11-21: "create instances of the torch materials so I
   can set different light factors and emissive brightnesses on these"). A model's
   skin takes the same <name>#<hash> instances a world surface does, one per placed
   copy of the model. The hash is the map's name and where the model stands, to the
   nearest unit, so it suits a model that stays put - a torch, a lamp, a
   decoration; a monster that walks off leaves its instance behind. `mat
   create_instance` with the crosshair on the model writes the section, into
   materials/<map>.mat as for a world surface, and the section must stay in a
   materials/ file: a skin's definition is only looked for in those (MAT_Find). */
static inline uint32_t entity_hash_mix(uint32_t h, uint32_t value)
{
	// FNV-1a, a byte at a time, as bsp_mesh.c's group hash
	for (int b = 0; b < 4; b++)
	{
		h ^= (value >> (b * 8)) & 0xffu;
		h *= 16777619u;
	}
	return h;
}

uint32_t MAT_EntityInstanceHash(const float origin[3])
{
	uint32_t h = 2166136261u;

	const char* map = current_map_name;
	const char* slash = strrchr(map, '/');
	if (slash)
		map = slash + 1;
	for (const char* c = map; *c && *c != '.'; c++)
		h = entity_hash_mix(h, (uint32_t)(unsigned char)Q_tolower(*c));

	for (int i = 0; i < 3; i++)
		h = entity_hash_mix(h, (uint32_t)(int32_t)floorf(origin[i] + 0.5f));

	// 0 is "no instance" everywhere
	return h ? h : 1u;
}

// Every instance section in (defs) whose base is a model skin registered for this
// level: made now, between frames, so that drawing only ever looks one up. A new
// material can load images, and one loaded mid-frame would be drawn before its
// descriptor is written.
static int register_entity_instances_from(const pbr_material_t* defs, uint32_t count)
{
	int made = 0;

	for (uint32_t i = 0; i < count; i++)
	{
		const char* sep = instance_separator(defs[i].name);
		if (!sep)
			continue;

		char base_name[MAT_NAME_MAX];
		Q_strlcpy(base_name, defs[i].name, min(sizeof(base_name), (size_t)(sep - defs[i].name) + 1));

		pbr_material_t* base = find_material(base_name, Com_HashString(base_name, RMATERIALS_HASH),
			r_materials, MAX_PBR_MATERIALS);

		// a world surface's instance is bsp_mesh.c's business
		if (!base || base->registration_sequence != registration_sequence || base->image_type == IT_WALL
			|| instance_separator(base->name))
			continue;

		uint32_t hash = (uint32_t)strtoul(sep + 1, NULL, 16);
		if (MAT_FindInstance(base, hash))
		{
			base->has_entity_instances = true;
			made++;
		}
	}

	return made;
}

void MAT_RegisterEntityInstances(void)
{
	for (uint32_t i = 0; i < MAX_PBR_MATERIALS; i++)
		r_materials[i].has_entity_instances = false;

	int made = register_entity_instances_from(r_global_materials, num_global_materials)
	         + register_entity_instances_from(r_map_materials, num_map_materials);

	if (made)
		Com_DPrintf("%d model material instance%s for this level\n", made, made == 1 ? "" : "s");
}

const pbr_material_t* MAT_EntityInstance(const pbr_material_t* base, const float origin[3])
{
	if (!base || !base->has_entity_instances)
		return NULL;

	char name[MAT_NAME_MAX];
	MAT_InstanceName(base->name, MAT_EntityInstanceHash(origin), name, sizeof(name));

	pbr_material_t* mat = find_material(name, Com_HashString(name, RMATERIALS_HASH), r_materials, MAX_PBR_MATERIALS);
	if (!mat || !mat->registration_sequence || (uint32_t)(mat - r_materials) > MATERIAL_INDEX_MASK)
		return NULL;

	return mat;
}

/* SPLIT FACES (models.c; 'mat split_face_emissive'). Every instance that states
   split_faces: in the .mat files, or typed on its live material - whose value is
   the one that counts, the way the material is drawn. */
mat_model_pick_t mat_model_pick;

static pbr_material_t* find_live_material(const char* name)
{
	return find_material(name, Com_HashString(name, RMATERIALS_HASH), r_materials, MAX_PBR_MATERIALS);
}

// the split_faces (name) has now: its live material's, else (def)'s
static const char* split_faces_now(const char* name, const pbr_material_t* def)
{
	const pbr_material_t* live = find_live_material(name);
	return live ? live->split_faces : def ? def->split_faces : NULL;
}

typedef void (*split_visit_t)(const char* name, const char* value, void* ctx);

static void for_each_split(split_visit_t visit, void* ctx)
{
	for (uint32_t i = 0; i < num_global_materials; i++)
	{
		const pbr_material_t* def = r_global_materials + i;
		if (MAT_SPECIFIED(def, MAT_SPLIT_FACES) && instance_separator(def->name))
			visit(def->name, split_faces_now(def->name, def), ctx);
	}
	// typed in the console on one whose entry states none
	for (uint32_t i = 0; i < MAX_PBR_MATERIALS; i++)
	{
		const pbr_material_t* mat = r_materials + i;
		if (!mat->registration_sequence || !mat->split_faces || !instance_separator(mat->name))
			continue;
		const pbr_material_t* def = find_global_definition(mat->name);
		if (!def || !MAT_SPECIFIED(def, MAT_SPLIT_FACES))
			visit(mat->name, mat->split_faces, ctx);
	}
}

// (value) names faces of (model_name)
static bool split_names_model(const char* value, const char* model_name)
{
	char model[MAX_QPATH * 2];
	return value && parse_split_faces(value, model, sizeof(model), NULL) > 0 && !Q_stricmp(model, model_name);
}

typedef struct {
	const char*             model;
	const pbr_material_t*   base;
	mat_face_split_t*       out;
	int                     max, count;
} split_collect_t;

static void collect_split(const char* name, const char* value, void* p)
{
	split_collect_t* c = p;
	if (c->count >= c->max || !split_names_model(value, c->model))
		return;
	const char* sep = instance_separator(name);
	const size_t base_len = strlen(c->base->name);
	if ((size_t)(sep - name) != base_len || strncmp(name, c->base->name, base_len))
		return;

	pbr_material_t* mat = find_live_material(name);
	if (mat && (uint32_t)(mat - r_materials) > MATERIAL_INDEX_MASK)
		return;
	if (!mat)
		mat = MAT_FindInstance(c->base, (uint32_t)strtoul(sep + 1, NULL, 16));
	if (!mat)
		return;

	int* tris = NULL;
	const int n = parse_split_faces(value, NULL, 0, &tris);
	if (n <= 0)
	{
		Z_Free(tris);
		return;
	}
	c->out[c->count].mat = mat;
	c->out[c->count].tris = tris;
	c->out[c->count].numtris = n;
	c->count++;
}

int MAT_FaceSplits(const char* model_name, const pbr_material_t* base, mat_face_split_t* out, int max_out)
{
	if (!model_name || !base || max_out <= 0 || instance_separator(base->name))
		return 0;
	split_collect_t c = { model_name, base, out, max_out, 0 };
	for_each_split(collect_split, &c);
	return c.count;
}

void MAT_FreeFaceSplits(mat_face_split_t* splits, int count)
{
	for (int i = 0; i < count; i++)
	{
		Z_Free(splits[i].tris);
		splits[i].tris = NULL;
	}
}

typedef struct {
	const char* model;
	uint32_t    sig;
} split_sign_t;

static void sign_split(const char* name, const char* value, void* p)
{
	split_sign_t* c = p;
	if (!split_names_model(value, c->model))
		return;
	uint32_t h = 2166136261u;
	for (const char* s = name; *s; s++)
		h = (h ^ (unsigned char)*s) * 16777619u;
	h = (h ^ '|') * 16777619u;
	for (const char* s = value; *s; s++)
		h = (h ^ (unsigned char)*s) * 16777619u;
	c->sig += h | 1u;    // in any order; none at all is 0
}

uint32_t MAT_FaceSplitSignature(const char* model_name)
{
	split_sign_t c = { model_name, 0 };
	if (model_name)
		for_each_split(sign_split, &c);
	return c.sig;
}

void MAT_UpdateRegistration(pbr_material_t * mat)
{
	if (!mat)
		return;

	// newly in use (a map load, a model registered mid-game): its maps' upscale
	// counts again. Not every call - MOD_Reference_RTX runs this for every skin.
	if (mat->registration_sequence != registration_sequence)
		MAT_UploadScalesChanged();

	mat->registration_sequence = registration_sequence;
	if (mat->image_base) mat->image_base->registration_sequence = registration_sequence;
	if (mat->image_normals) mat->image_normals->registration_sequence = registration_sequence;
	if (mat->image_emissive) mat->image_emissive->registration_sequence = registration_sequence;
	if (mat->image_roughness) mat->image_roughness->registration_sequence = registration_sequence;
	if (mat->image_metallic) mat->image_metallic->registration_sequence = registration_sequence;
	if (mat->image_height) mat->image_height->registration_sequence = registration_sequence;
	if (mat->image_mask) mat->image_mask->registration_sequence = registration_sequence;
	if (mat->image_stained_mask) mat->image_stained_mask->registration_sequence = registration_sequence;
	if (mat->image_burn) mat->image_burn->registration_sequence = registration_sequence;
	vkpt_q3_touch_program(mat);
}

/* THE CLIENT'S SWAPS KEPT THROUGH A RELOAD. A door's screen, the crane's, a
   skin's part: materials the client asks for by number as it draws
   (vkpt_d3_material), not as a map registers - so every reload of the map
   ('mat is_light', 'mat kind', 'mat create_instance' all do one) let go of
   them here, and the client asked again and got one made afresh from the .mat
   file: the edit gone ("I set is_light 1 and it came back as 0 when I printed
   the material again", Matt, 2026-11-29), or, its number kept while the slot
   was emptied, the screen gone ("the screen surface disappeared the same way
   the screen on the crane was"). The same map again keeps them and their
   images; a new map lets them go.

   AND EVERY MATERIAL WITH AN EDIT NOT YET SAVED. A model only Doom 3's game
   registers (client doom3.c: its map objects, registered as it draws) is let
   go by MOD_FreeUnused at the end of the reload the edit itself asked for, its
   materials with it, and registered again a frame later - made afresh from the
   texture, the edit gone. 'mat kind GLASS' on the klaxon dome of mc_underground
   glowed with the light inside it for a moment (the GPU's copy), then 'mat
   print' said REGULAR and moving the camera took the glow away (Matt,
   2026-12-01; the log: "model loaded mid-game - klaxon.lwo" after each
   "loading d3/mc_underground"). Kept, the model's next load finds it by name
   (MAT_Find). Run before MAT_RegisterEntityInstances, so a kept base has its
   placed instances made too. */
void MAT_KeepD3Remaps(void)
{
	if (!same_map_reload)
		return;
	for (uint32_t i = 0; i < MAX_PBR_MATERIALS; i++)
	{
		pbr_material_t* mat = r_materials + i;
		if (mat->registration_sequence && (mat->d3_remap || material_unsaved(mat)))
			MAT_UpdateRegistration(mat);
	}
}

//
int MAT_FreeUnused()
{
	for (uint32_t i = 0; i < MAX_PBR_MATERIALS; ++i)
	{
		pbr_material_t * mat = r_materials + i;

		if (mat->registration_sequence == registration_sequence)
			continue;

		if (!mat->registration_sequence)
			continue;

		if (mat->image_flags & IF_PERMANENT)
			continue;

		// delete the material from the hash table
		List_Remove(&mat->entry);

		MAT_Reset(mat);
	}

	// a map it drew may now be drawn by nothing that asks for an upscale
	MAT_UploadScalesChanged();

	return Q_ERR_SUCCESS;
}

/*
=================
ROUGH_SCALE / METAL_SCALE / EMISSIVE_SCALE: THE MAPS DRAWN NEAREST-NEIGHBOUR
UPSCALED (Matt, 2026-11-25). "When you have texture filtering on the material maps
aren't pixel accurate because they blend into the next pixel. If we display the
maps upscaled this won't happen" - a 64 x 64 Quake 1 roughness/metallic map read
up close ramped half a texel into each neighbour and smeared blurry and wrong,
where pt_nearest 1 showed it right. The texture made on the GPU is the map with
every texel an N x N block (image_t upload_scale; both renderers' texture
upload), so the filter blends only a 1/N-texel edge; the file, pix_data and what
`mat author` paints stay at the map's own size.

The scale is a material's, the texture an image's - shared by every material
that names the same file. An image is made at the LARGEST scale any live
material drawing it asks for. Quake III stage programs' own roughness and
metallic maps (stage<N>_texture_*) follow the material's rough_scale and
metal_scale too. Run before each renderer makes the frame's textures, and only
after something that can change the answer (MAT_UploadScalesChanged): a .mat
line or a `mat` command, a material newly registered or freed, a stage program
built.
=================
*/
static bool upload_scales_dirty = true;

void MAT_UploadScalesChanged(void)
{
	upload_scales_dirty = true;
}

static void want_upload_scale(uint8_t* want, const image_t* image, int scale)
{
	if (!image || scale <= 1)
		return;
	const ptrdiff_t index = image - r_images;
	if (index > 0 && index < MAX_RIMAGES && want[index] < scale)
		want[index] = (uint8_t)min(scale, VKPT_UPLOAD_SCALE_MAX);
}

void MAT_SyncUploadScales(void)
{
	if (!upload_scales_dirty)
		return;
	upload_scales_dirty = false;

	static uint8_t want[MAX_RIMAGES];
	memset(want, 0, sizeof(want));

	for (int i = 0; i < MAX_PBR_MATERIALS; i++)
	{
		const pbr_material_t* mat = r_materials + i;
		if (!mat->registration_sequence)
			continue;
		want_upload_scale(want, mat->image_roughness, mat->rough_scale);
		want_upload_scale(want, mat->image_metallic, mat->metal_scale);
		want_upload_scale(want, mat->image_emissive, mat->emissive_scale);

		// a Quake III stage's own maps (vkpt_q3_stage_image: 1 roughness, 2 metallic)
		if (mat->q3_program && (mat->rough_scale > 1 || mat->metal_scale > 1))
		{
			const int stages = vkpt_q3_paint_stage_count(mat);
			for (int s = 0; s < stages; s++)
			{
				const char* file;
				want_upload_scale(want, vkpt_q3_stage_image(mat, s, 1, &file), mat->rough_scale);
				want_upload_scale(want, vkpt_q3_stage_image(mat, s, 2, &file), mat->metal_scale);
			}
		}
	}

	int remade = 0;
	for (int i = 1; i < r_numImages; i++)
	{
		image_t* image = r_images + i;
		const uint8_t scale = image->registration_sequence ? want[i] : 0;
		if (image->upload_scale == scale)
			continue;
		const int before = vkpt_image_upload_scale(image);
		image->upload_scale = scale;
		// a texture already made at the other size is made again (the same slot,
		// so the materials' and geometry's index stays); one not made yet is made
		// at this size the first time
		if (image->pix_data && vkpt_image_upload_scale(image) != before)
		{
			IMG_PixelsEdited(image);
			remade++;
		}
	}
	if (remade)
		Com_DPrintf("rough_scale & co: %d map texture%s made again at a new size\n", remade, remade == 1 ? "" : "s");
}

int MAT_IndexOf(const pbr_material_t* mat)
{
	if (!mat || mat < r_materials || mat >= r_materials + MAX_PBR_MATERIALS)
		return -1;
	return (int)(mat - r_materials);
}

pbr_material_t* MAT_ForIndex(int index)
{
	if (index < 0 || index >= MAX_PBR_MATERIALS)
		return NULL;

	pbr_material_t* mat = r_materials + index;
	if (mat->registration_sequence == 0)
		return NULL;

	return mat;
}

pbr_material_t* MAT_ForSkin(image_t* image_base)
{
	// find the material
	pbr_material_t* mat = MAT_Find(image_base->name, IT_SKIN, IF_NONE);
	assert(mat);

	// if it's already using this skin, do nothing
	if (mat->image_base == image_base)
		return mat;

	/* A .MAT ENTRY'S OWN texture_base WINS OVER THE SKIN THE CLIENT REGISTERED.
	   Player bodies are the one model drawn through here: their skin is picked
	   per client (entity->skin), not from the model's skin list. Swapping in
	   that image unconditionally threw away the base of an entry such as
	   players/male/grunt pointing at a painted override, so player skins
	   ignored texture_base while every other model honoured it. A tuning-only
	   entry (no texture_base) still takes the registered skin below. */
	if (MAT_SPECIFIED(mat, MAT_TEXTURE_BASE) && mat->image_base)
		return mat;

	mat->image_base = image_base;

	// update registration sequence of material and its textures
	int rseq = image_base->registration_sequence;

	if (mat->image_normals)
		mat->image_normals->registration_sequence = rseq;

	if (mat->image_emissive)
		mat->image_emissive->registration_sequence = rseq;

	mat->registration_sequence = rseq;

	return mat;
}

// Where a .mat file a definition came from actually lives. The recorded name is
// game-relative, and in the rerelease that names two files - rerelease/'s
// materials/baseq2.mat shadows baseq2/'s - so say which folder it was read from,
// or that it came out of a pack. Found as the loader found it (FS_RealPath): the
// old guess called every file outside the game directory baseq2/'s, which
// quake3.mat, in baseq3/, is not.
static void material_source_location(const char* file_name, char* out, size_t size)
{
	char path[MAX_OSPATH];
	int where = material_file_real_path(file_name, path, sizeof(path));

	if (where == FS_REALPATH_DISK)
		Q_strlcpy(out, material_short_path(path), size);
	else if (where == FS_REALPATH_PACK)
		Q_concat(out, size, file_name, " (inside ", material_short_path(path), ")");
	else
		Q_concat(out, size, file_name, " (no longer on disk)");
}

//
// prints material properties on the console
//

/* Matt, 11-25: "On mat print can we leave the textures up top and
   alphabetize the rest of the fields". The texture lines print straight
   away; every other field line is collected here and printed sorted by its
   key (each line is "    key value", so a plain strcmp sorts by the key -
   ' ' sorts before '_', so "caustic" comes before "caustic_ripple"). The
   Quake III stages, "defined in" and the notes after it stay at the end. */
#define PRINT_FIELDS_MAX 96
static struct {
	int count;
	char line[PRINT_FIELDS_MAX][512];
} print_fields;

static void print_field(const char* fmt, ...)
{
	va_list argptr;
	va_start(argptr, fmt);
	if (print_fields.count < PRINT_FIELDS_MAX)
		Q_vsnprintf(print_fields.line[print_fields.count++], sizeof(print_fields.line[0]), fmt, argptr);
	else
	{
		char text[512];
		Q_vsnprintf(text, sizeof(text), fmt, argptr);
		Com_Printf("%s", text);
	}
	va_end(argptr);
}

static int print_field_compare(const void* a, const void* b)
{
	return strcmp((const char*)a, (const char*)b);
}

static void print_fields_flush(void)
{
	qsort(print_fields.line, print_fields.count, sizeof(print_fields.line[0]), print_field_compare);
	for (int i = 0; i < print_fields.count; i++)
		Com_Printf("%s", print_fields.line[i]);
	print_fields.count = 0;
}

void MAT_Print(pbr_material_t const * mat)
{
	print_fields.count = 0;
	Com_Printf("%s:\n", mat->name);

	// a Doom 3 effect picture's (EFFECT MATERIALS, transparency.c): the four
	// settings it reads, and nothing else applies
	if (mat->effect)
	{
		Com_Printf("    (a Doom 3 effect picture - fire, sparks: these four apply, live)\n");
		Com_Printf("    emissive_factor %g   (how bright it is drawn; 0 = hidden, no light)\n", mat->emissive_factor);
		Com_Printf("    tint %g,%g,%g   (its colour times this)\n", mat->tint[0], mat->tint[1], mat->tint[2]);
		Com_Printf("    is_light %d   (it lights what is round it)\n", (mat->flags & MATERIAL_FLAG_LIGHT) ? 1 : 0);
		Com_Printf("    light_factor %g   (the light it casts only)\n", mat->light_factor);
		// a particle system's own entry (MAT_ForEffectQuad): what it takes
		// from the picture's
		const pbr_material_t* pic = mat->effect_base > 0 && mat->effect_base <= MAX_PBR_MATERIALS
			? r_materials + mat->effect_base - 1 : NULL;
		if (pic && pic->registration_sequence && pic->effect)
		{
			static const struct { int attr; const char* name; } four[] = {
				{ MAT_EMISSIVE_FACTOR, "emissive_factor" }, { MAT_TINT, "tint" },
				{ MAT_IS_LIGHT, "is_light" }, { MAT_LIGHT_FACTOR, "light_factor" },
			};
			char stated[128] = "", taken[128] = "";
			for (int i = 0; i < (int)q_countof(four); i++)
			{
				char* list = MAT_SPECIFIED(mat, four[i].attr) ? stated : taken;
				if (list[0])
					Q_strlcat(list, ", ", sizeof(stated));
				Q_strlcat(list, four[i].name, sizeof(stated));
			}
			Com_Printf("    (this particle system's own entry for the picture: a change here changes no\n"
			           "     other effect. Stated here: %s; taken from %s: %s)\n",
			           stated[0] ? stated : "none", pic->name, taken[0] ? taken : "none");
		}
		return;
	}

	/* A filename with no image behind it renders exactly as if the slot were
	   empty, and a plain listing cannot tell the two apart - which is the very
	   case someone is trying to diagnose when they run this. "(NOT LOADED)"
	   means the path was stated and the file was not found. */
#define PRINT_TEXTURE(key, file, image) \
	if (mat->file[0]) \
		Com_Printf("    " key " %s%s\n", mat->file, (mat->image) ? "" : "   (NOT LOADED)"); \
	else \
		Com_Printf("    " key "\n")

	PRINT_TEXTURE("texture_base", filename_base, image_base);
	PRINT_TEXTURE("texture_normals", filename_normals, image_normals);
	PRINT_TEXTURE("texture_emissive", filename_emissive, image_emissive);
	PRINT_TEXTURE("texture_mask", filename_mask, image_mask);
	PRINT_TEXTURE("texture_roughness", filename_roughness, image_roughness);
	PRINT_TEXTURE("texture_metallic", filename_metallic, image_metallic);
	PRINT_TEXTURE("texture_height", filename_height, image_height);
	if (mat->stained_glass || mat->filename_stained_mask[0])
		PRINT_TEXTURE("texture_stained_mask", filename_stained_mask, image_stained_mask);
#undef PRINT_TEXTURE
	print_field("    bump_scale %f\n", mat->bump_scale);
	// always shown, so there is a number to tweak from (Matt, 2026-12-11)
	print_field("    uv_scale %g,%g   (x,y: every map's texture coordinates times this; 2 = twice as many repeats)\n",
		mat->uv_scale[0], mat->uv_scale[1]);
	print_field("    normal_uv_scale %g,%g   (x,y: the normal map's, on top of uv_scale)\n",
		mat->normal_uv_scale[0], mat->normal_uv_scale[1]);
	print_field("    displace_in %f\n", mat->displace_in);
	print_field("    displace_out %f\n", mat->displace_out);
	print_field("    displace_clamp %d\n", mat->displace_clamp ? 1 : 0);
	if (MAT_IsKind(mat->flags, MATERIAL_KIND_GLASS) || mat->alpha_glass)
		print_field("    alpha_glass %d%s\n", mat->alpha_glass ? 1 : 0,
			MAT_SPECIFIED(mat, MAT_ALPHA_GLASS) ? "" : " (auto)");
	if (MAT_IsKind(mat->flags, MATERIAL_KIND_GLASS) || mat->glass_caustic > 0.f)
		print_field("    caustic %g%s\n", mat->glass_caustic,
			mat->glass_caustic > 0.f && !MAT_IsKind(mat->flags, MATERIAL_KIND_GLASS) ? " (inactive: not GLASS)" : "");
	if (MAT_IsKind(mat->flags, MATERIAL_KIND_GLASS) || mat->caustic_ripple > 0.f)
		print_field("    caustic_ripple %g%s\n", mat->caustic_ripple,
			mat->caustic_ripple > 0.f && !MAT_IsKind(mat->flags, MATERIAL_KIND_GLASS) ? " (inactive: not GLASS)"
			: mat->caustic_ripple > 0.f ? "   (the light through it thrown in moving water ripples)" : "");
	if (mat->stained_glass)
	{
		print_field("    stained_glass 1   (glows with a made-up light behind it, and casts it into the room)\n");
		print_field("    stained_light_height %g   (1 = the tile's top, 0 = its bottom)\n", mat->stained_light_height);
		print_field("    stained_light_distance %g   (tile heights behind the glass)\n", mat->stained_light_distance);
		print_field("    stained_light_sun %d   (%s)\n", mat->stained_light_sun ? 1 : 0,
			mat->stained_light_sun ? "a sun: parallel light from where the lamp would be" : "a lamp");
		print_field("    stained_light_size %g   (degrees, its radius seen from the glass: the image's softness)\n", mat->stained_light_size);
		print_field("    stained_scatter %g   (0 = clear glass, 1 = all spread)\n", mat->stained_scatter);
		print_field("    stained_spread %g   (degrees: the bloom round the light)\n", mat->stained_spread);
	}
	print_field("    roughness_override %f%s\n", mat->roughness_override,
		mat->roughness_override < 0.f ? "" : MAT_RoughnessIsWhole(mat)
			? "   (the roughness all over: no roughness map)" : "   (a floor under its maps)");
	print_field("    metalness_factor %f\n", mat->metalness_factor);
	print_field("    emissive_factor %f\n", mat->emissive_factor);
	// a Doom 3 glow's colour (d3_glow_recolour)
	if (mat->image_emissive && d3_material_for(mat->name, mat->image_type))
		print_field("    tint %g,%g,%g   (its glow recoloured to this; 1,1,1 = as drawn)\n",
			mat->tint[0], mat->tint[1], mat->tint[2]);
	print_field("    light_factor %f   (the light it casts only)\n", mat->light_factor);
	// the faces of a model file drawn with this (SPLIT FACES)
	if (mat->split_faces)
	{
		const int n = parse_split_faces(mat->split_faces, NULL, 0, NULL);
		if (strlen(mat->split_faces) < 400)
			print_field("    split_faces %s   (%d triangle%s drawn with this)\n", mat->split_faces, n, n == 1 ? "" : "s");
		else
			print_field("    split_faces ...   (%d triangles of a model file drawn with this)\n", n);
	}
	// the nearest-neighbour upscales: shown for a map the material has, or a scale it states
	{
		const struct { const char* key; int scale; const image_t* image; } ups[3] = {
			{ "rough_scale", mat->rough_scale, mat->image_roughness },
			{ "metal_scale", mat->metal_scale, mat->image_metallic },
			{ "emissive_scale", mat->emissive_scale, mat->image_emissive },
		};
		for (int i = 0; i < 3; i++)
		{
			const image_t* img = ups[i].image;
			if (!img && ups[i].scale <= 1)
				continue;
			if (!img)
				print_field("    %s %d   (no map to draw)\n", ups[i].key, ups[i].scale);
			else if (ups[i].scale <= 1 && vkpt_image_upload_scale(img) > 1)
				print_field("    %s 1   (drawn %dx anyway: another material using the map asks it)\n", ups[i].key,
					vkpt_image_upload_scale(img));
			else if (ups[i].scale <= 1)
				print_field("    %s 1   (%dx%d, filtered; 2-4 = crisp texels)\n", ups[i].key, img->upload_width, img->upload_height);
			else
			{
				// what the GPU has now: the largest any material using the map asks, within the size limit
				const int now = vkpt_image_upload_scale(img);
				print_field("    %s %d   (%dx%d drawn %dx%d, nearest%s)\n", ups[i].key, ups[i].scale,
					img->upload_width, img->upload_height, img->upload_width * now, img->upload_height * now,
					now < ups[i].scale ? va(" - %dx: %d texels a side at most", now, VKPT_UPLOAD_SCALE_MAX_SIDE)
					: now > ups[i].scale ? va(" - %dx: another material using it asks more", now) : "");
			}
		}
	}
	/* The path tracer scales only the NON-metal shine by it (path_tracer_rgen.h:
	   specular_factor = mix(specular_factor, 1, metallic)), as stock Q2RTX did.
	   Matt, 11-21: "changing the specular factor of quake 1 textures doesn't
	   seem to do anything" - the Remix materials carry a metalness, and on
	   textures/q1/city4_7 (0.56 metal, roughness 1) 0 took off only a dim 4%
	   reflection from the other 44%. Say so where the number is read. */
	if (mat->filename_metallic[0] && mat->metalness_factor > 0.f)
		print_field("    specular_factor %f   (the non-metal part only: up to %.0f%% of it is metal, whose shine stays - "
			"metalness_factor takes that down)\n", mat->specular_factor, 100.f * min(mat->metalness_factor, 1.f));
	else
		print_field("    specular_factor %f\n", mat->specular_factor);
	print_field("    base_factor %f\n", mat->base_factor);
	if (mat->flags & MATERIAL_FLAG_CURVED_WATER)
		print_field("    curved_water 1\n");
	if (mat->flags & MATERIAL_FLAG_DOUBLE_SIDED)
		print_field("    double_sided 1\n");
	const char * kind = material_kind_name(mat);
	// "kind GLASSCAUSTIC" / "kind ALPHA_GLASS" have no kind of their own (the
	// kind field is full): GLASS plus a switch, which is what this line shows
	const bool glass = MAT_IsKind(mat->flags, MATERIAL_KIND_GLASS);
	const bool caustic = glass && mat->glass_caustic > 0.f;
	const bool alpha = glass && mat->alpha_glass;
	const bool stained = MAT_IsKind(mat->flags, MATERIAL_KIND_REGULAR) && mat->stained_glass;
	print_field("    kind %s%s%s%s%s%s%s\n", kind ? kind : "",
		(caustic || alpha) ? "   (" : "",
		caustic ? "GLASSCAUSTIC = GLASS + caustic" : "",
		(caustic && alpha) ? "; " : "",
		alpha ? "ALPHA_GLASS = GLASS + alpha_glass" : "",
		(caustic || alpha) ? ")" : "",
		stained ? "   (STAINEDGLASS = REGULAR + stained_glass + is_light)" : "");
	print_field("    is_light %d\n", (mat->flags & MATERIAL_FLAG_LIGHT) != 0);
	print_field("    light_styles %d%s\n", mat->light_styles,
		mat->light_styles == 0 ? "   (no light style)"
		: mat->light_styles == 1 ? "   (the face's own; 2-63 = that light style)"
		: "   (this light style on every face)");
	print_field("    bsp_radiance %d\n", mat->bsp_radiance ? 1 : 0);
	print_field("    default_radiance %f\n", mat->default_radiance);
	print_field("    synth_emissive %d\n", mat->synth_emissive ? 1 : 0);
	print_field("    emissive_threshold %d\n", mat->emissive_threshold);
	if (mat->volumetric_scale >= 0.f)
		print_field("    volumetric_scale %f\n", mat->volumetric_scale);
	else
	{
		// the number the fog uses for this material's lights (vertex_buffer.c);
		// negative on a Quake III map = they fog only inside its fog brushes
		const char *knob = "";
		float class_scale = vkpt_class_volumetric_scale(mat, &knob);
		print_field("    volumetric_scale (class default %g = %s%s)\n", fabsf(class_scale), knob,
			class_scale < 0.f ? ", inside fog brushes only" : "");
	}
	if (mat->dlss_guide_field >= 0)
		print_field("    dlss_guide_field %d\n", mat->dlss_guide_field);
	else
		print_field("    dlss_guide_field (pt_dlss_guide_field)\n");
	if (mat->albedo_strength > 0.f)
		print_field("    albedo_strength %f\n", mat->albedo_strength);
	else
		print_field("    albedo_strength (pt_bounce_albedo_power)\n");
	print_fields_flush();

	// a Quake III shader drawn stage by stage: what each stage really draws
	if (mat->q3_program)
		vkpt_q3_print_program(mat);

	// Last, so it sits right above the prompt: the file and line to edit.
	char where[MAX_OSPATH];
	if (mat->source_matfile[0])
	{
		material_source_location(mat->source_matfile, where, sizeof(where));
		Com_Printf("    defined in: %s line %u\n", where, mat->source_line);
	}
	else
		Com_Printf("    defined in: no .mat entry - generated from the texture and its sidecars "
			"('mat save' / mat author's Save gives it one)\n");

	// what 'mat save' would write back
	if (material_unsaved(mat))
	{
		char changed[512];
		material_console_field_names(mat, changed, sizeof(changed));
		char stage_key[64], stage_value[MAX_IMAGE_PATH];
		for (int k = 0; vkpt_q3_stage_unsaved_get(mat->name, k, stage_key, sizeof(stage_key),
			stage_value, sizeof(stage_value)); k++)
		{
			Q_strlcat(changed, " ", sizeof(changed));
			Q_strlcat(changed, stage_key, sizeof(changed));
		}
		Com_Printf("    changed, not saved:%s ('mat save')\n", changed);
	}

	// An md5 skin with no entry of its own takes the classic skin's tuning.
	if (mat->inherit_source[0])
	{
		const pbr_material_t* src = find_material_sorted(mat->inherit_source,
			r_global_materials, num_global_materials);
		if (src && src->source_matfile[0])
		{
			material_source_location(src->source_matfile, where, sizeof(where));
			Com_Printf("    inherits tuning from: %s, %s line %u\n", mat->inherit_source, where, src->source_line);
		}
	}
}

// Swap one of a live material's textures for the one the definition now names.
// A name that has not changed keeps the image that is already loaded, so a
// reload that only moves a number does no image work here - an edit to the
// file itself is picked up by material_refresh_images. Unless that name has no
// image: the name was recorded even when its file was missing, so a texture
// saved after the reload that first named it was never loaded at all.
static void material_reload_image(image_t** image, char* dest_name, const char* new_name,
                                  pbr_material_t* mat, imageflags_t extra)
{
	// no name: no image, whatever the slot held (an image under an empty name
	// would otherwise survive the name check below)
	if (!new_name[0]) {
		dest_name[0] = 0;
		*image = NULL;
		return;
	}

	if (!strcmp(dest_name, new_name) && *image)
		return;

	Q_strlcpy(dest_name, new_name, MAX_IMAGE_PATH);

	load_material_image(image, new_name, mat, mat->image_type, mat->image_flags | extra);

	/* IMG_Find matches an image that is already loaded by its name WITHOUT the
	   extension, IF_EXACT or not. So switching a map from foo_n.tga to
	   foo_n.png handed back the foo_n.tga still in memory, and the .png only
	   showed after a restart, where it is the first one asked for. Take the file
	   that was asked for as an image of its own (IMG_FindFile), or, failing that,
	   treat it as missing, as a cold load would. This used to read the new file
	   INTO the old image, which changed it for every material sharing it: the
	   other xceil1_39 lights' .jpg glow turned into the one entry's .png. */
	if (*image != R_NOTEXTURE && (*image)->filepath[0] && FS_pathcmp((*image)->filepath, new_name))
	{
		*image = IMG_FindFile(new_name, mat->image_type, (mat->image_flags | extra) & ~IF_SRC_MASK);
		if (*image != R_NOTEXTURE && (*image)->filepath[0] && FS_pathcmp((*image)->filepath, new_name))
			*image = R_NOTEXTURE;
	}

	if (*image == R_NOTEXTURE) {
		Com_WPrintf("Texture '%s' specified in material '%s' could not be found.\n", new_name, mat->name);
		*image = NULL;
	}
}

/*
=================
material_reapply_definition

Re-applies a freshly parsed .mat definition onto a LIVE material, in place.

The live material object must NOT be destroyed and re-created, which is what
this command used to do. Two things point straight into r_materials and survive
a reload:

  - maliasmesh_t::materials holds pbr_material_t* written when the model was
    parsed. MOD_Reference_RTX writes registration_sequence back through those
    pointers for every model that is already cached, and CL_PrepRefresh takes
    the cached path for all of them.
  - the material index is baked into geometry that has already been uploaded.

Resetting a live material therefore left every cached model pointing at a
zeroed slot - which is the visible corruption - and re-registering through that
pointer put registration_sequence back onto a material whose list node had just
been cleared by the memset in MAT_Reset. The next reload then found a material
that looked live but was not linked into r_materialsHash, called List_Remove on
a node whose next/prev were NULL, and crashed. Every time, on the second
reload, which is exactly what was reported.

So: identity is kept - the address, the hash linkage, the material index, and
any image whose name did not change. Only tuning and texture names are taken
from the definition.
=================
*/
static void material_reapply_definition(pbr_material_t* mat, const pbr_material_t* matdef)
{
	mat->bump_scale         = matdef->bump_scale;
	memcpy(mat->uv_scale, matdef->uv_scale, sizeof(mat->uv_scale));
	memcpy(mat->normal_uv_scale, matdef->normal_uv_scale, sizeof(mat->normal_uv_scale));
	mat->displace_in        = matdef->displace_in;
	mat->displace_out       = matdef->displace_out;
	mat->displace_clamp     = matdef->displace_clamp;
	mat->alpha_glass        = matdef->alpha_glass;
	mat->glass_caustic      = matdef->glass_caustic;
	mat->caustic_ripple     = matdef->caustic_ripple;
	mat->stained_glass          = matdef->stained_glass;
	mat->blood_liquid           = matdef->blood_liquid;
	mat->stained_light_height   = matdef->stained_light_height;
	mat->stained_light_distance = matdef->stained_light_distance;
	mat->stained_light_sun      = matdef->stained_light_sun;
	mat->stained_light_size     = matdef->stained_light_size;
	mat->stained_scatter        = matdef->stained_scatter;
	mat->stained_spread         = matdef->stained_spread;
	mat->roughness_override = matdef->roughness_override;
	mat->metalness_factor   = matdef->metalness_factor;
	mat->emissive_factor    = matdef->emissive_factor;
	mat->light_factor       = matdef->light_factor;
	mat->specular_factor    = matdef->specular_factor;
	mat->base_factor        = matdef->base_factor;
	mat->light_styles       = matdef->light_styles;
	mat->bsp_radiance       = matdef->bsp_radiance;
	mat->default_radiance   = matdef->default_radiance;
	mat->num_frames         = matdef->num_frames;
	mat->synth_emissive     = matdef->synth_emissive;
	mat->volumetric_scale   = matdef->volumetric_scale;
	mat->dlss_guide_field   = matdef->dlss_guide_field;
	mat->albedo_strength    = matdef->albedo_strength;
	mat->rough_scale        = matdef->rough_scale;
	mat->metal_scale        = matdef->metal_scale;
	mat->emissive_scale     = matdef->emissive_scale;
	mat->split_faces        = matdef->split_faces;
	MAT_UploadScalesChanged();
	// what the definition states ITSELF, which is what the auto-detection and
	// the inheritance below are gated on
	mat->specified_fields   = matdef->specified_fields;
	// a reload takes the file's values, so console changes not saved are gone
	mat->console_fields     = 0;

	// keep 'mat which' truthful about where the values came from
	Q_strlcpy(mat->source_matfile, matdef->source_matfile, sizeof(mat->source_matfile));
	mat->source_line = matdef->source_line;

	// everything except the index, which addresses geometry already uploaded.
	// The per-surface runtime bits (WARP, FLOWING, ...) are re-applied by
	// bsp_mesh_register_textures during the CL_PrepRefresh below.
	mat->flags = (matdef->flags & ~MATERIAL_INDEX_MASK) | (mat->flags & MATERIAL_INDEX_MASK);

	// an instance re-inherits from its base after its own definition is applied;
	// material_command_reload has already brought the base up to date
	const pbr_material_t* instance_base = find_instance_base(mat->name);

	// A synthesized emissive is cached under a derived '*E' name keyed on the
	// old threshold, so a changed threshold has to retire it - the same thing
	// 'mat emissive_threshold <n>' does. Not one an instance borrowed from its
	// base, though: retiring that would retire the base's.
	if (mat->emissive_threshold != matdef->emissive_threshold
		&& mat->image_emissive && strstr(mat->image_emissive->name, "*E")
		&& !(instance_base && mat->image_emissive == instance_base->image_emissive))
	{
		mat->image_emissive->name[0] = 0;
		mat->image_emissive = NULL;
	}
	mat->emissive_threshold = matdef->emissive_threshold;

	// Textures follow the same dichotomy MAT_Find draws. An entry that names a
	// texture_base describes EVERY texture, so a name it no longer carries has
	// to clear that slot. A TUNING-ONLY entry names none of them: its slots were
	// auto-detected from the sidecars beside the texture, and writing the
	// definition's empty strings over them threw away the base, normal, _rough,
	// _metallic and _glow maps - i.e. 'mat reload' rendered the model white for
	// exactly the reason MAT_Find used to, one layer up. That is why adding
	// 'specular_factor 3' to an md5 skin still looked broken after MAT_Find was
	// fixed: the model only goes white once the .mat has been reloaded, which is
	// how the value is tuned in the first place.
	const bool describes_textures = MAT_SPECIFIED(matdef, MAT_TEXTURE_BASE);

#define RELOAD_TEXTURE(attr, image, filename, extra) \
	if (describes_textures || MAT_SPECIFIED(matdef, attr)) \
		material_reload_image(&mat->image, mat->filename, matdef->filename, mat, extra)

	// a player skin's own map beats its model's shared one, as in MAT_Find -
	// unless the entry cleared the slot (MAT_CLEARED)
	char skin_map[MAX_IMAGE_PATH];
#define RELOAD_SKIN_TEXTURE(attr, image, filename, suffix, extra) \
	if (describes_textures || MAT_SPECIFIED(matdef, attr)) \
		material_reload_image(&mat->image, mat->filename, describes_textures && !MAT_CLEARED(matdef, attr, filename) \
			? player_skin_map(mat->name, matdef->filename_base, matdef->filename, suffix, skin_map, sizeof(skin_map)) \
			: matdef->filename, mat, extra)

	RELOAD_TEXTURE(MAT_TEXTURE_BASE,           image_base,      filename_base,                   IF_SRGB);
	RELOAD_SKIN_TEXTURE(MAT_TEXTURE_NORMALS,   image_normals,   filename_normals,   "_n",        IF_NONE);
	RELOAD_SKIN_TEXTURE(MAT_TEXTURE_ROUGHNESS, image_roughness, filename_roughness, "_rough",    IF_NONE);
	RELOAD_SKIN_TEXTURE(MAT_TEXTURE_METALLIC,  image_metallic,  filename_metallic,  "_metallic", IF_NONE);
	RELOAD_SKIN_TEXTURE(MAT_TEXTURE_HEIGHT,    image_height,    filename_height,    "_height",   IF_NONE);
	RELOAD_SKIN_TEXTURE(MAT_TEXTURE_EMISSIVE,  image_emissive,  filename_emissive,  "_light",    IF_SRGB);
	RELOAD_TEXTURE(MAT_TEXTURE_MASK,           image_mask,      filename_mask,                   IF_NONE);
	RELOAD_TEXTURE(MAT_TEXTURE_STAINED_MASK,   image_stained_mask, filename_stained_mask,        IF_NONE);

#undef RELOAD_SKIN_TEXTURE
#undef RELOAD_TEXTURE

	if (instance_base)
		material_inherit_instance(mat, instance_base);
	else if (describes_textures)
	{
		// as in MAT_Find: a Quake III shader still decides what the entry does not
		const q3shader_t* q3 = q3_shader_for(mat->name, mat->image_type);
		if (q3)
			apply_q3_shader(mat, q3, mat->image_type, mat->image_flags & ~IF_SRC_MASK);
		const d3material_t* d3 = d3_material_for(mat->name, mat->image_type);
		if (d3)
			apply_d3_material(mat, d3, mat->image_type, mat->image_flags & ~IF_SRC_MASK);
	}
	else
	{
		// re-detect the slots the definition left unsaid, as a cold load would
		autodetect_material_textures(mat, NULL, mat->name, mat->image_type,
		                             mat->image_flags & ~IF_SRC_MASK);

		// and what a Quake III shader says about the slots still empty - or a
		// Doom 3 material
		const q3shader_t* q3 = q3_shader_for(mat->name, mat->image_type);
		if (q3)
			apply_q3_shader(mat, q3, mat->image_type, mat->image_flags & ~IF_SRC_MASK);
		const d3material_t* d3 = d3_material_for(mat->name, mat->image_type);
		if (d3)
			apply_d3_material(mat, d3, mat->image_type, mat->image_flags & ~IF_SRC_MASK);

		// and re-apply the classic material's tuning, which no .mat file records -
		// without this a reload drops an md5 skin from the inherited base_factor
		// of 1.5-2.5 back to the 1.0 default and the model visibly darkens
		if (mat->inherit_source[0])
			MAT_InheritScalars(mat, mat->inherit_source);
	}
	if (!instance_base)
		q1_fence_mask(mat);     // QUAKE 1 FENCES ARE CUT OUT

	if (mat->synth_emissive && !mat->image_emissive)
	{
		MAT_SynthesizeEmissive(mat);

		// MAT_SynthesizeEmissive does not always produce one
		if (mat->image_emissive)
			IMG_Load(mat->image_emissive, mat->image_emissive->pix_data);
	}

	if (mat->image_normals)
		mat->image_normals->flags |= IF_NORMAL_MAP;

	if (mat->image_height)
		mat->image_height->flags |= IF_HEIGHT_MAP;

	if (mat->image_emissive && !mat->image_emissive->processing_complete)
		vkpt_extract_emissive_texture_info(mat->image_emissive);

	MAT_UpdateRegistration(mat);
}

// Re-read every texture of a live material whose file was saved since it was
// loaded - the base, normal, roughness ... map edited in a paint program while
// the game runs. The images keep their slots, so nothing that points at them
// has to change. An image shared between materials is read once: after that
// its time stamp is current.
static void material_refresh_images(pbr_material_t* mat)
{
	image_t* images[] = {
		mat->image_base, mat->image_normals, mat->image_roughness, mat->image_metallic,
		mat->image_height, mat->image_emissive, mat->image_mask, mat->image_stained_mask,
	};

	for (int i = 0; i < q_countof(images); i++)
		if (images[i])
			IMG_ReloadIfModified(images[i]);

	// a light's color and extent are measured from the pixels
	if (mat->image_emissive && !mat->image_emissive->processing_complete)
		vkpt_extract_emissive_texture_info(mat->image_emissive);
}

/* WHAT 'reload_textures <name>' SAYS ABOUT THE MATERIALS. Matt, 2026-11-18,
   painting the Quake III Doom player's doom_rough.tga with the game open:
   "I make changes do reload_textures and I always get zero textures new and I
   have to restart the game to see my changes". The logs show the file saved
   and the next 'mat reload' re-reading nothing, which the code as read cannot
   do for a live material's own map - so the report names, for each material
   with the name in it, the image each map really is (its slot, its file, and
   whether that slot is still a live image), and for each texture matched, the
   materials that draw it. One run of it tells which of the three it is: not
   the file that was edited, not a material that is drawn, or not seen as
   changed. */
static const char* const map_slot_names[] = {
	"base", "normals", "roughness", "metallic", "height", "emissive", "mask", "glassmask",
};
#define NUM_MAP_SLOTS ((int)q_countof(map_slot_names))

static void material_map_images(const pbr_material_t* mat, image_t* out[NUM_MAP_SLOTS], const char* names[NUM_MAP_SLOTS])
{
	out[0] = mat->image_base;      names[0] = mat->filename_base;
	out[1] = mat->image_normals;   names[1] = mat->filename_normals;
	out[2] = mat->image_roughness; names[2] = mat->filename_roughness;
	out[3] = mat->image_metallic;  names[3] = mat->filename_metallic;
	out[4] = mat->image_height;    names[4] = mat->filename_height;
	out[5] = mat->image_emissive;  names[5] = mat->filename_emissive;
	out[6] = mat->image_mask;      names[6] = mat->filename_mask;
	out[7] = mat->image_stained_mask; names[7] = mat->filename_stained_mask;
}

int MAT_ImageUsers(const image_t* image, char* out, size_t size)
{
	int count = 0;
	out[0] = 0;

	for (uint32_t i = 0; i < MAX_PBR_MATERIALS; i++)
	{
		const pbr_material_t* mat = r_materials + i;
		if (!mat->registration_sequence)
			continue;

		image_t* images[NUM_MAP_SLOTS];
		const char* names[NUM_MAP_SLOTS];
		material_map_images(mat, images, names);
		for (int k = 0; k < NUM_MAP_SLOTS; k++)
		{
			if (images[k] != image)
				continue;
			if (count++ < 4)
			{
				if (out[0])
					Q_strlcat(out, ", ", size);
				Q_strlcat(out, mat->name, size);
				Q_strlcat(out, " (", size);
				Q_strlcat(out, map_slot_names[k], size);
				Q_strlcat(out, ")", size);
			}
			break;
		}
	}
	if (count > 4)
		Q_strlcat(out, va(" and %d more", count - 4), size);
	return count;
}

void MAT_ReportImages(const char* filter)
{
	int shown = 0;

	for (uint32_t i = 0; i < MAX_PBR_MATERIALS; i++)
	{
		const pbr_material_t* mat = r_materials + i;
		if (!mat->registration_sequence || !Q_stristr(mat->name, filter))
			continue;

		if (!shown++)
			Com_Printf("Materials with '%s' in their name - the image each map is:\n", filter);
		Com_Printf("  %s (material %u%s)\n", mat->name, i,
		           mat->registration_sequence == registration_sequence ? "" : ", NOT registered for this level");

		image_t* images[NUM_MAP_SLOTS];
		const char* names[NUM_MAP_SLOTS];
		material_map_images(mat, images, names);
		for (int k = 0; k < NUM_MAP_SLOTS; k++)
		{
			const image_t* img = images[k];
			if (!img && !names[k][0])
				continue;
			if (!img)
			{
				Com_Printf("      %-9s %s (NOT LOADED)\n", map_slot_names[k], names[k]);
				continue;
			}
			const char* file = img->filepath[0] ? img->filepath : img->name;
			Com_Printf("      %-9s #%d %s%s%s\n", map_slot_names[k], (int)(img - r_images),
			           file[0] ? file : "(a freed slot)",
			           !img->registration_sequence ? " - FREED IMAGE SLOT, still drawn from" : "",
			           names[k][0] && file[0] && FS_pathcmp(file, names[k]) ? va(" - the entry names %s", names[k]) : "");
		}
		if (mat->q3_program)
			Com_Printf("      and a Quake III stage program: its stage images are listed above if their paths match\n");
	}
}

// what follows images re-read in place (IMG_ReloadModified)
void MAT_ImagesReloaded(void)
{
	// a light's color and extent are measured from the pixels
	for (uint32_t i = 0; i < MAX_PBR_MATERIALS; i++)
	{
		const pbr_material_t* mat = r_materials + i;
		if (mat->registration_sequence && mat->image_emissive && !mat->image_emissive->processing_complete)
			vkpt_extract_emissive_texture_info(mat->image_emissive);
	}
	// and the stage glows' CPU copies (q3stages.c light_image)
	vkpt_q3_light_cache_clear();
}

// Re-read every .mat file from disk and push the new values onto the materials
// that are already live, so brightness and other values can be tuned in a text
// editor without restarting. The definition tables (r_global_materials /
// r_map_materials) are safe to repopulate wholesale; the live materials in
// r_materials are updated in place - see material_reapply_definition for why
// they cannot simply be dropped and rebuilt.
static void material_command_reload(void)
{
	load_global_materials();

	// re-read this map's overrides too, if it has any
	if (current_map_name[0])
	{
		char map_name_no_ext[MAX_QPATH];
		truncate_extension(current_map_name, map_name_no_ext, sizeof(map_name_no_ext));
		char file_name[MAX_QPATH];
		Q_snprintf(file_name, sizeof(file_name), "%s.mat", map_name_no_ext);

		memset(r_map_materials, 0, sizeof(r_map_materials));
		vkpt_q3_stage_override_clear(Q3SS_SCOPE_MAP);
		num_map_materials = load_material_file(file_name, r_map_materials, MAX_PBR_MATERIALS);
		if (num_map_materials > 0) {
			sort_and_deduplicate_materials(r_map_materials, &num_map_materials);
			Com_Printf("Loaded %d materials from %s\n", num_map_materials, file_name);
		}
	}

	// instances in a second pass: each one re-inherits from its base, which
	// therefore has to have taken its own new definition first
	int updated = 0, generated = 0;

	/* WHAT THE RELOAD THROWS AWAY, SAID OUT LOUD. Re-applying the definition
	   drops what was typed and not saved (material_reapply_definition clears
	   console_fields), silently - and the slot it drops can be left printing
	   the typed path as "(NOT LOADED)". Matt typed texture_metallic for the
	   Anarki gun (anarki_g_metal.png), ran 'mat reload' to see it, and it was
	   gone; 'mat save' then said "Nothing to save", and the next save wrote
	   only the roughness typed after (2026-11-18, rerelease/logs/console.log). */
	int dropped = 0;
	char dropped_list[1024] = "";
	for (int pass = 0; pass < 2; pass++)
	for (uint32_t i = 0; i < MAX_PBR_MATERIALS; i++)
	{
		pbr_material_t* mat = r_materials + i;

		if (!mat->registration_sequence)
			continue;

		if ((instance_separator(mat->name) != NULL) != (pass == 1))
			continue;

		// a wall takes its map's override in preference to the global table,
		// the same order MAT_Find uses
		const pbr_material_t* matdef = NULL;
		if (mat->image_type == IT_WALL)
			matdef = find_material_sorted(mat->name, r_map_materials, num_map_materials);
		if (!matdef)
			matdef = find_global_definition(mat->name);

		if (!matdef) {
			// nothing in any .mat names this one - it was generated from the
			// texture and its sidecars, and there is nothing to re-apply.
			// Except what it inherits: an md5 skin with no entry of its own
			// still takes the classic skin's tuning, and that entry is one of
			// the ones just re-read - without this an edit to it (base_factor,
			// albedo_strength, ...) reached the md5 model only on a restart.
			//
			// AND EXCEPT WHAT WAS TYPED: a reload drops console changes not
			// saved, but this kept them, so the material went on looking as
			// typed - a Doom 3 door lamp's emissive_factor 0.1, default_radiance
			// 0.5 still "changed, not saved" after 'mat reload' (Matt
			// 2026-11-28: "I didn't save the material and did mat reload to go
			// back ... the look of the material still had my changes"). Such a
			// material is re-applied from a blank definition, which is what a
			// cold load makes of it: the defaults, then its texture's sidecars,
			// a Quake III shader or a Doom 3 material, its inherited tuning
			// (material_reapply_definition).
			if (mat->console_fields)
			{
				static pbr_material_t blank;
				if (dropped < 4)
				{
					char fields[512];
					material_console_field_names(mat, fields, sizeof(fields));
					Q_strlcat(dropped_list, "\n    ", sizeof(dropped_list));
					Q_strlcat(dropped_list, mat->name, sizeof(dropped_list));
					Q_strlcat(dropped_list, ":", sizeof(dropped_list));
					Q_strlcat(dropped_list, fields, sizeof(dropped_list));
				}
				++dropped;
				MAT_Reset(&blank);
				Q_strlcpy(blank.name, mat->name, sizeof(blank.name));
				material_reapply_definition(mat, &blank);
			}
			else if (mat->inherit_source[0])
				MAT_InheritScalars(mat, mat->inherit_source);
			material_refresh_images(mat);
			++generated;
			continue;
		}

		if (mat->console_fields)
		{
			if (dropped < 4)
			{
				char fields[512];
				material_console_field_names(mat, fields, sizeof(fields));
				Q_strlcat(dropped_list, "\n    ", sizeof(dropped_list));
				Q_strlcat(dropped_list, mat->name, sizeof(dropped_list));
				Q_strlcat(dropped_list, ":", sizeof(dropped_list));
				Q_strlcat(dropped_list, fields, sizeof(dropped_list));
			}
			++dropped;
		}

		material_reapply_definition(mat, matdef);
		material_refresh_images(mat);
		++updated;
	}

	// and the pictures the Quake III stages draw from, which are not the
	// material's own maps (q3stages.c)
	int stage_images = vkpt_q3_refresh_stage_images();

	// and every other live texture saved since it was read - what
	// 'reload_textures' does, so one command is enough (a model's skin
	// registered as an image of its own, a sprite, an image no map names)
	int other_images = IMG_ReloadModified(NULL, false, false);

	// a Doom 3 model file whose split faces changed in the files: made again
	// with them (SPLIT FACES)
	const int resplit = vkpt_d3_models_resplit();

	// Some material changes reclassify a mesh as transparent or masked, which
	// affects the static model BLAS, and emissive changes have to reach the
	// light lists - both are rebuilt from here.
	vkpt_vertex_buffer_invalidate_static_model_vbos(-1);
	CL_PrepRefresh();

	Com_Printf("Reloaded material definitions (%d materials updated, %d auto-generated with no .mat entry",
	           updated, generated);
	if (resplit)
		Com_Printf(", %d model%s made again with split faces", resplit, resplit == 1 ? "" : "s");
	if (stage_images)
		Com_Printf(", %d stage image%s re-read", stage_images, stage_images == 1 ? "" : "s");
	if (other_images)
		Com_Printf(", %d other texture%s re-read", other_images, other_images == 1 ? "" : "s");
	Com_Printf(").\n");

	if (dropped)
	{
		Com_WPrintf("Dropped unsaved console changes to %d material%s - 'mat save' before 'mat reload' keeps them:%s\n",
		            dropped, dropped == 1 ? "" : "s", dropped_list);
		if (dropped > 4)
			Com_WPrintf("    ... and %d more\n", dropped - 4);
	}
}

// The commented-out lines in a fresh instance stub: what the instance inherits
// from (mat) right now - see material_create_instance.
static void write_instance_stub_values(qhandle_t file, const pbr_material_t* mat)
{
	const bool synthesized = mat->image_emissive && strstr(mat->image_emissive->name, "*E");

#define STUB_TEXTURE(key, filename) \
	if (mat->filename[0]) \
		FS_FPrintf(file, "#\t" key " %s\n", mat->filename)

	STUB_TEXTURE("texture_base", filename_base);
	STUB_TEXTURE("texture_normals", filename_normals);
	STUB_TEXTURE("texture_roughness", filename_roughness);
	STUB_TEXTURE("texture_metallic", filename_metallic);
	STUB_TEXTURE("texture_height", filename_height);
	if (!synthesized)
		STUB_TEXTURE("texture_emissive", filename_emissive);
	STUB_TEXTURE("texture_mask", filename_mask);
	STUB_TEXTURE("texture_stained_mask", filename_stained_mask);

#undef STUB_TEXTURE

	FS_FPrintf(file, "#\tbump_scale %g\n", mat->bump_scale);
	FS_FPrintf(file, "#\tuv_scale %g,%g\n", mat->uv_scale[0], mat->uv_scale[1]);
	FS_FPrintf(file, "#\tnormal_uv_scale %g,%g\n", mat->normal_uv_scale[0], mat->normal_uv_scale[1]);
	FS_FPrintf(file, "#\tdisplace_in %g\n", mat->displace_in);
	FS_FPrintf(file, "#\tdisplace_out %g\n", mat->displace_out);
	if (mat->displace_clamp)
		FS_FPrintf(file, "#\tdisplace_clamp 1\n");
	if (mat->alpha_glass)
		FS_FPrintf(file, "#\talpha_glass 1\n");
	if (mat->glass_caustic > 0.f)
		FS_FPrintf(file, "#\tcaustic %g\n", mat->glass_caustic);
	if (mat->caustic_ripple > 0.f)
		FS_FPrintf(file, "#\tcaustic_ripple %g\n", mat->caustic_ripple);
	if (mat->stained_glass) {
		FS_FPrintf(file, "#\tstained_glass 1\n");
		FS_FPrintf(file, "#\tstained_light_height %g\n", mat->stained_light_height);
		FS_FPrintf(file, "#\tstained_light_distance %g\n", mat->stained_light_distance);
		FS_FPrintf(file, "#\tstained_light_sun %d\n", mat->stained_light_sun ? 1 : 0);
		FS_FPrintf(file, "#\tstained_light_size %g\n", mat->stained_light_size);
		FS_FPrintf(file, "#\tstained_scatter %g\n", mat->stained_scatter);
		FS_FPrintf(file, "#\tstained_spread %g\n", mat->stained_spread);
	}
	// negative means "no override" here, and is not something to write back
	if (mat->roughness_override >= 0.f)
		FS_FPrintf(file, "#\troughness_override %g\n", mat->roughness_override);
	FS_FPrintf(file, "#\tmetalness_factor %g\n", mat->metalness_factor);
	FS_FPrintf(file, "#\tspecular_factor %g\n", mat->specular_factor);
	FS_FPrintf(file, "#\tbase_factor %g\n", mat->base_factor);
	FS_FPrintf(file, "#\temissive_factor %g\n", mat->emissive_factor);
	FS_FPrintf(file, "#\tlight_factor %g\n", mat->light_factor);
	if (mat->rough_scale > 1)
		FS_FPrintf(file, "#\trough_scale %d\n", mat->rough_scale);
	if (mat->metal_scale > 1)
		FS_FPrintf(file, "#\tmetal_scale %d\n", mat->metal_scale);
	if (mat->emissive_scale > 1)
		FS_FPrintf(file, "#\temissive_scale %d\n", mat->emissive_scale);
	if (mat->synth_emissive || synthesized) {
		FS_FPrintf(file, "#\tsynth_emissive 1\n");
		FS_FPrintf(file, "#\temissive_threshold %d\n", mat->emissive_threshold);
	}

	const char* kind = material_kind_name(mat);
	if (kind)
		FS_FPrintf(file, "#\tkind %s\n", kind);
	FS_FPrintf(file, "#\tis_light %d\n", (mat->flags & MATERIAL_FLAG_LIGHT) ? 1 : 0);
	if (mat->flags & MATERIAL_FLAG_CURVED_WATER)
		FS_FPrintf(file, "#\tcurved_water 1\n");
	if (mat->flags & MATERIAL_FLAG_DOUBLE_SIDED)
		FS_FPrintf(file, "#\tdouble_sided 1\n");
	FS_FPrintf(file, "#\tlight_styles %d\n", mat->light_styles);
	FS_FPrintf(file, "#\tbsp_radiance %d\n", mat->bsp_radiance ? 1 : 0);
	FS_FPrintf(file, "#\tdefault_radiance %g\n", mat->default_radiance);

	// these three default to "not stated, the cvar decides" - only a stated
	// value is worth listing
	if (mat->volumetric_scale >= 0.f)
		FS_FPrintf(file, "#\tvolumetric_scale %g\n", mat->volumetric_scale);
	if (mat->dlss_guide_field >= 0)
		FS_FPrintf(file, "#\tdlss_guide_field %d\n", mat->dlss_guide_field);
	if (mat->albedo_strength > 0.f)
		FS_FPrintf(file, "#\talbedo_strength %g\n", mat->albedo_strength);
}

/* `mat create_instance` - give the surface under the crosshair a material of its
   own, so it can be tuned without dragging every other use of its texture along
   with it.

   The identity comes from the geometry, not from the texture: bsp_mesh.c hashes
   the connected group of BSP faces the crosshair is on, and that hash names a
   .mat section of its own. See the MATERIAL INSTANCE IDENTITY block there for
   what "connected group" means and why the hash is stable enough to write into
   a file by hand.

   A fresh instance is an exact copy of the texture's material as it stands -
   see material_inherit_instance - so splitting a surface off changes nothing
   until a line under its section says otherwise. The stub lists what it
   inherits as commented-out lines, so the usual edit is to uncomment one and
   change the value. Those lines are only a snapshot: the inheritance itself is
   live, and an edit to the base still reaches every line left commented. */
static void material_create_instance(const pbr_material_t* mat)
{
	if (!vkpt_refdef.fd)
		return;

	uint32_t instance_hash = vkpt_refdef.fd->feedback.view_prim_instance_hash;

	if (!instance_hash)
	{
		Com_Printf("No level surface or placed model under the crosshair.\n");
		Com_Printf("Instances are keyed on BSP geometry - the world's, or a door's or platform's - "
		           "or on where a model stands; not on the gun in hand or the sky.\n");
		return;
	}

	/* A SECTION UNDER AN OLD NAME (bsp_mesh.c ONE FIXTURE, ONE NAME): the surface
	   wears an instance keyed on the name its group had before - one half of a
	   Doom 3 fixture, shared with every copy of it. The fixture gets a section of
	   its own, of the same base, starting from that one's values. */
	const pbr_material_t* carried = NULL;
	if (instance_separator(mat->name))
	{
		const uint32_t worn = (uint32_t)strtoul(instance_separator(mat->name) + 1, NULL, 16);
		pbr_material_t* base = find_instance_base(mat->name);
		if (worn == instance_hash || !base)
		{
			Com_Printf("'%s' is already an instance", mat->name);
			if (mat->source_matfile[0])
				Com_Printf(", defined in %s line %d", mat->source_matfile, mat->source_line);
			Com_Printf(".\n");
			return;
		}
		carried = mat;
		mat = base;
	}

	char instance_name[MAT_NAME_MAX];
	MAT_InstanceName(mat->name, instance_hash, instance_name, sizeof(instance_name));

	/* ONE ENTRY PER INSTANCE. A section already declared is not appended again:
	   a Doom 3 model's instance was never made (register_instances_of_new_base),
	   so each try wrote one more copy of the same stub - three for the klaxon
	   on mc_underground (Matt, 2026-12-01) - and a line uncommented in a copy
	   the loader's deduplication dropped would do nothing. */
	{
		const pbr_material_t* declared = find_material_sorted(instance_name, r_map_materials, num_map_materials);
		if (!declared)
			declared = find_material_sorted(instance_name, r_global_materials, num_global_materials);
		if (declared)
		{
			Com_Printf("%s already has an entry", instance_name);
			if (declared->source_matfile[0])
				Com_Printf(" in %s line %u", declared->source_matfile, declared->source_line);
			Com_Printf(" - not written again.\n");
			return;
		}
	}

	/* The hash is only meaningful inside one BSP, so the stub belongs in a file
	   named after the map. materials/*.mat is already scanned wholesale at
	   startup, so no loader change is needed to pick it up, and FS_MODE_APPEND
	   writes into the active game directory - rerelease/ or baseq2/ - which is
	   where the rest of that game's materials live. */
	char map_base[MAX_QPATH];
	Q_strlcpy(map_base, current_map_name, sizeof(map_base));
	{
		char* slash = strrchr(map_base, '/');
		if (slash)
			memmove(map_base, slash + 1, strlen(slash + 1) + 1);
		char* dot = strrchr(map_base, '.');
		if (dot)
			*dot = 0;
	}

	if (!map_base[0])
	{
		Com_Printf("No map is loaded.\n");
		return;
	}

	// a Quake III map's into baseq3/materials, beside its data (files.c), and a
	// Quake 1 map's into id1/materials, beside quake1.mat: the rerelease's
	// directory is searched only in the rerelease game (MAT_IsQuake1)
	const bool world = vkpt_refdef.bsp_mesh_world_loaded;
	char file_name[MAX_QPATH];
	Q_snprintf(file_name, sizeof(file_name), "%smaterials/%s.mat",
		world && vkpt_refdef.bsp_mesh_world.q3 ? "baseq3/" : world && vkpt_refdef.bsp_mesh_world.q1 ? "id1/" : "",
		map_base);

	qhandle_t file = 0;
	int err = FS_OpenFile(file_name, &file, FS_MODE_APPEND);

	if (err < 0 || !file)
	{
		Com_WPrintf("Cannot open '%s' for writing: %s\n", file_name, Q_ErrorString(err));
		return;
	}

	/* '#' opens a comment only as the first non-whitespace character on a line,
	   which is also why a name containing '#' parses - see load_material_file. */
	FS_FPrintf(file, "\n# instance of %s\n", mat->name);
	FS_FPrintf(file, "# %s, created at (%.0f %.0f %.0f)\n", map_base,
	           vkpt_refdef.fd->vieworg[0], vkpt_refdef.fd->vieworg[1], vkpt_refdef.fd->vieworg[2]);
	if (vkpt_refdef.fd->feedback.view_on_model)
		FS_FPrintf(file, "# the model standing at (%.0f %.0f %.0f) - keyed on that spot\n",
		           vkpt_refdef.fd->feedback.view_model_origin[0], vkpt_refdef.fd->feedback.view_model_origin[1],
		           vkpt_refdef.fd->feedback.view_model_origin[2]);
	else if (vkpt_refdef.fd->feedback.view_brush_model > 0)
		FS_FPrintf(file, "# on brush entity *%d (a door, platform, ...) - keyed on its faces, moves with it\n",
		           vkpt_refdef.fd->feedback.view_brush_model);
	FS_FPrintf(file, "# Inherits everything from %s; the commented lines are what\n", mat->name);
	FS_FPrintf(file, "# it inherits now. Uncomment one and change it, then 'mat reload'.\n");
	FS_FPrintf(file, "%s:\n", instance_name);
	write_instance_stub_values(file, mat);

	// what the old section said, and what was typed on it and not saved
	int num_carried = 0;
	if (carried)
	{
		FS_FPrintf(file, "# carried over from %s (its own lines; this fixture only now)\n", carried->name);
		for (int i = 0; i < c_NumAttributes; i++)
		{
			const uint64_t bit = 1ull << c_Attributes[i].index;
			char value[MAX_QPATH * 2];
			if (!((carried->specified_fields | carried->console_fields) & bit)
				|| !format_attribute_value(carried, c_Attributes[i].index, value, sizeof(value)))
				continue;
			FS_FPrintf(file, "\t%s %s\n", c_Attributes[i].name, value);
			num_carried++;
		}
	}

	FS_CloseFile(file);

	Com_Printf("Created %s\n", instance_name);
	if (carried)
		Com_Printf("  this fixture wore %s, shared with its copies; its %d line%s carried over\n",
		           carried->name, num_carried, num_carried == 1 ? "" : "s");
	Com_Printf("  stub written to %s\n", file_name);
	Com_Printf("  the surface looks as before; uncomment and edit a line under that "
	           "section to change it, then 'mat reload'.\n");

	/* Re-read the material files and rebuild the map so the new section takes
	   effect now. Without the rebuild the faces keep the material index they
	   were given when the BSP mesh was built, and nothing appears to happen. */
	material_command_reload();
}

/* The Doom 3 model file mesh the crosshair is on (mat_model_pick) and its model;
   NULL, with (*why) saying what is there instead. */
static const maliasmesh_t* picked_d3_mesh(const model_t** model_out, const char** why)
{
	*model_out = NULL;
	*why = "No model under the crosshair";
	if (mat_model_pick.model <= 0)
		return NULL;
	const model_t* model = MOD_ForHandle(mat_model_pick.model);
	if (!model || model->type != MOD_ALIAS || !model->meshes
		|| mat_model_pick.mesh < 0 || mat_model_pick.mesh >= model->nummeshes)
		return NULL;
	*model_out = model;
	const maliasmesh_t* mesh = &model->meshes[mat_model_pick.mesh];
	if (!mesh->d3_file_tris)
	{
		*why = "Not a Doom 3 model file (.lwo, .ase) under the crosshair";
		return NULL;
	}
	if (mat_model_pick.tri < 0 || mat_model_pick.tri >= mesh->numtris)
		return NULL;
	*why = NULL;
	return mesh;
}

/* (lines) into (text): before line (at) */
static void mat_text_insert_lines(mat_text_t* t, int at, const char* const* lines, int count)
{
	if (at > 0 && at == t->count && t->lines[at - 1].eol[0] == 0)
		t->lines[at - 1].eol = t->eol;  // the file's last line had no ending
	for (int i = 0; i < count; i++)
		mat_text_insert(t, at + i, Z_CopyString(lines[i]), strlen(lines[i]), t->eol, true);
}

/* The split's entry (split_name) in (matfile) - found near (near_line), or a new
   one at the end - with split_faces (value) and, if given, texture_emissive
   (emissive). Written through .tmp, the old file kept as .bak (mat_text_write).
   (*line) gets the entry's header line, counted from 1. */
static bool write_split_entry(const char* matfile, uint32_t near_line, const char* split_name,
	const pbr_material_t* base, const char* model_name, const char* value, const char* emissive, uint32_t* line)
{
	char path[MAX_OSPATH];
	if (material_file_real_path(matfile, path, sizeof(path)) != FS_REALPATH_DISK)
	{
		Com_WPrintf("%s is not a file on disk (inside a pack?): nothing written\n", matfile);
		return false;
	}
	const char* shown = material_short_path(path);

	FILE* f = fopen(path, "rb");
	if (!f)
	{
		Com_WPrintf("Cannot read '%s': %s\n", shown, Q_ErrorString(Q_ERRNO));
		return false;
	}
	fseek(f, 0, SEEK_END);
	long size = ftell(f);
	fseek(f, 0, SEEK_SET);
	char* buf = Z_Malloc(size > 0 ? (size_t)size : 1);
	size_t got = size > 0 ? fread(buf, 1, (size_t)size, f) : 0;
	fclose(f);
	if (size < 0 || got != (size_t)size)
	{
		Com_WPrintf("Cannot read '%s'\n", shown);
		Z_Free(buf);
		return false;
	}

	mat_text_t text;
	mat_text_parse(&text, buf, got);

	int header, first, end, group_size;
	if (!mat_text_find_entry(&text, split_name, near_line, &header, &first, &end, &group_size))
	{
		char comment1[MAX_QPATH * 3], comment2[MAX_QPATH * 3], head[MAT_NAME_MAX + 2];
		Q_snprintf(comment1, sizeof(comment1), "# faces of %s split off %s ('mat split_face_emissive'):", model_name, base->name);
		Q_snprintf(comment2, sizeof(comment2), "# they wear this, which inherits everything else from %s", base->name);
		Q_snprintf(head, sizeof(head), "%s:", split_name);
		const char* const lines[] = { "", comment1, comment2, head };
		mat_text_insert_lines(&text, text.count, lines, (int)q_countof(lines));
		header = text.count - 1;
		first = end = text.count;
	}

	// a new line after the entry's last setting, or else after the comments
	// right under its header - as 'mat save' puts one (save_changes_to_file)
	int insert_at = -1;
	{
		char scratch[1024];
		char *a, *b;
		for (int l = first; l < end; l++)
			if (mat_line_kind(text.lines + l, scratch, &a, &b, NULL) == MATLINE_SETTING)
				insert_at = l + 1;
		if (insert_at < 0)
		{
			insert_at = first;
			while (insert_at < end && mat_line_kind(text.lines + insert_at, scratch, &a, &b, NULL) != MATLINE_BLANK)
				insert_at++;
		}
	}
	mat_text_set_setting(&text, first, &end, &insert_at, "split_faces", value);
	if (emissive)
		mat_text_set_setting(&text, first, &end, &insert_at, "texture_emissive", emissive);

	const bool ok = mat_text_write(&text, path);
	mat_text_free(&text);
	Z_Free(buf);
	if (ok)
		Com_Printf("  written to %s, line %d (the old file kept as .bak)\n", shown, header + 1);
	*line = (uint32_t)header + 1;
	return ok;
}

/* The flat face of model file (model_name) that its triangle (seed) is on, by
   the file's triangle numbers, ascending (Z_Malloc'd), (*count) of them; NULL
   if the file does not load. For a model file baked into the world where an
   entity stands (SPLIT FACES ON WHAT IS BAKED, bsp_mesh.c): grown as on a drawn
   copy's mesh (MAT_AuthorMeshFace), over the triangles that copy draws as one
   mesh - the seed's material's, in the same split of (base) as the seed, or in
   none (models.c MOD_LoadD3Mesh_RTX's buckets). */
static int* baked_face_tris(const char* model_name, const pbr_material_t* base, int seed, int* count)
{
	*count = 0;
	d3mesh_t src;
	if (!D3Model_Load(model_name, &src))
		return NULL;
	if (seed < 0 || seed >= src.numtris)
	{
		D3Model_Free(&src);
		return NULL;
	}

	// each triangle's mesh: -2 another material's, -1 the material's own, else its split
	mat_face_split_t splits[16];
	const int numsplits = MAT_FaceSplits(model_name, base, splits, (int)q_countof(splits));
	int* bucket = Z_Malloc(sizeof(int) * src.numtris);
	for (int t = 0; t < src.numtris; t++)
	{
		bucket[t] = -2;
		if (src.tris[t].material != src.tris[seed].material)
			continue;
		bucket[t] = -1;
		for (int k = 0; k < numsplits; k++)
		{
			if (bsearch(&t, splits[k].tris, splits[k].numtris, sizeof(int), int_compare))
			{
				bucket[t] = k;
				break;
			}
		}
	}
	MAT_FreeFaceSplits(splits, numsplits);

	int n = 0;
	for (int t = 0; t < src.numtris; t++)
		n += bucket[t] == bucket[seed];
	float* pos = Z_Malloc(sizeof(float) * 9 * n);
	float* uv = Z_Malloc(sizeof(float) * 6 * n);
	int* file = Z_Malloc(sizeof(int) * n);
	int local_seed = 0;
	n = 0;
	for (int t = 0; t < src.numtris; t++)
	{
		if (bucket[t] != bucket[seed])
			continue;
		if (t == seed)
			local_seed = n;
		for (int k = 0; k < 3; k++)
		{
			VectorCopy(src.tris[t].v[k].xyz, pos + n * 9 + k * 3);
			uv[n * 6 + k * 2] = src.tris[t].v[k].st[0];
			uv[n * 6 + k * 2 + 1] = src.tris[t].v[k].st[1];
		}
		file[n++] = t;
	}

	byte* sel = Z_Malloc((size_t)max(n, 1));
	const int picked = MAT_AuthorTriFace(pos, uv, n, local_seed, sel);
	int* face = Z_Malloc(sizeof(int) * max(picked, 1));
	for (int l = 0; l < n; l++)
		if (sel[l])
			face[(*count)++] = file[l];

	Z_Free(sel);
	Z_Free(file);
	Z_Free(uv);
	Z_Free(pos);
	Z_Free(bucket);
	D3Model_Free(&src);
	return face;
}

/* 'mat split_face_emissive [emissive texture]' (Matt, 2026-12-01): "All around
   the game are these little desk lights ... the bottom face of the lamp shares
   the same material coordinates as the top of the lamp. So I can't make the
   bottom of the lamp emissive without the top part being emissive ... maybe I
   could do 'mat split_face_emissive' and it will give the model a different
   emissive texture on that face and allow me to edit them separately in mat
   author depending on if the new instance face is under the cross hair or not".

   The flat face under the crosshair - grown as mat author's F grows one, but by
   its triangles, not its texels, which the top shares - goes to
   <material>#<hash of the model file>, an instance of the material it wears, on
   that model file wherever it is drawn: every desk lamp. Its entry states the
   faces (split_faces) in the material's game's main .mat (doom3.mat), and the
   model is made again now (vkpt_d3_models_resplit). Another face of the same
   model and material joins it; run on a face already split, the face goes
   back. An emissive texture named is the instance's texture_emissive; without
   one, 'mat author' on the face paints the instance a map of its own. */
static void material_split_face_emissive(const char* emissive)
{
	const model_t* model;
	const char* why;
	const maliasmesh_t* mesh = picked_d3_mesh(&model, &why);
	const pbr_material_t* here = NULL;
	char model_name[MAX_QPATH * 2];
	const bool baked = !mesh && mat_model_pick.model <= 0 && mat_model_pick.baked_model[0]
		&& mat_model_pick.baked_tri >= 0 && vkpt_refdef.fd;
	const int baked_tri = mat_model_pick.baked_tri;
	if (mesh)
	{
		here = mesh->materials[0];
		Q_strlcpy(model_name, model->name, sizeof(model_name));
	}
	else if (baked)
	{
		/* BAKED (SPLIT FACES ON WHAT IS BAKED, bsp_mesh.c): a model file the map
		   bakes into the world where it stands - mars_city1's one desk lamp, a
		   func_static (Matt, 2026-12-02: "I am trying to do a split face
		   emissive on this desk lamp and it's not working"). The material the
		   face is drawn with, the file and its triangle. */
		here = MAT_ForIndex(vkpt_refdef.fd->feedback.view_material_index);
		Q_strlcpy(model_name, mat_model_pick.baked_model, sizeof(model_name));
	}
	else
	{
		Com_Printf("%s: aim at the face to split (a Doom 3 model's - a desk lamp's underside).\n", why);
		return;
	}
	if (!here)
		return;
	const bool split_now = here->split_faces && instance_separator(here->name);
	const pbr_material_t* base = split_now ? find_instance_base(here->name) : here;
	if (!base || instance_separator(base->name))
	{
		Com_Printf("%s is an instance already: a face splits off the material it is one of\n", here->name);
		return;
	}

	// the face, by the file's triangle numbers
	int* face;
	int numface = 0;
	if (baked)
	{
		face = baked_face_tris(model_name, base, baked_tri, &numface);
		if (!face)
		{
			Com_Printf("Cannot read %s (triangle %d): nothing split\n", model_name, baked_tri);
			return;
		}
	}
	else
	{
		byte* sel = Z_Malloc((size_t)mesh->numtris);
		const int picked = MAT_AuthorMeshFace(mesh, mat_model_pick.tri, sel);
		face = Z_Malloc(sizeof(int) * max(picked, 1));
		for (int t = 0; t < mesh->numtris; t++)
			if (sel[t])
				face[numface++] = mesh->d3_file_tris[t];
		Z_Free(sel);
	}
	qsort(face, numface, sizeof(int), int_compare);

	// <base>#<model file>: one split a model and material
	uint32_t hash = 2166136261u;
	for (const char* s = "split:"; *s; s++)
		hash = (hash ^ (unsigned char)*s) * 16777619u;
	for (const char* s = model_name; *s; s++)
		hash = (hash ^ (unsigned char)Q_tolower(*s)) * 16777619u;
	if (!hash)
		hash = 1;
	char split_name[MAT_NAME_MAX];
	MAT_InstanceName(base->name, hash, split_name, sizeof(split_name));

	// the faces it has now, with this one added - or taken out
	const pbr_material_t* def = find_global_definition(split_name);
	const char* old_value = split_faces_now(split_name, def);
	int* old_tris = NULL;
	int numold = split_names_model(old_value, model_name) ? parse_split_faces(old_value, NULL, 0, &old_tris) : 0;
	numold = max(numold, 0);
	int* tris = Z_Malloc(sizeof(int) * (numold + numface + 1));
	int count = 0;
	for (int i = 0, j = 0; i < numold || (!split_now && j < numface); )
	{
		if (split_now)
		{
			// out: the old ones not in the face
			if (!bsearch(old_tris + i, face, numface, sizeof(int), int_compare))
				tris[count++] = old_tris[i];
			i++;
			continue;
		}
		// in: the two merged
		if (j >= numface || (i < numold && old_tris[i] < face[j]))
			tris[count++] = old_tris[i++];
		else if (i >= numold || face[j] < old_tris[i])
			tris[count++] = face[j++];
		else
		{
			tris[count++] = old_tris[i++];
			j++;
		}
	}
	Z_Free(old_tris);

	char value[SPLIT_FACES_MAX_LEN + 1];
	if (count)
	{
		char list[SPLIT_FACES_MAX_LEN + 1];
		format_split_tris(tris, count, list, sizeof(list));
		if (Q_snprintf(value, sizeof(value), "%s:%s", model_name, list) >= sizeof(value))
		{
			Com_WPrintf("%s: too many faces for one split_faces line (%d characters at most)\n", split_name,
				SPLIT_FACES_MAX_LEN);
			Z_Free(tris);
			Z_Free(face);
			return;
		}
	}
	else
		Q_strlcpy(value, "0", sizeof(value));

	// the emissive texture named, if it loads
	if (emissive && emissive[0])
	{
		if (IMG_FindFile(emissive, IT_SKIN, IF_NONE) == R_NOTEXTURE)
		{
			Com_WPrintf("Cannot load texture '%s': the face is split without it\n", emissive);
			emissive = NULL;
		}
	}
	else
		emissive = NULL;

	// the entry: where it is, or a new one in the game's main .mat
	char matfile[MAX_QPATH];
	uint32_t near_line = 0;
	if (def && def->source_matfile[0])
	{
		Q_strlcpy(matfile, def->source_matfile, sizeof(matfile));
		near_line = def->source_line;
	}
	else
	{
		const char* file = new_entry_matfile(base);
		if (!file)
		{
			Com_WPrintf("No .mat file on disk to write %s's entry in (materials/doom3.mat, rerelease.mat)\n",
				split_name);
			Z_Free(tris);
			Z_Free(face);
			return;
		}
		Q_strlcpy(matfile, file, sizeof(matfile));
	}

	Com_Printf("%s: %d triangle%s of %s %s (the face under the crosshair: %d)\n", split_name, count,
		count == 1 ? "" : "s", model_name, split_now ? "left" : "now", numface);
	uint32_t line = 0;
	if (!write_split_entry(matfile, near_line, split_name, base, model_name, value, emissive, &line))
	{
		Z_Free(tris);
		Z_Free(face);
		return;
	}

	// the definition as the file now has it, without reading every .mat again
	// (which would drop the Quake III stage settings typed and not saved)
	const char* interned = count ? intern_split_faces(value) : NULL;
	pbr_material_t* def_now = find_material_sorted(split_name, r_global_materials, num_global_materials);
	if (!def_now)
	{
		if (num_global_materials >= MAX_PBR_MATERIAL_DEFS)
			Com_WPrintf("No room for %s's definition until 'mat reload'\n", split_name);
		else
		{
			def_now = r_global_materials + num_global_materials;
			MAT_Reset(def_now);
			Q_strlcpy(def_now->name, split_name, sizeof(def_now->name));
			// as load_material_file marks one read from that file
			def_now->image_flags = (is_game_custom() && FS_FileExistsEx(matfile, FS_PATH_GAME))
				? IF_SRC_GAME : IF_SRC_BASE;
			def_now->registration_sequence = registration_sequence;
		}
	}
	if (def_now)
	{
		def_now->split_faces = interned;
		def_now->specified_fields |= 1ull << MAT_SPLIT_FACES;
		Q_strlcpy(def_now->source_matfile, matfile, sizeof(def_now->source_matfile));
		def_now->source_line = line;
		if (emissive)
			set_material_attribute(def_now, "texture_emissive", emissive, matfile, line, NULL);
		if (def_now == r_global_materials + num_global_materials)
		{
			num_global_materials++;
			sort_and_deduplicate_materials(r_global_materials, &num_global_materials);
		}
	}

	// ...and the live one, if it is drawn already
	pbr_material_t* live = find_live_material(split_name);
	if (live)
	{
		live->split_faces = interned;
		live->specified_fields |= 1ull << MAT_SPLIT_FACES;
		live->console_fields &= ~(1ull << MAT_SPLIT_FACES);
		if (emissive)
		{
			unsigned int flags = 0;
			set_material_attribute(live, "texture_emissive", emissive, NULL, 0, &flags);
			live->console_fields &= ~(1ull << MAT_TEXTURE_EMISSIVE);
		}
	}

	const int made = vkpt_d3_models_resplit();
	if (live && emissive)
		vkpt_models_relight(live);
	// ...and the world, where it bakes the file (SPLIT FACES ON WHAT IS BAKED)
	const bool world = vkpt_world_bakes_d3_model(model_name);
	if (world)
		CL_PrepRefresh();
	Com_Printf("  %d model%s made again%s; %s\n", made, made == 1 ? "" : "s",
		world ? ", the world built again (it bakes the file where an entity stands)" : "",
		count ? "'mat print' on the face shows its material, 'mat author' on it paints its own maps (4 = emissive)"
		      : "the face is back on the material it was split from");

	Z_Free(tris);
	Z_Free(face);
}

/* 'mat print' puts the material's albedo in the top-right corner of the screen,
   over the console, so the surface the crosshair picked can be checked to be the
   one meant before tuning it. 'mat print normals' (emissive, mask, roughness,
   metallic, height) shows that map instead, 'mat print <name> [map]' a named
   material's. The map is drawn as stored, its alpha ignored - an albedo whose
   alpha is a cutout, or zero everywhere, would otherwise draw as holes. It stays
   up while the console is open and for MAT_PREVIEW_MS after it closes. */

#define MAT_PREVIEW_MS 8000

enum { PREVIEW_ALBEDO, PREVIEW_NORMALS, PREVIEW_EMISSIVE, PREVIEW_MASK,
	PREVIEW_ROUGHNESS, PREVIEW_METALLIC, PREVIEW_HEIGHT, PREVIEW_STAINED_MASK };

static const struct {
	const char *word;
	int map;
} mat_preview_words[] = {
	{ "albedo", PREVIEW_ALBEDO }, { "base", PREVIEW_ALBEDO }, { "diffuse", PREVIEW_ALBEDO },
	{ "normals", PREVIEW_NORMALS }, { "normal", PREVIEW_NORMALS },
	{ "emissive", PREVIEW_EMISSIVE }, { "mask", PREVIEW_MASK },
	{ "roughness", PREVIEW_ROUGHNESS }, { "metallic", PREVIEW_METALLIC },
	{ "metalness", PREVIEW_METALLIC }, { "height", PREVIEW_HEIGHT },
	{ "glassmask", PREVIEW_STAINED_MASK }, { "stained_mask", PREVIEW_STAINED_MASK },
};

static const char *const mat_preview_names[] = {
	"albedo", "normals", "emissive", "mask", "roughness", "metallic", "height", "glassmask"
};

static struct {
	bool active;
	qhandle_t pic;                  // the map's r_images index; 0 = none
	char label[48];                 // which map: "albedo", "stage2 roughness"
	int width, height;
	char material[MAT_NAME_MAX];
	char file[MAX_IMAGE_PATH + 16]; // the image, or why there is none
	unsigned shown_ms;              // the print, or the last frame the console was open
} mat_preview;

// the PREVIEW_* a word after 'mat print' names, or -1
static int mat_preview_word(const char *word)
{
	for (int i = 0; i < (int)q_countof(mat_preview_words); i++)
		if (!Q_stricmp(word, mat_preview_words[i].word))
			return mat_preview_words[i].map;
	return -1;
}

static void mat_preview_set(pbr_material_t const *mat, int map)
{
	image_t *image = NULL;
	const char *file = "";
	switch (map)
	{
	case PREVIEW_ALBEDO:    image = mat->image_base;      file = mat->filename_base; break;
	case PREVIEW_NORMALS:   image = mat->image_normals;   file = mat->filename_normals; break;
	case PREVIEW_EMISSIVE:  image = mat->image_emissive;  file = mat->filename_emissive; break;
	case PREVIEW_MASK:      image = mat->image_mask;      file = mat->filename_mask; break;
	case PREVIEW_ROUGHNESS: image = mat->image_roughness; file = mat->filename_roughness; break;
	case PREVIEW_METALLIC:  image = mat->image_metallic;  file = mat->filename_metallic; break;
	case PREVIEW_HEIGHT:    image = mat->image_height;    file = mat->filename_height; break;
	case PREVIEW_STAINED_MASK: image = mat->image_stained_mask; file = mat->filename_stained_mask; break;
	}

	memset(&mat_preview, 0, sizeof(mat_preview));
	mat_preview.active = true;
	Q_strlcpy(mat_preview.label, mat_preview_names[map], sizeof(mat_preview.label));
	mat_preview.shown_ms = Sys_Milliseconds();
	Q_strlcpy(mat_preview.material, mat->name, sizeof(mat_preview.material));

	if (image && image > r_images && image < r_images + MAX_RIMAGES && image->registration_sequence)
	{
		mat_preview.pic = (qhandle_t)(image - r_images);
		mat_preview.width = image->width;
		mat_preview.height = image->height;
		Q_strlcpy(mat_preview.file, image->name, sizeof(mat_preview.file));
	}
	else if (file[0])
		Q_concat(mat_preview.file, sizeof(mat_preview.file), file, " (NOT LOADED)");
	else
		Q_concat(mat_preview.file, sizeof(mat_preview.file), "no ", mat_preview_names[map], " map");
}

/* 'mat view stage<N> [map]': what one stage of a Quake III program draws - its
   image as it shows now - or the roughness, metallic or normals map its
   stage<N>_* settings give it (q3stages.h STAGE SETTINGS). */
static void mat_preview_set_stage(pbr_material_t const *mat, int stage, int map)
{
	int which = 0;
	switch (map)
	{
	case PREVIEW_ROUGHNESS: which = 1; break;
	case PREVIEW_METALLIC:  which = 2; break;
	case PREVIEW_NORMALS:   which = 3; break;
	default:                which = 0; break;
	}

	const char *file = "";
	const image_t *image = vkpt_q3_stage_image(mat, stage, which, &file);

	memset(&mat_preview, 0, sizeof(mat_preview));
	mat_preview.active = true;
	Q_snprintf(mat_preview.label, sizeof(mat_preview.label), "stage%d %s", stage,
		which == 0 ? "image" : mat_preview_names[map]);
	mat_preview.shown_ms = Sys_Milliseconds();
	Q_strlcpy(mat_preview.material, mat->name, sizeof(mat_preview.material));

	if (image && image > r_images && image < r_images + MAX_RIMAGES && image->registration_sequence)
	{
		mat_preview.pic = (qhandle_t)(image - r_images);
		mat_preview.width = image->width;
		mat_preview.height = image->height;
	}
	Q_strlcpy(mat_preview.file, file, sizeof(mat_preview.file));
}

// a line of the preview's caption, cut from the left to `max_chars` if it is longer
static void mat_preview_line(int x, int y, int max_chars, int flags, const char *s, qhandle_t font)
{
	size_t len = strlen(s);
	if (max_chars > 3 && len > (size_t)max_chars)
	{
		char buf[MAX_IMAGE_PATH + 32];
		Q_concat(buf, sizeof(buf), "...", s + len - (max_chars - 3));
		R_DrawString_RTX(x, y, flags, max_chars, buf, font);
	}
	else
		R_DrawString_RTX(x, y, flags, max_chars, s, font);
}

// R_EndFrame_RTX and D3D12's R_EndFrame: last, over the console
void MAT_DrawPreview(void)
{
	if (!mat_preview.active)
		return;

	unsigned now = Sys_Milliseconds();
	if (Key_GetDest() & KEY_CONSOLE)
		mat_preview.shown_ms = now;
	else if (now - mat_preview.shown_ms > MAT_PREVIEW_MS)
	{
		mat_preview.active = false;
		return;
	}

	qhandle_t font = R_RegisterFont("conchars");

	// a virtual screen about 720 lines tall, the console text's size on most setups
	const float scale = 1.f / (float)max(1, (int)((float)r_config.height / 720.f + 0.5f));
	const int vw = (int)((float)r_config.width * scale + 0.5f);
	const int vh = (int)((float)r_config.height * scale + 0.5f);

	// the map fits a square 40% of the screen's height, its own shape kept
	const int box = max(64, vh * 2 / 5);
	int w = box, h = box;
	if (mat_preview.pic && mat_preview.width > 0 && mat_preview.height > 0)
	{
		if (mat_preview.width >= mat_preview.height)
			h = max(8, box * mat_preview.height / mat_preview.width);
		else
			w = max(8, box * mat_preview.width / mat_preview.height);
	}

	char size_line[64];
	if (mat_preview.pic)
		Q_snprintf(size_line, sizeof(size_line), "%s  %dx%d", mat_preview.label,
			mat_preview.width, mat_preview.height);
	else
		Q_strlcpy(size_line, mat_preview.label, sizeof(size_line));

	// wide enough for the longest caption line, up to half the screen
	const int pad = 4, margin = 8, line_h = 10;
	size_t longest = max(strlen(size_line), max(strlen(mat_preview.material), strlen(mat_preview.file)));
	int panel_w = max(w, (int)longest * CHAR_WIDTH) + 2 * pad;
	panel_w = min(panel_w, max(w + 2 * pad, vw / 2));
	const int max_chars = (panel_w - 2 * pad) / CHAR_WIDTH;
	const int panel_h = pad + h + pad + 3 * line_h + pad;
	const int px = vw - margin - panel_w, py = margin;

	vkpt_draw_push_state(scale);

	R_DrawFill32_RTX(px, py, panel_w, panel_h, MakeColor(0, 0, 0, 220));

	const int ix = px + (panel_w - w) / 2, iy = py + pad;
	if (mat_preview.pic)
		vkpt_draw_stretch_pic_opaque(ix, iy, w, h, mat_preview.pic);
	else
		R_DrawFill32_RTX(ix, iy, w, h, MakeColor(64, 0, 64, 255));

	if (font)
	{
		int ty = iy + h + pad + 1;
		mat_preview_line(px + pad, ty, max_chars, UI_ALTCOLOR, size_line, font);
		mat_preview_line(px + pad, ty + line_h, max_chars, 0, mat_preview.material, font);
		mat_preview_line(px + pad, ty + 2 * line_h, max_chars, 0, mat_preview.file, font);
	}

	vkpt_draw_pop_state();
}

// "stage2", or "stage" "2", at argument (*argi): the stage number, with (*argi)
// moved past it - else -1
static int parse_stage_arg(int* argi)
{
	if (*argi >= Cmd_Argc())
		return -1;
	const char* s = Cmd_Argv(*argi);
	if (Q_strncasecmp(s, "stage", 5))
		return -1;

	const char* num = s + 5;
	int used = 1;
	if (!*num && *argi + 1 < Cmd_Argc())
	{
		num = Cmd_Argv(*argi + 1);
		used = 2;
	}
	if (!Q_isdigit(num[0]) || num[1])
		return -1;

	*argi += used;
	return num[0] - '0';
}

/* 'mat stage<N> <setting> <value>' (q3stages.h STAGE SETTINGS): one stage of the
   crosshair's Quake III shader - its image, or a surface of its own where it
   shows. Kept as the console's until 'mat save' writes it into the material's
   .mat entry as stage<N>_<setting>. No value: what the stage has. */
static void material_command_stage(pbr_material_t* mat, int stage, const char* setting, int field, const char* value)
{
	const q3shader_t* q3 = q3_shader_of(mat);
	q3stagesettings_t s;
	char shown[MAX_IMAGE_PATH];

	if (!q3)
	{
		Com_Printf("%s is not a Quake III shader: it has no stages\n", mat->name);
		return;
	}
	if (stage >= q3->num_stages)
	{
		Com_Printf("%s has %d stages, stage0 to stage%d ('mat print' lists them)\n", mat->name,
			q3->num_stages, q3->num_stages - 1);
		return;
	}

	if (!setting || field < 0)
	{
		if (setting)
			Com_Printf("'%s' is not a stage setting.\n", setting);
		vkpt_q3_stage_settings(mat->name, stage, &s);
		Com_Printf("%s stage%d:%s\n", mat->name, stage, s.set ? "" : " nothing of its own");
		for (int f = 0; f < Q3SS_COUNT; f++)
		{
			if (!(s.set & (1u << f)))
				continue;
			vkpt_q3_stage_format_value(&s, f, shown, sizeof(shown));
			Com_Printf("    %s %s\n", vkpt_q3_stage_field_name(f), shown);
		}
		Com_Printf("usage: mat stage%d <setting> <value|none>, the setting one of: map (its image; "
			"'map off' leaves the stage out), roughness_override, metalness_factor, specular_factor, "
			"bump_scale, texture_roughness, texture_metallic, texture_normals, emissive_factor (its own "
			"glow, added to the material's)\n", stage);
		return;
	}

	if (!value)
	{
		vkpt_q3_stage_settings(mat->name, stage, &s);
		vkpt_q3_stage_format_value(&s, field, shown, sizeof(shown));
		Com_Printf("%s stage%d_%s %s\n", mat->name, stage, vkpt_q3_stage_field_name(field), shown);
		return;
	}

	char err[256];
	if (!vkpt_q3_stage_setting_add(Q3SS_SCOPE_CONSOLE, mat->name, stage, field, value, err, sizeof(err)))
	{
		Com_Printf("stage%d_%s %s: %s\n", stage, vkpt_q3_stage_field_name(field), value, err);
		return;
	}

	vkpt_q3_stage_settings(mat->name, stage, &s);
	vkpt_q3_stage_format_value(&s, field, shown, sizeof(shown));
	Com_Printf("%s stage%d_%s %s ('mat save' writes it into %s)\n", mat->name, stage,
		vkpt_q3_stage_field_name(field), shown,
		mat->source_matfile[0] ? mat->source_matfile : "nothing: no .mat entry - 'mat save <file>'");

	if (q3->stages[stage].lightmap && field != Q3SS_MAP)
		Com_Printf("  stage%d is the $lightmap - the light, not a surface: this does nothing\n", stage);

	if (!mat->q3_program)
	{
		if (field == Q3SS_MAP)
			Com_Printf("  %s draws still, its image taken when it loads: 'mat save', then 'mat reload'\n", mat->name);
		else
			Com_Printf("  %s draws still, from its own maps (no stage program): its stages have no surfaces "
				"of their own - set the material's (roughness_override, ...)\n", mat->name);
		return;
	}

	// a stage's own map typed in: the surface is no longer "basic diffuse"
	// (where the stage shows, what it does not state comes from the material)
	if ((field == Q3SS_TEXTURE_ROUGHNESS || field == Q3SS_TEXTURE_METALLIC || field == Q3SS_TEXTURE_NORMALS)
		&& (s.set & (1u << field)))
		material_revive_specular(mat, field == Q3SS_TEXTURE_METALLIC);

	// The program draws from what it was built with: rebuilt, as for 'mat
	// texture_emissive' - and for a new image the map too, which is what its
	// glow lights from.
	material_rebuild_program(mat, q3);
	if (field == Q3SS_MAP && vkpt_refdef.fd)
	{
		vkpt_vertex_buffer_invalidate_static_model_vbos(MAT_IndexOf(mat));
		CL_PrepRefresh();
	}
}

/*
=================
THE VIEW WEAPON'S MATERIALS ('mat view_weapon')

The crosshair cannot reach the gun in your hands: 'mat print' reads the
material under the middle of the screen, and the view weapon is off to one
side. Every frame notes the materials of what is drawn as the view weapon
(RF_WEAPONMODEL: the gun, a Quake III gun's barrel and flash, Quake II's flash
model), and keeps them while the same gun is up - so a flash that shows for a
frame or two can still be picked after the shot. A new gun starts the list
again. 'mat view_weapon [N] <command>' then runs any 'mat' command on number
N (the gun's own if left out: view_weapon_default) instead of the crosshair's. Matt,
2026-11-18: "mat view_weapon print", "mat view_weapon roughness_override 1".
=================
*/
#define MAX_VIEW_WEAPON_MATERIALS 16

static struct {
	char material[MAT_NAME_MAX];   // by name: a reload makes the materials anew
	char model[MAX_QPATH];      // what it is on
	int tris;                   // its biggest mesh's triangles (view_weapon_default)
} view_weapon_materials[MAX_VIEW_WEAPON_MATERIALS];
static int num_view_weapon_materials;
static qhandle_t view_weapon_gun;   // the frame's first view weapon model

// while 'mat view_weapon' runs a command: its material, not the crosshair's
static pbr_material_t* mat_command_target;

static const pbr_material_t* view_weapon_mesh_material(const entity_t* e, const model_t* model,
	const maliasmesh_t* mesh)
{
	// as the renderer picks it (main.c get_mesh_material)
	if (e->skin)
		return MAT_ForSkin(IMG_ForHandle(e->skin));

	int wanted = e->skinnum + model->skin_base;
	if (e->skinnum >= 0 && wanted < (int)q_countof(mesh->materials) && mesh->materials[wanted])
		return MAT_Remapped(e, mesh->materials[wanted]);
	return MAT_Remapped(e, mesh->materials[0]);
}

void MAT_NoteViewWeapon(const refdef_t* fd)
{
	bool first = true;

	for (int i = 0; i < fd->num_entities; i++)
	{
		const entity_t* e = fd->entities + i;
		if (!(e->flags & RF_WEAPONMODEL) || !e->model || (e->model & 0x80000000))
			continue;

		const model_t* model = MOD_ForHandle(e->model);
		if (!model || !model->meshes)
			continue;

		if (first)
		{
			first = false;
			if (e->model != view_weapon_gun)
			{
				view_weapon_gun = e->model;
				num_view_weapon_materials = 0;
			}
		}

		for (int m = 0; m < model->nummeshes; m++)
		{
			const pbr_material_t* mat = view_weapon_mesh_material(e, model, model->meshes + m);
			if (!mat || !mat->name[0])
				continue;

			int k;
			for (k = 0; k < num_view_weapon_materials; k++)
				if (!strcmp(view_weapon_materials[k].material, mat->name))
					break;
			if (k < num_view_weapon_materials)
			{
				view_weapon_materials[k].tris = max(view_weapon_materials[k].tris, model->meshes[m].numtris);
				continue;
			}
			if (k == MAX_VIEW_WEAPON_MATERIALS)
				continue;

			Q_strlcpy(view_weapon_materials[k].material, mat->name, sizeof(view_weapon_materials[k].material));
			Q_strlcpy(view_weapon_materials[k].model, model->name, sizeof(view_weapon_materials[k].model));
			view_weapon_materials[k].tris = model->meshes[m].numtris;
			num_view_weapon_materials++;
		}
	}
}

/* The gun last seen in hand is made of it. Photo mode leaves the gun out of the
   scene (client.h NO GUN IN PHOTO MODE), so 'mat author' can't find it in the
   frame there: this list, kept from the frames before, says whose it is. */
bool MAT_IsViewWeaponMaterial(const pbr_material_t* mat)
{
	if (!mat || !mat->name[0])
		return false;
	for (int k = 0; k < num_view_weapon_materials; k++)
		if (!strcmp(view_weapon_materials[k].material, mat->name))
			return true;
	return false;
}

/* THE GUN'S OWN, WHEN N IS LEFT OUT. Doom 3 draws your hands and arms as meshes
   of every view gun, and often first: the shotgun's mesh 0 is the hand, 1 the
   arm, 2 a shell, 3 the gun - so 'mat view_weapon author' painted the hand
   (Matt, 2026-12-07: "I only get the player's skin and not the weapon"). The
   rocket launcher starts with four shells. So: the biggest piece that is not
   your own body; the body only when there is nothing else (the fists). */
static bool view_weapon_is_body(const char* name)
{
	return Q_stristr(name, "/hands/") || Q_stristr(name, "characters/player/") ||
		Q_stristr(name, "berserk/fist");
}

static int view_weapon_default(void)
{
	int best = -1, best_body = -1;
	for (int k = 0; k < num_view_weapon_materials; k++)
	{
		int* pick = view_weapon_is_body(view_weapon_materials[k].material) ? &best_body : &best;
		if (*pick < 0 || view_weapon_materials[k].tris > view_weapon_materials[*pick].tris)
			*pick = k;
	}
	return best >= 0 ? best : max(best_body, 0);
}

static bool view_weapon_is_number(const char* n)
{
	if (!n[0])
		return false;
	for (const char* c = n; *c; c++)
		if (!Q_isdigit(*c))
			return false;
	return true;
}

static void material_command_view_weapon(void)
{
	int argi = 2, index = -1, skip = -1;

	if (mat_command_target)
	{
		Com_Printf("'mat view_weapon' is already picking the material\n");
		return;
	}

	// a number first: which of them
	if (argi < Cmd_Argc() && view_weapon_is_number(Cmd_Argv(argi)))
	{
		index = atoi(Cmd_Argv(argi));
		argi++;
	}
	// ... or straight after the words that take no value: 'mat view_weapon
	// print 1' is 'mat view_weapon 1 print', not a material named "1"
	else if (argi + 1 < Cmd_Argc() && view_weapon_is_number(Cmd_Argv(argi + 1)) &&
		(!strcmp(Cmd_Argv(argi), "print") || !strcmp(Cmd_Argv(argi), "view") || !strcmp(Cmd_Argv(argi), "which")))
	{
		index = atoi(Cmd_Argv(argi + 1));
		skip = argi + 1;
	}

	if (!num_view_weapon_materials)
	{
		Com_Printf("No view weapon drawn yet: one has to be up and on screen (cl_gun 1, hand 0 or 1)\n");
		return;
	}

	if (argi >= Cmd_Argc() || !strcmp(Cmd_Argv(argi), "list"))
	{
		const int def = view_weapon_default();
		Com_Printf("The view weapon's materials - 'mat view_weapon [N] <command>', N %d if left out:\n", def);
		for (int i = 0; i < num_view_weapon_materials; i++)
			Com_Printf("  %d: %s  (%s)%s\n", i, view_weapon_materials[i].material, view_weapon_materials[i].model,
				i == def ? "  <- the gun's own" : "");
		Com_Printf("e.g. 'mat view_weapon print', 'mat view_weapon 1 roughness_override 0.3', 'mat save'\n");
		return;
	}

	if (index < 0)
		index = view_weapon_default();
	if (index >= num_view_weapon_materials)
	{
		Com_Printf("The view weapon has no material %d: 'mat view_weapon' lists them\n", index);
		return;
	}

	const char* name = view_weapon_materials[index].material;
	pbr_material_t* mat = find_material(name, Com_HashString(name, RMATERIALS_HASH), r_materials, MAX_PBR_MATERIALS);
	if (!mat)
	{
		Com_Printf("'%s' is not loaded now\n", name);
		return;
	}

	const char* sub = Cmd_Argv(argi);
	if (!strcmp(sub, "create_instance"))
	{
		Com_Printf("Instances are keyed on the level's own surfaces: a weapon's material has none\n");
		return;
	}
	if (!strcmp(sub, "split_face_emissive"))
	{
		Com_Printf("split_face_emissive splits the face at the crosshair: aim at it and type it alone\n");
		return;
	}
	if (!strcmp(sub, "view_weapon"))
		return;

	// the rest of the line, as a 'mat' command of its own
	char line[MAX_STRING_CHARS];
	if (skip < 0)
		Q_concat(line, sizeof(line), "mat ", Cmd_RawArgsFrom(argi));
	else
	{
		Q_strlcpy(line, "mat", sizeof(line));
		for (int a = argi; a < Cmd_Argc(); a++)
			if (a != skip)
				Q_strlcat(line, va(" \"%s\"", Cmd_Argv(a)), sizeof(line));
	}
	Cmd_TokenizeString(line, false);

	mat_command_target = mat;
	material_command();
	mat_command_target = NULL;
}

/*
=================
THE DECAL OVER THE CROSSHAIR ('mat decal')

The crosshair cannot pick a Doom 3 multiply decal - blood, a stain, dirt: the
camera ray goes through it to the floor (primary_rays.rgen
skip_multiply_decals), and 'mat print' names the floor. That ray notes the
one it went through - the nearest that shows at the crosshair, else the
nearest (readback.decal_*, main.c process_render_feedback) - and
'mat decal <command>' runs any 'mat' command on it: print, view, its
attributes, author, save, create_instance (its own faces). A surface stated
on it shows on the floor where it covers it (MAT_DecalHasSurface,
pt_d3_decal_surface). Matt, 2026-12-01: "mat decal print", "mat decal author",
"like it was a different texture that I could do everything with it I could a
regular texture".
=================
*/
mat_decal_pick_t mat_decal_pick = { -1, 0, 1e30f };

// while 'mat decal' runs a command: its pick stands in for the crosshair's
static bool mat_command_decal;

static void material_command_decal(void)
{
	if (mat_command_target)
	{
		Com_Printf("'mat decal' is already picking the material\n");
		return;
	}

	pbr_material_t* mat = mat_decal_pick.material_index >= 0 ? MAT_ForIndex(mat_decal_pick.material_index) : NULL;
	// with pt_d3_decal_multiply 0 the camera ray stops on it: the crosshair's own
	if (!mat && vkpt_refdef.fd)
	{
		pbr_material_t* own = MAT_ForIndex(vkpt_refdef.fd->feedback.view_material_index);
		if (own && own->multiply_decal)
			mat = own;
	}
	if (!mat || !mat->multiply_decal)
	{
		Com_Printf("No Doom 3 multiply decal (blood, a stain, dirt) over the surface at the crosshair\n");
		return;
	}

	if (Cmd_Argc() < 3)
	{
		Com_Printf("The decal at the crosshair: %s\n", mat->name);
		Com_Printf("'mat decal <command>' runs any 'mat' command on it: 'mat decal print', "
		           "'mat decal roughness_override 0.2', 'mat decal author', 'mat save'\n");
		return;
	}
	const char* sub = Cmd_Argv(2);
	if (!strcmp(sub, "decal") || !strcmp(sub, "view_weapon"))
		return;

	// the rest of the line, as a 'mat' command of its own
	char line[MAX_STRING_CHARS];
	Q_concat(line, sizeof(line), "mat ", Cmd_RawArgsFrom(2));
	Cmd_TokenizeString(line, false);

	/* The decal's surface stands in for the crosshair's while the command runs:
	   'print' names its group of faces, 'create_instance' splits those off. */
	ref_feedback_t saved = { 0 };
	if (vkpt_refdef.fd)
	{
		ref_feedback_t* fb = &vkpt_refdef.fd->feedback;
		saved = *fb;
		fb->view_prim_instance_hash = mat_decal_pick.prim_instance_hash;
		fb->view_on_model = false;
		fb->view_brush_model = 0;
		fb->view_distance = mat_decal_pick.distance;
	}

	mat_command_target = mat;
	mat_command_decal = true;
	material_command();
	mat_command_decal = false;
	mat_command_target = NULL;

	if (vkpt_refdef.fd)
	{
		ref_feedback_t* fb = &vkpt_refdef.fd->feedback;
		fb->view_prim_instance_hash = saved.view_prim_instance_hash;
		fb->view_on_model = saved.view_on_model;
		fb->view_brush_model = saved.view_brush_model;
		fb->view_distance = saved.view_distance;
	}
}

/* 'mat named <material> <command>' (Matt, 2026-12-05, a Z-Sec's machine-gun
   flash: "I want to override this muzzle flash texture so it's emissive. I can't
   select it in the material editor. Is there anyway I can do this?"). Any 'mat'
   command on a loaded material by its name, as 'mat decal' runs one on the decal:
   what the crosshair can't hold - a flash drawn for an eighth of a second (Doom 3
   draws machinegun_mflash "if ( time + parm4 ) * 8 < 1.0", an effect quad named
   after its picture, doom3/textures/particles/pistol_mflash_strip), a see-through
   glow the pick passes through while it is dark. A name that is no material lists
   the loaded ones it is part of. The crosshair's own commands (author,
   create_instance, split_face_emissive) stay the crosshair's. */
static void material_command_named(void)
{
	if (mat_command_target)
	{
		Com_Printf("'mat named' can't be used inside 'mat decal' or 'mat view_weapon'\n");
		return;
	}
	if (Cmd_Argc() < 3)
	{
		Com_Printf("usage: mat named <material> <command> - any 'mat' command on a loaded material by its\n"
		           "name ('mat named doom3/textures/particles/pistol_mflash_strip is_light 1', then 'mat save').\n"
		           "Part of a name lists the loaded materials it is in ('mat named mflash').\n");
		return;
	}

	char name[MAT_NAME_MAX];
	truncate_extension(Cmd_Argv(2), name, sizeof(name));
	Q_strlwr(name);
	pbr_material_t* mat = find_material(name, Com_HashString(name, RMATERIALS_HASH), r_materials, MAX_PBR_MATERIALS);
	if (!mat)
	{
		int found = 0;
		for (uint32_t i = 0; i < MAX_PBR_MATERIALS; i++)
		{
			const pbr_material_t* m = r_materials + i;
			if (!m->registration_sequence || !m->name[0] || !strstr(m->name, name))
				continue;
			if (found++ < 40)
				Com_Printf("    %s\n", m->name);
		}
		if (found > 40)
			Com_Printf("    ... and %d more\n", found - 40);
		if (found)
			Com_Printf("%d loaded material%s with '%s' in the name: 'mat named <one of them> <command>'\n",
			           found, found == 1 ? "" : "s", name);
		else
			Com_Printf("No loaded material has '%s' in its name (is the thing on screen yet?)\n", name);
		return;
	}

	if (Cmd_Argc() < 4)
	{
		MAT_Print(mat);
		Com_Printf("'mat named %s <command>' runs any 'mat' command on it: 'print', 'is_light 1', "
		           "'emissive_factor 2', then 'mat save'\n", mat->name);
		return;
	}
	const char* sub = Cmd_Argv(3);
	if (!strcmp(sub, "named") || !strcmp(sub, "decal") || !strcmp(sub, "view_weapon"))
		return;
	if (!strcmp(sub, "author") || !strcmp(sub, "create_instance") || !strcmp(sub, "split_face_emissive"))
	{
		Com_Printf("'mat %s' works on what is at the crosshair, not a named material\n", sub);
		return;
	}

	// the rest of the line, as a 'mat' command of its own
	char line[MAX_STRING_CHARS];
	Q_concat(line, sizeof(line), "mat ", Cmd_RawArgsFrom(3));
	Cmd_TokenizeString(line, false);

	mat_command_target = mat;
	material_command();
	mat_command_target = NULL;
}

static void material_command_help(void)
{
	Com_Printf("mat command - interface to the material system\n");
	Com_Printf("usage: mat <command> <arguments...>\n");
	Com_Printf("available commands:\n");
	Com_Printf("    help: print this message\n");
	Com_Printf("    print [name] [map]: print the material at the crosshair, or the named one,\n");
	Com_Printf("        and show its albedo in the top-right corner - or the map named:\n");
	Com_Printf("        normals, emissive, mask, roughness, metallic, height ('mat print normals')\n");
	Com_Printf("    view [stage<N>] [map]: only show it - or what stage N of a Quake III shader draws,\n");
	Com_Printf("        or its own roughness, metallic or normals map ('mat view stage2 roughness')\n");
	Com_Printf("    stage<N> <setting> <value>: one stage of a Quake III shader - map (its image), or a\n");
	Com_Printf("        surface of its own where it shows: roughness_override, metalness_factor,\n");
	Com_Printf("        specular_factor, bump_scale, texture_roughness, texture_metallic, texture_normals\n");
	Com_Printf("        ('none' takes one away; 'map off' leaves the stage out of the drawing).\n");
	Com_Printf("        In a .mat file: stage2_roughness_override 0.8, stage1_map off\n");
	Com_Printf("    author [roughness|metallic|normals|emissive|height]: paint the crosshair's\n");
	Com_Printf("        material's maps with a brush, in photo mode (pauses the game). Hold the right\n");
	Com_Printf("        mouse button to look, WASD/QE to fly, left button paints. 'mat author save'\n");
	Com_Printf("        writes the painted maps; 'mat author off' (or Escape) leaves.\n");
	Com_Printf("        'mat author stage <N|mat>' paints a Quake III stage's own maps;\n");
	Com_Printf("        'mat author free|line|rect [corner radius]' picks the stroke: a rectangle is\n");
	Com_Printf("        dragged from corner to corner, its corners rounded (texels)\n");
	Com_Printf("        The panel's 'upscale' sets rough_scale / metal_scale / emissive_scale: that map\n");
	Com_Printf("        drawn 1-4x its size, nearest-neighbour, so its texels stay crisp up close\n");
	Com_Printf("    which: tell where the current material is defined\n");
	Com_Printf("    view_weapon [N] <command>: any of these for the gun in your hands instead of\n");
	Com_Printf("        the crosshair's material ('mat view_weapon print', 'mat view_weapon\n");
	Com_Printf("        roughness_override 1'); alone, it lists the gun's materials and their N.\n");
	Com_Printf("        No N: the gun's own (its biggest piece that isn't your hand or arm)\n");
	Com_Printf("    decal <command>: any of these for the Doom 3 decal (blood, a stain) over the surface\n");
	Com_Printf("        at the crosshair ('mat decal print', 'mat decal author'); a roughness, shine or\n");
	Com_Printf("        map set on it shows on the floor where it covers it (pt_d3_decal_surface)\n");
	Com_Printf("    named <material> <command>: any of these for a loaded material by its name - what the\n");
	Com_Printf("        crosshair can't hold, a muzzle flash ('mat named doom3/textures/particles/\n");
	Com_Printf("        pistol_mflash_strip is_light 1'); part of a name lists them ('mat named mflash')\n");
	Com_Printf("    create_instance: give the surface (a door's too) or placed model (a torch) at the crosshair its\n");
	Com_Printf("        own material, so it can be tuned without affecting other uses of the same texture.\n");
	Com_Printf("        Writes an empty section to materials/<map>.mat and reloads.\n");
	Com_Printf("    split_face_emissive [emissive texture]: give the flat face of a Doom 3 model at the\n");
	Com_Printf("        crosshair (a desk lamp's underside) a material of its own, on every copy of the\n");
	Com_Printf("        model - even where its texels are shared with another face. 'mat author' on it\n");
	Com_Printf("        then paints its own maps (4 = emissive), or the texture named is its glow. Again on\n");
	Com_Printf("        another face adds it; on a face already split, puts it back (split_faces)\n");
	Com_Printf("    reload: re-read all .mat files, and any texture saved since it was loaded, from disk and rebuild\n");
	Com_Printf("    save: write what 'mat <attribute> <value>' changed back into the .mat entries\n");
	Com_Printf("        those materials came from - only those lines (the old file is kept as .bak)\n");
	Com_Printf("    save <filename> <options>: save the active materials to a new file\n");
	Com_Printf("        option 'all': save all materials (otherwise only the undefined ones)\n");
	Com_Printf("        option 'force': overwrite the output file if it exists\n");
	Com_Printf("    <attribute> <value>: set an attribute of the current material\n");
	Com_Printf("        use 'mat print' to list the available attributes\n");
}

/* 'mat tint r,g,b' on a Doom 3 surface or model: its glow recoloured now
   (d3_glow_recolour). The material is made again from its Doom 3 material
   with the glow picture it started from, and the new picture is put on the
   GPU. No map reload, which would let go of the models only Doom 3's game
   registers (the hell skull among them; is_light below). A glow that lights
   things has its light made again: a model's light polys now, the world's
   with the map. False when there is no Doom 3 glow of its own to recolour. */
static bool d3_glow_retint(pbr_material_t* mat, unsigned int* reload_flags)
{
	const d3material_t* d3 = d3_material_for(mat->name, mat->image_type);
	if (!d3 || !d3->glow[0] || MAT_SPECIFIED(mat, MAT_TEXTURE_EMISSIVE))
		return false;
	const image_t* before = mat->image_emissive;
	mat->image_emissive = NULL;
	mat->filename_emissive[0] = 0;
	apply_d3_material(mat, d3, mat->image_type, mat->image_flags & ~IF_SRC_MASK);
	if (!mat->image_emissive)
		return false;
	if (mat->image_emissive != before)
		IMG_PixelsEdited(mat->image_emissive);
	if (mat->flags & MATERIAL_FLAG_LIGHT)
	{
		vkpt_models_relight(mat);
		if (vkpt_world_uses_material(mat))
			*reload_flags |= RELOAD_MAP;
	}
	return true;
}

static void material_command(void)
{
	if (Cmd_Argc() < 2)
	{
		material_command_help();
		return;
	}

	const char* key = Cmd_Argv(1);

	if (strcmp(key, "help") == 0)
	{
		material_command_help();
		return;
	}

	if (strcmp(key, "view_weapon") == 0)
	{
		material_command_view_weapon();
		return;
	}

	if (strcmp(key, "decal") == 0)
	{
		material_command_decal();
		return;
	}

	if (strcmp(key, "named") == 0)
	{
		material_command_named();
		return;
	}

	// 'mat author': paint the crosshair's material's maps (mat_author.c). Its own
	// words ('save', 'off') need no material; 'mat view_weapon author' paints the gun.
	if (strcmp(key, "author") == 0)
	{
		pbr_material_t* target = mat_command_target;
		if (!target && vkpt_refdef.fd)
			target = MAT_ForIndex(vkpt_refdef.fd->feedback.view_material_index);
		MAT_AuthorCommand(target);
		return;
	}

	if (strcmp(key, "save") == 0)
	{
		// no file name: into the files the changed materials came from
		if (Cmd_Argc() < 3)
		{
			save_to_source_files();
			return;
		}

		const char* file_name = Cmd_Argv(2);

		bool save_all = false;
		bool force = false;
		for (int i = 3; i < Cmd_Argc(); i++)
		{
			if (strcmp(Cmd_Argv(i), "all") == 0)
				save_all = true;
			else if (strcmp(Cmd_Argv(i), "force") == 0)
				force = true;
			else {
				Com_Printf("unrecognized argument: %s\n", Cmd_Argv(i));
				return;
			}
		}

		save_materials(file_name, save_all, force);
		return;
	}

	// handled before the crosshair lookup: a reload does not need a material
	// under the crosshair, and after it the old index would be stale anyway
	if (strcmp(key, "reload") == 0)
	{
		material_command_reload();
		return;
	}

	// 'print <name>' addresses a live material directly. The crosshair cannot
	// reach a skin that is not on screen - a monster variant this map does not
	// spawn, say - and that is exactly when one needs checking, because a
	// tuning-only .mat entry is invisible in 'mat save' by design.
	/* Which of the material's maps 'mat print' shows on screen: the albedo, or
	   one named after it - 'mat print normals' (the crosshair's material) or
	   'mat print <name> normals'. */
	int preview_map = PREVIEW_ALBEDO;
	/* ... or one stage of a Quake III program: 'mat print stage2', 'mat view
	   stage 2 roughness' - what it draws, or its own maps (STAGE SETTINGS).
	   'mat view' only shows, with nothing printed (Matt, 2026-11-16). */
	const bool view = strcmp(key, "view") == 0;
	int preview_stage = -1;
	if ((view || strcmp(key, "print") == 0) && Cmd_Argc() >= 3)
	{
		int argi = 2;
		preview_stage = parse_stage_arg(&argi);
		if (preview_stage < 0)
			argi = 2;
		if (argi < Cmd_Argc() && (preview_stage >= 0 || view))
		{
			preview_map = mat_preview_word(Cmd_Argv(argi));
			if (preview_map < 0)
			{
				Com_Printf("'%s' is not a map: albedo, normals, roughness or metallic%s\n", Cmd_Argv(argi),
					preview_stage >= 0 ? "" : ", emissive, mask or height");
				preview_map = PREVIEW_ALBEDO;
			}
		}
	}

	if (view || preview_stage >= 0)
	{
		// the crosshair's material, below
	}
	else if (strcmp(key, "print") == 0 && Cmd_Argc() >= 3 && mat_preview_word(Cmd_Argv(2)) >= 0)
	{
		preview_map = mat_preview_word(Cmd_Argv(2));
	}
	else if (strcmp(key, "print") == 0 && Cmd_Argc() >= 3)
	{
		char name_no_ext[MAT_NAME_MAX];
		truncate_extension(Cmd_Argv(2), name_no_ext, sizeof(name_no_ext));
		Q_strlwr(name_no_ext);

		pbr_material_t* named = find_material(name_no_ext,
			Com_HashString(name_no_ext, RMATERIALS_HASH), r_materials, MAX_PBR_MATERIALS);

		if (Cmd_Argc() >= 4)
		{
			preview_map = mat_preview_word(Cmd_Argv(3));
			if (preview_map < 0)
			{
				Com_Printf("'%s' is not a map: albedo, normals, emissive, mask, roughness, metallic or height\n", Cmd_Argv(3));
				preview_map = PREVIEW_ALBEDO;
			}
		}

		if (named)
		{
			MAT_Print(named);
			mat_preview_set(named, preview_map);
		}
		else
			Com_Printf("No material named '%s' is loaded\n", name_no_ext);
		return;
	}

	pbr_material_t* mat = mat_command_target;

	// a Doom 3 effect - the pipe's fire - in front of the crosshair's surface
	// (EFFECT MATERIALS, transparency.c)
	if (!mat)
		mat = MAT_PickEffectQuad();

	if (!mat && vkpt_refdef.fd)
		mat = MAT_ForIndex(vkpt_refdef.fd->feedback.view_material_index);

	if (!mat)
		return;

	if (view)
	{
		if (preview_stage >= 0)
			mat_preview_set_stage(mat, preview_stage, preview_map);
		else
			mat_preview_set(mat, preview_map);
		Com_Printf("%s: %s\n", mat_preview.label, mat_preview.file);
		return;
	}

	if (strcmp(key, "print") == 0)
	{
		MAT_Print(mat);
		if (preview_stage >= 0)
			mat_preview_set_stage(mat, preview_stage, preview_map);
		else
			mat_preview_set(mat, preview_map);

		/* The surface's own identity, so two uses of one texture can be told
		   apart BEFORE committing to splitting them - aim at each in turn and
		   compare. Nothing to report off the static world, where there is no
		   geometry hash. */
		if ((!mat_command_target || mat_command_decal) && vkpt_refdef.fd && vkpt_refdef.fd->feedback.view_prim_instance_hash)
		{
			uint32_t instance_hash = vkpt_refdef.fd->feedback.view_prim_instance_hash;
			char instance_name[MAT_NAME_MAX];
			MAT_InstanceName(mat->name, instance_hash, instance_name, sizeof(instance_name));

			const ref_feedback_t* fb = &vkpt_refdef.fd->feedback;
			const char* what = fb->view_on_model ? "model" : "surface";
			if (instance_separator(mat->name)
				&& (uint32_t)strtoul(instance_separator(mat->name) + 1, NULL, 16) != instance_hash
				&& find_instance_base(mat->name))
			{
				// keyed on the old name (bsp_mesh.c ONE FIXTURE, ONE NAME): shared
				MAT_InstanceName(find_instance_base(mat->name)->name, instance_hash, instance_name, sizeof(instance_name));
				Com_Printf("    %s: wears an instance under its OLD name, shared with its copies - "
				           "'mat create_instance' gives it its own, %s, starting from these values\n", what, instance_name);
			}
			else if (instance_separator(mat->name))
				Com_Printf("    %s: this IS an instance\n", what);
			else
				Com_Printf("    %s: %s ('mat %screate_instance' to split it off)\n", what, instance_name,
				           mat_command_decal ? "decal " : "");
			if (fb->view_on_model)
				Com_Printf("    (the model at %.0f %.0f %.0f - its instance stays at that spot)\n",
				           fb->view_model_origin[0], fb->view_model_origin[1], fb->view_model_origin[2]);
			else if (fb->view_brush_model > 0)
				Com_Printf("    (on brush entity *%d - its instance moves with it)\n", fb->view_brush_model);
		}

		// a face of a Doom 3 model file, which can have a material of its own
		// (SPLIT FACES)
		if (!mat_command_target)
		{
			const model_t* pm;
			const char* why;
			const maliasmesh_t* pmesh = picked_d3_mesh(&pm, &why);
			if (pmesh && pmesh->materials[0] && pmesh->materials[0]->split_faces)
				Com_Printf("    face: split off its model's material ('mat split_face_emissive' here puts it back)\n");
			else if (pmesh)
				Com_Printf("    face: 'mat split_face_emissive' gives the flat face here a material of its own\n");
		}

		// a decal over the crosshair's surface, which the crosshair passed through
		if (mat_command_decal)
			Com_Printf("    a decal: a surface stated on it %s on what is under it where it covers it\n",
			           MAT_DecalHasSurface(mat) ? "IS drawn" : "would be drawn (none stated yet)");
		else if (!mat_command_target && mat_decal_pick.material_index >= 0)
		{
			const pbr_material_t* decal = MAT_ForIndex(mat_decal_pick.material_index);
			if (decal && decal != mat && decal->multiply_decal)
				Com_Printf("    under the decal %s ('mat decal print', 'mat decal author')\n", decal->name);
		}
		return;
	}
	
	if (strcmp(key, "create_instance") == 0)
	{
		material_create_instance(mat);
		return;
	}

	if (strcmp(key, "split_face_emissive") == 0)
	{
		if (mat_command_target)
			Com_Printf("split_face_emissive splits the face at the crosshair: aim at it and type it alone\n");
		else
			material_split_face_emissive(Cmd_Argc() > 2 ? Cmd_Argv(2) : NULL);
		return;
	}

	if (strcmp(key, "which") == 0)
	{
		Com_Printf("%s: ", mat->name);
		if (mat->source_matfile[0])
		{
			char where[MAX_OSPATH];
			material_source_location(mat->source_matfile, where, sizeof(where));
			Com_Printf("%s line %u\n", where, mat->source_line);
		}
		else
			Com_Printf("automatically generated\n");
		return;
	}

	// 'mat stage2 roughness_override 0.8', 'mat stage 2 ...', or the .mat
	// file's spelling, 'mat stage2_roughness_override 0.8'
	{
		int argi = 1, field = -1;
		const char* setting = NULL;
		int stage = vkpt_q3_stage_parse_key(key, &field);
		if (stage >= 0)
		{
			setting = key + 7;
			argi = 2;
		}
		else if ((stage = parse_stage_arg(&argi)) >= 0)
		{
			setting = argi < Cmd_Argc() ? Cmd_Argv(argi) : NULL;
			field = vkpt_q3_stage_field(setting);
			argi++;
		}
		if (stage >= 0)
		{
			material_command_stage(mat, stage, setting, field, argi < Cmd_Argc() ? Cmd_Argv(argi) : NULL);
			return;
		}
	}

	if (Cmd_Argc() < 3)
	{
		Com_Printf("expected value for attribute\n");
		return;
	}

	unsigned int reload_flags = 0;
	const struct MaterialAttribute* attr = find_attribute(key);
	const uint64_t specified_before = mat->specified_fields;
	if (set_material_attribute(mat, key, Cmd_Argv(2), NULL, 0, &reload_flags) == Q_ERR_SUCCESS && attr)
	{
		/* Photo mode starts over: it went on averaging the new look into the
		   hundreds of frames of the old one, so a red pool made kind WATER looked
		   like red water until the camera moved (Matt, 2026-12-22). */
		vkpt_reset_accumulation();

		// what 'mat save' writes back (save_to_source_files) - with whatever
		// else it set: "kind ALPHA_GLASS" is also alpha_glass 1
		mat->console_fields |= (1ull << attr->index) | (mat->specified_fields & ~specified_before);
		if (attr->index == MAT_KIND && !Q_stricmp(Cmd_Argv(2), "ALPHA_GLASS"))
			mat->console_fields |= 1ull << MAT_ALPHA_GLASS;

		/* A QUAKE III PROGRAM DRAWS FROM THE IMAGES IT WAS BUILT WITH. Typed
		   here, texture_emissive / texture_base changed the material's image
		   and left its program drawing the old stages: firegorre.tga named as
		   the glow of q3dm1's skull arch (textures/gothic_door/skullarch_b)
		   never glowed - nor after a map reload, which keeps the live material
		   (Matt, 2026-11-16). Rebuilt as 'mat reload' would, and the map
		   reloaded so a glow that is new gets its light polys. */
		if ((attr->index == MAT_TEXTURE_EMISSIVE || attr->index == MAT_TEXTURE_BASE) && mat->q3_program)
		{
			// an instance's from its base's shader (q3_shader_of), and the
			// instances' of it with it
			const q3shader_t* q3 = q3_shader_of(mat);
			if (q3)
			{
				material_rebuild_program(mat, q3);
				reload_flags |= RELOAD_MAP;
			}
		}

		/* A height map typed in (or made by 'mat author'): flagged as one, as a
		   loaded material's is (MAT_Find), and uploaded again so its
		   mips are the max-filtered chain pt_pom 1 walks, not an average. */
		if (attr->index == MAT_TEXTURE_HEIGHT && mat->image_height && !(mat->image_height->flags & IF_HEIGHT_MAP))
		{
			mat->image_height->flags |= IF_HEIGHT_MAP;
			IMG_PixelsEdited(mat->image_height);
		}

		// a Doom 3 glow's colour (d3_glow_recolour); an effect's is read every frame
		if (attr->index == MAT_TINT && !mat->effect && !d3_glow_retint(mat, &reload_flags))
			Com_Printf("%s: no Doom 3 glow of its own to recolour (tint recolours a Doom 3 glow or an effect)\n",
			           mat->name);

		/* A model's light polys are made as it loads (models.c
		   extract_model_lights), and the map reload below keeps the models:
		   'is_light 1' on a model's material never lit anything (Matt,
		   2026-11-28, a Doom 3 swinging lamp). Made again now. */
		if (attr->index == MAT_IS_LIGHT || attr->index == MAT_TEXTURE_EMISSIVE)
		{
			const int relit = vkpt_models_relight(mat);
			if (relit)
				Com_Printf("%d model%s using %s: light polys made again (%s)\n", relit, relit == 1 ? "" : "s",
					mat->name, (mat->flags & MATERIAL_FLAG_LIGHT) ? "a light" : "not a light");

			/* ...and on no wall, no map reload: its lights are the models', taken
			   every frame, and the world has nothing of it to pick up. The reload
			   let go of every model only Doom 3's game registers (client
			   doom3.c), this material with them, made again from its texture with
			   is_light 0 - "I tried to change it to 1 but my setting never takes"
			   (Matt, 2026-11-28 #104; the log said "loading d3/admin" right after
			   "light polys made again", 11-29). */
			if (attr->index == MAT_IS_LIGHT && relit && !vkpt_world_uses_material(mat))
				reload_flags &= ~RELOAD_MAP;

			/* ...nor on a screen swapped onto a model (a door's, the crane's):
			   its light polys are made every frame from the mesh it is swapped
			   onto (main.c d3_screen_model_lights), so no model's are made
			   again and the world has none of it. */
			if (attr->index == MAT_IS_LIGHT && mat->d3_remap && !vkpt_world_uses_material(mat))
				reload_flags &= ~RELOAD_MAP;

		}

		// a map typed in: the surface is no longer "basic diffuse"
		if ((attr->index == MAT_TEXTURE_ROUGHNESS && mat->image_roughness)
			|| (attr->index == MAT_TEXTURE_METALLIC && mat->image_metallic)
			|| (attr->index == MAT_TEXTURE_NORMALS && mat->image_normals))
			material_revive_specular(mat, attr->index == MAT_TEXTURE_METALLIC);

		/* ... and a Doom 3 surface's roughness is the map's. One with no
		   specular map was given roughness_override 1 at load (apply_d3_material:
		   Doom 3 drew it with no shine), a floor under any map, so a roughness
		   map typed in - or made by 'mat author' - showed nothing until the next
		   load, when the map in the entry keeps that 1 off. Taken off now, as
		   that load would. Not a value the entry or the console states. */
		if (attr->index == MAT_TEXTURE_ROUGHNESS && mat->image_roughness
			&& !MAT_SPECIFIED(mat, MAT_ROUGHNESS_OVERRIDE) && mat->roughness_override == 1.f
			&& d3_material_for(mat->name, mat->image_type))
		{
			mat->roughness_override = -1.f;
			Com_Printf("  roughness_override 1 -> none: Doom 3's \"no specular map\" roughness, "
			           "which would have hidden the map\n");
		}

		// split faces typed in (SPLIT FACES): the models they name made again
		if (attr->index == MAT_SPLIT_FACES)
		{
			// ...and the world, where it bakes the model (SPLIT FACES ON WHAT IS BAKED)
			if (vkpt_world_uses_material(mat))
				reload_flags |= RELOAD_MAP;
			const int made = vkpt_d3_models_resplit();
			Com_Printf("%d model%s made again with %s's faces ('mat save' keeps them)\n", made,
			           made == 1 ? "" : "s", mat->name);
		}
	}

	// an effect picture's settings are read every frame (EFFECT MATERIALS): no
	// map reload, no light polys of models made again
	if (mat->effect)
		reload_flags = 0;

	if ((reload_flags & RELOAD_EMISSIVE) != 0)
	{
		if(mat->image_emissive && strstr(mat->image_emissive->name, "*E"))
		{
			// Prevent previous image being reused to allow emissive_threshold changes
			mat->image_emissive->name[0] = 0;
			mat->image_emissive = NULL;
		}
		if(mat->synth_emissive && !mat->image_emissive)
		{
			// Regenerate emissive image
			MAT_SynthesizeEmissive(mat);

			// In some cases, MAT_SynthesizeEmissive might not create an emissive image - test for that
			if (mat->image_emissive)
			{
				// Make sure it's loaded by CL_PrepRefresh()
				IMG_Load(mat->image_emissive, mat->image_emissive->pix_data);
			}

			reload_flags |= RELOAD_MAP;
		}
	}

	if ((reload_flags & RELOAD_MAP) != 0)
	{
		// Trigger a re-upload and rebuild of the models that use this material.
		// Reason to rebuild: some material changes result in meshes being classified as
		// transparent or masked, which affects the static model BLAS.
		vkpt_vertex_buffer_invalidate_static_model_vbos(MAT_IndexOf(mat));

		// Reload the map and necessary models.
		CL_PrepRefresh();
	}
}

/* 'mat <args>' run on (mat), as if it were under the crosshair - how 'mat author'
   (mat_author.c) points a material at a map it made or saved, so the change goes
   through everything a typed one does (the image loaded, specular revived, the
   attribute marked for 'mat save'). Retokenizes: read your own arguments first. */
void MAT_CommandFor(pbr_material_t* mat, const char* args)
{
	char line[MAX_STRING_CHARS];
	Q_concat(line, sizeof(line), "mat ", args);
	Cmd_TokenizeString(line, false);

	pbr_material_t* saved = mat_command_target;
	mat_command_target = mat;
	material_command();
	mat_command_target = saved;
}

// 'mat save' with no file name: every changed material into its own .mat entry;
// how many could not be written
int MAT_SaveToSourceFiles(void)
{
	return max(save_to_source_files(), 0);
}

// the words of a 'mat' command from (first) on: 1 for 'mat ...', 2 or 3 after
// 'mat view_weapon [N]', which takes the same commands for the gun
static void material_complete_from(genctx_t* ctx, int argnum, int first)
{
	const bool nested = first > 1;  // after 'mat view_weapon [N]' or 'mat decal'
	const bool weapon = nested && !strcmp(Cmd_Argv(1), "view_weapon");

	if (argnum == first) {
		// sub-commands

		Prompt_AddMatch(ctx, "print");
		Prompt_AddMatch(ctx, "view");
		Prompt_AddMatch(ctx, "save");
		Prompt_AddMatch(ctx, "which");
		Prompt_AddMatch(ctx, "author");
		if (!nested) {
			Prompt_AddMatch(ctx, "reload");
			Prompt_AddMatch(ctx, "view_weapon");
			Prompt_AddMatch(ctx, "decal");
		}
		if (!weapon)
			Prompt_AddMatch(ctx, "create_instance");
		if (!nested)
			Prompt_AddMatch(ctx, "split_face_emissive");
		for (int i = 0; i < Q3P_MAX_STAGES; i++)
			Prompt_AddMatch(ctx, va("stage%d", i));

		for (int i = 0; i < c_NumAttributes; i++)
			Prompt_AddMatch(ctx, c_Attributes[i].name);
	}
	else if (argnum == first + 1)
	{
		const char* sub = Cmd_Argv(first);

		if(strcmp(sub, "save") == 0)
		{
			// extra arguments for 'save'
			Prompt_AddMatch(ctx, "all");
			Prompt_AddMatch(ctx, "force");
		}
		else if (strcmp(sub, "author") == 0)
		{
			Prompt_AddMatch(ctx, "save");
			Prompt_AddMatch(ctx, "off");
			Prompt_AddMatch(ctx, "roughness");
			Prompt_AddMatch(ctx, "metallic");
			Prompt_AddMatch(ctx, "normals");
			Prompt_AddMatch(ctx, "emissive");
			Prompt_AddMatch(ctx, "height");
			Prompt_AddMatch(ctx, "glass");
			Prompt_AddMatch(ctx, "stage");
			Prompt_AddMatch(ctx, "free");
			Prompt_AddMatch(ctx, "line");
			Prompt_AddMatch(ctx, "rect");
			Prompt_AddMatch(ctx, "light");
		}
		else if (strcmp(sub, "print") == 0 || strcmp(sub, "view") == 0)
		{
			// the map to show on screen, or the stage
			for (int i = 0; i < (int)q_countof(mat_preview_names); i++)
				Prompt_AddMatch(ctx, mat_preview_names[i]);
			for (int i = 0; i < Q3P_MAX_STAGES; i++)
				Prompt_AddMatch(ctx, va("stage%d", i));
		}
		else if (!Q_strncasecmp(sub, "stage", 5) && Q_isdigit(sub[5]) && !sub[6])
		{
			// a stage's settings
			for (int f = 0; f < Q3SS_COUNT; f++)
				Prompt_AddMatch(ctx, vkpt_q3_stage_field_name(f));
		}
		else if((strcmp(sub, "which") == 0)
			|| (strcmp(sub, "create_instance") == 0)
			|| (strcmp(sub, "split_face_emissive") == 0))
		{
			// Nothing to complete for these
		}
		else
		{
			// Material property completion
			struct MaterialAttribute const* t = NULL;
			for (int i = 0; i < c_NumAttributes; ++i)
			{
				if (strcmp(sub, c_Attributes[i].name) == 0)
				{
					t = &c_Attributes[i];
					break;
				}
			}

			if(!t)
				return;

			// Attribute-specific completions
			switch(t->index)
			{
			case MAT_KIND:
				for (int i = 0; i < nMaterialKinds; ++i)
				{
					// Use lower-case for completion, that is what you'd typically type
					char kind[32];
					Q_strlcpy(kind, materialKinds[i].name, sizeof(kind));
					Q_strlwr(kind);
					Prompt_AddMatch(ctx, kind);
				}
				Prompt_AddMatch(ctx, "blood");
				return;
			default:
				break;
			}

			// Type-specific completions
			if(t->type == ATTR_BOOL)
			{
				Prompt_AddMatch(ctx, "0");
				Prompt_AddMatch(ctx, "1");
				return;
			}
		}
	}
}

static void material_completer(genctx_t* ctx, int argnum)
{
	if (argnum >= 2 && !strcmp(Cmd_Argv(1), "view_weapon"))
	{
		// 'mat view_weapon [N] ...': the gun's materials by number, then
		// whatever 'mat' itself takes
		const char* n = Cmd_Argv(2);
		bool digits = argnum > 2 && n[0] != 0;
		for (const char* c = n; digits && *c; c++)
			digits = Q_isdigit(*c) != 0;

		if (argnum == 2)
		{
			Prompt_AddMatch(ctx, "list");
			for (int i = 0; i < num_view_weapon_materials; i++)
				Prompt_AddMatch(ctx, va("%d", i));
		}
		material_complete_from(ctx, argnum, digits ? 3 : 2);
		return;
	}
	// 'mat decal ...': whatever 'mat' itself takes, for the decal at the crosshair
	if (argnum >= 2 && !strcmp(Cmd_Argv(1), "decal"))
	{
		material_complete_from(ctx, argnum, 2);
		return;
	}
	material_complete_from(ctx, argnum, 1);
}

uint32_t MAT_SetKind(uint32_t material, uint32_t kind)
{
	return (material & ~MATERIAL_KIND_MASK) | kind;
}

bool MAT_IsKind(uint32_t material, uint32_t kind)
{
	return (material & MATERIAL_KIND_MASK) == kind;
}

static image_t* get_fake_emissive_image(image_t* diffuse, int bright_threshold_int)
{
	switch(cvar_pt_surface_lights_fake_emissive_algo->integer)
	{
	case 0:
		return diffuse;
	case 1:
		return vkpt_fake_emissive_texture(diffuse, bright_threshold_int);
	default:
		return NULL;
	}
}

void MAT_SynthesizeEmissive(pbr_material_t * mat)
{
	mat->flags |= MATERIAL_FLAG_LIGHT;

	if (!mat->image_emissive) {
		mat->image_emissive = get_fake_emissive_image(mat->image_base, mat->emissive_threshold);
		mat->synth_emissive = true;

		if (mat->image_emissive) {
			vkpt_extract_emissive_texture_info(mat->image_emissive);
		}
	}
}

bool MAT_IsTransparent(uint32_t material)
{
	return MAT_IsKind(material, MATERIAL_KIND_SLIME)
		|| MAT_IsKind(material, MATERIAL_KIND_WATER)
		|| MAT_IsKind(material, MATERIAL_KIND_GLASS)
		|| MAT_IsKind(material, MATERIAL_KIND_TRANSPARENT)
		|| MAT_IsKind(material, MATERIAL_KIND_TRANSP_MODEL);
}

// "Masked" here means "goes in the masked-model BLAS" - the one built with
// VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR - so it is also how a
// model becomes two-sided, and double_sided materials ride along. That costs
// them nothing else: pt_logic_masked accepts every hit on a material with no
// mask texture, and the hit shaders already flip a back face's normal.
bool MAT_IsMasked(uint32_t material)
{
	const pbr_material_t* mat = MAT_ForIndex((int)(material & MATERIAL_INDEX_MASK));

	return mat && (mat->image_mask || (mat->flags & MATERIAL_FLAG_DOUBLE_SIDED));
}
