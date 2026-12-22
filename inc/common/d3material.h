/*
Copyright (C) 2026 Matt Stewart

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/

#ifndef D3MATERIAL_H
#define D3MATERIAL_H

//
// d3material.c -- reading Doom 3's materials/*.mtr
//
// Written from the file format, not from Doom 3's source (the engine stays
// GPL v2 or later; see bsp_d3.c). A Doom 3 material is a script naming its
// images - diffusemap, bumpmap, specularmap - and stages drawn over them, the
// glow of a light fixture among them ("blend add"). The path tracer lights the
// world itself, so a material is READ, not run: what is the colour, the normal
// map, the shine, what glows, what is see-through, a mirror, a sky.
//
// Names are as the renderers see them: "doom3/textures/base_wall/lfwall13f3"
// for base Doom 3's, "d3xp/..." for Resurrection of Evil's (its own scripts,
// then base's). Image names are ready for IMG_Find: a file under doom3/ or
// d3xp/, or "d3prog/<hash>.tga" for an image Doom 3 computes - heightmap(),
// addnormals(), makealpha()... - which images.c makes from
// D3Material_ImageProgram's text.
//

#define D3M_MAX_IMAGE       128     // MAX_IMAGE_PATH
#define D3M_MAX_EXPR        160     // one colour expression's text

/* A GLOW THAT TURNS OR GROWS (d3material_t.glow_stages). Matt, 2026-12-14, of
   the BFG's charge - models/weapons/bfg/bfgblast2, a teal ring Doom 3 spins
   (rotate time * 2) and pulses (centerscale bfg_bluescale[time]), with
   bfg_flare1's green star turning and flaring in it: "should be spinning and
   animiated. On ours it's just a still sprite card". A see-through glow's
   added stages, each with what moves its picture, as its script writes it:
   its texture-matrix keywords in order, their expressions' text, which
   D3Material_GlowMatrix evaluates each frame (vkpt q3stages.c draws them). */
#define D3M_GLOW_STAGES     4       // the added stages kept
#define D3M_MOVE_OPS        4       // the keywords kept of each
#define D3M_MOVE_EXPR       96      // one's expression; a longer one is left out

enum {
    D3MOVE_NONE,
    D3MOVE_TRANSLATE,       // translate / scroll a, b: picture widths
    D3MOVE_SCALE,           // scale a, b: about the corner
    D3MOVE_CENTERSCALE,     // centerScale a, b: about the middle (> 1 smaller)
    D3MOVE_SHEAR,           // shear a, b: about the middle
    D3MOVE_ROTATE           // rotate a: turns, about the middle
};

typedef struct {
    int     op;                     // D3MOVE_*
    char    a[D3M_MOVE_EXPR];
    char    b[D3M_MOVE_EXPR];
} d3move_t;

typedef struct {
    char        image[D3M_MAX_IMAGE];   // ready for IMG_Find
    vec3_t      color;                  // its colour, entity parms as 1
    bool        clamp;                  // clamp / zeroClamp: no repeats past its edge
    int         num_moves;
    d3move_t    moves[D3M_MOVE_OPS];
} d3glowstage_t;

// how a decal is drawn over the surface behind it (d3material_t.overlay)
enum {
    D3OVERLAY_NONE,
    D3OVERLAY_FILTER,       // multiplies what is behind it: dirt, stains ("blend filter")
    D3OVERLAY_BLEND,        // its colour, lit, by its alpha ("blend blend")
    D3OVERLAY_ADD           // its colour, lit, added: a translucent diffusemap - black is
                            // nothing, so drawn by its brightest channel as coverage
};

enum {
    D3SURF_NONE,
    D3SURF_METAL,
    D3SURF_STONE,
    D3SURF_FLESH,
    D3SURF_WOOD,
    D3SURF_CARDBOARD,
    D3SURF_LIQUID,
    D3SURF_GLASS,
    D3SURF_PLASTIC,
    D3SURF_RICOCHET
};

