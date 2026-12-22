/*
Copyright (C) 1997-2001 Id Software, Inc.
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

#ifndef REFRESH_H
#define REFRESH_H

#include "common/cvar.h"
#include "common/error.h"

// the rerelease's dynamic_light entities are submitted as dlights and the
// busiest map (mine1/mine2) has 69 of them, on top of the transient ones. The
// light editor's are added LAST (CL_AddEntities) and fill up to 256 on a
// Quake 1 map lit from its own light entities (lightedit.c LE_Q1EntityLights),
// so the budget is twice that: a rocket's light must not push a map light out
// for the frames it flies, which would blink it.
#define MAX_DLIGHTS     512

#define MAX_ENTITIES    8192    // == MAX_PACKET_ENTITIES * 2
#define MAX_PARTICLES   1000000
#define MAX_LIGHTSTYLES 256

// An IMAGE's path - image_t names and a material's texture_* files. Longer
// than MAX_QPATH (63 characters) because a .mat can name a loose file anywhere,
// e.g. materialDev/textures/base_door/shinymetaldoor_outside3a2_light.png (66).
// Nothing that goes over the network or into a configstring holds one; names
// the engine hands in (BSP textures, model skins, pics) still fit in MAX_QPATH,
// and pak entries are still looked up only below MAX_QPATH (files.c).
#define MAX_IMAGE_PATH  128

#define POWERSUIT_SCALE     4.0f
#define WEAPONSHELL_SCALE   0.5f

#define SHELL_RED_COLOR     0xF2
#define SHELL_GREEN_COLOR   0xD0
#define SHELL_BLUE_COLOR    0xF3

#define SHELL_RG_COLOR      0xDC
//#define SHELL_RB_COLOR        0x86
#define SHELL_RB_COLOR      0x68
#define SHELL_BG_COLOR      0x78

//ROGUE
#define SHELL_DOUBLE_COLOR  0xDF // 223
#define SHELL_HALF_DAM_COLOR    0x90
#define SHELL_CYAN_COLOR    0x72
//ROGUE

#define SHELL_WHITE_COLOR   0xD7

// NOTE: these flags are intentionally the same value
#define RF_LEFTHAND         RF_NOSHADOW

#define RF_SHELL_MASK       (RF_SHELL_RED | RF_SHELL_GREEN | RF_SHELL_BLUE | \
                             RF_SHELL_DOUBLE | RF_SHELL_HALF_DAM)

// [Q2RTX] Client to renderer only, never on the wire (entities.c strips it from
// what a server sends; bit 28, past every renderfx bit in shared.h). A quad
// entity on a Quake III map: the RTX renderers draw Quake III's powerups/quad
// lightning over it instead of the blue shell (vkpt q3stages.c "QUAKE III QUAD
// DAMAGE"). RF_SHELL_BLUE stays set beside it for GL and software.
#define RF_Q3_QUAD          0x10000000

// [Q2RTX] Client to renderer only, never on the wire, like RF_Q3_QUAD. A player
// under the invisibility powerup (the game's RF_TRANSLUCENT on a player model)
// and the weapon in its hands: the RTX renderers draw them as kind WATER that
// only refracts (vkpt main.c, TEXTURE_FLAG_CLOAK). RF_TRANSLUCENT stays for GL
// and software.
#define RF_CLOAK            0x20000000

// [Q2RTX] Client to renderer only, never on the wire (entities.c strips it). A
// mark on a surface - Quake III's bullet holes and scorches (client
// q3weapons.c) - drawn by the RTX renderers' sprite pass: always with RF_FLARE,
// whose image, tint and alpha it takes (frame, rgba, alpha), but lying flat on
// the surface whose normal is `angles`' forward, `angles[ROLL]` its turn, and
// `scale` its half size in world units. skinnum 0 darkens what is under it by
// the image's brightness (Quake III's GL_ZERO GL_ONE_MINUS_SRC_COLOR), 1 is
// an ordinary blended sprite (its alpha), 2 adds its light.
#define RF_DECAL            0x80000000
#define DECAL_DARKEN        0
#define DECAL_BLEND         1
#define DECAL_ADD           2

// [Q2RTX] A textured quad in the world with corners of its own (refdef_t
// quads): a Doom 3 particle - facing the view, or stretched along its motion
// - or a decal on a surface (client/doom3.c). Drawn by the RTX renderers'
// sprite pass as the RF_DECAL marks are, blended as `blend` (DECAL_*) says.
typedef struct r_quad_s {
    float       corner[4][3];   // the image's (0, 1), (0, 0), (1, 0), (1, 1) corners
    qhandle_t   image;
    uint32_t    rgba;           // tint as the sprite pass packs it (R in the top byte)
    float       alpha;
    int         blend;          // DECAL_DARKEN, DECAL_BLEND, DECAL_ADD
    // R_QUAD_ST: st[] are its corners' texture coordinates instead (a frame of
    // a strip, turned), repeated past 0..1 - or clamped, with R_QUAD_CLAMP;
    // within +-8 of 0
    int         flags;
    float       st[4][2];
    // R_QUAD_HAZE: `image` is a normal map, `mask` how much (0 all of it),
    // both linear; haze[] its scroll s, scroll t and magnitude (Doom 3's
    // heatHaze programs)
    qhandle_t   mask;
    float       haze[4];
    // R_QUAD_FX: its particle system ("impfireball2", lower case; kept by the
    // client for the whole run), whose picture has an entry of its own -
    // "doom3/particles/impfireball2/smokepuff" (vkpt transparency.c EFFECT
    // MATERIALS); NULL: the picture's own
    const char  *system;
} r_quad_t;

#define R_QUAD_ST       1
#define R_QUAD_CLAMP    2
#define R_QUAD_COLOR    4   // a colour laid over the view (a Doom 3 blended particle), not a light
#define R_QUAD_EMIT     8   // it lights what is round it too, at its colour (a Doom 3 spark; pt_spark_lights)
#define R_QUAD_HAZE     16  // not drawn: the eye's rays through it are bent (a Doom 3 heat haze; pt_heat_haze)
// a Doom 3 added particle (fire, sparks): drawn as Doom 3 added it, at the
// exposure, by the material of its picture - brightness, tint, the light it
// casts, hidden at emissive_factor 0 ('mat' picks it; vkpt transparency.c
// EFFECT MATERIALS)
#define R_QUAD_FX       32
// with DECAL_DARKEN: what is under it MULTIPLIED by its picture, not darkened
// by its brightness (GL_DST_COLOR, GL_ZERO) - a Doom 3 wound on a body
// (client/doom3.c WOUNDS)
#define R_QUAD_FILTER   64
// with R_QUAD_FILTER: a stain - what is under it multiplied toward its tint
// (rgba) by its picture's alpha (times `alpha`), not by the picture's colour:
// a Doom 3 monster's blood pool (client/doom3.c THE BLOODY MELT)
#define R_QUAD_STAIN    128
// with R_QUAD_FX: it lights nothing, nor counts among the effects that do (a
// Doom 3 hologram's ~1000 triangles; client/doom3.c THE HOLOGRAMS)
#define R_QUAD_NO_LIGHT 256

#define DLIGHT_CUTOFF       64

// entity_t.material_fades: material `from` drawn `amount` of the way to `to`
typedef struct {
    int     from, to;
    float   amount;
} material_fade_t;

typedef struct entity_s {
    qhandle_t           model;          // opaque type outside refresh
    vec3_t              angles;

    /*
    ** most recent data
    */
    vec3_t              origin;     // also used as RF_BEAM's "from"
    int                 frame;          // also used as RF_BEAM's diameter

    /*
    ** previous data for lerping
    */
    vec3_t              oldorigin;  // also used as RF_BEAM's "to"
    int                 oldframe;

    /*
    ** misc
    */
    float   backlerp;               // 0.0 = current, 1.0 = old
    int     skinnum;                // also used as RF_BEAM's palette index,
                                    // -1 => use rgba

    float   alpha;                  // ignore if RF_TRANSLUCENT isn't set
    color_t rgba;

    qhandle_t   skin;           // NULL for inline skin
    int         flags;

    int                 id;

	int tent_type;

	float scale;

	// cl_blood_skin: the body's key into the renderer's blood masks (entity
	// number + 1, MOD_BloodSkinSplat); 0 = none, as for everything but a packet
	// entity's main model
	int blood_key;

	// A skeletal model posed by someone else - Doom 3's own game (client/
	// doom3.c): num_joints ABSOLUTE model-space joint matrices, 3x4 row-major
	// (translation in the 4th column), in the .md5mesh's joint order.
	// R_ComputeIQMTransforms uses them in place of the model's animation when
	// the count matches the model's. NULL = the model's own frames.
	const float *joints;
	int num_joints;

	// Doom 3 (client/doom3.c): material swaps on its meshes - its skin, then its
	// GUI screens - as num_material_remap pairs of R_D3Material numbers, from
	// then to; a from of -1 is every material. Groups are split by a 0 0 pair,
	// each applied in turn, the first pair that fits in each. NULL = none.
	const int *material_remap;
	int num_material_remap;

	// Doom 3 (client/doom3.c A CROSS-FADE): materials drawn part of the way to
	// their second look - Poppy's face rotting in enpro. Each: the material as
	// drawn (after material_remap) and the look it fades to, as R_D3Material
	// numbers, and that look's share now, 0-1. NULL = none.
	const material_fade_t *material_fades;
	int num_material_fades;

	// Doom 3 (client/doom3.c LIVE LIGHTS): its colour now (shaderParm0-2, which
	// the game's setColor changes) as refdef_t.d3_lights index + 1, 0 = white:
	// what a "colored" glow of its is multiplied by (MATERIAL_W13_D3_COLORED)
	int d3_tint;

	// Doom 3 (client/doom3.c GLOWS THAT CHANGE): its glows whose colour reads
	// time - a commando's eyes, a camera's blinking lamp - as num_d3_glow_levels
	// pairs: the material as drawn (an R_D3Material number) and its level now,
	// as refdef_t.d3_lights index + 1. A mesh drawn with it glows by that
	// whatever the material, and so does its light. NULL = none.
	const int *d3_glow_levels;
	int num_d3_glow_levels;

	// Doom 3 (client/doom3.c THE BURN AWAY): a dead monster burning away, for
	// d3_burn_time seconds now (shaderParm 7, its time of death, set): each
	// of its materials with a burn (d3material_t.burn_image) eats its skin away
	// as Doom 3's did. false: whole.
	bool d3_burning;
	float d3_burn_time;
	// ... melting bloodily instead (client/doom3.c THE BLOODY MELT, d3_melt):
	// gone from the top down between the floor it lies on (d3_melt_z0) and
	// d3_melt_height above it, wet blood at the edge in place of the fire
	bool d3_melt;
	float d3_melt_z0, d3_melt_height;
	// ... holes in its skin suit where it was hit (client/doom3.c HOLES IN A
	// SKIN SUIT): d3_num_holes capsules, 8 floats each - start x y z, radius,
	// the way out x y z times its length, 0 - in the world, this frame; cut
	// through its meshes whose material is a skin suit (pbr_material_t
	// d3_skin_suit). NULL / 0: none.
	const float *d3_holes;
	int d3_num_holes;

	// Doom 3 (client/doom3.c ARCHITECTURE IN THE SKY BAKE): a model that is part
	// of the building though the game moves it - mars_city1's hangar roof, its
	// doors shut but while the shuttle lands. The fog's sky-exposure bake counts
	// it as solid (pt_fog_sky_exposure_arch) and bakes again once it stops.
	bool d3_sky_bake;

	// An md5's snapping joints (model_md5.c md5_snap_joint: muzzle flames, the
	// Thunderbolt's arcs) on a frame of their own: that frame + 1, 0 = the
	// nearer of frame and oldframe as usual. The Thunderbolt's arcs flicker
	// faster than its 10 Hz frames this way (entities.c cl_q1_arc_rate).
	int snap_frame;
} entity_t;

