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

#ifndef __MATERIAL_H_
#define __MATERIAL_H_


#include <shared/shared.h>
#include <shared/list.h>
#include <refresh/refresh.h>

#define MAX_PBR_MATERIALS 8192

/* A material's name: a texture's (MAX_QPATH, 63 characters) and room for an
   instance's "#%08x" (MAT_InstanceName). At MAX_QPATH a long name lost the end
   of its hash and was no instance - Doom 3's tinted paths
   ("doom3/models/mapobjects/doors/mcitydoorframeglow#fff19a", 55) did it, and
   the tint was then read from the hash (Matt, 2026-11-28: the door frame's
   instance went from yellow to blue). */
#define MAT_NAME_MAX (MAX_QPATH + 16)

typedef struct image_s image_t;

//
// PBR material
//

typedef struct pbr_material_s {
	list_t entry;
	char name[MAT_NAME_MAX];
	char filename_base[MAX_IMAGE_PATH];
	char filename_normals[MAX_IMAGE_PATH];
	char filename_emissive[MAX_IMAGE_PATH];
	char filename_mask[MAX_IMAGE_PATH];
	char filename_roughness[MAX_IMAGE_PATH];
	char filename_metallic[MAX_IMAGE_PATH];
	char filename_height[MAX_IMAGE_PATH];
	char filename_stained_mask[MAX_IMAGE_PATH];
	char source_matfile[MAX_QPATH];
	uint32_t source_line;
	int original_width;
	int original_height;
	image_t * image_base;
	image_t * image_normals;
	image_t * image_emissive;
	image_t * image_mask;
	// dedicated roughness/metallic maps. When present these win over the
	// legacy packing (roughness in base alpha, metallic in normals alpha).
	image_t * image_roughness;
	image_t * image_metallic;
	// Height map for parallax occlusion mapping, RTX-Remix style: white is the
	// surface, black is displace_in below it.
	image_t * image_height;
	float bump_scale;
	// Depth of the height map's black level below the surface, in UV units
	// (0.05 = 5% of one texture repeat) - the same unit as Remix's displaceIn,
	// so values carry over. Scaled globally by pt_pom_scale.
	float displace_in;
	// Height of the height map's white level ABOVE the surface, same units -
	// Remix's displaceOut. Height h lands at h * (in + out) - in, so with both
	// set the surface itself sits at h = in / (in + out).
	float displace_out;
	// displace_clamp 1: for a texture drawn ONCE on its face (a light fixture, a
	// sign), not tiled. POM treats everything outside the tile the hit lands in
	// as flat at the surface and keeps its result inside that tile. Without it a
	// grazing view traces round into the neighbouring copy of the texture, and a
	// lamp shows its lens twice. Default off, because tiled maps need the wrap.
	bool displace_clamp;
	// alpha_glass 1 (or "kind ALPHA_GLASS"): a GLASS material that is glass only
	// where its base texture's alpha is under a half - a window pane cut out of
	// a frame drawn on the same face (Quake III's textures/base_wall/glass_frame).
	// The rest is shaded as an ordinary surface, with the material's own maps.
	// Decided per pixel by the shaders (alpha_glass_solid, path_tracer_rgen.h);
	// apply_q3_shader sets it for an alpha-tested Quake III glass shader.
	bool alpha_glass;
	// caustic <s> (or "kind GLASSCAUSTIC" = GLASS + caustic 1): light from a
	// lamp INSIDE this glass is bent by the mesh's own vertex normals on its way
	// out, bunching up where the surface focuses it and thinning where it
	// spreads it (glass_caustic, path_tracer_rgen.h). 1 = real glass (IOR 1.52),
	// 2 = twice the bend, 0 = off. Needs pt_caustics 1. Shadow rays only.
	float glass_caustic;
	// caustic_ripple <s>: the light through this GLASS is thrown in moving
	// water ripples (the animated water normal map, as water's caustics), as if
	// the glass were rippling water - Matt's health orbs, 2026-11-16. Projected
	// out from the shape's centre of curvature, so a lamp the size of the glass
	// still throws sharp lines (glass_ripple, path_tracer_rgen.h). 1 = the
	// default network, 2 = stronger folds, 0 = off; the total light it lets
	// through stays the same. Separate from `caustic`, which it multiplies.
	// Needs pt_caustics 1. Shadow rays only.
	float caustic_ripple;
	// stained_glass 1 (or "kind STAINEDGLASS" = REGULAR + stained_glass 1 +
	// is_light 1): the texture is thick coloured glass with a made-up light
	// behind it (Matt, 2026-11-21, Quake 1's window02_1). The glass glows in
	// the light that comes through it, the lead stays dark, and the light comes
	// out into the room in the glass's colours - a sharp image of the window
	// thrown by the light (a window light, DYNLIGHT_WINDOW) plus a soft glow
	// in its average colour (an ordinary light poly). emissive_factor sets how
	// bright it all is. The surface itself is opaque: nothing behind the wall
	// is ever traced. See stained_glass.h.
	bool stained_glass;
	// "kind BLOOD": a pool of thick red liquid (Matt, 2026-12-22, Doom 3's
	// textures/sfx/waterbump). kind WATER is clear and never shows its texture,
	// so a pool of it had no red at all. REGULAR to the renderer - opaque, in the
	// texture's colour - with this switch on: slow waves in place of the normal
	// map (bump_scale their height) and a wet shine (roughness_override, where
	// the entry states one). Set by `kind` alone; the kind field itself is full,
	// and MATERIAL_KIND_BLOOD is the droplets' (blood.c).
	bool blood_liquid;
	// texture_stained_mask: which texels of a stained_glass texture are the
	// glass (white) and which are an ordinary surface - a stone frame round
	// the window, a wall the window is only part of (black). Read as 1 or 0
	// (half way is the cut). Without one, every texel is glass. The mask lets
	// the window light through only where it is white, and the fill light is
	// the glass's own average colour times the share of the tile that is glass.
	// Painted in `mat author` (the "glass" map, shown only for stained glass).
	image_t * image_stained_mask;
	// where the light sits behind the glass, up the texture tile: 1 = level
	// with the tile's top edge, 0 = its bottom, 0.5 = straight behind the middle
	float stained_light_height;
	// how far behind the glass, in tile heights
	float stained_light_distance;
	// stained_light_sun 1: a sun instead of a lamp - parallel light, from
	// where the lamp would be as seen from the middle of the tile
	bool stained_light_sun;
	// the light's radius as seen from the middle of the tile, in degrees: the
	// softness of the window's image on the floor (the sun is 0.27)
	float stained_light_size;
	// how much of the light the glass spreads (antique glass): 0 = clear, all
	// of it goes straight through (sharp image, the lamp seen as a spot), 1 =
	// all spread (only the soft glow)
	float stained_scatter;
	// how wide the bright bloom round the light is, in degrees: the angle at
	// which the spread light's forward half falls to half
	float stained_spread;
	// rough_scale / metal_scale / emissive_scale 1..4: the roughness, metallic
	// and emissive maps drawn N times their size, nearest-neighbour - every texel
	// an N x N block - so texture filtering blends only a thin edge between
	// texels, not each whole texel into the next. For low-resolution maps
	// (Quake 1's 64 x 64) that should look pixel-exact up close without
	// pt_nearest for the whole game (Matt, 2026-11-25). The file and what
	// `mat author` paints stay at their own size. 1 = as loaded.
	// image_t upload_scale, MAT_SyncUploadScales.
	int rough_scale;
	int metal_scale;
	int emissive_scale;
	float roughness_override;
	float metalness_factor;
	float emissive_factor;
	// light_factor: scales only the light the surface CASTS (its light polys),
	// not how bright it looks - emissive_factor and default_radiance scale both
	float light_factor;
	float specular_factor;
	float base_factor;
	uint32_t flags;
	int registration_sequence;
	int num_frames;
	int next_frame;
	// Quake 1: the material index + 1 of the other frame set's first frame
	// ("+abasebtn" for "+0basebtn"), drawn by a brush entity whose frame is
	// not 0 (bsp_q1.c, animate_material); 0 = none, so a cleared row says none
	int alt_frame;
	// its picture is redrawn in place while nothing moves - a Doom 3 GUI screen
	// (apply_d3_gui): DLSS-RR's responsivity mask, as for an animated texture
	// (word 13 bit 16, MATERIAL_W13_LIVE_PICTURE; pt_dlss_animated_responsive)
	bool live_picture;
	// a Doom 3 GUI screen's slot + 1, when the screen is its emissive
	// (apply_d3_gui); 0 = not one. Made a light ('mat is_light 1') it shines
	// its picture's mean now (vkpt_d3_gui_light; vertex_buffer.c copy_light)
	int d3_gui_slot1;
	// made for the client's swaps (vkpt_d3_material: a door's screen, a skin)
	// and so asked for by nothing as a map registers: kept through a reload of
	// the same map (MAT_KeepD3Remaps)
	bool d3_remap;
	// 'tint r,g,b': a Doom 3 effect's colour times this (1,1,1 none) - its
	// picture as drawn and the light it casts (transparency.c EFFECT MATERIALS)
	float tint[3];
	// 'uv_scale x,y': every map of the surface drawn with its texture coordinates
	// times this (1,1 none) - a picture swapped onto a face whose coordinates were
	// made for another, stretched; 'normal_uv_scale x,y' the normal map's on top
	// (Matt, 2026-12-11, a Quake II glass picture on mg3/map7's windows: "the
	// normal map looks weird probably because of the original texture
	// coordinates"). Material table words 14 and 15; the shader scales the UVs
	// as the triangle loads (vertex_buffer.h load_and_transform_triangle).
	float uv_scale[2];
	float normal_uv_scale[2];
	// made for a Doom 3 effect picture (MAT_ForEffectImage), not a surface:
	// read live every frame, so no change to it reloads the map
	bool effect;
	// a particle system's own entry for a picture (MAT_ForEffectQuad,
	// "doom3/particles/impfireball2/smokepuff"): 1 + the index of the
	// picture's entry, whose settings it takes where it states none; 0 none
	int effect_base;
	// ... a fire's or lava's system's, which lights by default though its
	// picture's entry does not (material.c A FIRE'S SYSTEM LIGHTS)
	bool effect_system_glows;
	// a Doom 3 multiply decal (word 13 bit 17, MATERIAL_W13_MULTIPLY_DECAL): the
	// camera ray passes it and multiplies the albedo under it by its colour
	bool multiply_decal;
	// a Doom 3 decal that is only a see-through glow (word 13 bit 21,
	// MATERIAL_W13_DECAL_GLOW): the camera ray passes it as it passes a
	// multiply decal, and its glow goes on the surface under it
	bool decal_glow;
	// 'split_faces <model>:<triangles>' ('mat split_face_emissive'): this
	// material - an instance of the one those faces wear - is drawn on those
	// triangles of that Doom 3 model file instead (models.c MOD_LoadD3Mesh_RTX).
	// Interned: never freed, so a copy of the struct may keep it. NULL = none.
	const char* split_faces;
	// a Doom 3 "noshadows" material (word 13 bit 18, MATERIAL_W13_NO_SHADOW):
	// as kind TRANSPARENT, light reaches what is under it (pt_d3_no_shadow)
	bool no_shadow;
	// a Doom 3 glow its entity colours ("colored": word 13 bit 19,
	// MATERIAL_W13_D3_COLORED): a model the game draws tints it by its colour now
	bool d3_colored;
	// THE BURN AWAY (d3material_t.burn_image; main.c d3_burn_instance): a Doom 3
	// monster's skin burned away once it is dead - the picture whose alpha says
	// in what order, and whose colour is the fire at the edge; the alpha test's
	// level at death for the cut (burn_cuts) and the fire (burn_fire), and how
	// much each rises a second. Set from Doom 3's material as it applies; NULL none.
	image_t * image_burn;
	float burn_cut, burn_edge, burn_rate;
	bool burn_cuts, burn_fire;
	// HOLES IN A SKIN SUIT (main.c d3_holes_instance): a Doom 3 model's lit,
	// translucent skin drawn solid here (the revenant's revenant2) - cut through
	// where its entity was hit (entity_t.d3_holes)
	bool d3_skin_suit;
	// LIGHT STYLES: 0 = none, 1 = the face's own (its BSP styles; Doom 3's
	// fixture), 2..MAT_LIGHT_STYLE_MAX = that light style on every face of the
	// material, glow and light both (Matt 12-01: `mat light_styles 10`, the
	// fluorescent flicker on a Doom 3 light panel). bsp_mesh.c material_light_style.
	int light_styles;
#define MAT_LIGHT_STYLE_MAX 63  // the 6 bits MATERIAL_LIGHT_STYLE_MASK holds
	bool bsp_radiance;
	float default_radiance;
	imageflags_t image_flags;
	imagetype_t image_type;
	bool synth_emissive;
	int emissive_threshold;
	// a .mat section names an instance of this skin for one placed model
	// (MAT_EntityInstance) - set by MAT_RegisterEntityInstances
	bool has_entity_instances;
	// One bit per .mat attribute (enum AttributeIndex in material.c) that this
	// definition stated ITSELF, as opposed to inheriting it or auto-detecting
	// it. Two things read it: the sidecar auto-detection in MAT_Find, which
	// only fills a texture slot the definition left unsaid, and
	// MAT_InheritScalars, which never overwrites a value the definition spelled
	// out.
	uint64_t specified_fields;
	// The same bits, for the attributes changed with 'mat <attribute> <value>'
	// since the material was loaded: what 'mat save' with no file name writes
	// back into the entry the material came from (material.c save_to_source_files).
	// Only ever set on a live material, never on a definition.
	uint64_t console_fields;
	// The material whose layout-independent tuning this one inherits, recorded
	// by MAT_InheritScalars - for an md5 skin, the classic .md2 skin it
	// replaces. Kept because 'mat reload' has to re-apply that inheritance and
	// no .mat file records it.
	char inherit_source[MAT_NAME_MAX];
	// How much light from surfaces using this material scatters into the
	// volumetric medium, relative to how much it lights other surfaces - RTX
	// Remix's per-light volumetricRadianceScale, expressed per material because
	// that is the only per-fixture handle a Quake II map gives us.
	// LIGHT_VOLUMETRIC_SCALE_UNSET (-1) = fall back to pt_fog_scale_emissive.
	float volumetric_scale;
	// Which of the two split reflection/refraction fields supplies this
	// surface's DLSS-RR guide buffers, overriding pt_dlss_guide_field, in that
	// cvar's own numbering: 0 refraction, 1 brighter layer, 2 reflection,
	// 3 reflection-on-glass. -1 means the material said nothing and the cvar
	// decides, which is every material that does not name it.
	//
	// It exists because the cvar answers per RENDERER what is really a question
	// per SURFACE: whether a pane of glass reads as a mirror you look AT or a
	// window you look THROUGH. Its default of 3 says "mirror" for all glass,
	// which turns a clear window into mush - RR is told the pixel is the
	// reflected surface while the colour is mostly the room behind it.
	// See CHECKERBOARD_FLAG_GUIDE_SET in shader/constants.h.
	int dlss_guide_field;
	// pt_bounce_albedo_power for surfaces using this material: the power their
	// albedo is raised to when they pass light on to the next bounce, in the
	// menu slider's own numbers (1 = physical, lower = more bounce light). It
	// REPLACES the slider rather than scaling it. Not stated (<= 0, the default)
	// means the slider decides.
	float albedo_strength;
	// A Quake III shader drawn stage by stage (q3stages.c): index + 1 of its
	// program, 0 for none. Built by apply_q3_shader for shaders that animate or
	// draw from more than one image; cleared with the material.
	uint16_t q3_program;
	// A Quake III shader that only ADDS light over what is behind it (q3shader.c
	// q3_analyze "additive"): nothing of the surface itself shows, so its faces
	// get alpha 0 (bsp_mesh.c create_poly) and the primary ray goes straight
	// through, picking up only the glow.
	bool q3_additive;
	// A Quake III dark cut-out (q3shader.c dark_cutout, material.c
	// apply_q3_shader): masked and black, so solid where the mask keeps it -
	// bsp_mesh.c does not turn its "see-through" faces TRANSPARENT.
	bool q3_cutout;
} pbr_material_t;