typedef struct {
    char        name[MAX_QPATH];            // "doom3/textures/..."; lower case
    int         game;                       // 1 Doom 3, 2 Resurrection of Evil
    bool        defined;                    // false: no script - the image of its name

    /* SHADERPARM 7, THE ENTITY'S "MODE" (D3_MODE): a door's lock light is red
       at 0 and green at 1 (doorlocklightg: "if ( parm7 == 1 )"), and the game
       moves it (Mover.cpp: an opened door, its "buddy"; a "shaderparm7" key).
       mode is the value this copy was drawn with; reads_mode, that some
       expression of it reads parm7, so another mode would draw differently. */
    int         mode;
    bool        reads_mode;

    char        diffuse[D3M_MAX_IMAGE];     // the surface colour
    char        bump[D3M_MAX_IMAGE];        // tangent-space normal map
    char        specular[D3M_MAX_IMAGE];    // Doom 3's specular colour map
    char        roughness[D3M_MAX_IMAGE];   // made from it ("d3prog/...")
    char        glow[D3M_MAX_IMAGE];        // the first stage that adds light
    char        blend_image[D3M_MAX_IMAGE]; // a see-through decal's image ("blend blend")
    char        editor[D3M_MAX_IMAGE];      // qer_editorimage: what the editor shows

    vec3_t      glow_color;                 // its colour, entity parms as 1
    bool        glow_colored;               // its colour is the entity's (parm0-2)
    bool        glow_dynamic;               // it flickers, pulses or switches (time, tables, if)

    // What changes over time, for D3Material_Level: the red, green and blue
    // expressions of the glow stage - or, for a material with no glow (a light's
    // own, lights/...), of its first stage that changes. Empty: still.
    char        anim_expr[3][D3M_MAX_EXPR];
    bool        anim;
    // anim_expr reads "sound": how loud its light's sound is (a fluorescent
    // tube flickering with its hum), D3Material_LevelSound
    bool        anim_sound;
    // anim_expr reads a global shader parm (global0..7), which a map's script
    // sets for all of them at once: its power (client/doom3.c THE POWER)
    bool        reads_global;

    // A surface Doom 3 shows only while a condition holds - a gun's muzzle
    // flash on its world model ("if ( time + parm4 ) * 3.4 < 1.0": a third of
    // a second after the shot) - because every stage that draws has that one
    // "if", and it reads the time (or a table, a sound, a global). Its text,
    // for D3Material_DrawsNow; empty: drawn whenever its surface is.
    char        draw_if[D3M_MAX_EXPR];

    /* A CROSS-FADE: two looks drawn together, each by its share - a
       bumpmap, diffusemap and specularmap at "rgb 1 - X", then another set at
       "rgb X". Poppy possessed in enpro (Matt, 2026-12-06: "this character
       was turning into a demon. I think the skin was supposed to change"):
       her skin goes to models/characters/female_npc/poppy/poppyfx1, her face
       fading to the rotted one over death_fade[(time + Parm4) * .5], two
       seconds from the swap (setShaderTime). Also the player going to hell,
       head05bad, dzsechead3, the RoE berserker and zombified heads. One
       surface draws one material here, so the client draws the second set
       (its copy D3_FADED) once X is past half: fade_expr is X's text, the
       second colour stage's, for D3Material_Fade. Empty: one look. faded:
       this copy is the second set. */
    char        fade_expr[D3M_MAX_EXPR];
    bool        faded;

    // A decal drawn over what is behind it (D3OVERLAY_*), from this image.
    int         overlay;
    char        overlay_image[D3M_MAX_IMAGE];

    bool        shiny;                      // a reflection cube map over all of it: polished
    bool        chrome;                     // nothing but that reflection: a mirror finish

    float       alpha_test;                 // the colour's alphaTest, 0 = none
    float       rotate_rate;                // the colour stage's rotate, turns a second (a world surface's parms); 0 = still
    float       scroll_rate[2];             // the colour stage's translate, picture widths a second (the hell flesh crawling); 0 0 = still
    bool        translucent;
    // a translucent colour with a glow of its own (ghostskull3, the plasma
    // and BFG cells): an ADD overlay drawn see-through, its colour lit and
    // added over what is behind it, the glow added on top (vkpt material.c
    // A DOOM 3 GHOST, pt_d3_ghost)
    bool        ghost;
    // "spectrum N": seen only where a light of spectrum N shines - the hell
    // writing mc_underground's invasion shows in a flash (hell.mtr
    // pentastic1_spectrum, lights/biground1_snd_spectrum). Drawn as its glow
    // alone (finish_material), which the map loader puts on the spectrum's
    // light style (bsp_d3.c), which the client sets from the lit spectrum
    // lights the engine reports (doom3.c CL_D3_SpectrumLevel). 0 none.
    int         spectrum;
    bool        glass;                      // a pane: translucent, and "glass" by type or name; a lens
    bool        metal;                      // a spectacle frame
    bool        visor;                      // goggles' lens: solid, polished, its tint's colour
    bool        zombie_visor;               // a lens only the Z-Secs wear: glows red (vkpt pt_d3_zombie_visor)
    bool        lens;                       // a spectacle lens: glass, see-through by its tint (below)
    char        tint[D3M_MAX_IMAGE];        // a lens' filter image, what it multiplies the eye behind by
    // a pane's print and smudges: the image its reflection cube map was added
    // through (a maskColor stage's, makealpha's own image), how much more it
    // reflects texel by texel (vkpt material.c: the glass's metallic map,
    // reflect_refract.rgen pt_glass_coat)
    char        coat[D3M_MAX_IMAGE];
    bool        coat_even;                  // no such mask, but a cube map added over all of the pane (chiglass1blue)
    bool        two_sided;
    bool        mirror;
    bool        sky;                        // texgen skybox / wobblesky

    /* THE SKY'S PICTURE: its texgen skybox stage's cube map, "<game>/env/
       cloudy" (textures/skies/commoutside, mars_city1's) - six faces,
       <name>_forward.tga, _back, _left, _right, _up, _down for a
       cameraCubeMap (sky_camera), <name>_px.tga ... _nz for a cubeMap - and
       the stage's colour (commoutside: .75), as Doom 3 draws it over the
       faces. Empty: none (vkpt main.c d3_sky_faces). */
    char        sky_cube[D3M_MAX_IMAGE];
    bool        sky_camera;
    vec3_t      sky_color;
    bool        deform;                     // sprite, tube, flare... (camera-facing fakes)
    // "deform particle" / "particle2": particles emitted from the surface,
    // which Doom 3 draws as well - deform only on a surface with no colour
    // of its own (d3material.c A PARTICLE DEFORM KEEPS ITS SURFACE)
    bool        particle_deform;
    bool        flare;                      // "deform flare": a fixture's halo, its entity's colour

    /* "deform eyeBall": an eye's iris, drawn over the head's white. The mesh
       is the eyeball plus two lone triangles - the point it turns about and
       the point it looks at - and the image is laid on the eyeball facing
       along that line (vkpt models.c d3_eyeball_texcoords). overlay is
       FILTER (multiplied over the white: cut out where the image is white)
       or ADD (a zombie's glowing eye: cut out where it is black), from
       overlay_image; eye_scale is the stage's centerScale. */
    bool        eyeball;
    float       eye_scale[2];
    bool        gui;                        // guisurf: a screen Doom 3 draws a GUI on
    bool        gui_global;                 // its own .gui, not its entity's ("guisurf entity")
    bool        decal;                      // DECAL_MACRO, sort decal
    bool        filter_only;                // only darkens what is behind it (blend filter)
    bool        no_shadows;
    bool        no_draw;                    // nothing the path tracer can draw
    bool        render_bump;                // "renderbump": Doom 3 makes its models' normals itself (d3model.c)
    bool        unsmoothed_tangents;        // "unsmoothedTangents": frames from one triangle per corner (vkpt models.c)
    int         surface_type;               // D3SURF_*

    /* THE BURN AWAY ("burning corpse effect": stages under "if parm7", which
       the game sets to a dead monster's time of death as it burns; monsters.mtr
       imp: alphaTest 0.05 + 0.3 * (time - parm7) drawing nothing, then the
       same picture drawn at 0.3 * (time - parm7) behind the skin). The picture
       (<monster>_dis, or spectre/global_dis): its alpha the order the skin
       burns away in, its colour the fire's. Seconds t after the death, the
       skin is gone where the alpha is under burn_cut + burn_rate * t (with
       burn_cuts), and the picture shows as fire where it is at or over
       burn_edge + burn_rate * t but under that (with burn_fire). vkpt
       main.c / path_tracer_hit_shaders.h pt_logic_masked. Empty: none. */
    char        burn_image[D3M_MAX_IMAGE];
    float       burn_cut, burn_edge, burn_rate;
    bool        burn_cuts, burn_fire;

    // A GLOW THAT TURNS OR GROWS (above): a see-through glow's added stages,
    // in order, when one of them moves its picture over time; else 0, NULL.
    // Freed with the material.
    int             num_glow_stages;
    d3glowstage_t  *glow_stages;
} d3material_t;