typedef enum dlight_type_e
{
    DLIGHT_SPHERE = 0,
    DLIGHT_SPOT
} dlight_type;

typedef enum dlight_spot_emission_profile_e
{
    DLIGHT_SPOT_EMISSION_PROFILE_FALLOFF = 0,
    DLIGHT_SPOT_EMISSION_PROFILE_AXIS_ANGLE_TEXTURE
} dlight_spot_emission_profile;

// "no explicit volumetric scale", i.e. fall back to the per-class cvar default
// in copy_light(). Negative so that 0 keeps its literal meaning of "this light
// lights the room and adds no fog glow at all".
//
// Lives here rather than beside light_poly_t in models.h because both the
// client (view.c, lightedit.c, dynamiclights.c) and the renderer need it, and
// refresh.h is the header they have in common.
#define LIGHT_VOLUMETRIC_SCALE_UNSET (-1.f)

typedef struct dlight_s {
    vec3_t  origin;
#if USE_REF == REF_GL
    vec3_t  transformed;
#endif
    vec3_t  color;
    float   intensity;
	float   radius;

    // Per-light volumetric scale, carried through add_dlights() onto the
    // light_poly_t. LIGHT_VOLUMETRIC_SCALE_UNSET (-1) = use the class default;
    // V_AddSphereLight sets that, so a caller only touches this to override.
    float   volumetric_scale;

    // A light that stays put in the map - placed with the light editor, or a
    // rerelease dynamic_light entity - rather than weapon fire or a flash. The
    // froxel fog keeps these on its long history with the map's own lights;
    // see partition_bmodel_lights() in vkpt main.c. Set by V_MarkLightFixture.
    bool    fixture;

    // Who this light is, frame to frame, for a light that MOVES but is still
    // one light (the Quake III skull lamps, client q3lamps.c). 0 = none: the
    // renderer goes by position (vkpt main.c add_dlights), which gives a moving
    // light a fresh ReSTIR reservoir whenever it crosses a quarter unit. Set by
    // V_SetLightId.
    uint32_t id;

    // A light the player carries - Doom 3's flashlight beam, a gun's flash
    // (client doom3.c) - whose shadow rays pass through the player's own body
    // and gun: Doom 3 drew no shadow of the player in his own view
    // (g_showPlayerShadow 0), and the beam starts inside his arms. Set by
    // V_SetLightCarried.
    bool    carried;

    // A light-editor light that MOVES - riding a Doom 3 light (a lift's lamp),
    // on a model's joint - and is not a fixture this frame: the froxel fog
    // shades it on its own (vkpt main.c partition_bmodel_lights, fog_medium.glsl
    // MOVING LIGHTS SHADED EXACTLY, pt_fog_dyn_exact) rather than in the
    // dynamic lights' random pick. Set by V_SetLightFogExact.
    bool    fog_exact;

    // VKPT light types support
    dlight_type light_type;
    // Spotlight options
    struct {
        // Spotlight emission profile
        dlight_spot_emission_profile emission_profile;
        // Spotlight direction
        vec3_t  direction;
        union {
            // Options for DLIGHT_SPOT_EMISSION_PROFILE_FALLOFF
            struct {
                // Cosine of angle of spotlight cone width (no emission beyond that)
                float   cos_total_width;
                // Cosine of angle of start of falloff (full emission below that)
                float   cos_falloff_start;
            };
            // Options for DLIGHT_SPOT_EMISSION_PROFILE_AXIS_ANGLE_TEXTURE
            struct {
                // Angle of spotlight cone width (no emission beyond that), in radians
                float   total_width;
                // Emission profile texture, indexed by 'angle / total_width'
                qhandle_t texture;
            };
        };
    } spot;

    // A sphere light that lights what is INSIDE it too, by this weight (vkpt
    // shader light_sampling.h A POINT INSIDE THE BALL): a lost soul's Flow
    // fire, whose face is inside its glow (vkpt flow.c LOST SOULS' FIRE). 0,
    // as every other: nothing inside is lit. Last, so that initialisers by
    // position leave it 0.
    float   inside;
} dlight_t;