extern pbr_material_t r_materials[MAX_PBR_MATERIALS];

// clears the material table, adds the mat command
void MAT_Init(void);

// unregisters the mat command
void MAT_Shutdown(void);

// resets all previously loaded wall materials and loads a map-specific material file
void MAT_ChangeMap(const char* map_name);

// finds or loads a material by name, which must have no extension
// all available textures will be initialized in the returned material
pbr_material_t* MAT_Find(const char* name, imagetype_t type, imageflags_t flags);

// copies the layout-independent tuning (brightness, roughness, kind, ...) of the
// material definition named (source_name) onto (mat). Textures are not copied.
void MAT_InheritScalars(pbr_material_t* mat, const char* source_name);

// registration sequence: update registration sequence of images used by the material
void MAT_UpdateRegistration(pbr_material_t * mat);

// Builds the name of a material instance: "<base name>#<8 hex digits>".
// One place so the loader, the lookup and the stub writer cannot disagree.
void MAT_InstanceName(const char* base_name, uint32_t instance_hash, char* out, size_t out_size);

// The material for one connected group of BSP faces, identified by the geometry
// hash bsp_mesh_t::prim_instance_hash carries, or NULL when no .mat section has
// claimed that group - which is the overwhelmingly common case, so this is a
// sorted lookup that fails fast and allocates nothing.
pbr_material_t* MAT_FindInstance(const pbr_material_t* base, uint32_t instance_hash);