// The material of that name, "doom3/..." or "d3xp/..." (any case, extension
// ignored); NULL for any other name. A Doom 3 name no script defines is still
// a material: the image of its name, as Doom 3 draws it. A GUI screen's slot
// suffix (D3_GUI_SLOT) is ignored: "<material>@3" is <material>; so is a tint
// (D3_TINT).
const d3material_t *D3Material_Find(const char *name);

// A GUI SCREEN (bsp_d3.c gui_pass): a surface of a guiSurf material the engine
// draws a GUI on has a material of its own, "<material>@<slot>", drawn with
// the image the client fills for that slot (client/doom3.c). The slot, or -1
// for a name without one.
#define D3_GUI_SLOT     '@'
int D3Material_GuiSlot(const char *name);

// A FIXTURE IN ITS LIGHT'S COLOUR (bsp_d3.c tint_material): "<material>#rrggbb",
// whose glow vkpt material.c multiplies by that colour. The colour 0..1, false
// for a name without one. Find ignores it: "<material>#ff8020" is <material>.
#define D3_TINT         '#'
bool D3Material_Tint(const char *name, vec3_t out);

// THE MATERIAL IN A MODE: "<material>%<n>" is it as Doom 3 draws it on an entity
// whose shaderParm7 is n (d3material_t.mode) - bsp_d3.c for an entity baked into
// the map with a "shaderparm7", client/doom3.c for one the game moves. Find
// knows it; the slot and the tint go after it ("<material>%1#ff8020").
#define D3_MODE         '%'