typedef struct particle_s {
    vec3_t  origin;
    int     color;              // -1 => use rgba
    float   alpha;
    color_t rgba;
	float   brightness;
	float   radius;
    // [Q2RTX] Which view the particle belongs to: 0 = both, or
    // RF_FIRST_PERSON_FX (primary rays only) / RF_REFLECTION_FX (mirrors only),
    // the same split the muzzle flash makes. The path tracers honour it per
    // ray (pt_logic_particle); GL and SW are never sent RF_REFLECTION_FX ones.
    // EVERY writer must set it - r_particles is reused from frame to frame.
    int     flags;
    // [Q2RTX] How far it moved in the world since the previous frame, so that
    // origin - motion is where it was then: the motion vector Ray
    // Reconstruction's particle layer follows (pt_dlss_particle_layer 2).
    // 0 = held still. EVERY writer must set this too, for the same reason.
    vec3_t  motion;
} particle_t;

// A blood droplet drawn as real, shaded SPHERE GEOMETRY in the path tracer's
// geometry TLAS, instead of as a camera-facing quad in the effects pass.
//
// The difference is not cosmetic. Ordinary particles go through
// pt_logic_particle(), which is not a shading pass at all - it fetches a colour,
// applies a radial falloff and alpha-composites the result over the traced
// image. Nothing there has a normal or a BRDF, so a particle can never be lit,
// never casts a shadow and never appears in a reflection. These do all three.
//
// Behind cl_blood_spheres; built in src/refresh/vkpt/blood.c.
// A CEILING, not the budget. The budget is cl_blood_max, which is what sizes the
// staging memory (see vkpt_blood_slot_capacity) - so raising this alone costs
// nothing at all.
//
// It has to be a ceiling rather than the budget because g_no_janitor changed what
// the budget means. While splats faded after cl_blood_splat_life, 512 was a
// ROLLING WINDOW that emptied itself, and a big fight could paint all of it. With
// permanence nothing ever expires, so the same number became a lifetime total:
// the floor fills once, stays full, and from then on there is only ever room for
// the most recent monster. Permanence did not add blood, it froze the budget.
// 8192 since 2026-10-04: the menu goes to 5120 (512 held the blood of about two
// monsters), and 4096 silently clamped it. Arrays sized from this are a few
// hundred KB in all.
#define MAX_BLOOD_SPHERES 8192

typedef struct blood_sphere_s {
    // WHERE THIS DROPLET'S GEOMETRY LIVES, and it is stable for the droplet's
    // whole life. The renderer writes every droplet at slot * stride in the blood
    // section, so a droplet that has not changed still finds its own vertices
    // exactly where it left them and can skip regenerating entirely.
    //
    // A packed array cannot do this. CL_AllocParticle PREPENDS, so every new
    // droplet shifted every existing one by one array position, moved all their
    // geometry, and invalidated the whole cache - which is why the cost appeared
    // precisely while blood was landing and vanished the moment it stopped.
    int     slot;

    vec3_t  origin;
    vec3_t  prev_origin;        // last frame's origin - this IS the motion vector
    float   radius;
    int     color;              // palette index, -1 => use rgba
    color_t rgba;
    float   seed;               // per-droplet phase for the animated surface ripple

    // Splat shape.  A droplet in flight is a sphere (flatten 1, normal unused);
    // one that has hit something is an ellipsoid squashed along the surface
    // normal, which is what makes it read as stuck to the wall rather than
    // resting against it.  The renderer derives the tangential spread from
    // flatten, so a splat keeps roughly the volume the droplet had.
    vec3_t  normal;
    float   flatten;            // 1 = sphere; smaller = flatter against `normal`

    // Directionality. `tangent` is the impact direction projected into the
    // surface, and `stretch` elongates the splat along it - which is what turns
    // a round dot into a mark that shows which way the blood was travelling.
    // stretch 1 (or a zero tangent) is the round splat.
    vec3_t  tangent;
    float   stretch;

    // The half-extent ACROSS `tangent`, as a multiple of the same spread that
    // `stretch` multiplies.  1 is the droplet's own width.
    //
    // THIS USED TO BE DERIVED (`stretch - stretch_trail`, the impact's share of
    // the elongation) AND IT COULD NOT STAY THAT WAY.  A derived cross axis is
    // never more than the droplet's own width, so the mark could never be WIDER
    // across its travel than along it - and that is exactly the shape a
    // horizontal smear has the moment it starts running down a wall.  With the
    // two extents independent the slide can DEFORM the mark, drawing it out
    // downhill while it narrows across; before, all it could do was pivot a
    // fixed ellipse onto the new axis, which reads as a needle swinging round
    // rather than as blood running.
    //
    // See CL_BloodReshapeSlide: the re-expression at each committed turn is
    // AREA-PRESERVING, so a 2:1 bar turned ninety degrees becomes a round mark
    // of the same size rather than a 2:1 bar facing the other way.
    float   cross;

    // How much of `stretch` the pool picked up by SLIDING rather than by landing,
    // in the same units.  The renderer shifts the mesh back along `tangent` by
    // exactly that much, so the length a pool gains while running downhill trails
    // BEHIND it instead of growing forward as well - a smear being drawn rather
    // than a stretched blob being carried.
    //
    // The impact smear is deliberately not counted here: it belongs to the moment
    // of contact and stays centred on it.  0 for everything that never slid,
    // which is the great majority of splats, and they are byte-identical to
    // before this field existed.
    float   stretch_trail;

    // Rim clipping - eight nibbles giving how far the surface reaches in eight
    // directions around the splat, in tenths of the nominal rim radius.  See
    // cparticle_t::blood_rim for how it is measured; here it only trims the
    // outline, so a splat that landed at the edge of a ledge stops AT the edge
    // instead of hanging its far half out over the drop.
    //
    // 0xffffffff (BLOOD_RIM_FULL) takes the untouched path, so every splat away
    // from an edge generates byte-identical geometry to before this existed.  It
    // is quantized for the same reason the fade is: it feeds the geometry cache,
    // and anything that varies continuously there rebuilds the mesh every frame.
    uint32_t rim_support;

    // Blood DISSOLVING INTO WATER (see CL_BloodDissolve). `alpha` multiplies
    // pt_blood_splat_alpha, so 1 is an ordinary splat; `wobble` > 0 replaces
    // pt_blood_wobble for this splat and skips the world-unit lobe cap, which is
    // what lets a cloud spreading under the surface stay ragged as it grows.
    // Ordinary splats carry 1 and 0 and generate byte-identical geometry.
    float   alpha;
    float   wobble;
} blood_sphere_t;

/*
SURFACE BLOOD (cl_blood_film) - blood that has landed on the world, simulated by
the client as a thickness field on each surface (src/client/blood_film.c) and
handed over as one ready-made triangle list per TILE of that field.

The renderer draws a tile with the landed-splat material, so everything the
material reads has to be here: positions and the blood's DEPTH per vertex (0 at
the outline, 1 where it reads as a full pool - see cl_blood_film_full), and the
surface plane. A splat's material measures its thickness from its dome normals;
a film is flat, so it hands the depth over directly and its normals are the
plane's (write_film_geometry puts the depth in the spare half of each vertex's
custom field).

`slot` is stable for the tile's whole life; `version` changes whenever the
triangles do, which is what the renderer caches on. The renderer stores a tile in
as many CHUNKS of BLOOD_FILM_CHUNK_TRIS as it fills, out of cl_blood_film_tris
worth - the client keeps its tiles within that, counting the same way
(BLOOD_FILM_CHUNKS). Both renderers take these through blood.c, so neither
backend has any film-specific code.
*/
// cl_blood_film_tiles' ceiling. A tile averages ~530 triangles, so this has to be
// ~1/500 of the most triangles (MAX_BLOOD_FILM_CHUNKS) or that most could never
// be filled: at 1024 the 1M-triangle ceiling stopped at ~600K. ~4.6 KB of state a
// tile on the client, a few bytes in the renderer.
#define MAX_BLOOD_FILM_TILES    2048
// Triangles a tile may hand over. A 16x16-cell tile is 2 triangles per cell
// of full pool and, at cl_blood_film_detail 2, up to 16 where the outline crosses
// a cell - a typical tile lands between 300 and 1200. The rare tile past this cap
// is meshed coarser or truncated (cl_blood_film_stats counts both).
#define BLOOD_FILM_TILE_TRIS    2048