// R_D3GuiUpdate: a Doom 3 GUI screen's new pixels (apply_d3_gui)
void vkpt_d3_gui_update(int slot, const byte* rgba, int width, int height);

// R_D3GuiCrt: the arcade machine's screen and its tube; the UBO's crt_screen_*
// from them (THE ARCADE MACHINE'S TUBE, path_tracer_rgen.h crt_screen)
void vkpt_d3_gui_crt(int slot, int mode);
void vkpt_d3_gui_crt_ubo(int* texture, int* mode);

// R_D3Marquee: the arcade machine's sign - the games it plays (1 Quake, 2 Quake
// II, 3 both) as their menu emblems on black, 0 its own picture
void vkpt_d3_marquee(int games);

// a Doom 3 screen's light now: the mean of its picture, linear, plus
// EMISSIVE_TRANSFORM_BIAS as an emissive map's light_color (0 0 0 when black)
const float* vkpt_d3_gui_light(int slot);

// R_D3Material: a Doom 3 material's number for entity_t.material_remap
int vkpt_d3_material(const char* name);

// the client's swapped-in materials (d3_remap) kept through a reload of the
// same map, with their images: before the frees (vkpt_end_registration)
void MAT_KeepD3Remaps(void);

// EFFECT MATERIALS (transparency.c): the material of a Doom 3 effect picture -
// "doom3/textures/particles/pfiresmall" - made on first use; and the effect
// quad the crosshair is on, in front of its surface, NULL none
struct image_s;
pbr_material_t* MAT_ForEffectImage(const struct image_s* image);
pbr_material_t* MAT_ForEffectQuad(const struct image_s* image, const char* system);
pbr_material_t* MAT_PickEffectQuad(void);