// A CROSS-FADE'S SECOND LOOK (d3material_t.fade_expr): "<material>~" is it
// drawn with its second bumpmap, diffusemap and specularmap set - what Doom 3
// fades to. Find knows it.
#define D3_FADED        '~'

// How much of a cross-fade's second look shows on an entity with these parms
// (12) at `time` (seconds, the view's): fade_expr, 0 for a material with none.
float D3Material_Fade(const d3material_t *m, float time, const float *parms);

// The material of that name if it is read already, NULL if not: Find without
// ever reading the scripts (for a renderer asking each frame, which must not
// load Doom 3's scripts back after they were dropped).
const d3material_t *D3Material_Loaded(const char *name);

// A GLOW THAT TURNS OR GROWS: glow stage `stage`'s picture at `time`
// (seconds) with these parms (12; NULL = a world surface's), as Doom 3 moves
// it - its keywords in order, each applied to the coordinates before the ones
// written ahead of it. Into n: s' = n0 s + n1 t + n4, t' = n2 s + n3 t + n5
// (vkpt q3stages.c's layout). False, and n the identity, for no such stage.
bool D3Material_GlowMatrix(const d3material_t *m, int stage, float time, const float *parms, float n[6]);

// A skin's material swaps (skins/*.skin): game 1 Doom 3, 2 Resurrection of
// Evil; names as the scripts write them, lower case, '/'. A from of "*" is
// every material. The count, at most max; 0 = no such skin.
typedef struct {
    char    from[MAX_QPATH * 2];
    char    to[MAX_QPATH * 2];
} d3swap_t;

int D3Material_Skin(int game, const char *name, d3swap_t *swaps, int max);

// True for a name D3Material_Find answers.
bool D3Material_IsName(const char *name);

// For an image name "d3prog/<hash>.tga" from a material: the program it
// stands for, "<game>|<program>" - "doom3|addnormals(textures/x_local,
// heightmap(textures/x_h,4))" - where a bare image is a file under <game>/.
// The programs are made here: also "d3rough(<image>)", a roughness map from a
// Doom 3 specular map.
bool D3Material_ImageProgram(const char *name, char *out, size_t size);

// The material's brightness at `time` (seconds): the largest of its anim_expr
// channels, evaluated with these entity parms (parm0..11; NULL = a world
// surface's: 1 1 1 1, then 0) and its tables looked up for real. 1 when still.
float D3Material_Level(const d3material_t *m, float time, const float *parms);
// the same with "sound" read as (sound), 0..1 - the amplitude of the light's
// sound (d3e_light_sound_t); D3Material_Level reads a steady 0.75
float D3Material_LevelSound(const d3material_t *m, float time, const float *parms, float sound);

// The game's global shader parms (global0..7) now, for the live values here;
// as a material is read, and in D3Material_LevelStats, each is 1 (full power).
void D3Material_SetGlobals(const float globals[8]);
// a reads_global material's level now against full power, whatever its
// entity's colour (parms, 12, may be NULL)
float D3Material_GlobalLevel(const d3material_t *m, float time, const float *parms);

// Whether the material's surface shows at `time` (seconds) on an entity with
// these parms (12; NULL = a world surface's): its draw_if, true when it has none.
bool D3Material_DrawsNow(const d3material_t *m, float time, const float *parms);

// D3Material_Level over a while (16 s at 30 Hz): its average (its peak if
// that is ~0), its peak and its lowest - with "sound" anywhere from 0 to 1
// for the peak and the lowest (anim_sound). Any may be NULL.
void D3Material_LevelStats(const d3material_t *m, const float *parms, float *mean, float *peak, float *low);
float D3Material_LevelMean(const d3material_t *m, const float *parms);

// Drops everything read: the next Find reads the scripts again.
void D3Material_Shutdown(void);

// Registers d3mat_print.
void D3Material_Init(void);

#endif // D3MATERIAL_H