// The renderer's unit of film storage, and how many a tile of n triangles takes.
#define BLOOD_FILM_CHUNK_TRIS   256
#define BLOOD_FILM_CHUNKS(n)    (((n) + BLOOD_FILM_CHUNK_TRIS - 1) / BLOOD_FILM_CHUNK_TRIS)
#define MAX_BLOOD_FILM_CHUNKS   4096

// cl_blood_film_tris: film triangles the blood section holds, all tiles together.
// 256K is ~45 MB of primitives (and as much again on the GPU), and holds about
// 450 typical tiles. Both sides register it, so both need the default.
//
// WHAT MORE COSTS (g_no_janitor: blood only goes when this runs low). The blood
// BLAS is rebuilt on every frame the section changes - a fight, blood flowing -
// and measured ~0.23 ms per 256K triangles on top of a 0.3 ms base (D3D12,
// 2026-11-06: 1.13 ms at ~957K). Settled blood reuses its BLAS and costs nothing.
// Each 256K is also ~43 MB more on each side - and on the CPU side twice that again
// in upload staging (one shadow-sized buffer per frame in flight, both backends),
// so ~130 MB of system memory and ~43 MB of VRAM (2026-11-14, sizeof(VboPrimitive)
// 128 + positions 36). cl_blood_film_tiles has to rise with it (~1 tile per 500
// triangles) or the tiles run out first.
//
// 1M is Matt's (2026-11-20; was 256K): by the figures above ~170 MB of VRAM and
// ~520 MB of system memory while cl_blood_film is on, and ~1.1 ms of BLAS
// rebuild on a frame the section changes. 0 film cost while cl_blood_film is 0.
#define BLOOD_FILM_TRIS_DEFAULT "1048576"

typedef struct {
    vec3_t  pos;
    float   depth;      // 0 at the outline .. 1 full pool
} blood_film_vert_t;

typedef struct blood_film_s {
    int                      slot;      // 0 .. MAX_BLOOD_FILM_TILES-1
    uint32_t                 version;   // bumped whenever verts change
    int                      num_tris;
    const blood_film_vert_t  *verts;    // 3 * num_tris
    vec3_t                   plane;     // the surface's normal
    int                      color;     // as blood_sphere_t
    color_t                  rgba;
    float                    alpha;     // multiplies pt_blood_splat_alpha
    float                    seed;      // ripple phase
} blood_film_t;

// The rim encoding, shared because the client measures it and the renderer
// consumes it. Eight directions around the splat, each a reach in TENTHS of the
// nominal rim radius - so 10 is exactly the rim, 15 covers the outward lobes
// pt_blood_wobble adds, and 0 is "no surface at all this way".
#define BLOOD_RIM_SAMPLES   8
#define BLOOD_RIM_FULL      0xffffffffu
#define BLOOD_RIM_SCALE     10.0f

typedef struct lightstyle_s {
    float           white;          // highest of RGB
    vec3_t          rgb;            // 0.0 - 2.0
} lightstyle_t;

#ifdef USE_SMALL_GPU
#define MAX_DECALS 2
#else
#define MAX_DECALS 50
#endif
typedef struct decal_s {
    vec3_t pos;
    vec3_t dir;
    float spread;
    float length;
    float dummy;
} decal_t;

// passes information back from the RTX renderer to the engine for various development maros
typedef struct ref_feedback_s {
	int         viewcluster;
	int         lookatcluster;
	int         num_light_polys;
	int         resolution_scale;

	/* Presents performed for the last rendered frame: 1 normally, or the frame
	   generation multiplier (2..6) when DLSS-G is running. The FPS readout counts
	   RENDERED frames, so it needs this to report what reached the display. */
	int         presented_frames;

	char        view_material[MAX_IMAGE_PATH];
	char        view_material_override[MAX_IMAGE_PATH];
    int         view_material_index;

	/* The geometry the crosshair is on, for the material system's per-surface
	   instances. view_prim_instance_hash names the connected group of BSP faces
	   under the crosshair - on a brush entity too, whose inline model (*N) is
	   then view_brush_model - or - view_on_model - the placed model there by
	   where it stands (MAT_EntityInstanceHash, view_model_origin); 0 when there
	   is neither: the gun in hand or nothing at all. See `mat create_instance`. */
	uint32_t    view_prim_instance_hash;
	bool        view_on_model;
	vec3_t      view_model_origin;
	int         view_brush_model;   // 0 = none
	// how far off the crosshair's surface is (1e30 the sky): 'mat' takes a
	// Doom 3 effect in front of it instead (transparency.c MAT_PickEffectQuad)
	float       view_distance;

	vec3_t      hdr_color;
	float       adapted_luminance;
} ref_feedback_t;

// The fog medium for this frame, built by the client in src/client/mapfog.c.
// A map's authored fog keys give it its SHAPE and colour only - the densities
// are normalised to a peak of 1, so how bright the fog renders is decided by
// the pt_fog_scale_* knobs alone and the same setting looks the same on every
// map. A map with no fog keys gets a flat medium of density 1 (no_map_fog), white
// - which the renderer turns the colour of the map's own sky (pt_fog_sky_color).
typedef struct {
    int     mode;               // the renderer's fog_mode; 3 whenever cl_fog is on

    float   density;            // plain distance fog, normalised
    vec3_t  color;

    float   hf_density;         // altitude-banded fog, normalised
    float   hf_falloff;
    float   hf_start_z;         // world Z of the TOP of the band
    float   hf_end_z;           // world Z of the BOTTOM; always below start
    vec3_t  hf_start_color;
    vec3_t  hf_end_color;
    float   hf_color_start_z;   // the colour is hf_start_color at this world Z
    float   hf_color_end_z;     // and hf_end_color at this one
    bool    color_layers;       // each fog in its own colour by its share (cl_fog_rerelease)
    bool    no_map_fog;         // the map has no fog of its own: the default medium above
} mapfog_params_t;

/* THE RENDERER-SIDE ACCESSOR FOR THE ABOVE, DECLARED HERE ON PURPOSE.

   It is defined in src/client/mapfog.c and was declared ONLY in
   src/client/client.h, which the refresh modules do not include. god_rays.c
   calls it at three sites and therefore called it with NO PROTOTYPE, which MSVC
   reported as:

     god_rays.c(460): warning C4013: 'CL_GetMapFog' undefined;
                      assuming extern returning int

   That is not cosmetic. The function returns `bool`, which the Microsoft x64
   ABI passes in AL with THE UPPER 24 BITS OF EAX UNDEFINED. An unprototyped
   caller assumes `int` and tests the whole of EAX, so a `false` can read as
   true (or a `true` be corrupted) depending on whatever last used that
   register. The result is a BOOLEAN that flips for reasons unrelated to the
   fog - and vkpt_froxel_enabled() is exactly such a boolean, gating ONLY the
   froxel grid: when it reads false the grid's passes are skipped and
   god_rays_filter reads a stale/empty integrated volume, i.e. ALL the map fog
   disappears at once while the per-pixel march stays correct.

   Declaring it next to the struct it fills gives every refresh TU the real
   signature. client.h keeps its identical declaration; the two agree. */
bool CL_GetMapFog(mapfog_params_t *out);

// The rerelease's fog as KEX draws it - the authored values, not normalised,
// under KEX's rules, with trigger_fog's fades - for the software renderer's
// analytic fog (src/client/mapfog.c CL_GetMapFogKEX). q2repro's
// src/refresh/shader.c has the formulas these feed.
typedef struct {
    float   density;            // fog_density; the shader uses density / 64
    vec3_t  color;              // fog_color
    float   sky_factor;         // fog_sky_factor
    float   hf_density;         // heightfog_density; 0 = no height fog
    float   hf_falloff;
    float   hf_ref_z;           // heightfog_start_dist as authored
    vec3_t  hf_start_color;
    vec3_t  hf_end_color;
    float   hf_color_start_z;   // the colour is hf_start_color at this world Z
    float   hf_color_end_z;     // and hf_end_color at this one
} mapfog_kex_t;

bool CL_GetMapFogKEX(mapfog_kex_t *out);