// A DOOM 3 DECAL'S OWN SURFACE (primary_rays.rgen skip_multiply_decals): a
// multiply decal whose entry or console states one - a roughness, metallic or
// normal map, roughness_override, specular_factor, metalness_factor or
// bump_scale (word 13 bit 20, MATERIAL_W13_DECAL_SURFACE)
bool MAT_DecalHasSurface(const pbr_material_t* mat);

// 'mat decal' (material.c): the multiply decal the crosshair's ray went
// through to its surface - the nearest that shows there, else the nearest -
// from the readback (main.c process_render_feedback)
typedef struct {
	int         material_index;      // -1 none
	uint32_t    prim_instance_hash;  // its group of BSP faces ('mat create_instance'), 0 off the world
	float       distance;
} mat_decal_pick_t;
extern mat_decal_pick_t mat_decal_pick;

// SPLIT FACES (Matt, 2026-12-01: a desk lamp's underside shares its texels with
// its top, so it could not glow alone): the faces of a Doom 3 model file that a
// .mat entry's split_faces gives a material of their own, an instance of the
// one they wear (<base>#<hash>). For each, the material and the file's triangle
// numbers, sorted (Z_Malloc'd: MAT_FreeFaceSplits). MOD_LoadD3Mesh_RTX draws
// them as meshes of their own.
typedef struct {
	pbr_material_t* mat;
	int*            tris;
	int             numtris;
} mat_face_split_t;
int MAT_FaceSplits(const char* model_name, const pbr_material_t* base, mat_face_split_t* out, int max_out);
void MAT_FreeFaceSplits(mat_face_split_t* splits, int count);
// what every split of (model_name) says now: a model loaded with another is
// made again (vkpt_d3_models_resplit)
uint32_t MAT_FaceSplitSignature(const char* model_name);

// the model triangle the crosshair is on (main.c process_render_feedback), for
// 'mat split_face_emissive'
typedef struct {
	int         model;      // its handle, 0 none
	int         mesh;       // index in model->meshes
	int         tri;        // triangle in that mesh
	// ...or a model file baked into the world where an entity stands (Doom 3's
	// func_static: bsp_t.d3facesrc): the file as the renderers load it
	// ("doom3/models/...lwo"), "" none, and the triangle there in its order
	char        baked_model[MAX_QPATH * 2];
	int         baked_tri;
} mat_model_pick_t;
extern mat_model_pick_t mat_model_pick;

// a mesh's material after an entity's swaps (entity_t.material_remap)
const pbr_material_t* MAT_Remapped(const entity_t* entity, const pbr_material_t* mat);

// whether a model's light poly made from (from) still casts light once the
// entity swaps (to) onto its mesh, and in what colour (main.c SWAPPED LIGHTS)
bool MAT_RemappedLight(const pbr_material_t* from, const pbr_material_t* to, const float from_color[3],
	float out_color[3]);

// ENTITY INSTANCES: one placed model's own material, <skin>#<hash of the map's
// name and where the model stands> (MAT_EntityInstanceHash). They are created
// between frames, at the end of registration (MAT_RegisterEntityInstances);
// MAT_EntityInstance only looks one up, and is NULL when (base) has none there.
uint32_t MAT_EntityInstanceHash(const float origin[3]);
void MAT_RegisterEntityInstances(void);
const pbr_material_t* MAT_EntityInstance(const pbr_material_t* base, const float origin[3]);