typedef struct refdef_s {
    int         x, y, width, height;// in virtual screen coordinates
    float       fov_x, fov_y;
    vec3_t      vieworg;
    vec3_t      viewangles;
    vec4_t      blend;          // rgba 0-1 full screen blend
    float       time;               // time is uesed to auto animate
    int         rdflags;            // RDF_UNDERWATER, etc

    byte        *areabits;          // if not NULL, only areas with set bits will be drawn

    lightstyle_t    *lightstyles;   // [MAX_LIGHTSTYLES]

    int         num_entities;
    entity_t    *entities;

    int         num_dlights;
    dlight_t    *dlights;

    int         num_particles;
    particle_t  *particles;

    int             num_blood_spheres;
    blood_sphere_t  *blood_spheres;

    int                 num_blood_films;    // cl_blood_film - see blood_film_t
    const blood_film_t  *blood_films;

    // [Q2RTX] textured quads with corners of their own (r_quad_t): Doom 3's
    // particles and decals (client/doom3.c). The RTX renderers' sprite pass.
    int                 num_quads;
    const struct r_quad_s *quads;

    // [Q2RTX] Doom 3's map lights as the game has them now (client/doom3.c LIVE
    // LIGHTS): per bsp_t.d3lights entry, rgb against its _color - 0 off, 1 as
    // it spawned. A face standing for one (mface_t.d3light) glows by it, and
    // so does the light it casts. NULL: every one at 1.
    int                 num_d3_lights;
    const float         *d3_lights;     // [num_d3_lights * 3]

    // [Q2RTX] the lights that show Doom 3's spectrum glows (client/doom3.c
    // SPECTRUM LIGHTS' REACH), [num_d3_spectrum_lights * 8]: origin xyz, the
    // spectrum, half-size xyz, its level against its spectrum's (0..1). A glow
    // of the spectrum shows only within their reach. 0: everywhere, as its
    // style says.
    int                 num_d3_spectrum_lights;
    const float         *d3_spectrum_lights;

    // [Q2RTX] Doom 3's flashlight as a glowing lens (client/doom3.c
    // d3_flashlight_emissive, GitHub #46): the view weapon's lens
    // (models/items/flashlight/bulb) is a light, its two triangles shining
    // this much straight ahead in all - Doom 3's light as lit now - toward
    // d3_lens_dir (vkpt main.c d3_lens_lights). 0 0 0: none.
    vec3_t              d3_lens_glow;
    vec3_t              d3_lens_dir;

    int         decal_beg;
    int         decal_end;
    decal_t     decal[MAX_DECALS];

	ref_feedback_t feedback;
} refdef_t;

typedef enum {
    QVF_ACCELERATED     = (1 << 0),
    QVF_GAMMARAMP       = (1 << 1),
    QVF_FULLSCREEN      = (1 << 2)
} vidFlags_t;

typedef struct {
    int         width;
    int         height;
    vidFlags_t  flags;
} refcfg_t;

extern refcfg_t r_config;

typedef struct {
    int left, right, top, bottom;
} clipRect_t;

typedef enum {
    IF_NONE         = 0,
    IF_PERMANENT    = (1 << 0),
    IF_TRANSPARENT  = (1 << 1),
    IF_PALETTED     = (1 << 2),
    IF_UPSCALED     = (1 << 3),
    IF_SCRAP        = (1 << 4),
    IF_TURBULENT    = (1 << 5),
    IF_REPEAT       = (1 << 6),
    IF_NEAREST      = (1 << 7),
    IF_OPAQUE       = (1 << 8),
    IF_SRGB         = (1 << 9),
    IF_FAKE_EMISSIVE= (1 << 10),
    IF_EXACT        = (1 << 11),
    IF_NORMAL_MAP   = (1 << 12),
    IF_BILERP       = (1 << 13), // always lerp, independent of bilerp_pics cvar
    IF_NO_MIPMAPS   = (1 << 14), // upload mip 0 only; for images drawn 1:1 and replaced every frame
    IF_HEIGHT_MAP   = (1 << 15), // POM height map: mips hold the MAXIMUM of the texels below, not the average

    // Image source indicator/requirement flags
    IF_SRC_BASE     = (0x1 << 16),
    IF_SRC_GAME     = (0x2 << 16),
    IF_SRC_MASK     = (0x3 << 16),

    IF_VIDEO        = (1 << 18), // a cinematic frame: SDR video, given its own SDR->HDR curve (ui_hdr_video_gamma)
} imageflags_t;

// Shift amount for storing fake emissive synthesis threshold
#define IF_FAKE_EMISSIVE_THRESH_SHIFT  20

typedef enum {
    IT_PIC,
    IT_FONT,
    IT_SKIN,
    IT_SPRITE,
    IT_WALL,
    IT_SKY,

    IT_MAX
} imagetype_t;

typedef enum ref_type_e
{
    REF_TYPE_NONE = 0,
    REF_TYPE_GL,
    REF_TYPE_VKPT,
    REF_TYPE_SW,
    // the D3D12 path tracer (vid_rtx 3). Not REF_TYPE_VKPT: the client's
    // "== REF_TYPE_VKPT" branches are what only Vulkan has (Flow, frame
    // generation, dynamic resolution, the world-less player setup view); what
    // both path tracers share asks CL_PathTraced() (client.h).
    REF_TYPE_D3D12
} ref_type_t;

// called when the library is loaded
extern ref_type_t  (*R_Init)(bool total);

// called before the library is unloaded
extern void        (*R_Shutdown)(bool total);

// All data that will be used in a level should be
// registered before rendering any frames to prevent disk hits,
// but they can still be registered at a later time
// if necessary.
//
// EndRegistration will free any remaining data that wasn't registered.
// Any model_s or skin_s pointers from before the BeginRegistration
// are no longer valid after EndRegistration.
//
// Skins and images need to be differentiated, because skins
// are flood filled to eliminate mip map edge errors, and pics have
// an implicit "pics/" prepended to the name. (a pic name that starts with a
// slash will not use the "pics/" prefix or the ".pcx" postfix)
extern void    (*R_BeginRegistration)(const char *map);
qhandle_t R_RegisterModel(const char *name);
// for a model only R_DrawModel2D draws (models.c): kept out of the path tracer's
// decision to compile the Quake III code in
qhandle_t R_RegisterModel2D(const char *name);
qhandle_t R_RegisterImage(const char *name, imagetype_t type,
                          imageflags_t flags, int *err_p);
qhandle_t R_RegisterRawImage(const char *name, int width, int height, byte* pic, imagetype_t type,
                          imageflags_t flags);
void R_UnregisterImage(qhandle_t handle);

extern void    (*R_SetSky)(const char *name, float rotate, int autorotate, const vec3_t axis);
extern void    (*R_EndRegistration)(void);

#define R_RegisterPic(name)     R_RegisterImage(name, IT_PIC, IF_PERMANENT | IF_SRGB, NULL)
#define R_RegisterPic2(name)    R_RegisterImage(name, IT_PIC, IF_SRGB, NULL)
#define R_RegisterFont(name)    R_RegisterImage(name, IT_FONT, IF_PERMANENT | IF_SRGB, NULL)
#define R_RegisterSkin(name)    R_RegisterImage(name, IT_SKIN, IF_SRGB, NULL)

extern void    (*R_RenderFrame)(refdef_t *fd, int waterLevel);
extern void    (*R_LightPoint)(const vec3_t origin, vec3_t light);

extern void    (*R_ClearColor)(void);
extern void    (*R_SetAlpha)(float clpha);
extern void    (*R_SetAlphaScale)(float alpha);
extern void    (*R_SetColor)(uint32_t color);
extern void    (*R_SetClipRect)(const clipRect_t *clip);
float   R_ClampScale(cvar_t *var);
extern void    (*R_SetScale)(float scale);
extern void    (*R_DrawChar)(int x, int y, int flags, int ch, qhandle_t font);
extern int     (*R_DrawString)(int x, int y, int flags, size_t maxChars,
                     const char *string, qhandle_t font);  // returns advanced x coord