// The Quake III shader a material draws (an instance's is its base's), or NULL
// when no script defines one.
const struct q3shader_s* MAT_Q3Shader(const pbr_material_t* mat);

// True if (mat)'s own definition or a 'mat kind' command set its kind, rather
// than it inheriting the kind from a base material or a default.
bool MAT_KindSpecified(const pbr_material_t* mat);
// a kind BLOOD surface's roughness: its own roughness_override, or the wet default
float MAT_BloodLiquidRoughness(const pbr_material_t* mat);

// True if (mat)'s roughness_override is its roughness all over, not a floor
// under its maps: no roughness map, normal map or metallic map to carry one.
bool MAT_RoughnessIsWhole(const pbr_material_t* mat);

// A Quake III Arena material: its .mat entry is in baseq3/ (or, with none, it is
// a Quake III shader or its texture is Quake III's). The mat author writes its
// new maps into baseq3/materialDev for these.
bool MAT_IsQuake3(const pbr_material_t* mat);

// A Quake 1 material: a Quake 1 name (textures/q1/, progs/, id1/) or its .mat
// entry is in Quake 1's data (id1/). The mat author writes its new maps into
// id1/materialDev for these.
bool MAT_IsQuake1(const pbr_material_t* mat);

// returns a material by index, if it's valid - NULL otherwise
pbr_material_t* MAT_ForIndex(int index);