bool R_GetPicSize(int *w, int *h, qhandle_t pic);   // returns transparency bit
extern void    (*R_DrawPic)(int x, int y, qhandle_t pic);
extern void    (*R_DrawStretchPic)(int x, int y, int w, int h, qhandle_t pic);
// a pic w x h centred on (cx, cy), turned clockwise by angle radians
extern void    (*R_DrawRotatedPic)(float cx, float cy, float w, float h, float angle, qhandle_t pic);
// part of a pic - texture coordinates s1,t1 to s2,t2 (0..1 across the whole
// image) - stretched over x, y, w, h; floats, so a 640x480 layout scaled to
// the screen keeps its sub-pixel places. Quake III's menu fonts are drawn
// with it (client/ui/q3sp.c).
extern void    (*R_DrawStretchSubPic)(float x, float y, float w, float h,
                                      float s1, float t1, float s2, float t2, qhandle_t pic);
// A MODEL DRAWN INTO THE 2D LAYER, as Quake III's CG_Draw3DModel drew its HUD
// icons with cg_draw3dIcons (client/hud_q3.c): the head, the ammo box, the
// armor. (ent) stands in a camera of its own at the origin looking down +X
// (+Y left, +Z up) - its origin, angles, model, skinnum and frame; (fov_x,
// fov_y) in degrees across the box x, y, w, h, which it is not clipped to. Lit
// by Quake III's fixed light for a scene with no world, its skins' colour only.
// false: not drawn - draw the 2D icon. NULL where the renderer has none (GL,
// software).
extern bool    (*R_DrawModel2D)(float x, float y, float w, float h,
                                float fov_x, float fov_y, const entity_t *ent);
// the box frame 0 of a model fits in, for framing it in R_DrawModel2D; false
// for a model it can't measure. NULL with R_DrawModel2D.
extern bool    (*R_ModelBounds)(qhandle_t model, vec3_t mins, vec3_t maxs);
extern void    (*R_TileClear)(int x, int y, int w, int h, qhandle_t pic);
extern void    (*R_DrawFill8)(int x, int y, int w, int h, int c);
extern void    (*R_DrawFill32)(int x, int y, int w, int h, uint32_t color);

// video mode and refresh state management entry points
extern void    (*R_BeginFrame)(void);
extern void    (*R_EndFrame)(void);
extern void    (*R_ModeChanged)(int width, int height, int flags, int rowbytes, void *pixels);

// add decal to ring buffer
extern void    (*R_AddDecal)(decal_t *d);

extern bool    (*R_InterceptKey)(unsigned key, bool down);
extern bool    (*R_IsHDR)(void);

// NVIDIA Reflex: blocks until the driver judges this frame should begin. Called at the
// top of the client frame, BEFORE input is sampled - that ordering is what turns it
// into a latency reduction rather than just a frame limiter. NULL on renderers that
// do not implement it.
extern void    (*R_LatencySleep)(void);

// Sound off the walls, traced on the GPU for client/sound/steamaudio.c: one
// run of Steam Audio's reflection simulation, and the ways round corners
// (see refresh/vkpt/sound_trace.c). Everything is in Steam Audio's space, in
// metres.
typedef struct {
    int             num_verts, num_tris;
    const float     *verts;         // 3 per vertex
    const int       *tris;          // 3 per triangle
    const int       *mats;          // per triangle, into the materials
} r_sound_mesh_t;

// A corner of the world that sound bends round: R_SOUND_EDGE_FLOATS per edge,
// its start (3) and length (1); which way it runs (3, unit) and its wedge
// index (1): the open space round it is that many half turns, between 1 and 2
// for a corner that sticks out; the way one of its two faces goes off from it
// (3, unit), and 0; and that face's normal, out into the open (3), and 0.
#define R_SOUND_EDGE_FLOATS         16

typedef struct {
    unsigned        key;            // a new key is a new scene, built on its first run
    int             num_meshes;
    const r_sound_mesh_t *meshes;
    int             num_edges;
    const float     *edges;         // R_SOUND_EDGE_FLOATS each, the world's only
} r_sound_geom_t;

// What a diffraction query finds, R_SOUND_DIFFRACTION_FLOATS per query: the
// energy per band (3) that comes round the edges, against a free field at the
// shortest way's length; that length (1), 0 for no way round; the way it comes
// from (3), the energy-weighted sum of unit vectors from the listener to the
// edges, shorter as they disagree; and 1 when the listener sees the point, in
// which case the rest is 0.
#define R_SOUND_DIFFRACTION_FLOATS  8

typedef struct {
    int             mesh;
    float           transform[3][4];    // to the world, row-major
} r_sound_instance_t;

typedef struct {
    const r_sound_geom_t *geom;
    int             num_instances;  // the meshes where they are, the world among them
    const r_sound_instance_t *instances;
    int             num_materials;
    const float     (*materials)[4];    // absorption low, mid, high; scattering
    float           listener[3];
    int             num_sources;
    const float     *sources;       // 3 per source
    int             num_rays, num_bounces;
    float           duration;       // seconds a path may last
    float           min_distance;   // nearer to a wall than this, a source is not heard off it
    unsigned        seed;           // different every run
    int             num_channels, num_bins;
    float           *const *fields; // per source, [channel][band][bin], written whole

    // The way round the edges from the listener to each point, as well or
    // instead (num_sources 0).
    int             num_queries;
    const float     *queries;       // 3 per query
    float           *diffraction;   // R_SOUND_DIFFRACTION_FLOATS per query, written whole
} r_sound_trace_t;

// Runs on the calling thread and waits for the GPU. NULL `trace` asks only
// whether it could. False, and why, when it cannot; NULL on renderers that
// never can.
extern bool    (*R_SoundTrace)(const r_sound_trace_t *trace, const char **why);

// What NVIDIA Flow makes of an explosion (refresh/vkpt/flow.c).
typedef enum {
    R_FLOW_FIRE,        // a fireball that burns out into smoke
    R_FLOW_PLASMA,      // the BFG's green flash
    R_FLOW_BUBBLES,     // under water: foam that rises to `surface`
    R_FLOW_RAIL,        // the railgun's trail, an R_FLOW_BEAM: a blue spiral round a line of smoke
    R_FLOW_HEATBEAM,    // the plasma beam, an R_FLOW_BEAM given every frame it is on, by `key`:
                        // a hot core in place of its model, yellow rings of heat running out
                        // along it, and a hot spot where it `hit`s
    R_FLOW_STYLES
} r_flow_style_t;

// How an effect puts its gas into NVIDIA Flow.
typedef enum {
    R_FLOW_BURST,       // an explosion: a moment's emission at `origin`
    R_FLOW_TRAIL,       // a moving source, the same `key` every frame it is
                        // there; it stops the first frame it is not given
    R_FLOW_BEAM,        // a moment's emission along `origin` to `end` - but
                        // R_FLOW_HEATBEAM's is a TRAIL's: the same `key`
                        // every frame, gone the first frame it is not given
    R_FLOW_BLAST,       // the BFG's blast at `origin`: puffs, lumps and jets
                        // of plasma thrown out as far as `reach` lets them
    R_FLOW_BURN,        // something on fire (R_FLOW_FIRE): flames over the box
                        // `origin` (its mins) to `end` (its maxs), as hot as
                        // `scale` - 1 burning, toward 0 going out into smoke;
                        // the same `key` every frame it burns, as a TRAIL's,
                        // and it stops the first frame it is not given
    R_FLOW_SOUL,        // DOOM 3: a lost soul's fire (client/doom3.c LOST
                        // SOULS' FIRE), given every frame it burns, by `key`,
                        // as a trail is: a fire jet, as R_FLOW_JET's -
                        // `origin` its nozzle (out of the back of its skull),
                        // `axis`, `half`, `speed` and `thickness` as a jet's -
                        // with its light at `end` (the skull's middle, its
                        // flame joint, so its face is lit). Only on a Doom 3
                        // map; `style`
                        // and `scale` unused but for the checks every emit
                        // has (R_FLOW_FIRE, 1)
    R_FLOW_STEAM,       // DOOM 3: a vent blowing steam (client/doom3.c VENT
                        // STEAM), given every frame it blows, by `key`, as a
                        // trail is: out of the box round `origin` - `axis[0]`
                        // the way it blows, `half` its half size along each
                        // axis - at `speed` units/s, `thickness` how much
                        // steam (1 as tuned), `tint` its colour. Only on a
                        // Doom 3 map; `style` and `scale` as R_FLOW_SOUL's
    R_FLOW_JET,         // DOOM 3: a fire jet (client/doom3.c FIRE JETS), given
                        // every frame it burns, by `key`: its nozzle at
                        // `origin`, burning along `axis[0]` (unit axes, as
                        // R_FLOW_STEAM's) for half[0] units, half[1] wide each
                        // way at the nozzle and half[2] at the tip, out at
                        // `speed` units/s; `thickness` how much (1 as tuned).
                        // Its fire burns into smoke. Only on a Doom 3 map;
                        // `style` and `scale` as R_FLOW_SOUL's
} r_flow_kind_t;

/*
FLOW EDIT (client/flowedit.c). Matt, 2026-12-04, of one of mars_city2's fire
jets: "I would like to make this flame a little smaller without effecting the
other flow fire that is everywhere else ... if I point my cross hair at a flow
effect and type "flow edit" in the console it will take me to UI similar to
mat author where I can adjust the invidual values of the simulation for that
instance". One emitter's own settings, in place of the shared cvars it would
read: value[i] wherever bit i of `set` is on. The first R_FLOW_TUNE_KIND0 are
every kind's and are the client's to apply to the emit it gives (its size,
amount, speed); the rest are the kind's own and are vkpt flow.c's, which reads
them where it read the cvar named beside each. All 0 (no bit set): the cvars,
as before.
*/
#define R_FLOW_TUNES    32
typedef struct {
    unsigned        set;
    float           value[R_FLOW_TUNES];
} r_flow_tune_t;

enum {
    R_FLOW_TUNE_SIZE,           // half[] x this (the client)
    R_FLOW_TUNE_LENGTH,         // half[0] x this
    R_FLOW_TUNE_WIDTH,          // half[1], half[2] x this
    R_FLOW_TUNE_AMOUNT,         // thickness x this
    R_FLOW_TUNE_SPEED,          // speed x this
    // MARCH RESOLUTION (vkpt shader/flow.h FLOW_LAYER_RES_CLASS): the share of
    // the render resolution, each way, this effect's gas is marched at - 1,
    // 0.75, 0.5, 0.25 - the map's flow edit setting for every effect of its
    // kind, as a layer's gas is all of them (vkpt flow.c flow_layer_res_class);
    // not set: pt_flow_d3_*_res
    R_FLOW_TUNE_RES,
    // the size of the cells its gas is simulated on, in world units - the map's
    // for every effect of its kind, as the resolution (vkpt flow.c
    // flow_layer_cell_size); not set: pt_flow_d3_jet_cell_size, _steam_cell_size
    R_FLOW_TUNE_CELL,
    // above 0: the resolution above (or the cvar's) is halved, down to 0.25,
    // while the flow march is over pt_flow_res_dynamic_ms - the map's for every
    // effect of its kind, as the resolution (vkpt flow.c DYNAMIC MARCH
    // RESOLUTION); not set or 0: never
    R_FLOW_TUNE_DYNAMIC,
    // THIS effect's own march resolution, 1, 0.75, 0.5, 0.25 (flow edit "its
    // res"): where its gas is on the screen, its layer is marched at this and
    // not at the layer's (vkpt flow.c MARCH RESOLUTION BY PLACE) - a fire jet's
    R_FLOW_TUNE_OWN_RES,
    R_FLOW_TUNE_KIND0
};

// R_FLOW_JET's own
enum {
    R_FLOW_TUNE_JET_TONGUES = R_FLOW_TUNE_KIND0,    // pt_flow_d3_jet_tongues
    R_FLOW_TUNE_JET_HOLD,           // pt_flow_d3_jet_hold
    R_FLOW_TUNE_JET_LUMPS,          // pt_flow_d3_jet_lumps
    R_FLOW_TUNE_JET_COUPLE,         // pt_flow_d3_jet_couple
    R_FLOW_TUNE_JET_FLAME,          // pt_flow_d3_jet_flame
    R_FLOW_TUNE_JET_SLOW,           // pt_flow_d3_jet_slow
    R_FLOW_TUNE_JET_SWAY,           // pt_flow_d3_jet_sway
    R_FLOW_TUNE_JET_FLICKER,        // pt_flow_d3_jet_flicker
    R_FLOW_TUNE_JET_SURGE,          // pt_flow_d3_jet_surge
    R_FLOW_TUNE_JET_TEMPERATURE,    // pt_flow_d3_jet_temperature
    R_FLOW_TUNE_JET_FUEL,           // pt_flow_d3_jet_fuel
    R_FLOW_TUNE_JET_EXIT,           // pt_flow_d3_jet_exit
    R_FLOW_TUNE_JET_ROOT,           // pt_flow_d3_jet_root
    R_FLOW_TUNE_JET_LIGHT,          // pt_flow_d3_jet_light
    R_FLOW_TUNE_JET_PUFFS,          // pt_flow_d3_jet_puffs (pt_flow_d3_jet_roar 0)
    R_FLOW_TUNE_JET_SPEED,          // pt_flow_d3_jet_speed (pt_flow_d3_jet_roar 0)
    R_FLOW_TUNE_JET_SMOKE,          // pt_flow_d3_jet_smoke (pt_flow_d3_jet_roar 0)
    R_FLOW_TUNE_JET_END
};

// R_FLOW_STEAM's own, a vent's
enum {
    R_FLOW_TUNE_VENT_STRIPS = R_FLOW_TUNE_KIND0,    // pt_flow_d3_steam_strips
    R_FLOW_TUNE_VENT_GAP,           // pt_flow_d3_steam_gap
    R_FLOW_TUNE_VENT_GUST,          // pt_flow_d3_steam_gust
    R_FLOW_TUNE_VENT_COUPLE,        // pt_flow_d3_steam_couple
    R_FLOW_TUNE_VENT_SMOKE,         // pt_flow_d3_steam_smoke
    R_FLOW_TUNE_VENT_FLUTTER,       // pt_flow_d3_steam_flutter
    R_FLOW_TUNE_VENT_EXPAND,        // pt_flow_d3_steam_expand
    R_FLOW_TUNE_VENT_PUFF,          // pt_flow_d3_steam_puff
    R_FLOW_TUNE_VENT_WIND,          // pt_flow_d3_steam_wind
    R_FLOW_TUNE_VENT_WIND_FROM,     // pt_flow_d3_steam_wind_from
    R_FLOW_TUNE_VENT_WIND_REACH,    // pt_flow_d3_steam_wind_reach
    R_FLOW_TUNE_VENT_WIND_COUPLE,   // pt_flow_d3_steam_wind_couple
    R_FLOW_TUNE_VENT_END
};

// R_FLOW_STEAM's own, a pipe's blast (`blast`)
enum {
    R_FLOW_TUNE_BLAST_PUFFS = R_FLOW_TUNE_KIND0,    // pt_flow_d3_steam_blast_puffs
    R_FLOW_TUNE_BLAST_HOLD,         // pt_flow_d3_steam_blast_hold
    R_FLOW_TUNE_BLAST_SPEED,        // pt_flow_d3_steam_blast_speed
    R_FLOW_TUNE_BLAST_SLOW,         // pt_flow_d3_steam_blast_slow
    R_FLOW_TUNE_BLAST_EXPANSION,    // pt_flow_d3_steam_blast_expansion
    R_FLOW_TUNE_BLAST_SMOKE,        // pt_flow_d3_steam_blast_smoke
    R_FLOW_TUNE_BLAST_COUPLE,       // pt_flow_d3_steam_blast_couple
    R_FLOW_TUNE_BLAST_SWAY,         // pt_flow_d3_steam_blast_sway
    R_FLOW_TUNE_BLAST_FLICKER,      // pt_flow_d3_steam_blast_flicker
    R_FLOW_TUNE_BLAST_END
};