// 'mat print's picture of the material's albedo (or another map) in the top-right
// corner; both renderers' R_EndFrame call it before drawing the 2D layer
void MAT_DrawPreview(void);
// The materials of the view weapon this frame draws, for 'mat view_weapon':
// the crosshair cannot reach the gun in your hands. vkpt_prepare_frame, both
// renderers.
void MAT_NoteViewWeapon(const refdef_t* fd);
// one of the materials of the gun last seen in hand (MAT_NoteViewWeapon)
bool MAT_IsViewWeaponMaterial(const pbr_material_t* mat);
// reload_textures (textures.c): the live materials whose maps include (image),
// as "a, b, ..." - how many; every live material with (filter) in its name and
// the image each map is; and what has to follow images re-read in place
int MAT_ImageUsers(const image_t* image, char* out, size_t size);
void MAT_ReportImages(const char* filter);
void MAT_ImagesReloaded(void);
// The index of a live material (one of r_materials), or -1 for a definition.
int MAT_IndexOf(const pbr_material_t* mat);
// 'mat <args>' on (mat), as if typed with it under the crosshair ('mat author')
void MAT_CommandFor(pbr_material_t* mat, const char* args);
// 'mat save': every changed material written into its .mat file - one with no
// entry gets one in its game's main .mat; how many could not be written
int MAT_SaveToSourceFiles(void);
// 'mat author' (mat_author.c): the command, with the crosshair's material, and
// its panel - both renderers' R_EndFrame, after MAT_DrawPreview
void MAT_AuthorCommand(pbr_material_t* crosshair);
void MAT_AuthorDraw(void);

// rough_scale / metal_scale / emissive_scale: each image's upload_scale made the
// largest any live material asks of it, and an image whose scale changed made
// again on the GPU (IMG_PixelsEdited). Does nothing unless something that can
// change them happened (MAT_UploadScalesChanged). Both renderers' R_BeginFrame,
// before they make the frame's new textures.
void MAT_SyncUploadScales(void);
void MAT_UploadScalesChanged(void);

// update material when a skin is applied
pbr_material_t* MAT_ForSkin(image_t * image_base);

// reset materials textures (call before loading a level)
int MAT_FreeUnused(void);

// replaces the material kind field with the given value
uint32_t MAT_SetKind(uint32_t material, uint32_t kind);

// tests if the material is of a given kind
bool MAT_IsKind(uint32_t material, uint32_t kind);

// synthesize 'emissive' image for a material, if necessary
void MAT_SynthesizeEmissive(pbr_material_t * mat);

// vertex_buffer.c: the fog's class-default volumetric_scale for a surface light of
// this material (NULL = none); `knob`, if given, names the cvar it comes from
float vkpt_class_volumetric_scale(const pbr_material_t *material, const char **knob);

// test if the material is one of the trapsnarent kinds (glass, water, ...)
bool MAT_IsTransparent(uint32_t material);

// test if the material has an alpha mask
bool MAT_IsMasked(uint32_t material);

#endif // __MATERIAL_H_