// R_FLOW_SOUL's own - one setting for every lost soul on the map (client/
// flowedit.c: souls fly about, so there is no one place to keep one's own). A
// soul's fire is a fire jet (vkpt flow.c LOST SOULS' FIRE): R_FLOW_JET's
// settings first (R_FLOW_TUNE_JET_*, the same pt_flow_d3_jet_* cvars, but its
// heat and flame core pt_flow_d3_soul_temperature and _flame) but the jet's
// light, then these
enum {
    R_FLOW_TUNE_SOUL_LIGHT = R_FLOW_TUNE_JET_END,   // pt_flow_d3_soul_glow
    R_FLOW_TUNE_SOUL_BRIGHTNESS,    // pt_flow_d3_soul_brightness: its flame's glow, every soul's layer
    R_FLOW_TUNE_SOUL_RISE,          // pt_flow_d3_soul_rise: pushed up as it leaves, units/s
    R_FLOW_TUNE_SOUL_BACK,          // the client's: d3_soul_fire_back, how far behind the joint its fire is
    R_FLOW_TUNE_SOUL_END
};

typedef struct {
    r_flow_kind_t   kind;
    r_flow_style_t  style;
    vec3_t          origin;
    vec3_t          end;        // R_FLOW_BEAM
    float           scale;      // 1 is a rocket's explosion, the BFG ball, a laser, its blast
    float           surface;    // R_FLOW_BUBBLES: the height of the water above
    int             key;        // R_FLOW_TRAIL, R_FLOW_HEATBEAM, R_FLOW_BURN: which source this is
    // R_FLOW_TRAIL of fire: smoke and no flame - a grenade's, where the rest
    // are a rocket's. R_FLOW_BURN: a wisp of smoke and no flame - a gib the
    // railgun blew off
    bool            smoke_only;
    // R_FLOW_TRAIL of fire with smoke_only: a Quake lava ball's - a rocket's
    // smoke, all the way, with the grenade's lift and no flame
    bool            lava;
    // R_FLOW_HEATBEAM: `end` is on something the beam burns - not the sky,
    // not the end of its range
    bool            hit;
    // R_FLOW_HEATBEAM, when drawn: if not NULL, set to the stretch of the
    // beam its core takes the place of the model on, in units from `origin`
    // toward `end` - [0] from, [1] to. The caller draws the rest its own way.
    float           *stretch;
    // R_FLOW_HEATBEAM: who sees it - everyone (R_FLOW_VIEW_ALL), or, for your
    // own beam in first person, given twice: the camera and anything seen
    // through glass (R_FLOW_VIEW_FIRST_PERSON, down the barrel), or a mirror
    // (R_FLOW_VIEW_MIRROR, from the gun your body holds) - the beam's model's
    // RF_WEAPONMODEL and RF_VIEWERMODEL.
    int             view;
    // R_FLOW_BURN: how much of each flame is its white-hot heart, 0 to 1;
    // 0 takes pt_flow_burn_flame's
    float           core;
    // R_FLOW_BURN: the plasma beam's own fire where it hits a wall. With
    // pt_flow_heatbeam_trails 0 it burns only where the beam is, not all along
    // the way it was swept since Flow's last step.
    bool            beam_fire;
    // R_FLOW_BLAST: how far gas may go from `start` along the unit `dir`
    // before the world stops it, up to `distance`; called during R_FlowEmit
    // only. NULL lets it go anywhere.
    float           (*reach)(const vec3_t start, const vec3_t dir, float distance);
    // R_FLOW_BURST of fire: its own radius (below). R_FLOW_STEAM, R_FLOW_JET,
    // R_FLOW_SOUL: how much it gives, 1 as tuned; and a vent's steam's colour,
    // brightest channel 1
    float           radius;
    float           thickness;
    vec3_t          tint;
    // R_FLOW_STEAM: the vent's frame, unit axes (axis[0] out of it), its half
    // size along each, and how fast it blows, units/s. R_FLOW_JET: the same
    // frame; `half` its length, nozzle and tip (above); its speed. R_FLOW_SOUL:
    // its flame joint's frame, and `half` the box its flames are in
    vec3_t          axis[3];
    vec3_t          half;
    float           speed;
    // R_FLOW_STEAM: a pipe's high-pressure blast, not a vent (vkpt flow.c A
    // STEAM BLAST): `half` its length, nozzle and tip as R_FLOW_JET's, `speed`
    // how fast it leaves the pipe
    bool            blast;
    // R_FLOW_BURST of fire with a `radius` (above): its own ball of gas that
    // many units across, thrown out at `expansion` units/s at its edge for
    // `life` seconds, in place of pt_flow_radius, _expansion and _burst - a
    // Doom 3 rocket's (client/doom3.c d3_fx_flow_rocket_*). 0 radius: theirs.
    float           expansion;
    float           life;
    // R_FLOW_JET, R_FLOW_STEAM, R_FLOW_SOUL: this one's own settings (FLOW
    // EDIT, above)
    r_flow_tune_t   tune;
} r_flow_emit_t;

// R_FlowEmit's result: drawn at all, and lighting the world itself (the
// caller's own light for it would be counted twice).
#define R_FLOW_DRAWN    1
#define R_FLOW_LIT      2

// r_flow_emit_t.view
#define R_FLOW_VIEW_ALL             0
#define R_FLOW_VIEW_FIRST_PERSON    1
#define R_FLOW_VIEW_MIRROR          2

// An effect for NVIDIA Flow. 0 when it will not be drawn - Flow missing or
// switched off, or a rocket's trail (R_FLOW_TRAIL of fire) while the gas
// fills too much of the grid - so the caller can keep its classic effect;
// NULL on renderers without Flow.
extern int     (*R_FlowEmit)(const r_flow_emit_t *emit);

// DOOM 3'S GUI SCREENS (client/doom3.c): what the engine drew for the map's
// screen <slot> (bsp_t.d3guis), D3_GUI_WIDTH x D3_GUI_HEIGHT RGBA, top row
// first, display (sRGB) values - shown from the next frame. NULL on renderers
// without them.
#define D3_GUI_WIDTH    640
#define D3_GUI_HEIGHT   480
extern void    (*R_D3GuiUpdate)(int slot, const byte *rgba, int width, int height);

// THE ARCADE MACHINE'S TUBE (client/doom3.c d3_arcade_crt): GUI screen <slot>
// is Mars City's arcade cabinet, drawn through a CRT's tube - <mode> 1 a TV
// (240 lines), 2 a VGA monitor (480) - or none is (-1, 0). NULL on renderers
// without GUI screens.
extern void    (*R_D3GuiCrt)(int slot, int mode);

// THE ARCADE MACHINE'S MARQUEE (client/doom3.c, client/arcade.c CL_Arcade_Games):
// the sign over Mars City's arcade cabinet shows <games> - 1 Quake, 2 Quake II,
// 3 both - as their menus' emblems on black, 0 its own picture. Every frame of
// a Doom 3 map. NULL on renderers without Doom 3 materials.
extern void    (*R_D3Marquee)(int games);

// The slots: the map's screens (bsp_t.d3guis) first, then those on models the
// game moves (a door's panel, a soda machine's), given out by client/doom3.c.
#define D3_GUI_MAP_SLOTS    256
#define D3_GUI_SLOTS        512

// A material's number (common/d3material.c names: "doom3/<material>",
// "d3xp/<material>", a screen's "<material>@<slot>"), loaded if it is not yet:
// for entity_t.material_remap. 0 = none; NULL on renderers without them.
extern int     (*R_D3Material)(const char *name);

// A raw image (R_RegisterRawImage) given new pixels in place, the same size: its
// texture rewritten, not made new (D3D12 keeps the resource). `name` is the name it
// was registered by: false when the handle is not that image any more, or the size
// differs - register a new one then. NULL on renderers without it.
extern bool    (*R_UpdateRawImage)(qhandle_t pic, const char *name, const byte *rgba, int width, int height);

#if REF_GL
void R_RegisterFunctionsGL(void);
#endif
#if REF_VKPT
void R_RegisterFunctionsRTX(void);
#endif

#if REF_SOFT
void R_RegisterFunctionsSW(void);
#endif

#if REF_D3D12
void R_RegisterFunctionsD3D12(void);
#endif

#endif // REFRESH_H
