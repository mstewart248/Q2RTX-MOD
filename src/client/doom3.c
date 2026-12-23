/*
Copyright (C) 2026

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

/*
DOOM 3'S OWN GAME, PLAYED IN Q2RTX.

Doom 3 runs on its own game code: dhewm3's engine and game in the Doom 3
DLLs, <basedir>/d3engine/ (d3engine.dll, base.dll, d3xp.dll - built from
src/doom3 and extern/dhewm3). No Doom 3 code is in the exe: this file is
the exe's side of inc/doom3/d3engine.h, written fresh for Q2RTX. It

- starts the engine when a Doom 3 map loads ("map d3/<map>", "map
  d3xp/<map>") with d3_game 1, and tells it the map - or for its own menus,
  single player's "doom 3" (DOOM 3'S OWN MENUS, ui/doom3ui.c);
- forwards the keys and the mouse while the game has them (CL_D3_KeyEvent,
  CL_D3_MouseMove) - Escape and the console key stay Quake II's;
- runs an engine frame before each of ours (CL_D3_Frame: the engine runs
  its 60 Hz game tics as they come and returns at once between them);
- draws the engine's scene with our renderer (CL_D3_RenderView): its camera,
  and each entity by its render model's name -
    an .md5mesh, posed by the game's joints (entity_t.joints);
    a brush model the map loader kept apart for the game ("*N", by its .proc
    model name: bsp_t.d3modelnames);
    an .lwo / .ase model file, unless the map loader baked that very one
    into the world (bsp_t.d3baked);
  each with its skin and its GUI screens (entity_t.material_remap);
  its particles and decals as flat pictures (EFFECTS, refdef_t.quads);
  beams are not drawn yet.

The world itself is ours already: the map loader read the same .proc
(common/bsp_d3.c) and, with d3_game 1, leaves out everything the game moves.
Quake II's own server still runs the map underneath; its player stands at
the start, unseen, and gets no input.

The engine cannot be started twice in one process (its statics), so once up
it stays up until Q2RTX quits: a new map is a "map" command, leaving one a
"disconnect". When the game changes map itself (a level's exit), Quake II
follows it (CL_D3_Frame).
*/

#include "client.h"
#include "common/bsp.h"
#include "common/files.h"
#include "system/system.h"
#include "refresh/images.h"     // R_GrabView, IMG_ReadGrabbedView
#include "doom3/d3engine.h"
#include "refresh/models.h"     // the bodies' wounds on their pose: MOD_ForHandle, MD5_SkinVertices (WOUNDS)
#include "common/d3material.h"
#include "common/d3model.h"
#include "client/sound/vorbis.h"    // OGG_Hold: Quake II's music waits while Doom 3 has the turn

extern cvar_t   *sensitivity, *m_pitch, *m_invert;     // input.c
extern int      r_numentities;                          // view.c

static cvar_t   *d3_game;           // 1: Doom 3's game runs on Doom 3 maps (read at map load)
static cvar_t   *d3_engine_dir;     // the DLLs' folder, under basedir
static cvar_t   *d3_draw_entities;  // 0: the game's camera only, none of its entities
static cvar_t   *d3_show;           // 1: print what the scene had, once a second
static cvar_t   *d3_smooth;         // 1: the camera glides between the game's 60 Hz views
static cvar_t   *d3_smooth_joints;  // 1: and the models' poses (d3_joints_smooth)
static cvar_t   *d3_volume_dB;      // Doom 3's sound against Quake II's (d3_sound_volume_db)
static cvar_t   *d3_flashlight;     // 1: Doom 3's flashlight casts Q2RTX's flashlight beam
static cvar_t   *d3_flashlight_beam;    // 1: the beam's shape and width are Doom 3's
static cvar_t   *d3_flashlight_emissive;        // 1: the flashlight's lens glows and is the light, no beam (#46)
static cvar_t   *d3_flashlight_emissive_power;  // its brightness: 1 = Doom 3's beam's, straight ahead
static cvar_t   *d3_muzzle_light;   // a gun's flash of light: its radius times this as the intensity, 0 none
static cvar_t   *d3_plasma_light;           // 1: the plasma gun's light is its balls' and canisters', not a flash
static cvar_t   *d3_plasma_ball_light;      // a ball's light: 1 = the power of the gun's flash at its peak, 0 none
static cvar_t   *d3_plasma_canister_light;  // the canisters' glow's light, on the same scale
static cvar_t   *d3_mouse_pace;     // 1: the mouse given to each tic as it moved by its start (d3e_mousePace)
static cvar_t   *d3_look_ahead;     // 1: the view turns with the mouse at once, as Quake II's (LOOK AHEAD)
static cvar_t   *d3_look_from;      // 1: that turn from the scene drawn (API 29); 0 from the engine's newest
static cvar_t   *d3_gl_front_end;   // 1: the engine still does what only its GL drawing needs (GL FRONT END)
static cvar_t   *d3_burn_delay;     // seconds more before a dead monster burns away (d3e_burnDelay, BURN DELAY)
static cvar_t   *d3_load_warm;      // frames drawn under the loading screen before it goes (LOADING WARM-UP)
static cvar_t   *d3_melt;           // 1: a dead monster melts away bloodily instead of burning (THE BLOODY MELT)
static cvar_t   *d3_melt_drips;     // the blood dripping off a melting body: drops a second, times 60
static cvar_t   *d3_melt_pool_time; // seconds its pool stays once the body is gone (then fades over 5)
static cvar_t   *d3_gui;            // 1: the GUI screens show what the engine draws (0: they keep the last)
static cvar_t   *d3_arcade_crt;     // the arcade machine's screen through a CRT: 0 off, 1 a TV, 2 a VGA monitor
static cvar_t   *d3_shots;          // 1: the pictures the game wants of views are drawn (0: left black)
static cvar_t   *d3_shot_settle;    // seconds a picture's view is held before it is taken

typedef enum {
    D3_OFF,         // never started
    D3_RUNNING,
    D3_DEAD         // failed or quit: not again this session
} d3_state_t;

#define D3_MODEL_HASH   1024
#define D3_TIC_US       16667       // the game's tic, 60 a second

/*
GL FRONT END (d3_gl_front_end 0). Matt, 2026-12-04: "I was wondering it was
possible to make the Doom3 more threaded so it doesn't hit the CPU as hard as
it does?" - then "lets get rid of the waste" first. Every tic the engine's
renderer front end still did the work only its OpenGL drawing would use,
which never draws here: for each light the view's portals reach, its
interactions with every entity it touches (renderer/Interaction.cpp
R_CreateLightTris: each lit surface's triangles culled to the light), the
shadow-only entities those bring into the view, and whole extra views for
mirrors and remote cameras (tr_subview.cpp). The scene the engine exports
reads none of it: its entities, world lights, weapon lights and light sounds
come from the render world's full lists, its particles, decals and deforms
from the view's own surfaces, and a subview is never taken for the scene.
The path tracer lights and mirrors everything itself. Doom 3's own switches
skip it: r_singleLight, its one-light debug tool, set to a light no map has
keeps every light off the view's list (RenderWorld_portals.cpp
AddAreaLightRefs), and r_skipSubviews 1 makes no subviews. 1 = as before.
*/
#define D3_NO_LIGHT     "999999"    // r_singleLight: no light has this index

// where a render entity was in a scene (d3_smooth)
typedef struct {
    int     frame;                  // the scene's; 0 = none
    int     entity_num;
    float   origin[3];
    float   axis[3][3];
    int     num_joints;             // its pose: 0 none, else at d3.jointpool[same scene] + joints_at
    int     joints_at;
} d3_entpos_t;

typedef struct {
    char        name[MAX_QPATH * 2];    // the engine's name for it
    qhandle_t   handle;                 // 0: not drawn
    int         kind;                   // D3E_MODEL_*
    int         baked_first, baked_count;   // its copies in the world (d3_baked)
    int         next;                   // hash chain, -1 end
} d3_model_t;

typedef struct {
    char        model[MAX_QPATH * 2];
    vec3_t      origin;
} d3_baked_t;

// A CROSS-FADE (d3material_t.fade_expr, d3_fade_swaps): materials that fade
// to a second look - each one's number, its second look's (D3_FADED), and its
// full name, looked up as it is checked (d3mat_reload frees what Find gave)
#define D3_FADES        4
typedef struct {
    int         num;
    int         from[D3_FADES];
    int         to[D3_FADES];
    char        names[D3_FADES][MAX_QPATH * 2];
} d3_fades_t;

// GLOWS THAT CHANGE (d3_glow_levels): materials whose glow's colour reads time
// - each one's number and its full name, looked up as it is drawn
#define D3_GLOWS        8
typedef struct {
    int         num;
    int         mat[D3_GLOWS];
    char        names[D3_GLOWS][MAX_QPATH * 2];
} d3_glows_t;

// a skin's swaps as material numbers (R_D3Material), -1 from = every material
#define D3_MAX_SWAPS    64
typedef struct {
    char        name[MAX_QPATH * 2];
    int         numswaps;
    int         swaps[D3_MAX_SWAPS][2];
    d3_fades_t  fades;                  // the materials it swaps in that cross-fade
    d3_glows_t  glows;                  // ... and that glow on a clock
    int         next;                   // hash chain, -1 end
} d3_skin_t;

// a model's materials that read its entity's mode (D3_MODE: shaderParm7), and
// their copies in each mode as material numbers (R_D3Material), 0 = not asked
// yet, -1 = none
#define D3_MODAL_MATS   8
#define D3_MAX_MODE     8
typedef struct {
    char        model[MAX_QPATH * 2];
    int         num;
    char        names[D3_MODAL_MATS][MAX_QPATH * 2];
    int         from[D3_MODAL_MATS];
    int         to[D3_MODAL_MATS][D3_MAX_MODE];
    // its materials shown only while their "if" holds (d3material_t.draw_if,
    // d3_timed_swaps): their full names and material numbers
    int         numtimed;
    char        timed_names[D3_MODAL_MATS][MAX_QPATH * 2];
    int         timed_from[D3_MODAL_MATS];
    // its materials drawn only while it lives (PARTS DRAWN ONLY WHILE ALIVE):
    // material numbers
    int         numalive;
    int         alive_from[D3_MODAL_MATS];
    // one of its .md5mesh's materials is a skin suit (HOLES IN A SKIN SUIT)
    bool        suit;
    d3_fades_t  fades;                  // its own materials that cross-fade
    d3_glows_t  glows;                  // ... and that glow on a clock
} d3_modal_t;

// an .md5mesh's joint names, in the order of d3e_entity_t.joints
typedef struct {
    char        model[MAX_QPATH * 2];
    int         num;
    char        (*names)[MAX_QPATH];
    // where the model faces (its +X) in each joint's own frame at its bind
    // pose: d3_joint_world's axes, a lost soul's back (LOST SOULS' FIRE)
    vec3_t      *face;
} d3_jointnames_t;

#define D3_SKIN_HASH        256
#define D3_ENT_GUIS         (D3_GUI_SLOTS - D3_GUI_MAP_SLOTS)
#define D3_ENT_GUI_KEEP     600         // scenes unseen (10 s) before its slot is given to another
#define D3_MAX_REMAP        8192        // swap pairs, all the frame's entities

static struct {
    d3_state_t          state;
    void                *library;
    const d3e_export_t  *api;
    char                game[8];        // "doom3" / "d3xp": the engine's
    char                map[MAX_QPATH]; // what it was told ("alphalabs1"); "" none
    bool                active;         // this Quake II map is the engine's
    bool                following;      // Quake II is going to the map the game went to
    int                 seen_frame;     // the last scene CL_D3_Frame looked at (d3e_scene_t.frame)

    // Doom 3's own menus on our page (ui/doom3ui.c, DOOM 3'S OWN MENUS below)
    bool                menu;           // the page is up: the engine runs, every key its
    float               menu_cursor[2]; // the pointer as last given, Doom 3's 640 x 480; -1 none
    int                 menu_drawn;     // and whether the engine draws it (-1 not given)
    int                 menu_exits;     // its ways out of its main menu seen (d3e_scene_t menu_exits; both 0 at its start)

    // keys passed down and not yet let go (released when input goes elsewhere)
    byte                held[256];
    bool                any_held;

    // synced to the engine when they change
    float               sensitivity, m_pitch;
    int                 mouse_pace;     // d3_mouse_pace as given (-1 not yet)
    int                 gl_front_end;   // d3_gl_front_end as given (-1 not yet)
    float               burn_delay;     // d3_burn_delay as given
    int                 arcade_quiet;   // CL_Arcade_Quiet as given (d3e_arcade)
    int                 arcade_play;    // CL_Arcade_Playing as given (d3e_arcadePlay)
    float               volume_db;      // the s_volume_dB last given the game (d3_sound_volume_db)
    bool                sound_paused;   // api->pause(1) given: no frames are being run

    // the models of this map
    d3_model_t          *models;
    int                 nummodels, allocmodels;
    int                 hash[D3_MODEL_HASH];
    d3_baked_t          *baked;         // bsp_t.d3baked, sorted by model
    int                 numbaked;

    unsigned            show_time;

    // the game's last two views, for d3_smooth (d3_view_smooth)
    struct {
        int         frame;              // the scene they came from
        vec3_t      origin;
        float       axis[3][3];
        int         gametime;           // the game's clock, ms (16 a tic)
        int64_t     due;                // when its tic was due, Sys_Microseconds
        int64_t     gap;                // since the view before, us
        float       view_angles[3];     // the player's own (d3e_scene_t.view_angles, LOOK AHEAD)
        int         look;               // d3e_scene_t.look
    } views[2];                         // [0] the newest
    int                 numviews;
    int64_t             frame_time;     // the last frame(), Sys_Microseconds
    d3_entpos_t        *entpos[2];      // by render slot: [0] the newest view's scene, [1] the one before
    int                 numentpos;
    float              *jointpool[2];   // the poses of entpos[]'s scenes (d3_joints_smooth)
    int                 jointpool_alloc[2], jointpool_used[2];
    float              *lerpjoints;     // this frame's poses between them, floats
    int                 lerpjoints_alloc;

    // the GUI screens, by slot (D3_GUI_SLOTS): what each was last given - the
    // map's (bsp_t.d3guis) first, then those on models (entguis)
    struct {
        const void  *from;              // the engine's image it came from
        int         serial;
        int         frame;              // the scene it was given in
    }                   guis[D3_GUI_SLOTS];
    int                 numguis;        // the map's
    int                 guis_given, guis_unmatched;    // since the last d3_show line
    // THE ARCADE MACHINE (arcade.c): its screen's slot + 1 (0 not seen on
    // this map yet), and its middle as the engine last gave it
    int                 arcade_gui;
    vec3_t              arcade_center;

    // GUIs on models the game moves (a door's panel): slot D3_GUI_MAP_SLOTS + i
    struct {
        int         entity_index;       // its render entity's slot (d3e_entity_t.index), -1 free
        char        material[MAX_QPATH * 2];
        int         frame;              // the scene it was last seen in
        int         from, to;           // the mesh's material and the slot's (R_D3Material)
    }                   entguis[D3_ENT_GUIS];
    int                 numentguis;     // in use, at most

    // the skins asked for on this map
    d3_skin_t           *skins;
    int                 numskins, allocskins;
    int                 skinhash[D3_SKIN_HASH];

    // the models seen in a mode (d3_modal_for)
    d3_modal_t          *modals;
    int                 nummodals, allocmodals;
    int                 nodraw;     // textures/common/nodraw's material number, 0 not asked, -1 none

    // the .md5mesh joint names asked for (d3_joint_index)
    d3_jointnames_t     *jointnames;
    int                 numjointnames, allocjointnames;

    // the 2D the game draws over its view (d3e_scene_t.screen_rgba): the
    // picture it last gave, as an image of ours; 0 = nothing covers the view
    int                 screen_serial;
    qhandle_t           screen_pic;
    // the image itself, kept while nothing covers the view too, and the name
    // it was registered by: each new picture is written into it
    // (R_UpdateRawImage) rather than made a new image
    qhandle_t           screen_image;
    char                screen_name[MAX_QPATH];
    // this map's first view (d3e_scene_t.frame; 0 = none yet) and when it
    // came (cls.realtime): CL_D3_Waiting holds the view back until the
    // screen is of a frame from then
    int                 first_frame;
    unsigned            first_time;

    // Doom 3's loading screen (d3_loading): up while true; its last picture
    // (opaque), kept to make the image again after a map's registration let
    // it go (d3_clear_models); the scene that stood when it came
    bool                loading;
    byte                *loading_rgba;
    int                 loading_width, loading_height;
    qhandle_t           loading_pic;
    int                 loading_serial;
    int                 loading_frame;
    unsigned            loading_start;  // Sys_Milliseconds it came up
    // LOADING WARM-UP (CL_D3_DrawLoading): the world drawn under it, the
    // game held, and how many frames so far
    bool                warming;
    int                 warm_frames;
    // ITS OWN SCREEN (CL_D3_DrawLoading): scenes read after the engine's frame
    // (d3_frame_scene) - one since its loading screen's last picture means its
    // load is done - and whether its own screen (a new game's story) has shown
    // since: black after it, not the picture
    unsigned            scene_reads, loading_reads;
    bool                loading_own;

    // the picture of a view being drawn (d3e_shot_t, CL_D3_RenderView), 0 none
    struct {
        int             id;
        bool            elsewhere;      // not the view the game shows: drawn under black
        unsigned        start;          // cls.realtime its view was first drawn
        int             frames;         // drawn so far
        bool            grabbing;       // R_GrabView asked this frame
    } shot;

    // the flashlight's beam as Doom 3 draws it (d3_flashlight_beam): its
    // picture's brightness by angle from the middle, 0 none yet, -1 none to be
    // had - one per picture and width (the player's flashlight, a light
    // editor light's beam, CL_D3_BeamProfile)
    struct {
        qhandle_t       pic;
        char            name[MAX_QPATH];    // the light's material it was made from
        float           half;               // its half-width, radians
    } beams[4];
    int                 beam_next;
    int                 beam_serial;

    // THE GAME'S OWN THREAD (d3_thread): the engine's frames on its thread
    bool                threaded;
    bool                in_sync;        // between sync() and unsync(): the engine's scene is ours to read
    struct {
        d3e_scene_t     s;              // its pointers into mem
        byte            *mem;
        size_t          size;
    }                   kept[2];        // the scene as last read between its frames (d3_scene_keep)
    int                 kept_cur;
    int                 kept_shots;     // the shots' ids summed, when kept: they change without a new scene
    int64_t             late_us;        // how long after its tic a scene is done, at most lately (d3_view_smooth)
    bool                sync_missed;    // the last sync found a frame running: the next waits for it
} d3;

/*
THE GAME'S OWN THREAD (d3_thread 1; the engine's d3e_main.cpp, API 28). Matt,
2026-12-04: "Let's work on threading the code and see if we can get the CPU
performance better." The engine's tics ran on this thread, inside our frame,
whenever one was due - 4.65 ms of the frame on average, 7.24 in the frame he
showed, up to 31.5 ms with Reflex off, two tics in one frame when one came
late - and Reflex, which times the frame by the last ones, had the GPU wait
for it. With the switch on the engine runs its frames on its own thread, each
when its tic is due. Here, once a frame, the engine is held between its frames
(sync): its new scene's pictures are taken (d3_update_screen, d3_update_guis),
its views and entities recorded, the lights that ride things placed - and the
scene copied (d3_scene_keep), which everything after reads (d3_scene) while
the engine goes on to its next tic. A frame running when we look is not
waited for: the last copy stands, and the next look waits. The view is drawn
as of now less how long the engine took to make its scene (late_ms):
smoothed, a scene not taken yet is never needed (d3_view_smooth). Read at
the engine's start and on a change; 0 = the tics on this thread, as before.
*/
static cvar_t   *d3_thread;

// the scene to read: the engine's (threaded: only between sync and unsync), or our copy
static const d3e_scene_t *d3_scene(void)
{
    if (!d3.threaded || d3.in_sync)
        return d3.api->scene();
    return &d3.kept[d3.kept_cur].s;
}

#define D3_KEEP_ALIGN(n)    (((size_t)(n) + 15) & ~(size_t)15)

static size_t d3_keep_str_size(const char *s)
{
    return s ? D3_KEEP_ALIGN(strlen(s) + 1) : 0;
}

static const char *d3_keep_str(byte **p, const char *s)
{
    if (!s)
        return NULL;
    const size_t len = strlen(s) + 1;
    char *out = (char *)*p;
    memcpy(out, s, len);
    *p += D3_KEEP_ALIGN(len);
    return out;
}

static void *d3_keep_array(byte **p, const void *src, size_t size)
{
    if (!src || !size)
        return NULL;
    void *out = *p;
    memcpy(out, src, size);
    *p += D3_KEEP_ALIGN(size);
    return out;
}

// the scene's shots, as a number that changes when they do
static int d3_shots_key(const d3e_scene_t *s)
{
    int key = s->num_shots;
    for (int i = 0; i < s->num_shots; i++)
        key = key * 31 + s->shots[i].id;
    return key;
}

/* The engine's scene, kept for the frames until the next is read: everything
   it points at copied - but the pictures, taken already (screen_rgba and the
   screens' rgba are NULL here). Between sync and unsync. A scene with the same
   frame and shots only brings its few values that change without one (its
   menu, its 2D, the look). */
static void d3_scene_keep(void)
{
    const d3e_scene_t *src = d3.api->scene();
    const int shots = d3_shots_key(src);
    d3e_scene_t *cur = &d3.kept[d3.kept_cur].s;
    if (cur->frame == src->frame && cur->has_view == src->has_view && shots == d3.kept_shots &&
        (cur->map != NULL) == (src->map != NULL)) {
        cur->menu = src->menu;
        cur->in_game = src->in_game;
        cur->menu_exits = src->menu_exits;
        cur->screen_width = src->screen_width;
        cur->screen_height = src->screen_height;
        cur->screen_serial = src->screen_serial;
        cur->screen_frame = src->screen_frame;
        cur->screen_covered = src->screen_covered;
        VectorCopy(src->view_angles, cur->view_angles);
        cur->look = src->look;
        cur->late_ms = src->late_ms;
        cur->look_taken[0] = src->look_taken[0];
        cur->look_taken[1] = src->look_taken[1];
        return;
    }

    size_t size = d3_keep_str_size(src->map);
    size += D3_KEEP_ALIGN(sizeof(d3e_entity_t) * src->num_entities);
    for (int i = 0; i < src->num_entities; i++) {
        const d3e_entity_t *e = &src->entities[i];
        size += d3_keep_str_size(e->model) + d3_keep_str_size(e->skin) + d3_keep_str_size(e->shader);
        if (e->joints && e->num_joints > 0)
            size += D3_KEEP_ALIGN(sizeof(float) * 12 * e->num_joints);
    }
    size += D3_KEEP_ALIGN(sizeof(d3e_gui_t) * src->num_guis);
    for (int i = 0; i < src->num_guis; i++)
        size += d3_keep_str_size(src->guis[i].model) + d3_keep_str_size(src->guis[i].material);
    size += D3_KEEP_ALIGN(sizeof(d3e_light_t) * src->num_lights);
    for (int i = 0; i < src->num_lights; i++)
        size += d3_keep_str_size(src->lights[i].shader);
    size += D3_KEEP_ALIGN(sizeof(d3e_shot_t) * src->num_shots);
    for (int i = 0; i < src->num_shots; i++)
        size += d3_keep_str_size(src->shots[i].path);
    size += D3_KEEP_ALIGN(sizeof(d3e_quad_t) * src->num_quads);
    for (int i = 0; i < src->num_quads; i++)
        size += d3_keep_str_size(src->quads[i].image) + d3_keep_str_size(src->quads[i].system) +
                d3_keep_str_size(src->quads[i].mask);
    size += D3_KEEP_ALIGN(sizeof(d3e_wound_t) * src->num_wounds);
    for (int i = 0; i < src->num_wounds; i++)
        size += d3_keep_str_size(src->wounds[i].image);
    size += D3_KEEP_ALIGN(sizeof(d3e_light_sound_t) * src->num_light_sounds);
    size += D3_KEEP_ALIGN(sizeof(d3e_spectrum_light_t) * src->num_spectrum_lights);
    size += D3_KEEP_ALIGN(sizeof(d3e_world_light_t) * src->num_world_lights);
    // the shards (API 30): a pane's share one name, copied once
    size += D3_KEEP_ALIGN(sizeof(d3e_shard_t) * src->num_shards);
    for (int i = 0; i < src->num_shards; i++)
        if (!i || src->shards[i].material != src->shards[i - 1].material)
            size += d3_keep_str_size(src->shards[i].material);

    // the other copy: this one's pointers may be in the renderer's hands this frame
    const int next = d3.kept_cur ^ 1;
    if (size > d3.kept[next].size || !d3.kept[next].mem) {
        Z_Free(d3.kept[next].mem);
        d3.kept[next].size = max(size + size / 4, (size_t)65536);
        d3.kept[next].mem = Z_Malloc(d3.kept[next].size);
    }
    byte *p = d3.kept[next].mem;
    d3e_scene_t *dst = &d3.kept[next].s;
    *dst = *src;
    dst->map = d3_keep_str(&p, src->map);
    dst->screen_rgba = NULL;

    d3e_entity_t *ents = d3_keep_array(&p, src->entities, sizeof(d3e_entity_t) * src->num_entities);
    for (int i = 0; ents && i < src->num_entities; i++) {
        const d3e_entity_t *e = &src->entities[i];
        ents[i].model = d3_keep_str(&p, e->model);
        ents[i].skin = d3_keep_str(&p, e->skin);
        ents[i].shader = d3_keep_str(&p, e->shader);
        ents[i].joints = e->num_joints > 0 ? d3_keep_array(&p, e->joints, sizeof(float) * 12 * e->num_joints) : NULL;
    }
    dst->entities = ents;

    d3e_gui_t *guis = d3_keep_array(&p, src->guis, sizeof(d3e_gui_t) * src->num_guis);
    for (int i = 0; guis && i < src->num_guis; i++) {
        guis[i].model = d3_keep_str(&p, src->guis[i].model);
        guis[i].material = d3_keep_str(&p, src->guis[i].material);
        guis[i].rgba = NULL;
    }
    dst->guis = guis;

    d3e_light_t *lights = d3_keep_array(&p, src->lights, sizeof(d3e_light_t) * src->num_lights);
    for (int i = 0; lights && i < src->num_lights; i++)
        lights[i].shader = d3_keep_str(&p, src->lights[i].shader);
    dst->lights = lights;

    d3e_shot_t *shot = d3_keep_array(&p, src->shots, sizeof(d3e_shot_t) * src->num_shots);
    for (int i = 0; shot && i < src->num_shots; i++)
        shot[i].path = d3_keep_str(&p, src->shots[i].path);
    dst->shots = shot;

    d3e_quad_t *quads = d3_keep_array(&p, src->quads, sizeof(d3e_quad_t) * src->num_quads);
    for (int i = 0; quads && i < src->num_quads; i++) {
        quads[i].image = d3_keep_str(&p, src->quads[i].image);
        quads[i].system = d3_keep_str(&p, src->quads[i].system);
        quads[i].mask = d3_keep_str(&p, src->quads[i].mask);
    }
    dst->quads = quads;

    d3e_wound_t *wounds = d3_keep_array(&p, src->wounds, sizeof(d3e_wound_t) * src->num_wounds);
    for (int i = 0; wounds && i < src->num_wounds; i++)
        wounds[i].image = d3_keep_str(&p, src->wounds[i].image);
    dst->wounds = wounds;

    dst->light_sounds = d3_keep_array(&p, src->light_sounds, sizeof(d3e_light_sound_t) * src->num_light_sounds);
    dst->spectrum_lights = d3_keep_array(&p, src->spectrum_lights,
                                         sizeof(d3e_spectrum_light_t) * src->num_spectrum_lights);
    dst->world_lights = d3_keep_array(&p, src->world_lights, sizeof(d3e_world_light_t) * src->num_world_lights);

    d3e_shard_t *shards = d3_keep_array(&p, src->shards, sizeof(d3e_shard_t) * src->num_shards);
    for (int i = 0; shards && i < src->num_shards; i++)
        shards[i].material = i && src->shards[i].material == src->shards[i - 1].material ?
            shards[i - 1].material : d3_keep_str(&p, src->shards[i].material);
    dst->shards = shards;

    d3.kept_cur = next;
    d3.kept_shots = shots;
}

// the copies and the engine's thread, forgotten (a new engine, a dead one)
static void d3_thread_reset(void)
{
    for (int i = 0; i < 2; i++) {
        Z_Free(d3.kept[i].mem);
        memset(&d3.kept[i], 0, sizeof(d3.kept[i]));
    }
    d3.kept_cur = 0;
    d3.kept_shots = 0;
    d3.threaded = false;
    d3.in_sync = false;
    d3.sync_missed = false;
    d3.late_us = D3_TIC_US / 4;
}

// the game stops after the frame its thread is in (we stopped running it)
static void d3_hold(void)
{
    if (d3.threaded)
        d3.api->hold();
}

// the frame's entities' material swaps (entity_t.material_remap)
static int  d3_remap[D3_MAX_REMAP][2];
static int  d3_numremap;
// ... and their cross-fades part of the way (entity_t.material_fades)
#define D3_MAX_FADES        256
static material_fade_t d3_fades_now[D3_MAX_FADES];
static int  d3_numfades;
// ... and their glows on a clock now (entity_t.d3_glow_levels)
#define D3_MAX_GLOW_NOW     512
static int  d3_glow_now[D3_MAX_GLOW_NOW][2];
static int  d3_numglow;
// a glow's level over 16 seconds for an entity's parms (d3_glow_mean), kept: a
// material number and the parms, its time offset (parm4) left out; mean 0 =
// steady for them. Emptied with the map.
#define D3_GLOW_MEANS       512
typedef struct {
    int         mat;
    float       parms[12];
    float       mean;
} d3_glow_mean_t;
static d3_glow_mean_t d3_glow_means[D3_GLOW_MEANS];

static char d3_base_path[MAX_OSPATH];
static char d3_save_path[MAX_OSPATH];
static d3e_import_t d3_import;      // the engine keeps a pointer to it

static void d3_fx_clear(void);      // EFFECTS

/*
===============================================================================

THE ENGINE

===============================================================================
*/

// Doom 3's console text, without its colour escapes (^1 .. ^9)
static void d3_print(const char *text)
{
    char    buf[MAXPRINTMSG];
    size_t  o = 0;

    for (const char *s = text; *s && o < sizeof(buf) - 1; s++) {
        if (s[0] == '^' && s[1] >= '0' && s[1] <= '9') {
            s++;
            continue;
        }
        buf[o++] = *s;
    }
    buf[o] = 0;
    Com_Printf("%s", buf);
}

/*
DOOM 3'S LOADING SCREEN (Matt, 2026-11-29: "can we show the inbetween level
load screens" - the map's picture, its name and blurb, LOADING and its bar).
The engine loads a map within one frame(), seconds that hold our thread; it
hands its loading screen over each time it draws it again (API 16,
d3e_import_t.loading) and we show it there and then. It stays up through
Quake II's own load of that map after (following it, CL_D3_Frame), until the
game's first view of it is drawn: CL_D3_DrawLoading. Not Quake II's loading
plaque, half console or black screen.
*/
static void d3_loading_clear(void)
{
    if (d3.loading_pic)
        R_UnregisterImage(d3.loading_pic);
    d3.loading_pic = 0;
    Z_Free(d3.loading_rgba);
    d3.loading_rgba = NULL;
    d3.loading = false;
    d3.warming = false;
    d3.warm_frames = 0;
    d3.loading_own = false;
}

/* Its image, from the kept picture: made OUTSIDE a frame - the renderer takes
   a new image to the GPU at a frame's start (vkpt R_BeginFrame_RTX), and one
   made while a frame was drawn showed as the missing-texture magenta, 11-29.
   The image takes the pixels and frees them (d3_update_screen). */
static void d3_loading_register(void)
{
    if (!d3.loading || d3.loading_pic || !d3.loading_rgba)
        return;
    const size_t size = (size_t)d3.loading_width * d3.loading_height * 4;
    byte *pixels = Z_Malloc(size);
    memcpy(pixels, d3.loading_rgba, size);
    d3.loading_serial++;
    d3.loading_pic = R_RegisterRawImage(va("**d3loading**[%d]", d3.loading_serial), d3.loading_width,
                                        d3.loading_height, pixels, IT_SPRITE, IF_SRGB | IF_NO_MIPMAPS | IF_VIDEO);
    if (!d3.loading_pic)
        Z_Free(pixels);
}

static void d3_loading(const unsigned char *rgba, int width, int height)
{
    if (!rgba || width <= 0 || height <= 0 || width > 4096 || height > 4096 || d3.state != D3_RUNNING)
        return;
    if (!d3.loading_rgba || width != d3.loading_width || height != d3.loading_height) {
        Z_Free(d3.loading_rgba);
        d3.loading_rgba = Z_Malloc(width * height * 4);
        d3.loading_width = width;
        d3.loading_height = height;
    }
    // opaque: what nothing covers is the black it was drawn over
    const byte *in = rgba;
    byte *out = d3.loading_rgba;
    for (int i = 0; i < width * height; i++, in += 4, out += 4) {
        out[0] = in[0];
        out[1] = in[1];
        out[2] = in[2];
        out[3] = 255;
    }
    if (d3.loading_pic)
        R_UnregisterImage(d3.loading_pic);
    d3.loading_pic = 0;
    if (!d3.loading)
        d3.loading_start = Sys_Milliseconds();
    d3.loading = true;
    d3.warming = false;
    d3.warm_frames = 0;
    d3.loading_frame = d3_scene()->frame;
    d3.loading_reads = d3.scene_reads;
    d3.loading_own = false;
    d3_loading_register();
    SCR_UpdateScreen();

    // tests: d3_loading_shots N - the first N shown, a second apart, to
    // screenshots/d3t_load<n> (nothing else runs while the engine loads)
    static cvar_t *d3_loading_shots;
    static int shots;
    static unsigned shot_time;
    if (!d3_loading_shots)
        d3_loading_shots = Cvar_Get("d3_loading_shots", "0", 0);
    if (shots < d3_loading_shots->integer && (!shots || Sys_Milliseconds() - shot_time >= 1000)) {
        Cmd_ExecuteString(&cmd_buffer, va("screenshothdr d3t_load%d", shots));
        shots++;
        shot_time = Sys_Milliseconds();
    }
}

// "d3/alphalabs1" -> game "doom3", map "alphalabs1"; false for a map that is not Doom 3's
static bool d3_split_map(const char *mapname, char *game, size_t gamesize, char *map, size_t mapsize)
{
    if (!Q_strncasecmp(mapname, "d3/", 3)) {
        Q_strlcpy(game, "doom3", gamesize);
        Q_strlcpy(map, mapname + 3, mapsize);
        return true;
    }
    if (!Q_strncasecmp(mapname, "d3xp/", 5)) {
        Q_strlcpy(game, "d3xp", gamesize);
        Q_strlcpy(map, mapname + 5, mapsize);
        return true;
    }
    return false;
}

/* DOOM 3 AS LOUD AS QUAKE II (d3_volume_dB, live; Matt, 2026-12-03: "the sound
   in doom3 is still really quiet when compared with quake and quake2"). The
   game's sound is its own (the DLL's OpenAL), at the s_volume_dB given here.
   - Quake II's s_volume is a perceptual slider, S_GetLinearVolume's 50 dB
     curve (0.7 = -15 dB); it was taken as a linear gain (0.7 = -3 dB). At 1
     both are 0 dB.
   - dhewm3's s_scaleDownAndClamp (on) clamps each sound at full gain and then
     takes it to 0.333, -9.5 dB, against OpenAL's limiter; stock Doom 3 played a
     sound at full gain, and Quake II plays its own (as hot, peaks at 0 dBFS)
     at full gain. d3_volume_dB is added on top: 9.5 brings a full sound back
     to full, the mix as it was and the slider as before (nothing reaches
     OpenAL's per-source clamp until past 9.5, where the loudest stop rising).
     0 = as before. */
static float d3_sound_volume_db(void)
{
    static cvar_t *s_volume;
    if (!s_volume)
        s_volume = Cvar_FindVar("s_volume");
    const float gain = S_GetLinearVolume(s_volume ? s_volume->value : 1.0f);
    if (gain <= 0.0f)
        return -80.0f;      // Quake II's own floor: silent
    return 20.0f * log10f(gain) + d3_volume_dB->value;
}

/* THE DLL REALLY GOES (SHUT DOWN WHEN ANOTHER GAME PLAYS; Matt, 2026-12-07:
   "I was playing the enpro map and switched to the admin map and the doom3
   game stopped" - "the engine did not start: d3engine: init called twice").
   A thread still running in the DLL keeps it loaded past FreeLibrary - the
   C runtime holds the module of a std::thread's code while it runs - and the
   next LoadLibrary gives that copy back, its engine already shut down. OpenAL
   Soft's WASAPI message thread never ended (d3engine.cmake ends it now, at the
   engine's shutdown: measured with d3host -restart, STILL LOADED on WASAPI,
   let go of on wave and DirectSound); the GUI screens' workers end a moment
   after the shutdown asks them to. So: wait for it to go, up to two seconds. */
static char d3_library_path[MAX_OSPATH];

static bool d3_library_gone(const char *path)
{
    const unsigned start = Sys_Milliseconds();
    while (Sys_LibraryLoaded(path)) {
        if (Sys_Milliseconds() - start > 2000)
            return false;
        Sys_Sleep(1);
    }
    return true;
}

static bool d3_start(const char *game, const char *map)
{
    char        path[MAX_OSPATH];
    void        *entry;

    if (d3.state == D3_DEAD)
        return false;

    if (Q_snprintf(path, sizeof(path), "%s/%s/d3engine" LIBSUFFIX, sys_basedir->string,
                   d3_engine_dir->string) >= sizeof(path))
        return false;

    // the last engine's DLL not gone yet (SHUT DOWN WHEN ANOTHER GAME PLAYS):
    // loading it now would give that copy back, its engine shut down
    if (!d3_library_gone(path)) {
        Com_EPrintf("Doom 3: the last engine's %s is still loaded; restart Q2RTX to play Doom 3 again\n", path);
        d3.state = D3_DEAD;
        return false;
    }
    Q_strlcpy(d3_library_path, path, sizeof(d3_library_path));

    entry = Sys_LoadLibrary(path, D3E_GET_API_NAME, &d3.library);
    if (!entry) {
        Com_EPrintf("Doom 3: cannot load %s\n", path);
        d3.state = D3_DEAD;
        return false;
    }

    Q_strlcpy(d3_base_path, sys_basedir->string, sizeof(d3_base_path));
    Q_snprintf(d3_save_path, sizeof(d3_save_path), "%s/d3save",
               sys_homedir->string[0] ? sys_homedir->string : sys_basedir->string);

    memset(&d3_import, 0, sizeof(d3_import));
    d3_import.api_version = D3E_API_VERSION;
    d3_import.base_path = d3_base_path;
    d3_import.save_path = d3_save_path;
    d3_import.print = d3_print;
    d3_import.loading = d3_loading;

    d3.api = ((d3e_get_api_t)entry)(&d3_import);
    if (!d3.api) {
        Com_EPrintf("Doom 3: %s is not API version %d\n", path, D3E_API_VERSION);
        Sys_FreeLibrary(d3.library);
        d3.library = NULL;
        d3.state = D3_DEAD;
        return false;
    }

    // the renderer's front end runs (it poses the models and finds what is in
    // view) on no GPU: no shadow volumes, no images. Its sound is its own: the
    // DLL's OpenAL, at Quake II's volume (CL_D3_Frame)
    char sens[32], pitch[32], vol[32], burn[32], mapcmd[MAX_QPATH + 8];
    Q_snprintf(sens, sizeof(sens), "%g", sensitivity->value);
    d3.volume_db = d3_sound_volume_db();
    Q_snprintf(vol, sizeof(vol), "%g", d3.volume_db);
    d3.sound_paused = false;
    d3.mouse_pace = -1;
    // GL FRONT END: on the command line too, so the first map loads without it
    d3.gl_front_end = d3_gl_front_end->integer ? 1 : 0;
    // BURN DELAY (d3engine d3e_main.cpp): on the command line, so the defs
    // are patched with it before the first map spawns its monsters
    d3.burn_delay = max(d3_burn_delay->value, 0.0f);
    Q_snprintf(burn, sizeof(burn), "%g", d3.burn_delay);
    // THE ARCADE MACHINE (arcade.c): its own music and voice off from the start
    d3.arcade_quiet = CL_Arcade_Quiet();
    d3.arcade_play = 0;     // the engine's default; d3_frame sends a change
    d3.sensitivity = sensitivity->value;
    d3.m_pitch = m_pitch->value * (m_invert->integer ? -1.f : 1.f);
    Q_snprintf(pitch, sizeof(pitch), "%g", d3.m_pitch);
    if (map)
        Q_concat(mapcmd, sizeof(mapcmd), "game/", map);

    const char *argv[48];
    int argc = 0;
#define ARG3(a, b, c)   (argv[argc++] = (a), argv[argc++] = (b), argv[argc++] = (c))
    ARG3("+set", "com_skipRenderer", "0");
    ARG3("+set", "r_shadows", "0");
    ARG3("+set", "image_preload", "0");
    ARG3("+set", "s_noSound", "0");
    ARG3("+set", "s_volume_dB", vol);
    ARG3("+set", "r_fullscreen", "0");
    ARG3("+set", "sensitivity", sens);
    ARG3("+set", "m_pitch", pitch);
    ARG3("+set", "d3e_burnDelay", burn);
    ARG3("+set", "d3e_arcade", d3.arcade_quiet ? "1" : "0");
    ARG3("+set", "r_singleLight", d3.gl_front_end ? "-1" : D3_NO_LIGHT);
    ARG3("+set", "r_skipSubviews", d3.gl_front_end ? "0" : "1");
    // its menus fill its 640 x 480 screen, which our page shows at 4:3
    // (CL_D3_MenuDraw): not squeezed again for a wide video mode of its own
    ARG3("+set", "r_scaleMenusTo43", "0");
    if (!strcmp(game, "d3xp"))
        ARG3("+set", "fs_game", "d3xp");
#undef ARG3
    // no map: not the main menu the engine opens by itself either (Common.cpp:
    // no command but "set"s on its command line -> StartMenu(true)), which
    // plays its id logo first. CL_D3_MenuOpen opens it without (Matt,
    // 2026-12-02: "It shouldn't play when you select doom from the menu"):
    // the logo is one of the two the attract loop opens on (common.c). A
    // "wait" is a command that does nothing.
    if (map) {
        argv[argc++] = "+map";
        argv[argc++] = mapcmd;
    } else {
        argv[argc++] = "+wait";
    }

    Com_Printf("Doom 3: starting the engine (%s), %s %s\n", game, map ? "map" : "its", map ? map : "menu");
    d3_thread_reset();  // THE GAME'S OWN THREAD: switched on by the first frame
    int result = d3.api->init(argc, argv);
    if (result != D3E_RUNNING) {
        Com_EPrintf("Doom 3: the engine did not start: %s\n", d3.api->error());
        d3.state = D3_DEAD;
        return false;
    }

    d3.state = D3_RUNNING;
    Q_strlcpy(d3.game, game, sizeof(d3.game));
    Q_strlcpy(d3.map, map ? map : "", sizeof(d3.map));
    return true;
}

// let go of every key passed down (the input is going elsewhere)
static void d3_release_keys(void)
{
    if (!d3.any_held || d3.state != D3_RUNNING)
        return;
    for (int k = 0; k < 256; k++) {
        if (!d3.held[k])
            continue;
        d3e_input_t in = { D3E_INPUT_KEY, k, 0 };
        d3.api->input(&in);
        d3.held[k] = 0;
    }
    d3.any_held = false;
}

static void d3_died(int result)
{
    if (result == D3E_FATAL)
        Com_EPrintf("Doom 3: the engine stopped: %s\n", d3.api->error());
    else
        Com_Printf("Doom 3: the engine quit\n");
    d3.state = D3_DEAD;
    d3.active = false;
    d3_loading_clear();
    // its thread ends (idle now: the engine is gone)
    if (d3.threaded)
        d3.api->threaded(0);
    d3_thread_reset();
}

/*
A WAY OUT OF ITS MENU (2026-12-02): its main menu's QUIT CURRENT GAME or EXIT,
confirmed (d3e_menu.cpp THE WAYS OUT) - the game, if one was up, has ended,
and its main menu is up out of one. Matt: "Exit game in the doom menu should
have restarted the attract mode." Our page closes, the game's sounds stop
(no frames of it run from here), and the attract loop starts again from its
logo (common.c "attract"), which takes Quake II off the map that stood in
for the game.
*/
static void d3_menu_way_out(void)
{
    Com_Printf("Doom 3: left from its menu - back to the attract loop\n");
    d3_release_keys();
    if (!d3.sound_paused) {
        d3.api->pause(1);
        d3.sound_paused = true;
    }
    Cbuf_AddText(&cmd_buffer, "forcemenuoff\nattract\n");
}

/*
===============================================================================

THE MAP'S MODELS

===============================================================================
*/

static int d3_baked_cmp(const void *a, const void *b)
{
    return Q_stricmp(((const d3_baked_t *)a)->model, ((const d3_baked_t *)b)->model);
}

static void d3sl_free(void);    // SCRIPTED LIGHTS
static cvar_t *d3_shards;               // GLASS SHARDS
static void d3_shards_forget(void);
static void d3_shards_register(void);

static void d3_clear_models(void)
{
    d3sl_free();
    d3_shards_forget();
    d3.numviews = 0;
    Z_Free(d3.entpos[0]);
    Z_Free(d3.entpos[1]);
    d3.entpos[0] = d3.entpos[1] = NULL;
    d3.numentpos = 0;
    for (int k = 0; k < 2; k++) {
        Z_Free(d3.jointpool[k]);
        d3.jointpool[k] = NULL;
        d3.jointpool_alloc[k] = d3.jointpool_used[k] = 0;
    }
    Z_Free(d3.lerpjoints);
    d3.lerpjoints = NULL;
    d3.lerpjoints_alloc = 0;
    Z_Free(d3.models);
    Z_Free(d3.baked);
    Z_Free(d3.skins);
    d3.models = NULL;
    d3.baked = NULL;
    d3.skins = NULL;
    d3.numskins = d3.allocskins = 0;
    for (int i = 0; i < D3_SKIN_HASH; i++)
        d3.skinhash[i] = -1;
    Z_Free(d3.modals);
    d3.modals = NULL;
    d3.nummodals = d3.allocmodals = 0;
    memset(d3_glow_means, 0, sizeof(d3_glow_means));
    d3.nodraw = 0;
    for (int i = 0; i < d3.numjointnames; i++) {
        Z_Free(d3.jointnames[i].names);
        Z_Free(d3.jointnames[i].face);
    }
    Z_Free(d3.jointnames);
    d3.jointnames = NULL;
    d3.numjointnames = d3.allocjointnames = 0;
    memset(d3.guis, 0, sizeof(d3.guis));
    d3.numguis = 0;
    d3.arcade_gui = 0;
    if (R_D3GuiCrt)
        R_D3GuiCrt(-1, 0);      // THE ARCADE MACHINE'S TUBE: no screen of this map's yet
    // the screen's image goes with the registration; given again
    d3_fx_clear();
    d3.screen_pic = 0;
    d3.screen_image = 0;
    d3.screen_name[0] = 0;
    d3.screen_serial = -1;
    d3.loading_pic = 0;     // made again from loading_rgba while it is up
    memset(d3.beams, 0, sizeof(d3.beams));
    d3.beam_next = 0;
    d3.first_frame = 0;
    for (int i = 0; i < D3_ENT_GUIS; i++)
        d3.entguis[i].entity_index = -1;
    d3.numentguis = 0;
    d3.nummodels = d3.allocmodels = 0;
    d3.numbaked = 0;
    for (int i = 0; i < D3_MODEL_HASH; i++)
        d3.hash[i] = -1;
}

// a model name as both sides spell it: lower case, '/'
static void d3_model_name(char *out, size_t size, const char *in)
{
    Q_strlcpy(out, in, size);
    for (char *s = out; *s; s++)
        *s = *s == '\\' ? '/' : Q_tolower(*s);
}

// "*N" for the .proc model the map loader kept apart under (name), else 0
static int d3_inline_model(const char *name)
{
    const bsp_t *bsp = cl.bsp;
    if (!bsp || !bsp->d3modelnames)
        return 0;
    for (int i = 1; i < bsp->nummodels; i++)
        if (!Q_stricmp(bsp->d3modelnames[i], name))
            return i;
    return 0;
}

static qhandle_t d3_register(const char *name)
{
    char path[MAX_OSPATH], shortname[MAX_QPATH];

    Q_concat(path, sizeof(path), d3.game, "/", name);
    if (FS_Doom3ShortName(path, shortname, sizeof(shortname)) >= sizeof(shortname))
        return 0;
    return R_RegisterModel(shortname);
}

static const d3_model_t *d3_model_for(const d3e_entity_t *ent)
{
    char        name[MAX_QPATH * 2];
    unsigned    h;
    int         i;

    d3_model_name(name, sizeof(name), ent->model);
    h = Com_HashString(name, D3_MODEL_HASH);
    for (i = d3.hash[h]; i >= 0; i = d3.models[i].next)
        if (!strcmp(d3.models[i].name, name))
            return &d3.models[i];

    if (d3.nummodels == d3.allocmodels) {
        d3.allocmodels = max(256, d3.allocmodels * 2);
        d3.models = Z_Realloc(d3.models, sizeof(d3_model_t) * d3.allocmodels);
    }
    d3_model_t *m = &d3.models[d3.nummodels];
    memset(m, 0, sizeof(*m));
    Q_strlcpy(m->name, name, sizeof(m->name));
    m->kind = ent->kind;
    m->next = d3.hash[h];
    d3.hash[h] = d3.nummodels++;

    const char *ext = COM_FileExtension(name);
    if (ent->kind == D3E_MODEL_MD5) {
        m->handle = d3_register(name);
    } else if (ent->kind == D3E_MODEL_STATIC) {
        if (!Q_stricmp(ext, ".lwo") || !Q_stricmp(ext, ".ase")) {
            m->handle = d3_register(name);
            // its copies the map loader baked where they stand
            d3_baked_t key;
            Q_strlcpy(key.model, name, sizeof(key.model));
            int lo = 0, hi = d3.numbaked;
            while (lo < hi) {
                int mid = (lo + hi) / 2;
                if (d3_baked_cmp(&d3.baked[mid], &key) < 0)
                    lo = mid + 1;
                else
                    hi = mid;
            }
            m->baked_first = lo;
            while (lo < d3.numbaked && !d3_baked_cmp(&d3.baked[lo], &key))
                lo++;
            m->baked_count = lo - m->baked_first;
        } else if (!ext[0]) {
            // a .proc model: one kept apart for the game, or one baked (func_static)
            int n = d3_inline_model(name);
            if (n) {
                char inl[16];
                Q_snprintf(inl, sizeof(inl), "*%d", n);
                m->handle = R_RegisterModel(inl);
            }
        }
        // .ma (Maya, RoE): not read yet
    }
    if (d3_show->integer > 1)
        Com_Printf("Doom 3: model %s -> %s\n", name, m->handle ? "drawn" : "not drawn");
    return m;
}

static bool d3_is_baked(const d3_model_t *m, const float *origin)
{
    for (int i = 0; i < m->baked_count; i++) {
        const d3_baked_t *b = &d3.baked[m->baked_first + i];
        if (fabsf(b->origin[0] - origin[0]) < 1 && fabsf(b->origin[1] - origin[1]) < 1 &&
            fabsf(b->origin[2] - origin[2]) < 1)
            return true;
    }
    return false;
}

/*
===============================================================================

THE CLIENT'S HOOKS

===============================================================================
*/

bool CL_D3_Active(void)
{
    return d3.active && d3.state == D3_RUNNING;
}

// the map the scene's view is of ("maps/game/mars_city1.map" -> "mars_city1")
static void d3_scene_map(const d3e_scene_t *scene, char *out, size_t size)
{
    const char *s = scene->map ? scene->map : "";
    if (!Q_strncasecmp(s, "maps/", 5))
        s += 5;
    if (!Q_strncasecmp(s, "game/", 5))
        s += 5;
    COM_StripExtension(out, s, size);
}

/* Its game has shown no view of this map yet: the engine loads a map in its
   first frame after the "map" command (seconds, the window held on what it
   showed last), and its first view is the intro's camera. Until then the
   screen is black (SCR_DrawActive), not Quake II's view from the start. */
/* A LIGHT FLICKERING WITH ITS SOUND (bsp_d3.c find_style, bspd3style_t
   sound): how loud the sound of the nearest light of style `style` is now, as
   the engine hears it (API 13, d3e_light_sound_t: Doom 3's own sound, the
   amplitude R_AddLightSurfaces read as "sound"). A light is the engine's by
   where it stands. Worked out once a scene, for every style; false while
   none of the style's lights is heard (no sound of its own, or another map),
   when the caller keeps its steady 0.75. d3_light_sound 0 (live): always that. */
#define D3_SOUND_STYLES 64

/* SEEN ONLY IN ITS SPECTRUM'S LIGHT (d3material_t.spectrum, bsp_d3.c
   spectrum_style): how lit spectrum (n)'s lights are now (API 17,
   d3e_spectrum_light_t) - the brightest of them against its own colour (the
   invasion's light: its stinger's loudness; the skull's: its fire), at least
   d3_spectrum_floor while one is on, 0 with none on - eased towards that over
   d3_spectrum_fade seconds, so it fades in and out (Matt, 2026-11-29: "the
   effect should fade in and out and be visible then not visible"), and times
   d3_spectrum. All live: d3_spectrum 0 never shows them. d3_show 5 prints the
   levels. */
#define D3_SPECTRA  8

/* SPECTRUM LIGHTS' REACH (d3_spectrum_reach, live). A spectrum's glow showed
   wherever it was, as lit as the brightest of its lights - and Doom 3 shows it
   only where one of them reaches. commoutside's hell hallway (Matt,
   2026-12-09: "the glowing pentagrams are just on. I think they should only fade
   in and out... when you go into the hall the regular lights shut off then these
   pentagrams are supposed to light up every couple seconds but not the whole
   thing like a little chunk of it lights up and it looks like it travels down the
   hall"): its one spectrum light (light_5229, lights/roundfire_spectrumLight,
   200 x 200 x 300) rides spectrumlight_mover down the hall, and every symbol
   along it showed at once. Now each light of a spectrum is eased on its own
   (d3_spectrum_fade), and the renderer gets where each is, how far it reaches and
   how lit it is against its spectrum (refdef_t.d3_spectrum_lights): a glow shows
   by the falloff of the nearest one (vkpt vertex_buffer.h d3_spectrum_reach,
   roundfire's: about (1 - r^2)^2 across, and the same up and down).
   d3_spectrum_reach 0: everywhere, as before. */
#define D3_SPECTRUM_LIGHTS  32      // vkpt shader constants.h MAX_D3_SPECTRUM_LIGHTS
static float d3_spectrum_light_eased[D3_SPECTRUM_LIGHTS];
static float d3_spectrum_eased[D3_SPECTRA];     // CL_D3_SpectrumLevel's, before d3_spectrum

float CL_D3_SpectrumLevel(int n)
{
    static cvar_t *d3_spectrum, *d3_spectrum_floor, *d3_spectrum_fade;
    float *const eased = d3_spectrum_eased;
    static unsigned eased_time;
    static int light_count;
    if (!d3_spectrum) {
        d3_spectrum = Cvar_Get("d3_spectrum", "0.6", 0);
        d3_spectrum_floor = Cvar_Get("d3_spectrum_floor", "0.2", 0);
        d3_spectrum_fade = Cvar_Get("d3_spectrum_fade", "0.4", 0);
    }
    if (n <= 0 || n >= D3_SPECTRA || !CL_D3_Active())
        return 0;
    const d3e_scene_t *scene = d3_scene();
    if (!scene || !scene->has_view)
        return 0;

    // once a frame: every spectrum's level now, and each eased towards it
    if (cls.realtime != eased_time) {
        const float dt = eased_time && cls.realtime > eased_time ? (cls.realtime - eased_time) * 0.001f : 0.0f;
        eased_time = cls.realtime;
        float target[D3_SPECTRA] = { 0 };
        float light_target[D3_SPECTRUM_LIGHTS] = { 0 };
        for (int i = 0; i < scene->num_spectrum_lights; i++) {
            const d3e_spectrum_light_t *l = &scene->spectrum_lights[i];
            if (l->spectrum <= 0 || l->spectrum >= D3_SPECTRA)
                continue;
            const float own = max(l->color[0], max(l->color[1], l->color[2]));
            if (own <= 1.0f / 255.0f)
                continue;   // off
            float v = max(l->shade[0], max(l->shade[1], l->shade[2])) / own;
            v = max(v, d3_spectrum_floor->value);
            target[l->spectrum] = max(target[l->spectrum], v);
            if (i < D3_SPECTRUM_LIGHTS)
                light_target[i] = min(v, 2.0f);
        }
        const float tau = max(d3_spectrum_fade->value, 0.0f);
        const float k = tau > 0.001f ? 1.0f - expf(-dt / tau) : 1.0f;
        // each light on its own (SPECTRUM LIGHTS' REACH): from 0 when the
        // list is another one (a map change)
        if (light_count != scene->num_spectrum_lights) {
            light_count = scene->num_spectrum_lights;
            memset(d3_spectrum_light_eased, 0, sizeof(d3_spectrum_light_eased));
        }
        for (int i = 0; i < D3_SPECTRUM_LIGHTS; i++) {
            d3_spectrum_light_eased[i] += (light_target[i] - d3_spectrum_light_eased[i]) * k;
            if (d3_spectrum_light_eased[i] < 0.002f && light_target[i] <= 0)
                d3_spectrum_light_eased[i] = 0;
        }
        for (int s = 1; s < D3_SPECTRA; s++) {
            clamp(target[s], 0.0f, 2.0f);
            eased[s] += (target[s] - eased[s]) * k;
            if (eased[s] < 0.002f && target[s] <= 0)
                eased[s] = 0;
        }
        if (d3_show->integer == 5 && (eased[1] > 0 || target[1] > 0))
            Com_Printf("D3SPECTRUM %u target %.3f eased %.3f\n", cls.realtime, target[1], eased[1]);
    }
    return eased[n] * max(d3_spectrum->value, 0.0f);
}

// SPECTRUM LIGHTS' REACH for the renderer this frame (refdef_t.d3_spectrum_lights)
static void d3_spectrum_give_renderer(void)
{
    static cvar_t *d3_spectrum_reach;
    static float out[D3_SPECTRUM_LIGHTS * 8];
    if (!d3_spectrum_reach)
        d3_spectrum_reach = Cvar_Get("d3_spectrum_reach", "1", 0);
    if (!d3_spectrum_reach->integer)
        return;
    const d3e_scene_t *scene = d3_scene();
    if (!scene || !scene->has_view || scene->num_spectrum_lights <= 0)
        return;
    CL_D3_SpectrumLevel(1);     // this frame's levels, eased
    int n = 0;
    for (int i = 0; i < scene->num_spectrum_lights && i < D3_SPECTRUM_LIGHTS; i++) {
        const d3e_spectrum_light_t *l = &scene->spectrum_lights[i];
        if (l->spectrum <= 0 || l->spectrum >= D3_SPECTRA)
            continue;
        const float all = d3_spectrum_eased[l->spectrum];
        float *o = out + n * 8;
        VectorCopy(l->origin, o);
        o[3] = (float)l->spectrum;
        VectorCopy(l->radius, o + 4);
        o[7] = all > 0.0001f ? min(d3_spectrum_light_eased[i] / all, 1.0f) : 0.0f;
        n++;
    }
    cl.refdef.num_d3_spectrum_lights = n;
    cl.refdef.d3_spectrum_lights = out;
}

/*
SCRIPTED LIGHTS (common/bsp_d3.c). The map's lights the game changes - on,
off, faded, recoloured, broken - have their fixtures on styles of their own;
each style is held at how lit its brightest light is now: the engine's light
of the same place (API 18, d3e_world_light_t), its colour against its _color.
A light the list never had yet is as the map starts it (start_off: 0); one it
had and lost (hidden, removed) is off. d3_scripted_lights 0: every style at 1
(live; the start_off lights' fixtures then glow from the start, as before).

The lights that ride things and start off - bound to an entity the game
shows later: the hell skulls' fire, roundfire2 - are lights of Q2RTX's where
they are now (any light of the engine's with such a light's material that is
not one of the map's lights where it stands), as bright as their
material makes them this frame (d3_bound_light times their radius, as the
gun's flash; 0 none, live). Matt, 2026-11-29: "The flying skull should look
like it's on fire." Off since the same day (d3_bound_light 0): a light the
light editor never saw lit the start's lift and the bridge once Round 15's
squarelight1 name put that material on the list ("Any light source added
should be modifiable through that system") - LIGHTS THAT RIDE, below.

LIGHTS THAT RIDE (Matt, 2026-11-29: "I need to be able to edit those bound
lights"). A light bound to something - a lift's lamp, the bridge's floor
lights, the crane's, a skull's fire - is a dormant light of the editor's like
the rest (bsp_d3.c build_entity_string), and it is followed where the game
has it now: the engine says where its entity is (d3e_export_t.entity_place,
by bspd3light_t.name), and the move from where the entity stood as the map
started (bspd3light_t.ent_origin, ent_axis) takes any point placed against
the light as the map stood to where it is now (CL_D3_LightRide): its marker,
the light standing in for it (lightedit.c), and the engine's light of it,
found there for its level (d3sl_update).

LIVE LIGHTS. Every light of the map, not only the ones on a style: each one's
level now goes to the renderer (refdef_t.d3_lights), and every face that is a
light's fixture (mface_t.d3light) glows by it, and shines by it: its colour
against its _color (on, off, faded, recoloured), times its flicker - the
engine's shade over its colour, against its material's peak
(bspd3light_t.flicker) - unless its fixture flickers by a material of its own.
The light styles held 51 of them; mc_underground has 621 lights, 112 groups the
script changes, 37 of which had a style, and its flickers had what was left
(Matt, 2026-11-29: "none of the flickering light styles have been implemented",
"The lights didn't go off in this room like they were scripted to"). Its
dormant light (bsp_d3.c build_entity_string "_d3light"), and the light editor's
replacement of it, follow it too (CL_D3_LiveLight). d3_scripted_lights 0: all
at 1, live.
*/
#define D3SL_HASH   1024
static struct {
    const bsp_t *bsp;
    int         frame;              // the scene they were read from
    int         count;
    float       *level;             // per .map light: its colour now / its _color
    float       *rgb;               // per .map light: rgb now against its _color (LIVE LIGHTS)
    byte        *claimed;           // this list's light of it found
    byte        *seen;              // the engine's list ever had it
    int         *next;              // hash chains
    int         head[D3SL_HASH];
    float       style[MAX_LIGHTSTYLES];  // -1: not a scripted style
    int         matched;            // lights found in the last list
    char        (*bound)[64];       // the materials of the bound lights
    int         numbound;
    int         numtints;           // entities' colours this frame, in rgb after the shares
    // LIGHTS' OWN LAMPS (d3sl_own_light): per .map light, its flicker this
    // frame (1 still); the named ones sorted by name; chains by where each
    // light's entity stands
    float       *flick;
    // EACH LIGHT'S OWN FLICKER (d3sl_flicker_shown): per .map light, its top of late
    float       *fhi;
    int         *byname;
    int         numnamed;
    int         ehead[D3SL_HASH];
    int         *enext;
    int         numshares;          // shared fixtures' slots, in rgb after the lights (d3sl_shares)
    float       *sharepeak;         // per share: its brightest light's _color
    float       *shareacc;          // per share: its lights' colours now, summed
    // LIGHTS THAT RIDE: per .map light, where its entity is now (origin, axis
    // rows), when it is a bound one the game has
    byte        *placed;
    float       (*place)[12];
    byte        *wclaimed;          // per light of the engine's list: one of the map's has it
    int         wclaimed_alloc;
} d3sl;

/* how many of the game's models a frame can give their colour (d3sl_tint).
   256 was too few: mc_underground draws 344 coloured models a frame (headless
   d3host -track, 2026-11-30), so about 88 got none and were drawn white - 35
   of them lights' own lamps (airlock door lights, the post-invasion red
   bclights), which never went off, faded or flickered with their lights
   (Matt, 11-30: "None of the flickering emissives are working", "when the
   lights cut out in this room the light above the door ... should go off
   too"). Still capped by BSP_D3_MAX_LIVE_LIGHTS with the map's lights. */
#define D3SL_TINTS  1280

static cvar_t *d3_scripted_lights, *d3_bound_light, *d3_bound_light_size, *d3_lamp_flicker, *d3_lamp_own_flicker;

static unsigned d3sl_key(const float *o)
{
    const int x = (int)floorf(o[0] + 0.5f), y = (int)floorf(o[1] + 0.5f), z = (int)floorf(o[2] + 0.5f);
    return ((unsigned)x * 73856093u ^ (unsigned)y * 19349663u ^ (unsigned)z * 83492791u) & (D3SL_HASH - 1);
}

static void d3sl_free(void)
{
    Z_Free(d3sl.level);
    Z_Free(d3sl.rgb);
    Z_Free(d3sl.claimed);
    Z_Free(d3sl.seen);
    Z_Free(d3sl.next);
    Z_Free(d3sl.bound);
    Z_Free(d3sl.sharepeak);
    Z_Free(d3sl.shareacc);
    Z_Free(d3sl.placed);
    Z_Free(d3sl.place);
    Z_Free(d3sl.wclaimed);
    Z_Free(d3sl.flick);
    Z_Free(d3sl.fhi);
    Z_Free(d3sl.byname);
    Z_Free(d3sl.enext);
    memset(&d3sl, 0, sizeof(d3sl));
}

// the .map light standing at `o`, -1 none. `material`: of the ones not claimed
// yet this list, the first of that material, else the first (two lights in one
// place: the engine's lights come in the map's order)
static int d3sl_find(const float *o, const char *material)
{
    int any = -1;
    for (int i = d3sl.head[d3sl_key(o)]; i >= 0; i = d3sl.next[i]) {
        const float *p = d3sl.bsp->d3lights[i].origin;
        if (fabsf(p[0] - o[0]) >= 0.5f || fabsf(p[1] - o[1]) >= 0.5f || fabsf(p[2] - o[2]) >= 0.5f)
            continue;
        if (!material)
            return i;
        if (d3sl.claimed[i])
            continue;
        if (!strcmp(d3sl.bsp->d3lights[i].material, material))
            return i;
        if (any < 0)
            any = i;
    }
    return any;
}

/*
LIGHTS' OWN LAMPS (Matt, 2026-11-29: the strip over mc_underground's MOXIMO
door "should flicker", and should go off "when the lights go dark in this
room"; "we need to do this correct systemically"). A light can carry a model
of its own - its lamp: light_2489's brush model is that strip and its housing -
which the game draws, coloured by the light: idLight::SetLightLevel puts the
light's colour times its level in the model's shaderParm0-2, so the lamp's
"colored" glow fades and goes out with it (target_light_fadeout, Off). That
much came through (d3sl_tint). The light's flicker did not, and in Doom 3 it
does: the light gives its model its material as the referenceShader
(Light.cpp:343), and the renderer puts that material's stage-0 colour now -
tables, hum, fades - in the model's parm0-2 (tr_light.cpp:1255-1270), so the
lamp flickers with its light. Now the lamp is that colour times its light's
flicker this frame (d3sl_live: shade over colour), as a fixture of the map's is
(LIVE LIGHTS), for every light with a model of its own: what Doom 3 draws. A
brush model is found by its name, the light entity's; a model file by standing
exactly where a light entity stands (a lamp the mapper set on its light).
d3_lamp_flicker 0: the colour only, steady (the old way, NOT stock). Live.

A LAMP FLICKERS WHATEVER ITS FIXTURES DO (Matt, 2026-12-15, comm1's Satellite
Control Skyway: "This light should flicker too" - light_4951, biground1_snd
with light_broken_02, its model the octagon striplight3_break). Two trilight2
triangles 40 units off, whose glow blinks on its own (blamptable 0.90-0.95),
follow it too, and one such fixture marks its whole light OWN_FLICKER: its
flicker was dropped everywhere, its own lamp's too, so the lamp stood steady
while its hum ran 0.10-0.78. Stock's lamp pulses with it (referenceShader,
above) whatever any fixture of the map does. Now its own lamp takes its
flicker always; its map fixtures under OWN_FLICKER still don't (a blink of
their own, not two). d3_lamp_own_flicker 0: the old way. Live.
*/
static const bsp_t *d3sl_sort_bsp;

static int d3sl_name_cmp(const void *a, const void *b)
{
    return Q_stricmp(d3sl_sort_bsp->d3lights[*(const int *)a].name, d3sl_sort_bsp->d3lights[*(const int *)b].name);
}

static void d3sl_own_lamps_init(const bsp_t *bsp)
{
    d3sl.flick = Z_Malloc(sizeof(float) * max(d3sl.count, 1));
    d3sl.fhi = Z_Mallocz(sizeof(float) * max(d3sl.count, 1));
    d3sl.byname = Z_Malloc(sizeof(int) * max(d3sl.count, 1));
    d3sl.enext = Z_Malloc(sizeof(int) * max(d3sl.count, 1));
    d3sl.numnamed = 0;
    for (int k = 0; k < D3SL_HASH; k++)
        d3sl.ehead[k] = -1;
    for (int i = d3sl.count - 1; i >= 0; i--) {
        const bspd3light_t *l = &bsp->d3lights[i];
        d3sl.flick[i] = 1.0f;
        if (l->name[0])
            d3sl.byname[d3sl.numnamed++] = i;
        // one that rides something stands somewhere else now: by name only
        if (l->flags & BSP_D3LIGHT_BOUND) {
            d3sl.enext[i] = -1;
            continue;
        }
        const unsigned k = d3sl_key(l->ent_origin);
        d3sl.enext[i] = d3sl.ehead[k];
        d3sl.ehead[k] = i;
    }
    d3sl_sort_bsp = bsp;
    qsort(d3sl.byname, d3sl.numnamed, sizeof(int), d3sl_name_cmp);
}

// the .map light whose own model (its lamp) this is, -1 none
static int d3sl_own_light(const d3e_entity_t *ent)
{
    if (!d3sl.bsp || d3sl.bsp != cl.bsp || !d3sl.flick || !ent->model || ent->kind != D3E_MODEL_STATIC)
        return -1;
    const bspd3light_t *lights = d3sl.bsp->d3lights;
    int lo = 0, hi = d3sl.numnamed - 1;
    while (lo <= hi) {
        const int mid = (lo + hi) / 2;
        const int c = Q_stricmp(ent->model, lights[d3sl.byname[mid]].name);
        if (!c)
            return d3sl.byname[mid];
        if (c < 0)
            hi = mid - 1;
        else
            lo = mid + 1;
    }
    for (int i = d3sl.ehead[d3sl_key(ent->origin)]; i >= 0; i = d3sl.enext[i]) {
        const float *p = lights[i].ent_origin;
        if (fabsf(p[0] - ent->origin[0]) < 0.5f && fabsf(p[1] - ent->origin[1]) < 0.5f &&
            fabsf(p[2] - ent->origin[2]) < 0.5f)
            return i;
    }
    return -1;
}

/*
EACH LIGHT'S OWN FLICKER, AS DOOM 3'S SCREEN SHOWED IT. Matt, 2026-11-30,
mc_underground's junction lamp (light_2420: lights/squareishlight_snd, "red
sound * Parm0" - its hum's loudness, 0.68..0.85, a new value every 16 ms,
headless): "it should be flickering from it's normal brightness to less
bright", and no console variable for it: "there are different flicker
effects". Each light's flicker is its own material's - a table's steps at its
speed, a hum's loudness - read from the engine every frame. What hid it:
Doom 3 multiplied the DISPLAY's values by it (the lit wall, the lamp's
"colored" glow, in its 8-bit framebuffer), so the hum's dip to 80% darkened
the screen by 20%; as light here it darkened it about 10% and showed
nothing. So the flicker against its top - the loudest its hum has been of
late (eased down over ~20 s), its table's peak - is taken to the 2.2: the
lamp and the light it casts dip as far on screen as Doom 3's did. Scripted
fades and switching are not flicker: they go through its colour, untouched.
(An on/off switch with a global depth, d3_flicker_onoff/off, came first and
is gone.)
DEEPER THAN DOOM 3'S (Matt, 2026-11-30: "the denoiser is completely dropping
the actual light flicker. Can you make the flicker pattern go a little bit
more dark on it's dark cycle so the effect is more visible"): the power is
2.2 x d3_flicker_depth (live; 1 = as Doom 3's screen dipped, 2 = default).
Its top stays where it is and only the dips go darker: at depth 2 the hum's
dip to 80% shows as ~64% on screen, not 80%. A table that reaches 0 or 1 is
unchanged there; only its in-between steps darken.
*/
static cvar_t *d3_flicker_depth;

/*
THE POWER. Matt, 2026-12-21, delta1: "all the regular lights on this level were
supposed to be off", "The lights were supposed to start off and when you start
the hologram thing they were supposed to turn on but they kind of pulsate". Its
lights and lamps (lights/biground1_global, globalfadelight, striplight3_delta1,
sterlightdecal_global...) are "parm0 * global0": the script sets the global
shader parms for all of them at once - 0 as the map starts, .25 with the key in,
a surge every 12 to 16 s (power_flux: up to 1.5, back to .15), .65 with the
reactor on. A global read as 0 here, so such a light had no peak and its level
was left out: full on from the start.

Now the engine gives the globals with each scene (API 32), and a light, lamp or
model's glow that reads one is at its level against full power, as bright as
Doom 3's screen showed it: to the d3_power_gamma (2.2, live; 1 = that share of
the light). Not a flicker: d3sl_flicker_shown's top eases down, and a steady
quarter power would creep up to full. d3_power 0 (live): full, as before.
*/
static cvar_t *d3_power, *d3_power_gamma;

/* THE REST IS DARK (d3_power_dark, 0.25, live; 0 = off). Between surges delta1's
   script leaves its lights at .25, then .15: next to nothing, but a lamp that
   faint still draws white. Matt, 2026-12-21: "at their lowest value ...
   completely dark so it goes from completely dark to super bright". At that
   level and under the power shows nothing; it eases in over the next
   D3_POWER_EASE, and from there on (the reactor's steady .65, the surges to
   1.5) is as bright as it ever was. */
static cvar_t *d3_power_dark;
#define D3_POWER_EASE 0.3f

float CL_D3_PowerShown(float level)
{
    if (!d3_power || !d3_power->integer)
        return 1;
    float ease = 1;
    if (d3_power_dark->value > 0) {
        ease = max(0.0f, min((level - d3_power_dark->value) / D3_POWER_EASE, 1.0f));
        // the script's .25 comes as a ramp's last step and a float: no glimmer from it
        ease = ease < 0.01f ? 0 : ease * ease * (3 - 2 * ease);
    }
    // a surge to 1.5 no brighter than a style can be: a lamp and its light alike
    return min(powf(max(level, 0.0f), max(d3_power_gamma->value, 0.1f)) * ease, 2.0f);
}

static float d3sl_flicker_shown(int i, float f)
{
    if (!d3sl.fhi || i < 0 || i >= d3sl.count)
        return f;
    float *hi = &d3sl.fhi[i];
    // each frame of the game's (60 a second): its top eased down over ~20 s
    *hi = *hi <= 0.0f ? f : max(f, *hi + (f - *hi) * 0.0008f);
    const float depth = d3_flicker_depth ? max(d3_flicker_depth->value, 0.0f) : 2.0f;
    return *hi > 1e-4f ? powf(min(f / *hi, 1.0f), 2.2f * depth) : f;
}

// light `i`'s rgb now from the engine's light of it (LIVE LIGHTS); and its
// colour now as it is, times its flicker (`absolute`, for SHARED FIXTURES).
// Returns that flicker, 1 still (LIGHTS' OWN LAMPS)
static float d3sl_live(int index, const bspd3light_t *l, const d3e_world_light_t *wl, float *rgb, float *absolute)
{
    // on, off, faded, recoloured: its colour against its _color
    const float own = max(wl->color[0], max(wl->color[1], wl->color[2]));
    // one that spawned black (_color 0 0 0) and is faded in later, as
    // chamber1's red bclights after the invasion: its colour now as it is
    // (against 1/255 it was a white clamp at 4); bsp_d3.c measured its table
    // at white
    const bool black = max(l->colour[0], max(l->colour[1], l->colour[2])) < 1.0f / 255;
    float f = 1.0f;
    for (int c = 0; c < 3; c++)
        rgb[c] = black ? wl->color[c] :
                 l->colour[c] > 0.05f * l->spawn ? wl->color[c] / l->colour[c] : own / l->spawn;
    // its flicker: its shade over its colour, its peak 1 - unless its fixture
    // flickers by its own material (a style of its own): then not on its
    // fixtures, but still on its own lamp (A LAMP FLICKERS WHATEVER ITS
    // FIXTURES DO)
    // (the map's power is no flicker: it goes to every fixture. delta1's wl_25,
    // a blinking panel beside it, left its ceiling lamp lit with the power out:
    // Matt, 2026-12-21)
    const bool own_style = (l->flags & BSP_D3LIGHT_OWN_FLICKER) && !(l->flags & BSP_D3LIGHT_GLOBAL);
    const bool lamp_only = own_style && d3_lamp_own_flicker && d3_lamp_own_flicker->integer;
    float lamp = 1.0f;
    if (l->flicker > 0 && (!own_style || lamp_only) && own > 1e-4f) {
        f = max(wl->shade[0], max(wl->shade[1], wl->shade[2])) / own * l->flicker;
        f = max(0.0f, min(f, 2.0f));
        if (l->flags & BSP_D3LIGHT_GLOBAL)
            f = CL_D3_PowerShown(f);        // THE POWER
        else
            f = d3sl_flicker_shown(index, f);   // EACH LIGHT'S OWN FLICKER
        lamp = f;
        if (lamp_only)
            f = 1.0f;
        VectorScale(rgb, f, rgb);
    }
    for (int c = 0; c < 3; c++) {
        rgb[c] = max(0.0f, min(rgb[c], 4.0f));
        absolute[c] = max(wl->color[c], 0.0f) * f;
    }
    return lamp;
}

/* SHARED FIXTURES (bsp_d3.c): lights standing in one place share one lamp -
   mc_underground's red2green_relay turns light_2414 (red) off and light_51499
   (green) on over one console. Its slot is the colours of the engine's lights
   there now summed, each times its flicker, against the brightest one's
   _color; its faces are untinted. Summed from the engine's lights as they
   are: two in one place with one material are told apart by the order of the
   engine's list, which is not the map's (light_51499 comes first, headless
   2026-11-29) - the sum is the same whichever is taken for which. */
static void d3sl_share_add(int i, const float *absolute)
{
    const int s = d3sl.bsp->d3lights[i].share - d3sl.count - 1;
    if (s >= 0 && s < d3sl.numshares)
        VectorAdd(d3sl.shareacc + s * 3, absolute, d3sl.shareacc + s * 3);
}

// one not in the engine's list, at `rgb` against its _color
static void d3sl_share_add_rgb(int i, const float *rgb)
{
    const bspd3light_t *l = &d3sl.bsp->d3lights[i];
    if (!l->share)
        return;
    vec3_t absolute;
    for (int c = 0; c < 3; c++)
        absolute[c] = rgb[c] * l->colour[c];
    d3sl_share_add(i, absolute);
}

static void d3sl_shares(void)
{
    float *out = d3sl.rgb + d3sl.count * 3;
    for (int s = 0; s < d3sl.numshares; s++)
        for (int c = 0; c < 3; c++)
            out[s * 3 + c] = max(0.0f, min(d3sl.shareacc[s * 3 + c] / max(d3sl.sharepeak[s], 1.0f / 255), 4.0f));
    if (d3sl.numshares)
        memset(d3sl.shareacc, 0, sizeof(float) * 3 * d3sl.numshares);
}

/* LIGHTS THAT RIDE: a point placed against light `live` as the map stood
   (or, RIDE_BACK, one where it is now) to where it is now (or as the map
   stood); RIDE_DIR: a direction. False, and `in` as it is, when the light
   rides nothing or the game has no entity of it now. */
bool CL_D3_LightRide(int live, const vec3_t in, vec3_t out, int how)
{
    VectorCopy(in, out);
    if (live <= 0 || !CL_D3_Active() || !d3sl.bsp || d3sl.bsp != cl.bsp || live > d3sl.count ||
        !d3sl.placed || !d3sl.placed[live - 1])
        return false;
    const bspd3light_t *l = &d3sl.bsp->d3lights[live - 1];
    const float *now = d3sl.place[live - 1];
    const float *from_o = (how & RIDE_BACK) ? now : l->ent_origin;
    const float *to_o = (how & RIDE_BACK) ? l->ent_origin : now;
    vec3_t from_a[3], to_a[3], d, local;
    for (int r = 0; r < 3; r++) {
        VectorCopy((how & RIDE_BACK) ? now + 3 + r * 3 : l->ent_axis[r], from_a[r]);
        VectorCopy((how & RIDE_BACK) ? l->ent_axis[r] : now + 3 + r * 3, to_a[r]);
    }
    if (how & RIDE_DIR)
        VectorCopy(in, d);
    else
        VectorSubtract(in, from_o, d);
    for (int c = 0; c < 3; c++)
        local[c] = DotProduct(d, from_a[c]);
    if (how & RIDE_DIR)
        VectorClear(out);
    else
        VectorCopy(to_o, out);
    for (int c = 0; c < 3; c++)
        VectorMA(out, local[c], to_a[c], out);
    return true;
}

// whether a map light ("_d3light") rides something, whether the game has it
// placed yet or not
bool CL_D3_LightBound(int live)
{
    const bsp_t *bsp = cl.bsp;
    return live > 0 && bsp && bsp->d3 && live <= bsp->numd3lights &&
           (bsp->d3lights[live - 1].flags & BSP_D3LIGHT_BOUND);
}

// it rides a swinging fixture or a desk lamp (bsp_d3.c LAMPS LIGHT THEMSELVES)
bool CL_D3_LightOnLamp(int live)
{
    const bsp_t *bsp = cl.bsp;
    return live > 0 && bsp && bsp->d3 && live <= bsp->numd3lights &&
           (bsp->d3lights[live - 1].flags & BSP_D3LIGHT_ON_LAMP);
}

// a map light's entity name ("light_2381"), or NULL
const char *CL_D3_LightName(int live)
{
    const bsp_t *bsp = cl.bsp;
    if (live <= 0 || !bsp || !bsp->d3 || live > bsp->numd3lights || !bsp->d3lights[live - 1].name[0])
        return NULL;
    return bsp->d3lights[live - 1].name;
}

// whether bound light `i` stands where the map started it (within half a unit)
static bool d3sl_ride_home(int i)
{
    const bspd3light_t *l = &d3sl.bsp->d3lights[i];
    vec3_t now;
    if (!CL_D3_LightRide(i + 1, l->origin, now, 0))
        return true;
    return fabsf(now[0] - l->origin[0]) < 0.5f && fabsf(now[1] - l->origin[1]) < 0.5f &&
           fabsf(now[2] - l->origin[2]) < 0.5f;
}

// once a scene: every .map light's level, and each scripted style's
static void d3sl_update(const d3e_scene_t *scene)
{
    const bsp_t *bsp = cl.bsp;
    if (scene)
        D3Material_SetGlobals(scene->globals);  // THE POWER
    if (!bsp || !bsp->d3 || !bsp->numd3lights) {
        if (d3sl.bsp)
            d3sl_free();
        return;
    }
    if (d3sl.bsp != bsp) {
        d3sl_free();
        d3sl.bsp = bsp;
        d3sl.count = bsp->numd3lights;
        // SHARED FIXTURES: their slots after the lights
        for (int i = 0; i < d3sl.count; i++)
            d3sl.numshares = max(d3sl.numshares, bsp->d3lights[i].share - d3sl.count);
        d3sl.sharepeak = Z_Mallocz(sizeof(float) * max(d3sl.numshares, 1));
        d3sl.shareacc = Z_Mallocz(sizeof(float) * 3 * max(d3sl.numshares, 1));
        for (int i = 0; i < d3sl.count; i++) {
            const int s = bsp->d3lights[i].share - d3sl.count - 1;
            if (s >= 0)
                d3sl.sharepeak[s] = max(d3sl.sharepeak[s], bsp->d3lights[i].spawn);
        }
        d3sl.level = Z_Malloc(sizeof(float) * d3sl.count);
        d3sl.rgb = Z_Malloc(sizeof(float) * 3 * (d3sl.count + d3sl.numshares + D3SL_TINTS));
        d3sl.claimed = Z_Mallocz(d3sl.count);
        d3sl.seen = Z_Mallocz(d3sl.count);
        d3sl.next = Z_Malloc(sizeof(int) * d3sl.count);
        d3sl.bound = Z_Mallocz(sizeof(d3sl.bound[0]) * d3sl.count);
        d3sl.placed = Z_Mallocz(d3sl.count);
        d3sl.place = Z_Mallocz(sizeof(d3sl.place[0]) * d3sl.count);
        for (int k = 0; k < D3SL_HASH; k++)
            d3sl.head[k] = -1;
        for (int i = d3sl.count - 1; i >= 0; i--) {
            const bspd3light_t *l = &bsp->d3lights[i];
            const unsigned k = d3sl_key(l->origin);
            // as the map starts it until the engine's list says
            const float v = (l->flags & BSP_D3LIGHT_START_OFF) ? 0.0f : 1.0f;
            VectorSet(d3sl.rgb + i * 3, v, v, v);
            d3sl_share_add_rgb(i, d3sl.rgb + i * 3);
            d3sl.next[i] = d3sl.head[k];
            d3sl.head[k] = i;
            // lit when what carries it shows (the skulls' fire); those that
            // ride movers from the start (a lift's lamps, a fan's grate
            // pattern) stay as they were
            if ((l->flags & BSP_D3LIGHT_BOUND) && (l->flags & BSP_D3LIGHT_START_OFF)) {
                int b;
                for (b = 0; b < d3sl.numbound && strcmp(d3sl.bound[b], l->material); b++)
                    ;
                if (b == d3sl.numbound)
                    Q_strlcpy(d3sl.bound[d3sl.numbound++], l->material, sizeof(d3sl.bound[0]));
            }
        }
        d3sl_shares();
        d3sl_own_lamps_init(bsp);
        d3sl.frame = -1;
    }
    if (!scene || scene->frame == d3sl.frame)
        return;
    d3sl.frame = scene->frame;

    for (int i = 0; i < d3sl.count; i++) {
        d3sl.level[i] = -1;
        d3sl.flick[i] = 1.0f;
    }
    memset(d3sl.claimed, 0, d3sl.count);
    d3sl.matched = 0;
    // LIGHTS THAT RIDE: where the game has each bound one's entity now
    for (int i = 0; i < d3sl.count; i++) {
        const bspd3light_t *l = &bsp->d3lights[i];
        if (!(l->flags & BSP_D3LIGHT_BOUND) || !l->name[0] || !d3.api || !d3.api->entity_place)
            continue;
        float o[3], a[3][3];
        if (!d3.api->entity_place(l->name, o, a)) {
            d3sl.placed[i] = 0;     // removed: off (below)
            continue;
        }
        d3sl.placed[i] = 1;
        float *p = d3sl.place[i];
        VectorCopy(o, p);
        for (int r = 0; r < 3; r++)
            VectorCopy(a[r], p + 3 + r * 3);
    }
    if (scene->num_world_lights > d3sl.wclaimed_alloc) {
        d3sl.wclaimed_alloc = max(scene->num_world_lights, d3sl.wclaimed_alloc * 2);
        Z_Free(d3sl.wclaimed);
        d3sl.wclaimed = Z_Malloc(d3sl.wclaimed_alloc);
    }
    if (scene->num_world_lights)
        memset(d3sl.wclaimed, 0, scene->num_world_lights);
    for (int w = 0; w < scene->num_world_lights; w++) {
        const d3e_world_light_t *wl = &scene->world_lights[w];
        int i = d3sl_find(wl->origin, wl->material);
        // a bound one somewhere else now: found where it is (below)
        if (i >= 0 && d3sl.placed[i] && !d3sl_ride_home(i))
            i = -1;
        if (i < 0)
            continue;
        d3sl.wclaimed[w] = 1;
        d3sl.claimed[i] = 1;
        const float own = max(wl->color[0], max(wl->color[1], wl->color[2]));
        const float v = own / bsp->d3lights[i].spawn;
        d3sl.level[i] = max(d3sl.level[i], min(v, 4.0f));
        vec3_t absolute;
        d3sl.flick[i] = d3sl_live(i, &bsp->d3lights[i], wl, d3sl.rgb + i * 3, absolute);
        d3sl_share_add(i, absolute);
        if (!d3sl.seen[i])
            d3sl.seen[i] = 1;
        d3sl.matched++;
    }
    for (int i = 0; i < d3sl.count; i++) {
        if (!d3sl.placed[i] || d3sl.claimed[i] || d3sl_ride_home(i))
            continue;
        const bspd3light_t *l = &bsp->d3lights[i];
        vec3_t now;
        CL_D3_LightRide(i + 1, l->origin, now, 0);
        int best = -1;
        float bestd = 1.0f;
        for (int w = 0; w < scene->num_world_lights; w++) {
            const d3e_world_light_t *wl = &scene->world_lights[w];
            if (d3sl.wclaimed[w] || strcmp(wl->material, l->material))
                continue;
            const float d = Distance(wl->origin, now);
            if (d < bestd) {
                bestd = d;
                best = w;
            }
        }
        if (best < 0)
            continue;
        const d3e_world_light_t *wl = &scene->world_lights[best];
        d3sl.wclaimed[best] = 1;
        d3sl.claimed[i] = 1;
        const float own = max(wl->color[0], max(wl->color[1], wl->color[2]));
        d3sl.level[i] = max(d3sl.level[i], min(own / l->spawn, 4.0f));
        vec3_t absolute;
        d3sl.flick[i] = d3sl_live(i, l, wl, d3sl.rgb + i * 3, absolute);
        d3sl_share_add(i, absolute);
        d3sl.seen[i] = 1;
        d3sl.matched++;
    }
    // not in the list: as the map starts it, or gone (hidden, removed) - but
    // one riding a mover holds as it was, being somewhere else now
    for (int i = 0; i < d3sl.count; i++) {
        const bspd3light_t *l = &bsp->d3lights[i];
        if (d3sl.level[i] >= 0)
            continue;
        /* unless the game has no such entity any more: a script removed it.
           delta1's spectrum_move sends speclight1 down the hall with the
           pentagrams once, 3 s, then removes it and its mover; held, it burned
           on where the trip had ended (Matt, 2026-12-22: "suppose to travel down
           the halls with the pentagrams once then turn off"). Seen or not: a
           game saved after that never had it. */
        if ((l->flags & BSP_D3LIGHT_BOUND) && l->name[0] && !d3sl.placed[i] && d3.api && d3.api->entity_place)
            d3sl.level[i] = 0.0f;
        if (d3sl.level[i] >= 0) {
            VectorClear(d3sl.rgb + i * 3);
            d3sl_share_add_rgb(i, d3sl.rgb + i * 3);
            continue;
        }
        if (!(d3sl.seen[i] && (l->flags & BSP_D3LIGHT_BOUND))) {
            const float v = d3sl.seen[i] || (l->flags & BSP_D3LIGHT_START_OFF) ? 0.0f : 1.0f;
            VectorSet(d3sl.rgb + i * 3, v, v, v);
        }
        d3sl_share_add_rgb(i, d3sl.rgb + i * 3);
    }
    d3sl_shares();

    for (int s = 0; s < MAX_LIGHTSTYLES; s++)
        d3sl.style[s] = -1;
    for (int i = 0; i < d3sl.count; i++) {
        const bspd3light_t *l = &bsp->d3lights[i];
        if (l->style <= 0 || l->style >= MAX_LIGHTSTYLES)
            continue;
        float v = d3sl.level[i];
        if (v < 0)  // not in the list: as it starts, or gone
            v = d3sl.seen[i] || (l->flags & BSP_D3LIGHT_START_OFF) ? 0.0f : 1.0f;
        d3sl.style[l->style] = max(d3sl.style[l->style], v);
    }

    if (d3_show->integer == 6) {
        static unsigned last;
        if (cls.realtime - last >= 1000) {
            last = cls.realtime;
            char line[1024];
            size_t len = Q_snprintf(line, sizeof(line), "D3LIGHTS %u: %d of %d world lights are the map's (%d)",
                                    cls.realtime, d3sl.matched, scene->num_world_lights, d3sl.count);
            for (int s = 0; s < MAX_LIGHTSTYLES && len < sizeof(line) - 16; s++)
                if (d3sl.style[s] >= 0)
                    len += Q_snprintf(line + len, sizeof(line) - len, " %d:%.2f", s, d3sl.style[s]);
            Com_Printf("%s\n", line);
        }
    }
}

/* the map's lights for the renderer this frame (LIVE LIGHTS): kept from the
   last list when this frame has none */
static void d3sl_give_renderer(void)
{
    if (!d3sl.bsp || d3sl.bsp != cl.bsp || !d3_scripted_lights || !d3_scripted_lights->integer)
        return;
    cl.refdef.num_d3_lights = d3sl.count + d3sl.numshares + d3sl.numtints;
    cl.refdef.d3_lights = d3sl.rgb;
}

/* A model the game draws, coloured: its colour now (shaderParm0-2 - the game's
   setColor, a script's crossfade), for its "colored" glows (entity_t.d3_tint):
   a slot after the map's lights, 0 white. mc_underground's energy machine turns
   its tube and the pod it lifts from red to blue and back (Matt, 2026-11-29:
   "The machine should have red liquid, then it picks up the pod and the blue
   gets sucked in and replaces the red"). */
static int d3sl_tint_rgb(const float *colour, bool white_is_none)
{
    /* Its hue as Doom 3's screen showed it: it multiplied the display's values,
       this multiplies light, where delta1's door lamps, power out, "0.627 0.1 0",
       were orange and not red (Matt, 2026-12-21: "it was a more orange color
       before when it should have been red"). The brightest channel stays, so
       white, grey and how bright a colour is are as they were. */
    vec3_t parms;
    const float top = max(colour[0], max(colour[1], colour[2]));
    for (int c = 0; c < 3; c++)
        parms[c] = top > 0 ? top * powf(max(colour[c], 0.0f) / top, 2.2f) : 0;

    if (!d3sl.bsp || d3sl.bsp != cl.bsp || !d3_scripted_lights || !d3_scripted_lights->integer)
        return 0;
    if (white_is_none && fabsf(parms[0] - 1) < 0.004f && fabsf(parms[1] - 1) < 0.004f && fabsf(parms[2] - 1) < 0.004f)
        return 0;
    if (d3sl.numtints >= D3SL_TINTS || d3sl.count + d3sl.numshares + d3sl.numtints >= BSP_D3_MAX_LIVE_LIGHTS) {
        // say so once a map: a model past the last slot is drawn white
        static const bsp_t *warned;
        if (warned != d3sl.bsp) {
            warned = d3sl.bsp;
            Com_WPrintf("Doom 3: more coloured models than colour slots (%d + %d lights): the rest drawn white\n",
                        d3sl.numtints, d3sl.count + d3sl.numshares);
        }
        return 0;
    }
    const int slot = d3sl.count + d3sl.numshares + d3sl.numtints++;
    for (int c = 0; c < 3; c++)
        d3sl.rgb[slot * 3 + c] = max(0.0f, min(parms[c], 4.0f));
    return slot + 1;
}

static int d3sl_tint(const float *parms)
{
    return d3sl_tint_rgb(parms, true);
}

// a model the game draws: its colour now - a light's own lamp's times its
// light's flicker (LIGHTS' OWN LAMPS)
static int d3sl_entity_tint(const d3e_entity_t *ent)
{
    const int l = d3_lamp_flicker && d3_lamp_flicker->integer ? d3sl_own_light(ent) : -1;
    if (l < 0 || fabsf(d3sl.flick[l] - 1.0f) < 0.004f)
        return d3sl_tint(ent->shader_parms);
    vec3_t rgb;
    VectorScale(ent->shader_parms, d3sl.flick[l], rgb);
    return d3sl_tint_rgb(rgb, false);
}

// a map light (bsp_t.d3lights index + 1: a dormant light's "_d3light") as the
// game has it now, rgb against its _color; false (and 1) when not known
bool CL_D3_LiveLight(int live, vec3_t rgb)
{
    VectorSet(rgb, 1.0f, 1.0f, 1.0f);
    if (live <= 0 || !CL_D3_Active() || !d3_scripted_lights || !d3_scripted_lights->integer)
        return false;
    if (!d3sl.bsp || d3sl.bsp != cl.bsp || live > d3sl.count)
        return false;
    VectorCopy(d3sl.rgb + (live - 1) * 3, rgb);
    return true;
}

// how lit a scripted style's lights are now, against their _color; 1 unknown
float CL_D3_ScriptedLevel(int style)
{
    if (!CL_D3_Active() || !d3_scripted_lights || !d3_scripted_lights->integer)
        return 1.0f;
    const d3e_scene_t *scene = d3_scene();
    if (scene && scene->has_view)
        d3sl_update(scene);
    if (!d3sl.bsp || style < 0 || style >= MAX_LIGHTSTYLES || d3sl.style[style] < 0)
        return 1.0f;
    return d3sl.style[style];
}

// the lights that ride things, where they are now
static void d3sl_add_bound(const d3e_scene_t *scene)
{
    static unsigned shown;
    int added = 0;
    const float scale = d3_bound_light ? d3_bound_light->value : 0.0f;
    if (scale <= 0 || !d3sl.bsp || !d3sl.numbound)
        return;
    for (int w = 0; w < scene->num_world_lights; w++) {
        const d3e_world_light_t *wl = &scene->world_lights[w];
        if (max(wl->shade[0], max(wl->shade[1], wl->shade[2])) <= 1.0f / 255.0f)
            continue;
        // a light of the map's where it stands is the map's (but a bound one
        // before it moves)
        const int i = d3sl_find(wl->origin, NULL);
        if (i >= 0 && !(d3sl.bsp->d3lights[i].flags & BSP_D3LIGHT_BOUND))
            continue;
        int b;
        for (b = 0; b < d3sl.numbound && strcmp(d3sl.bound[b], wl->material); b++)
            ;
        if (b == d3sl.numbound)
            continue;
        /* A sphere bigger than what carries it: the skulls' fire sits inside
           the skull, which would shadow all of it from everything outside;
           the side of the sphere a point sees is outside the skull. As bright
           in all as V_AddLight's sphere of 10 (radiance by the square of the
           radii). */
        const float radius = (wl->radius[0] + wl->radius[1] + wl->radius[2]) * (1.0f / 3.0f);
        const float size = max(d3_bound_light_size->value, 1.0f);
        V_AddSphereLight(wl->origin, radius * scale * (10.0f / size) * (10.0f / size),
                         wl->shade[0], wl->shade[1], wl->shade[2], size);
        added++;
        if (d3_show->integer == 6 && cls.realtime - shown >= 1000)
            Com_Printf("D3BOUND %u %s at %.0f %.0f %.0f shade %.2f %.2f %.2f radius %.0f\n", cls.realtime,
                       wl->material, wl->origin[0], wl->origin[1], wl->origin[2],
                       wl->shade[0], wl->shade[1], wl->shade[2], radius);
    }
    if (d3_show->integer == 6 && cls.realtime - shown >= 1000) {
        // and the fire of the skull's own particles (d3e_scene.cpp A MODEL'S OWN PARTICLES)
        int fire = 0;
        for (int i = 0; i < scene->num_quads; i++)
            if (scene->quads[i].system && !strcmp(scene->quads[i].system, "ghostskull"))
                fire++;
        Com_Printf("D3BOUND %u: %d bound lights, %d ghostskull particles\n", cls.realtime, added, fire);
        shown = cls.realtime;
    }
}

bool CL_D3_StyleSound(int style, float *sound)
{
    static int scene_frame = -1;
    static const bsp_t *scene_bsp;
    static bool heard[D3_SOUND_STYLES];
    static float amplitude[D3_SOUND_STYLES];
    static cvar_t *d3_light_sound;

    if (!d3_light_sound)
        d3_light_sound = Cvar_Get("d3_light_sound", "1", 0);
    if (!d3_light_sound->integer || style < 0 || style >= D3_SOUND_STYLES)
        return false;
    if (!CL_D3_Active() || !cl.bsp || !cl.bsp->numd3soundlights)
        return false;
    const d3e_scene_t *scene = d3_scene();
    if (!scene || !scene->has_view)
        return false;

    if (scene->frame != scene_frame || cl.bsp != scene_bsp) {
        scene_frame = scene->frame;
        scene_bsp = cl.bsp;
        float nearest[D3_SOUND_STYLES];
        for (int s = 0; s < D3_SOUND_STYLES; s++) {
            heard[s] = false;
            nearest[s] = 1e30f;
        }
        for (int i = 0; i < scene->num_light_sounds; i++) {
            const d3e_light_sound_t *ls = &scene->light_sounds[i];
            for (int j = 0; j < cl.bsp->numd3soundlights; j++) {
                const bspd3soundlight_t *l = &cl.bsp->d3soundlights[j];
                if (l->style < 0 || l->style >= D3_SOUND_STYLES || DistanceSquared(l->origin, ls->origin) > 1.0f)
                    continue;
                const float d = DistanceSquared(ls->origin, scene->view.origin);
                if (d < nearest[l->style]) {
                    nearest[l->style] = d;
                    amplitude[l->style] = ls->amplitude;
                    heard[l->style] = true;
                }
                break;
            }
        }
    }

    if (!heard[style])
        return false;
    const float level = amplitude[style];
    *sound = level < 0 ? 0 : level > 1 ? 1 : level;
    return true;
}

bool CL_D3_Waiting(void)
{
    if (!CL_D3_Active())
        return false;
    const d3e_scene_t *scene = d3_scene();
    if (!scene->has_view)
        return true;
    // (another map only as CL_D3_Frame would follow it: one of game/)
    char map[MAX_QPATH];
    d3_scene_map(scene, map, sizeof(map));
    if (map[0] && !strchr(map, '/') && Q_stricmp(map, d3.map) != 0)
        return true;
    // and its 2D over it: a map can start under a fade to black (mars_city1's
    // intro, 1.5 s, then its camera fades in) - the view alone was its start
    // position, in the open, until the screen caught up. A second at most: a
    // screen that never comes does not hold the game back.
    if (!d3.first_frame) {
        d3.first_frame = scene->frame;
        d3.first_time = cls.realtime;
    }
    return scene->screen_frame < d3.first_frame && cls.realtime - d3.first_time < 1000;
}

// A console line Quake II has no command for, which would go to the server:
// Doom 3's own cheats and commands are the player's while its game runs.
bool CL_D3_Command(const char *line)
{
    char cmd[MAX_STRING_CHARS];
    if (!CL_D3_Active() || !line || !*line)
        return false;
    Q_concat(cmd, sizeof(cmd), line, "\n");
    d3.api->command(cmd);
    return true;
}

/*
SHUT DOWN WHEN ANOTHER GAME PLAYS (Matt, 2026-12-06: "I was playing a doom3
level and then switched to q3 bot mach and I had heard the doom3 title music
playing over the bot match. Can we make sure doom3 completely shuts down when
we play a different game"). Leaving its game, Quake II gave the engine Doom
3's own "disconnect" - Session.cpp Session_Disconnect_f: Stop, then StartMenu,
its main menu with the menu's music on the menu sound world - and paused the
sound world then playing, the game's. The command ran later, on a frame of the
engine's own thread (d3e_command queues it), and the menu's music played on
under whatever came next: Doom 3's sound thread mixes by itself, frames or no.

Now the engine is shut down - common->Shutdown: its threads, its sound, its
game library - and its DLL let go of:
 - when Quake II leaves its game for anything but the map the game went to
   (CL_D3_Disconnect), with our page of its menus not up;
 - when a map of another game comes up (CL_D3_MapLoaded), the engine still
   running its menus only - not under the attract loop's demos, which play
   behind the main menu.
d3e_init runs once a load of the DLL, so the DLL is loaded again - a new engine
- the next time Doom 3 is picked (d3_start), as it was the first time.
*/
static void d3_engine_stop(const char *why)
{
    if (d3.state != D3_RUNNING)
        return;
    Com_Printf("Doom 3: shutting the engine down (%s)\n", why);
    d3_release_keys();
    d3.api->shutdown();     // its own thread first (THE GAME'S OWN THREAD)
    d3.api = NULL;
    if (d3.library) {
        Sys_FreeLibrary(d3.library);
        d3.library = NULL;
        // gone before anything loads it again (THE DLL REALLY GOES)
        if (!d3_library_gone(d3_library_path))
            Com_WPrintf("Doom 3: %s is still loaded after the shutdown; playing Doom 3 again will need a "
                        "restart of Q2RTX\n", d3_library_path);
    }
    d3.state = D3_OFF;
    d3.game[0] = 0;
    d3.map[0] = 0;
    d3.active = false;
    d3.following = false;
    d3.menu = false;
    d3.sound_paused = false;
    // the new engine counts its scenes, ways out and pictures from the start
    d3.seen_frame = 0;
    d3.menu_exits = 0;
    memset(&d3.shot, 0, sizeof(d3.shot));
    d3.beam_serial = 0;
    d3_clear_models();
    d3_loading_clear();
    d3_thread_reset();
}

// the attract loop's demo plays: Quake II's (a client demo), or Quake 1's or
// Quake III's, which the server plays on their maps with "set nextserver
// attract_next" after (common.c Com_AttractNext_f; a map command clears it)
static bool d3_attract_playing(void)
{
    return cls.demo.playback || strstr(Cvar_VariableString("nextserver"), "attract_next");
}

/*
A map is up (CL_PrepRefresh, after the renderer registered it): a Doom 3 one
with d3_game 1 is the engine's. The model list is the map's own: the
renderer let go of the last map's models with it.
*/
void CL_D3_MapLoaded(void)
{
    char game[8], map[MAX_QPATH];

    d3_clear_models();
    // the loading screen, still up until the game's first view here: its
    // image again, before the next frame (CL_PrepRefresh draws one at once)
    d3_loading_register();
    d3.active = false;
    bool following = d3.following;
    d3.following = false;

    // another game's map (SHUT DOWN WHEN ANOTHER GAME PLAYS)
    if (!cl.bsp || !cl.bsp->d3 || !cl.bsp->d3game || !d3_split_map(cl.mapname, game, sizeof(game), map, sizeof(map))) {
        if (cl.bsp && !d3.menu && !d3_attract_playing())
            d3_engine_stop(va("another game's map, %s", cl.mapname));
        return;
    }

    // the map loader's baked model files, sorted for d3_model_for
    if (cl.bsp->numd3baked > 0) {
        d3.numbaked = cl.bsp->numd3baked;
        d3.baked = Z_Malloc(sizeof(d3_baked_t) * d3.numbaked);
        for (int i = 0; i < d3.numbaked; i++) {
            d3_model_name(d3.baked[i].model, sizeof(d3.baked[i].model), cl.bsp->d3baked[i].model);
            VectorCopy(cl.bsp->d3baked[i].origin, d3.baked[i].origin);
        }
        qsort(d3.baked, d3.numbaked, sizeof(d3.baked[0]), d3_baked_cmp);
    }
    d3.numguis = min(cl.bsp->numd3guis, D3_GUI_MAP_SLOTS);

    if (d3.state == D3_OFF) {
        if (!d3_start(game, map))
            return;
    } else if (d3.state == D3_RUNNING) {
        if (strcmp(game, d3.game)) {
            // one game per engine: its file system is set up at start
            Com_WPrintf("Doom 3: the engine runs %s; restart Q2RTX to play %s\n",
                        d3.game, game);
            return;
        }
        if (Q_stricmp(map, d3.map) && !following) {
            char cmd[MAX_QPATH + 16];
            Q_concat(cmd, sizeof(cmd), "map game/", map, "\n");
            d3.api->command(cmd);
            Q_strlcpy(d3.map, map, sizeof(d3.map));
        }
    } else {
        return;
    }

    d3.active = true;
    // the broken glass's model now, not at the first pane shot (GLASS SHARDS)
    if (d3_shards->integer)
        d3_shards_register();
}

void CL_D3_Disconnect(bool reconnect)
{
    // Quake II leaving its map to follow the game: the game stays where it went
    if (d3.following) {
        d3_release_keys();
        d3.active = false;
        d3_clear_models();
        return;
    }
    /* Quake II's server restarting for its next map (ERR_RECONNECT): "map
       d3/admin" typed in enpro took the engine down here as if Doom 3 were
       left, and then could not start it again (Matt, 2026-12-07). Which game
       the next map is shows when it is up (CL_D3_MapLoaded): another game's
       shuts the engine down there, a Doom 3 one is given to it as its map -
       the same one too, which "map" restarts. Until then nothing of it runs
       and nothing of it is heard. */
    if (reconnect && d3.state == D3_RUNNING && d3.active && !d3.menu) {
        d3_release_keys();
        d3.map[0] = 0;
        if (!d3.sound_paused) {
            d3.api->pause(1);
            d3.sound_paused = true;
        }
        d3.active = false;
        d3_clear_models();
        d3_loading_clear();
        return;
    }
    // its game left for anything else: the engine goes, not to its main menu
    // and that menu's music (SHUT DOWN WHEN ANOTHER GAME PLAYS) - unless our
    // page of its menus is up, which shows that menu
    if (d3.state == D3_RUNNING && d3.active && !d3.menu) {
        d3_engine_stop("its game left");
        return;
    }
    if (d3.state == D3_RUNNING && d3.active) {
        d3_release_keys();
        d3.api->command("disconnect\n");
        d3.map[0] = 0;
    }
    // no frames of it run from here (unless our page of its menus is up,
    // which runs them): what it was playing stops where it is
    if (d3.state == D3_RUNNING && !d3.menu && !d3.sound_paused) {
        d3.api->pause(1);
        d3.sound_paused = true;
    }
    d3.active = false;
    d3_clear_models();
    d3_loading_clear();
}

void CL_D3_Shutdown(void)
{
    if (d3.state == D3_RUNNING)
        d3.api->shutdown();
    // the DLL stays loaded: its threads are gone, but freeing it buys nothing
    d3.state = D3_DEAD;
    d3.active = false;
    d3.menu = false;
    d3_clear_models();
    d3_loading_clear();
    d3_thread_reset();
}

// the game takes the input: in the game, no menu or console over it, not
// paused (the keys are Quake II's then: Pause again ends it)
static bool d3_has_input(void)
{
    return CL_D3_Active() && cls.key_dest == KEY_GAME && cls.state == ca_active && !cl_paused->integer;
}

// the new view's scene: where its entities are, the last scene's kept (d3_entity_smooth)
static void d3_record_entities(const d3e_scene_t *scene)
{
    int need = 0;
    for (int i = 0; i < scene->num_entities; i++)
        need = max(need, scene->entities[i].index + 1);
    need = min(need, 1 << 16);
    if (need > d3.numentpos) {
        int n = max(need, max(d3.numentpos * 2, 256));
        for (int k = 0; k < 2; k++) {
            d3.entpos[k] = Z_Realloc(d3.entpos[k], n * sizeof(d3_entpos_t));
            memset(d3.entpos[k] + d3.numentpos, 0, (n - d3.numentpos) * sizeof(d3_entpos_t));
        }
        d3.numentpos = n;
    }

    d3_entpos_t *t = d3.entpos[1];
    d3.entpos[1] = d3.entpos[0];
    d3.entpos[0] = t;
    float *pool = d3.jointpool[1];
    d3.jointpool[1] = d3.jointpool[0];
    d3.jointpool[0] = pool;
    int alloc = d3.jointpool_alloc[1];
    d3.jointpool_alloc[1] = d3.jointpool_alloc[0];
    d3.jointpool_alloc[0] = alloc;
    d3.jointpool_used[1] = d3.jointpool_used[0];
    d3.jointpool_used[0] = 0;

    for (int i = 0; i < scene->num_entities; i++) {
        const d3e_entity_t *ent = &scene->entities[i];
        if (ent->index < 0 || ent->index >= d3.numentpos)
            continue;
        d3_entpos_t *p = &d3.entpos[0][ent->index];
        p->frame = scene->frame;
        p->entity_num = ent->entity_num;
        VectorCopy(ent->origin, p->origin);
        memcpy(p->axis, ent->axis, sizeof(p->axis));
        p->num_joints = 0;
        if (ent->kind == D3E_MODEL_MD5 && ent->joints && ent->num_joints > 0 && ent->num_joints <= 4096) {
            const int n = ent->num_joints * 12;
            if (d3.jointpool_used[0] + n > d3.jointpool_alloc[0]) {
                d3.jointpool_alloc[0] = max(d3.jointpool_used[0] + n, max(d3.jointpool_alloc[0] * 2, 65536));
                d3.jointpool[0] = Z_Realloc(d3.jointpool[0], d3.jointpool_alloc[0] * sizeof(float));
            }
            memcpy(d3.jointpool[0] + d3.jointpool_used[0], ent->joints, n * sizeof(float));
            p->num_joints = ent->num_joints;
            p->joints_at = d3.jointpool_used[0];
            d3.jointpool_used[0] += n;
        }
    }
}

/*
One engine frame, before the screen is drawn (CL_Frame). While Quake II's
menu or console is up the engine is not run, so Doom 3 stands still as the
game under the menu does (it catches up 10 tics at most, Session.cpp).
*/
/*
GUI SCREENS: each GUI the engine drew this frame (d3e_gui_t) is the map's
screen (bsp_t.d3guis, bsp_d3.c gui_pass) of the same material whose middle is
nearest its own - in the world, or in its brush model's space for one the
game moves - and goes to the renderer when its pixels changed.
*/
#define D3_GUI_MATCH    16.0f       // how far apart the two middles may be

static int d3_gui_slot(const d3e_gui_t *g)
{
    char model[MAX_QPATH * 2], material[MAX_QPATH * 2];
    d3_model_name(model, sizeof(model), g->model);
    d3_model_name(material, sizeof(material), g->material);
    int best = -1;
    float bestd = D3_GUI_MATCH * D3_GUI_MATCH;
    for (int k = 0; k < d3.numguis; k++) {
        const bspd3gui_t *s = &cl.bsp->d3guis[k];
        if (strcmp(s->material, material))
            continue;
        float d;
        if (s->model[0]) {
            if (strcmp(s->model, model))
                continue;
            d = DistanceSquared(s->center, g->local_center);
        } else {
            d = DistanceSquared(s->center, g->center);
        }
        if (d < bestd) {
            bestd = d;
            best = k;
        }
    }
    return best;
}

// a material's number, by its name in the engine's game (R_D3Material)
static int d3_material(const char *name)
{
    char full[MAX_QPATH * 2];
    if (!R_D3Material || !name || !name[0])
        return 0;
    if (Q_concat(full, sizeof(full), d3.game, "/", name) >= MAX_QPATH)
        return 0;       // longer than a material's name can be (MAT_Find)
    return R_D3Material(full);
}

/*
A GUI on a model file the game moves - a door's panel (textures/common/
entitygui2 on mcitydoor2l.lwo), a soda machine's screen, the PDA: no screen of
the map's, so a slot of its own, kept while the entity is seen, and the model's
GUI material swapped for the slot's on that entity (d3_entity_remap). A model
has one GUI per material (the entity's gui, gui2, gui3), so its surfaces of one
material show one picture, as in Doom 3.
*/
static int d3_entity_gui_slot(const d3e_gui_t *g, int frame)
{
    char material[MAX_QPATH * 2];

    if (g->entity_index < 0 || !R_D3Material || !g->model || !COM_FileExtension(g->model)[0])
        return -1;
    d3_model_name(material, sizeof(material), g->material);

    int free_slot = -1, oldest = -1;
    for (int i = 0; i < d3.numentguis; i++) {
        const int e = d3.entguis[i].entity_index;
        if (e == g->entity_index && !strcmp(d3.entguis[i].material, material)) {
            d3.entguis[i].frame = frame;
            return d3.entguis[i].to ? D3_GUI_MAP_SLOTS + i : -1;
        }
        if (e < 0 && free_slot < 0)
            free_slot = i;
        if (e >= 0 && frame - d3.entguis[i].frame > D3_ENT_GUI_KEEP &&
            (oldest < 0 || d3.entguis[i].frame < d3.entguis[oldest].frame))
            oldest = i;
    }
    int i = free_slot >= 0 ? free_slot : d3.numentguis < D3_ENT_GUIS ? d3.numentguis++ : oldest;
    if (i < 0)
        return -1;

    char slotted[MAX_QPATH * 2];
    Q_snprintf(slotted, sizeof(slotted), "%s%c%d", material, D3_GUI_SLOT, D3_GUI_MAP_SLOTS + i);
    d3.entguis[i].entity_index = g->entity_index;
    Q_strlcpy(d3.entguis[i].material, material, sizeof(d3.entguis[i].material));
    d3.entguis[i].frame = frame;
    d3.entguis[i].from = d3_material(material);
    d3.entguis[i].to = d3.entguis[i].from ? d3_material(slotted) : 0;
    memset(&d3.guis[D3_GUI_MAP_SLOTS + i], 0, sizeof(d3.guis[0]));
    if (d3_show->integer == 4)
        Com_Printf("Doom 3 GUI: slot %d for %s on %s (render entity %d)\n",
                   D3_GUI_MAP_SLOTS + i, material, g->model, g->entity_index);
    return d3.entguis[i].to ? D3_GUI_MAP_SLOTS + i : -1;
}

/*
A GUN'S OWN SCREEN IS NOT THE WALL'S. Matt, 2026-12-02, mc_underground: "when I
get near this glitching screen, it really starts glitching with my plasma gun
UI" - the plasma gun's ammo picture over the wall screen, flicking with the
screen's own. The gun's screen is textures/common/entityGui
(viewplasmagun.md5mesh), the material most of the wall screens have, and
d3_gui_slot takes the map's screen of that material whose middle is within
D3_GUI_MATCH (16 units) of the GUI's: up against a wall screen the gun's is
that near, and the two GUIs took the one screen in turns (the first of a frame
wins). A GUI whose render entity is the view weapon, or any skinned (md5)
model - none is ever part of the map - is matched to no map screen: it has its
own slot (d3_entity_gui_slot), as the gun's always had away from walls.
*/
static bool d3_gui_moves_alone(const d3e_scene_t *scene, const d3e_gui_t *g)
{
    if (g->entity_index < 0)
        return false;
    for (int i = 0; i < scene->num_entities; i++) {
        const d3e_entity_t *ent = &scene->entities[i];
        if (ent->index == g->entity_index)
            return (ent->flags & D3E_ENT_WEAPON) || ent->kind == D3E_MODEL_MD5;
    }
    return false;
}

/*
THE ARCADE MACHINE (arcade.c, d3_arcade). Mars City's cafeteria's, in
mars_city1 only: func_static_4311, arcade_machine.lwo with the GUI
guis/marscity/sttp.gui (Super Turbo Turkey Puncher 3). The same model stands
broken in mars_city2 (sttpcracked.gui, not interactive) and alphalabs2. Its
screen is a map screen of ours (the model is baked into the world), so its
plane and size are the map loader's (bspd3gui_t normal, radius).
*/
#define D3_ARCADE_MAP       "mars_city1"
#define D3_ARCADE_MODEL     "models/mapobjects/arcade_machine/arcade_machine.lwo"
#define D3_ARCADE_REACH     80.0f   // how far off Doom 3 lets a GUI take the pointer (game/Player.cpp UpdateFocus)
#define D3_ARCADE_RADIUS    12.0f   // its screen's half size, were it no map screen

bool CL_D3_ArcadeMap(void)
{
    return d3.state == D3_RUNNING && d3.active && !d3.loading && d3.numviews > 0 &&
           !strcmp(d3.game, "doom3") && !Q_stricmp(d3.map, D3_ARCADE_MAP);
}

static bool d3_is_arcade_gui(const d3e_gui_t *g)
{
    char model[MAX_QPATH * 2];
    if (!g->model || !CL_D3_ArcadeMap())
        return false;
    d3_model_name(model, sizeof(model), g->model);
    return !strcmp(model, D3_ARCADE_MODEL);
}

/*
The player's view aims at the machine's screen within Doom 3's reach for a
GUI: the line from the eye meets the screen's plane no further than that, within its
radius of its middle (without a plane: passes that near its middle).
*/
bool CL_D3_ArcadeAimed(void)
{
    if (!d3.arcade_gui || !CL_D3_ArcadeMap())
        return false;
    const d3e_scene_t *scene = d3_scene();
    if (!scene || !scene->has_view)
        return false;

    const float *eye = scene->view.origin, *fwd = scene->view.axis[0];
    vec3_t normal = { 0, 0, 0 };
    float radius = D3_ARCADE_RADIUS;
    const int k = d3.arcade_gui - 1;
    if (cl.bsp && k < d3.numguis && k < cl.bsp->numd3guis && !cl.bsp->d3guis[k].model[0]) {
        VectorCopy(cl.bsp->d3guis[k].normal, normal);
        if (cl.bsp->d3guis[k].radius > 0)
            radius = cl.bsp->d3guis[k].radius;
    }

    vec3_t to;
    VectorSubtract(d3.arcade_center, eye, to);
    float t;
    if (!VectorEmpty(normal)) {
        const float facing = DotProduct(normal, fwd);
        if (fabsf(facing) < 0.05f)
            return false;       // along it, edge on
        t = DotProduct(normal, to) / facing;
    } else {
        t = DotProduct(to, fwd);
    }
    if (t <= 0 || t > D3_ARCADE_REACH)
        return false;
    vec3_t at;
    VectorMA(eye, t, fwd, at);
    return DistanceSquared(at, d3.arcade_center) <= radius * radius;
}

// how far the view is from the machine's screen, -1 not known: its screen not
// seen on this map yet (the engine gives a GUI only when it draws it)
float CL_D3_ArcadeDistance(void)
{
    if (!d3.arcade_gui || !CL_D3_ArcadeMap())
        return -1;
    const d3e_scene_t *scene = d3_scene();
    if (!scene || !scene->has_view)
        return -1;
    return Distance(scene->view.origin, d3.arcade_center);
}

bool CL_D3_HasInput(void)
{
    return d3_has_input();
}

void CL_D3_ReleaseKeys(void)
{
    d3_release_keys();
}

static void d3_update_guis(const d3e_scene_t *scene)
{
    if (!R_D3GuiUpdate || !scene->has_view || !d3_gui->integer)
        return;
    for (int i = 0; i < scene->num_guis; i++) {
        const d3e_gui_t *g = &scene->guis[i];
        if (g->width != D3_GUI_WIDTH || g->height != D3_GUI_HEIGHT || !g->rgba)
            continue;
        int k = d3_gui_moves_alone(scene, g) ? -1 : d3_gui_slot(g);
        if (k < 0)
            k = d3_entity_gui_slot(g, scene->frame);
        if (k < 0) {
            d3.guis_unmatched++;
            if (d3_show->integer == 4)
                Com_Printf("Doom 3 GUI: no screen for %s on %s at (%.0f %.0f %.0f)\n",
                           g->material, g->model, g->center[0], g->center[1], g->center[2]);
            continue;
        }
        // THE ARCADE MACHINE: its screen is the cabinet's Quake II's while that
        // is up (arcade.c), and where it is, for clicking it
        const byte *rgba = g->rgba;
        int serial = g->serial;
        if (d3_is_arcade_gui(g)) {
            d3.arcade_gui = k + 1;
            VectorCopy(g->center, d3.arcade_center);
            CL_Arcade_Picture(&rgba, &serial);
        }
        // two of the engine's surfaces on one of ours: once a frame
        if (d3.guis[k].from == rgba && d3.guis[k].serial == serial)
            continue;
        if (d3.guis[k].frame == scene->frame && d3.guis[k].from != rgba)
            continue;
        d3.guis[k].from = rgba;
        d3.guis[k].serial = serial;
        d3.guis[k].frame = scene->frame;
        R_D3GuiUpdate(k, rgba, g->width, g->height);
        d3.guis_given++;
    }
    // THE ARCADE MACHINE'S TUBE: its screen, once seen on this map, through a CRT
    // (d3_arcade_crt) - told every frame, so the renderer is never left with a
    // slot of another map's
    if (R_D3GuiCrt)
        R_D3GuiCrt(d3.arcade_gui && CL_D3_ArcadeMap() ? d3.arcade_gui - 1 : -1,
                   Cvar_ClampInteger(d3_arcade_crt, 0, 2));
}

/*
THE SCREEN: what the game draws in 2D over its view - the HUD, the PDA, the
cursor, fades (d3e_scene_t.screen_rgba). A new picture becomes an image of
ours, as a cinematic's frames do (cin.c); one nothing covers is none.
*/
static void d3_drop_screen_image(void)
{
    if (d3.screen_image)
        R_UnregisterImage(d3.screen_image);
    d3.screen_image = d3.screen_pic = 0;
    d3.screen_name[0] = 0;
}

/* ONE IMAGE, REWRITTEN (Matt, 2026-12-03: CPU spikes standing still in
   mc_underground). The HUD's picture changes ~47 times a second with nothing
   moving, and each change was a new 1280 x 960 image: 4.9 MB allocated, its
   colours divided out of the coverage pixel by pixel here (1.4 ms on this
   thread), and on D3D12 a new texture resource made and the old one
   released. The engine's workers now hand the colours over straight (API 26,
   d3e_gui.cpp DrawJob) with whether anything covers the view, and a new
   picture is written into the image there is (R_UpdateRawImage: D3D12
   rewrites the same texture). A new image only for the first picture, a new
   size, or after a map's registration let it go. */
static void d3_update_screen(const d3e_scene_t *scene)
{
    if (!scene->screen_rgba || scene->screen_serial == d3.screen_serial)
        return;
    d3.screen_serial = scene->screen_serial;
    CPUPROF_COUNT_SET(D3_HUD_NEW, 1);

    const int w = scene->screen_width, h = scene->screen_height;
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096) {
        d3_drop_screen_image();
        return;
    }
    // nothing covers the view: no picture (the image waits for the next)
    d3.screen_pic = 0;
    if (!scene->screen_covered)
        return;
    if (d3.screen_image && R_UpdateRawImage &&
        R_UpdateRawImage(d3.screen_image, d3.screen_name, scene->screen_rgba, w, h)) {
        d3.screen_pic = d3.screen_image;
        return;
    }

    // a new image. It takes the pixels and frees them (IMG_Load_RTX, as
    // cin.c's frames): its own buffer - the engine's is rewritten
    d3_drop_screen_image();
    byte *pixels = Z_Malloc(w * h * 4);
    memcpy(pixels, scene->screen_rgba, (size_t)w * h * 4);
    Q_snprintf(d3.screen_name, sizeof(d3.screen_name), "**d3screen**[%d]", d3.screen_serial);
    d3.screen_image = R_RegisterRawImage(d3.screen_name, w, h, pixels, IT_SPRITE, IF_SRGB | IF_NO_MIPMAPS | IF_VIDEO);
    if (!d3.screen_image) {
        Z_Free(pixels);
        d3.screen_name[0] = 0;
    }
    d3.screen_pic = d3.screen_image;
}

/*
The game's 2D over the whole view, width x height in the 2D scale's units
(SCR_Draw2D, before Quake II's crosshair: true = drawn, and it has its own).
Not in photo mode: the picture is the scene's (and Quake II's crosshair aims
the mat and light tools there).

No picture is the game drawing nothing over its view - a cutscene, where its
HUD and crosshair are gone: true, so Quake II's crosshair stays off too (Matt,
2026-11-29: "Lets not show the cross hair during cut scenes").
*/
bool CL_D3_DrawScreen(int width, int height)
{
    if (!CL_D3_Active() || cl_paused->integer == 2)
        return false;
    if (!d3.screen_pic)
        return true;
    R_ClearColor();
    R_DrawStretchPic(0, 0, width, height, d3.screen_pic);
    return true;
}

static void d3_frame(void);

/* THE PROFILER'S "doom 3 game" (Matt, 2026-12-03: CPU spikes standing still in
   mc_underground). This frame ran outside every section of the CPU profiler,
   so its 4-10 ms showed as "other". Its own section now, and its parts as
   details: the engine's frame (a game tic, its renderer's front end), the
   entities recorded, the HUD picture and the screens' pictures handed over -
   with counters for whether a tic ran and how many pictures were new. */
void CL_D3_Frame(void)
{
    CPUPROF_BEGIN(D3_GAME);
    d3_frame();
    CPUPROF_END(D3_GAME);
}

static void d3_frame_scene(bool active, int frame_before);

static void d3_frame(void)
{
    // the loading screen's image, if a registration let it go (before the frame)
    d3_loading_register();

    // THE GAME'S OWN THREAD on or off, as d3_thread says - and a first copy
    // of the scene to read until the next
    if (d3.state == D3_RUNNING && (d3_thread->integer != 0) != d3.threaded) {
        d3.api->threaded(d3_thread->integer != 0);
        d3.threaded = d3_thread->integer != 0;
        if (d3.threaded) {
            d3.api->sync(1);
            d3.in_sync = true;
            d3_scene_keep();
            d3.in_sync = false;
            d3.api->unsync();
        }
        Com_Printf("Doom 3: its game runs on %s\n", d3.threaded ? "a thread of its own" : "this thread");
    }

    // the engine's map is ours, or our page shows its menus (Quake II on
    // another map, or none)
    const bool active = CL_D3_Active();
    const bool menu = d3.menu && d3.state == D3_RUNNING;
    // Quake II's music (the attract demo's too) waits while Doom 3 has the
    // turn: its menus, its game (sound/ogg.c OGG_Hold) - and the load in
    // between, its loading screen up and Quake II following it to its map.
    // A loaded game closes our menus as Quake II connects, and its map is
    // the engine's only once it is up (CL_D3_MapLoaded): with menu and
    // active alone the hold let go across Quake II's load, and the demo's
    // track played for half a second before the game showed (Matt,
    // 2026-12-03). A level's exit went the same way.
    const bool between = d3.state == D3_RUNNING && (d3.following || d3.loading);
    OGG_Hold(active || menu || between);
    /* QUIET UNTIL IT SHOWS (LOADING WARM-UP, CL_D3_DrawLoading): nothing of
       the game is heard while its loading screen is up - through Quake II's
       load of the map it went to, when no frames of it run here but what its
       first tics started plays on in its sound thread - until the frame its
       first picture shows. Not under our page of its menus, whose sound world
       may be the one playing (d3e_pause pauses whichever is). */
    const bool quiet = between && !menu;
    if (!active && !menu) {
        d3_hold();
        if (quiet && !d3.sound_paused) {
            d3.sound_paused = true;
            d3.api->pause(1);
        }
        return;
    }

    if (!d3_has_input() && !menu)
        d3_release_keys();
    // paused (the Pause key: photo mode accumulates a still scene) or under a
    // menu: the game's clock stops, its last scene stands, its sounds stop
    // where they are (they play on by themselves otherwise). Out of focus they
    // stop as Quake II's do (s_auto_focus, sound/main.c S_Activate). Our page
    // of its menus is the one menu it runs under (Quake II's pause with it).
    const bool stopped = menu ? (cls.key_dest & KEY_CONSOLE) != 0
                              : (cls.key_dest & (KEY_MENU | KEY_CONSOLE)) || cl_paused->integer;
    static cvar_t *s_auto_focus;
    if (!s_auto_focus)
        s_auto_focus = Cvar_FindVar("s_auto_focus");
    const bool unheard = s_auto_focus && (int)cls.active < s_auto_focus->integer;
    // ... and held at its first view while the world warms up under the
    // loading screen (LOADING WARM-UP): its first tic shown is the next one
    const bool held = d3.loading && d3.warming && !menu;
    const bool silent = stopped || unheard || quiet || held;
    if (stopped || held)
        d3_hold();      // before the pause: that waits for the frame its thread is in
    if (silent != d3.sound_paused) {
        d3.sound_paused = silent;
        d3.api->pause(d3.sound_paused);
    }
    if (stopped || held)
        return;

    // the volume is Quake II's, and d3_volume_dB's (d3_sound_volume_db)
    const float volume_db = d3_sound_volume_db();
    if (fabsf(volume_db - d3.volume_db) > 0.005f) {
        char cmd[64];
        d3.volume_db = volume_db;
        Q_snprintf(cmd, sizeof(cmd), "set s_volume_dB %g\n", volume_db);
        d3.api->command(cmd);
    }

    // the mouse feel is Quake II's
    float pitch = m_pitch->value * (m_invert->integer ? -1.f : 1.f);
    if (sensitivity->value != d3.sensitivity || pitch != d3.m_pitch) {
        char cmd[96];
        d3.sensitivity = sensitivity->value;
        d3.m_pitch = pitch;
        Q_snprintf(cmd, sizeof(cmd), "set sensitivity %g; set m_pitch %g\n", d3.sensitivity, d3.m_pitch);
        d3.api->command(cmd);
    }
    // the mouse in even tics (d3e_main.cpp MOUSE PACING)
    if (d3_mouse_pace->integer != d3.mouse_pace) {
        d3.mouse_pace = d3_mouse_pace->integer;
        d3.api->command(d3.mouse_pace ? "set d3e_mousePace 1\n" : "set d3e_mousePace 0\n");
    }
    // what only Doom 3's GL drawing needs, done or not (GL FRONT END)
    if ((d3_gl_front_end->integer ? 1 : 0) != d3.gl_front_end) {
        d3.gl_front_end = d3_gl_front_end->integer ? 1 : 0;
        d3.api->command(d3.gl_front_end ? "set r_singleLight -1; set r_skipSubviews 0\n"
                                        : "set r_singleLight " D3_NO_LIGHT "; set r_skipSubviews 1\n");
    }
    // a dead monster's burn, this much later than Doom 3's (BURN DELAY): on
    // the defs at once, on monsters spawned from then on
    if (max(d3_burn_delay->value, 0.0f) != d3.burn_delay) {
        char cmd[64];
        d3.burn_delay = max(d3_burn_delay->value, 0.0f);
        Q_snprintf(cmd, sizeof(cmd), "set d3e_burnDelay %g\n", d3.burn_delay);
        d3.api->command(cmd);
    }
    // THE ARCADE MACHINE (arcade.c): a Quake game chosen for it, Doom 3's own
    // music and voice for it off (d3e_main.cpp d3e_arcade)
    if (CL_Arcade_Quiet() != d3.arcade_quiet) {
        d3.arcade_quiet = CL_Arcade_Quiet();
        d3.api->command(d3.arcade_quiet ? "set d3e_arcade 1\n" : "set d3e_arcade 0\n");
    }
    // ...and the player at it: Doom 3's crosshair off (d3e_hud.cpp D3E_ArcadeCrosshair)
    if (CL_Arcade_Playing() != d3.arcade_play) {
        d3.arcade_play = CL_Arcade_Playing();
        d3.api->command(d3.arcade_play ? "set d3e_arcadePlay 1\n" : "set d3e_arcadePlay 0\n");
    }

    const d3e_scene_t *before = d3_scene();
    const int frame_before = before ? before->frame : -1;
    CPUPROF_DETAIL_BEGIN(D3_ENGINE);
    int result = d3.api->frame();
    // THE GAME'S OWN THREAD: its scene read between its frames - not waiting
    // for one that is running, unless the view has got to the newest scene
    // we have (it would stand still, d3_view_smooth) or the last look missed
    bool synced = true;
    if (result == D3E_RUNNING && d3.threaded) {
        bool wait = d3.sync_missed;
        if (d3.numviews && (int64_t)Sys_Microseconds() - d3.late_us >= d3.views[0].due + D3_TIC_US)
            wait = true;
        synced = d3.api->sync(wait) != 0;
        d3.sync_missed = !synced;
    }
    CPUPROF_DETAIL_END(D3_ENGINE);
    if (result != D3E_RUNNING) {
        d3_died(result);
        return;
    }
    if (!synced) {
        CPUPROF_COUNT_SET(D3_TIC, 0);
        return;     // the last copy stands
    }
    if (!d3.threaded) {
        d3_frame_scene(active, frame_before);
        return;
    }
    d3.in_sync = true;
    d3_frame_scene(active, frame_before);
    {
        CPUPROF_DETAIL_BEGIN(D3_ENTITIES);
        if (d3.threaded)
            d3_scene_keep();
        CPUPROF_DETAIL_END(D3_ENTITIES);
    }
    d3.in_sync = false;
    if (d3.state == D3_RUNNING)
        d3.api->unsync();
}

// after the engine's frame: its scene read (threaded: between sync and unsync)
static void d3_frame_scene(bool active, int frame_before)
{
    /* A new view (d3_view_smooth): its tic was due a tic before the next
       one, which the engine's tic clock says. */
    const d3e_scene_t *scene = d3.api->scene();
    d3.scene_reads++;   // (ITS OWN SCREEN, CL_D3_DrawLoading)
    CPUPROF_COUNT_SET(D3_TIC, scene->frame != frame_before);
    // a way out of its main menu taken (A WAY OUT OF ITS MENU)
    if (scene->menu_exits != d3.menu_exits) {
        d3.menu_exits = scene->menu_exits;
        d3_menu_way_out();
        return;
    }
    const int64_t now = (int64_t)Sys_Microseconds();
    d3.frame_time = now;
    {
        CPUPROF_DETAIL_BEGIN(D3_HUD);
        d3_update_screen(scene);
        CPUPROF_DETAIL_END(D3_HUD);
    }
    // a view made in this frame - not the last one a scene kept from a map
    // the engine has left since (has_view stays)
    const bool new_view = scene->has_view && scene->frame != d3.seen_frame;
    d3.seen_frame = scene->frame;
    // its models and screens are only of the map Quake II has
    if (active && scene->has_view && (!d3.numviews || scene->frame != d3.views[0].frame)) {
        int64_t due = now + (int64_t)(d3.api->next_tic() * 1000.f) - D3_TIC_US;
        int64_t gap = D3_TIC_US;
        if (due > now)
            due = now;
        if (d3.numviews) {
            int tics = (scene->view.time - d3.views[0].gametime + 8) / 16;
            if (tics >= 1 && tics <= 6)
                gap = tics * D3_TIC_US;
            else
                d3.numviews = 0;    // a jump in the game's clock: start again
        }
        d3.views[1] = d3.views[0];
        d3.views[0].frame = scene->frame;
        VectorCopy(scene->view.origin, d3.views[0].origin);
        memcpy(d3.views[0].axis, scene->view.axis, sizeof(d3.views[0].axis));
        d3.views[0].gametime = scene->view.time;
        d3.views[0].due = due;
        d3.views[0].gap = gap;
        VectorCopy(scene->view_angles, d3.views[0].view_angles);
        d3.views[0].look = scene->look;
        d3.numviews = min(d3.numviews + 1, 2);
        if (d3.threaded) {
            /* how long its thread took past the tic to make it: the view is
               drawn at least that far behind (d3_view_smooth) - at once when
               longer, slowly back when shorter, a millisecond to spare */
            const int64_t late = (int64_t)(scene->late_ms * 1000.f) + 1000;
            if (late > d3.late_us)
                d3.late_us = late;
            else
                d3.late_us += (late - d3.late_us) / 64;
            d3.late_us = min(max(d3.late_us, 0), (int64_t)D3_TIC_US);
            // the lights that ride things, placed while the engine is held
            // (entity_place would wait for its frame otherwise)
            d3sl_update(scene);
        }
        {
            CPUPROF_DETAIL_BEGIN(D3_ENTITIES);
            d3_record_entities(scene);
            CPUPROF_DETAIL_END(D3_ENTITIES);
        }
        {
            const int given = d3.guis_given;
            CPUPROF_DETAIL_BEGIN(D3_GUIS);
            d3_update_guis(scene);
            CPUPROF_DETAIL_END(D3_GUIS);
            CPUPROF_COUNT_SET(D3_GUIS_NEW, d3.guis_given - given);
        }
        // THE ARCADE MACHINE'S MARQUEE: the sign over the cabinet shows its
        // games' emblems (client/arcade.c CL_Arcade_Games) - GUI screens or not
        if (R_D3Marquee)
            R_D3Marquee(CL_D3_ArcadeMap() ? CL_Arcade_Games() : 0);
    }

    // the game went to another map itself (a level's exit, a new game or a
    // loaded one from its menu): follow it
    if (new_view && scene->map) {
        char map[MAX_QPATH];
        d3_scene_map(scene, map, sizeof(map));
        if (map[0] && !strchr(map, '/') && Q_stricmp(map, d3.map)) {
            char cmd[MAX_QPATH + 16];
            Com_Printf("Doom 3: the game went to %s\n", map);
            Q_strlcpy(d3.map, map, sizeof(d3.map));
            d3.following = true;
            Q_concat(cmd, sizeof(cmd), "map ", !strcmp(d3.game, "d3xp") ? "d3xp/" : "d3/", map, "\n");
            Cbuf_AddText(&cmd_buffer, cmd);
        }
    }

    // one of its menus came up by itself over the game - death's (restart.gui,
    // Session.cpp "died"), a message box: it takes all the input, which only
    // our page passes down the way it wants it (the pointer where ours is).
    // Not its main menu: with no game that is the one Escape leaves the page
    // from (CL_D3_MenuKey), which would open it again here at once
    if (active && !d3.menu && scene->menu == D3E_MENU_OTHER && cls.key_dest == KEY_GAME)
        Cbuf_AddText(&cmd_buffer, !strcmp(d3.game, "d3xp") ? "pushmenu doom3xp\n" : "pushmenu doom3\n");
}

// a key down to the engine, held until it is let go (d3_release_keys)
static void d3_send_key(unsigned key, bool down)
{
    // the system auto-repeats a held key: the game wants one press
    if (down && d3.held[key & 255])
        return;
    if (!down && !d3.held[key & 255])
        return;

    // Quake II's codes are the interface's (d3engine.h D3E_K_*); letters go lower case
    int code = key;
    if (code >= 'A' && code <= 'Z')
        code += 'a' - 'A';

    d3e_input_t in = { D3E_INPUT_KEY, code, down ? 1 : 0 };
    d3.api->input(&in);
    d3.held[key & 255] = down;
    if (down)
        d3.any_held = true;
}

/*
A key while the game has the input (Key_Event, after Escape and the console
key, which stay Quake II's). Everything goes down to the game except the
keys bound here to the screenshot and console commands, and the left/right
modifier copies (the system sends K_SHIFT alongside K_LSHIFT). The game's
own bindings are its own (Doom 3's config).
*/
bool CL_D3_KeyEvent(unsigned key, bool down)
{
    if (!d3_has_input()) {
        return false;
    }
    if (key >= K_LALT && key <= K_RSHIFT)
        return true;
    if (key == K_ESCAPE)
        return false;

    // Quake II's own: screenshots, the console, and pause - photo mode
    // (Matt, 2026-11-28: "the pause button wasn't working in doom to switch
    // accumulation mode")
    const char *bind = Key_GetBindingForKey(key);
    if (bind && (!Q_strncasecmp(bind, "screenshot", 10) || !Q_strncasecmp(bind, "toggleconsole", 13) ||
                 !Q_stricmp(bind, "pause")))
        return false;

    d3_send_key(key, down);
    return true;
}

/*
Escape in the game: a cinematic is skipped, the PDA put away; anything else
is Quake II's menu (Key_Event).
*/
bool CL_D3_Escape(void)
{
    if (!d3_has_input())
        return false;
    return d3.api->escape() != 0;
}

// The mouse while the game has the input (CL_MouseMove): raw counts - the
// game applies the sensitivity (Quake II's, synced in CL_D3_Frame)
bool CL_D3_MouseMove(int dx, int dy)
{
    if (!d3_has_input())
        return false;
    if (dx || dy) {
        d3e_input_t in = { D3E_INPUT_MOUSE };
        in.dx = dx;
        in.dy = dy;
        d3.api->input(&in);
    }
    return true;
}

/*
===============================================================================

DOOM 3'S SAVEGAMES AS THE SAVE MENU'S SLOTS

Matt, 2026-12-02: "save games in doom3 don't seem to working correctly. They
seem to start me off at the beginning of the map. Also can each game have
sperate save slots? If I am playing Doom3 I should only see Doom3 saves."

His saves were Quake II's: the server on the stand-in map Quake II follows the
engine to, with nothing of Doom 3's game in it - loaded, CL_D3_MapLoaded put
the engine on that map afresh. While Doom 3 is played, the save menu's slots
are now the engine's own savegames (server save.c EACH GAME ITS OWN SAVE
SLOTS, which hands them here), named as the slot: "save3" is
savegames/save3.save, with its .txt (the name, the map's title, the preview
picture) - the same ones its own Load Game lists. The Auto Save slot (save0)
is its newest autosave (Autosave_<map>, made as each level starts), Quick its
QuickSave (it keeps com_numQuicksaves and loads the newest). A load on another
map is followed as its menu's is (CL_D3_Frame); on this one Quake II stays.

===============================================================================
*/

// where its engine keeps them: <save path>/<base|d3xp>/savegames (fs_savepath, fs_game)
static void d3_savegames_dir(const char *game, char *dir, size_t size)
{
    Q_snprintf(dir, size, "%s/d3save/%s/savegames",
               sys_homedir->string[0] ? sys_homedir->string : sys_basedir->string,
               !strcmp(game, "d3xp") ? "d3xp" : "base");
}

// the newest savegame named name, or whose name starts with it (prefix): its
// name without the .save and when it was written - false = none
static bool d3_find_save(const char *dir, const char *name, bool prefix,
                         char *found, size_t size, time_t *when)
{
    listfiles_t list;
    bool        any = false;

    memset(&list, 0, sizeof(list));
    list.filter = ".save";
    list.flags = FS_SEARCH_EXTRAINFO;
    Sys_ListFiles_r(&list, dir, 0);

    for (int i = 0; i < list.count; i++) {
        file_info_t *info = list.files[i];
        char stem[MAX_QPATH];
        Q_strlcpy(stem, info->name, sizeof(stem));
        *COM_FileExtension(stem) = 0;
        const bool match = prefix ? !Q_stricmpn(stem, name, strlen(name)) : !Q_stricmp(stem, name);
        if (match && (!any || info->mtime > *when)) {
            Q_strlcpy(found, stem, size);
            *when = info->mtime;
            any = true;
        }
        Z_Free(info);
    }
    Z_Free(list.files);
    return any;
}

// a slot's savegame: the newest autosave (save0), the newest quick save, or its own
static bool d3_slot_save(const char *dir, const char *slot, char *found, size_t size, time_t *when)
{
    if (!strcmp(slot, "save0"))
        return d3_find_save(dir, "Autosave", true, found, size, when);
    if (!strcmp(slot, "quick"))
        return d3_find_save(dir, "QuickSave", true, found, size, when);
    return d3_find_save(dir, slot, false, found, size, when);
}

char *CL_D3_SaveInfo(const char *game, const char *slot)
{
    char    dir[MAX_OSPATH], name[MAX_QPATH], path[MAX_OSPATH], text[1024];
    char    title[MAX_QPATH] = "", date[MAX_QPATH];
    time_t  when = 0;

    d3_savegames_dir(game, dir, sizeof(dir));
    if (!d3_slot_save(dir, slot, name, sizeof(name), &when))
        return NULL;

    // its .txt: "the name" "the map's title" "the preview" (Session.cpp SaveGame)
    if (Q_snprintf(path, sizeof(path), "%s/%s.txt", dir, name) < sizeof(path)) {
        FILE *f = fopen(path, "rb");
        if (f) {
            size_t len = fread(text, 1, sizeof(text) - 1, f);
            fclose(f);
            text[len] = 0;
            const char *p = text;
            COM_Parse(&p);
            // its colour codes (^3) out
            const char *s = COM_Parse(&p);
            size_t n = 0;
            for (; *s && n < sizeof(title) - 1; s++) {
                if (*s == '^' && s[1]) {
                    s++;
                    continue;
                }
                title[n++] = *s;
            }
            title[n] = 0;
        }
    }
    if (!title[0])
        Q_strlcpy(title, name, sizeof(title));

    if (!strcmp(slot, "save0"))
        return Z_CopyString(va("ENTERING %s", title));

    // the date as Quake II's slots show theirs (server save.c SV_GetSaveInfo)
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    const int year = tm ? tm->tm_year : -1;
    size_t len = 0;
    if ((tm = localtime(&when)) != NULL)
        len = strftime(date, sizeof(date), tm->tm_year == year ? "%b %d %H:%M" : "%b %d  %Y", tm);
    if (!len)
        strcpy(date, "???");
    return Z_CopyString(va("%s %s", date, title));
}

bool CL_D3_SaveGame(const char *game, const char *slot, bool load)
{
    char dir[MAX_OSPATH], name[MAX_QPATH], cmd[MAX_QPATH + 16];
    time_t when = 0;

    if (d3.state != D3_RUNNING || strcmp(game, d3.game)) {
        Com_Printf("Doom 3 is not running: its own menu's %s Game\n", load ? "Load" : "Save");
        return false;
    }

    if (!strcmp(slot, "quick")) {
        // its QuickSave / QuickLoad (Session.cpp: the newest of com_numQuicksaves)
        Q_strlcpy(name, "quick", sizeof(name));
    } else if (!strcmp(slot, "save0")) {
        // its autosaves are its own, made as a level starts
        if (!load) {
            Com_Printf("Doom 3 writes its autosaves itself\n");
            return false;
        }
        d3_savegames_dir(game, dir, sizeof(dir));
        if (!d3_slot_save(dir, slot, name, sizeof(name), &when)) {
            Com_Printf("No such savegame: %s\n", slot);
            return false;
        }
    } else {
        Q_strlcpy(name, slot, sizeof(name));
    }

    Q_concat(cmd, sizeof(cmd), load ? "loadGame " : "saveGame ", name, "\n");
    d3.api->command(cmd);
    // our menus close over its game: a load on this same map is no map change
    // of ours to close them (connecting does), and a save is from the game
    Cbuf_AddText(&cmd_buffer, "forcemenuoff\n");
    return true;
}

/*
===============================================================================

DOOM 3'S OWN MENUS

Matt, 2026-11-28: "Lets also hook this up to the main menu. When you choose
Doom3 it should bring you into the Doom3 UI with the only options to save,
load or start a new game." Single player's "doom 3" (and "resurrection of
evil") is a page of our menu (ui/doom3ui.c) that shows the engine's own: its
main menu - New Game, Load Game, Save Game and nothing else (src/doom3/sys/
d3e_menu.cpp) - and whatever screen it puts up next: the story text a new
game opens with, a message box. The engine starts with no map for it, which
opens its main menu by itself, or opens that over the game it runs.

The page draws the engine's screen (d3e_scene_t.screen_rgba) at 4:3 in the
middle of the window, black around it. Every key goes down, the characters
too (a savegame's name), and the pointer as a place on Doom 3's 640 x 480
screen - in a window the system's pointer shows and Doom 3 draws none.
Escape is Doom 3's - back to its game from the main menu, past the story
text - except on its main menu with no game loaded, where it is ours: back
to single player.

What happens next is the engine's: a new game, or a loaded one, goes to its
map, and Quake II follows it there as it follows a level's exit (CL_D3_Frame)
- the page black until Quake II's map is up, and connecting closes the menus
(CL_CheckForResend). Back to a game on the map Quake II has, the page closes.
When the engine puts up a menu of its own over the game - death's restart
menu - the page opens on it (CL_D3_Frame).

===============================================================================
*/

// the engine's screen at 4:3 in the middle of width x height: x, y, w, h
static void d3_menu_rect(float width, float height, float r[4])
{
    const float shape = 4.0f / 3.0f;
    if (width > height * shape) {
        r[2] = height * shape;
        r[3] = height;
    } else {
        r[2] = width;
        r[3] = width / shape;
    }
    r[0] = (width - r[2]) * 0.5f;
    r[1] = (height - r[3]) * 0.5f;
}

/*
Doom 3's loading screen (d3_loading), while it is up, at 4:3 in the middle of
width x height and black round it: true = drawn (SCR_DrawActive, and the
menu page's). It is done once the game has made a scene since, Quake II has
followed it to its map, and its first view there is to be drawn
(CL_D3_Waiting) - or the engine has stopped.
*/
bool CL_D3_DrawLoading(int width, int height)
{
    if (!d3.loading)
        return false;
    const bool stopped = d3.state != D3_RUNNING || !d3.loading_rgba;
    const bool followed = !stopped && !d3.following && CL_D3_Active() && cls.state == ca_active;

    /* ITS OWN SCREEN (Matt, 2026-12-09: "if you start a new game you can hear
       the intro cinematic playing but you just see a loading screen"). A new
       game's load ends with the engine's story screen over the game
       (Session_menu.cpp "startGame": guis/intro.gui, its voice on the menu's
       sound world) - some 35 s of it, the game waiting under it and making no
       view, so the loading screen, waiting for one, covered all of it. Once
       the load is done (a scene read since the loading screen's last picture)
       and Quake II has followed, a screen of the engine's own on our page of
       its menus is drawn there instead (CL_D3_MenuDraw, given false here).
       The loading stays up behind it: the game's first view after is warmed
       as any (below), under black - the story ends on black and the game
       fades in from it - not the picture. */
    if (followed && d3.menu && d3.scene_reads != d3.loading_reads && d3_scene()->menu == D3E_MENU_OTHER) {
        if (!d3.loading_own)
            Com_Printf("Doom 3: its own screen over the loading screen after %.1f s\n",
                       (Sys_Milliseconds() - d3.loading_start) * 0.001f);
        d3.loading_own = true;
        return false;
    }

    const bool ready = followed && d3_scene()->frame != d3.loading_frame && !CL_D3_Waiting();

    /* WHAT HOLDS IT (Matt, 2026-12-10: Load Game on Vulkan, the loading page
       black for 111.7 s until he opened the menu). Once up 8 s, every 5 s: each
       part of `followed` and `ready` above, and whether there is a picture to
       show (0 = the black). Only a page that is held prints. */
    {
        static unsigned last_report;
        const unsigned up = Sys_Milliseconds() - d3.loading_start;
        if (up > 8000 && Sys_Milliseconds() - last_report > 5000) {
            const d3e_scene_t *s = d3_scene();
            char smap[MAX_QPATH];
            d3_scene_map(s, smap, sizeof(smap));
            last_report = Sys_Milliseconds();
            Com_Printf("Doom 3: loading screen held %.0f s - state %d rgba %d following %d active %d cls.state %d menu %d;"
                       " scene frame %d (loading %d) has_view %d map '%s' (ours '%s') screen_frame %d first %d;"
                       " waiting %d warming %d (%d frames) own %d pic %d\n",
                       up * 0.001f, (int)d3.state, d3.loading_rgba != NULL, d3.following, CL_D3_Active(),
                       (int)cls.state, d3.menu, s->frame, d3.loading_frame, s->has_view, smap, d3.map,
                       s->screen_frame, d3.first_frame, CL_D3_Waiting(), d3.warming, d3.warm_frames,
                       d3.loading_own, d3.loading_pic);
        }
    }

    /* LOADING WARM-UP (Matt, 2026-12-04: "you start hearing sound effects
       before the renderer starts. The first couple rendered frames are
       rendered before the map is even fully loaded (doors are missing holes
       in geometry)"). The screen went the moment the game's first view was
       ready, and the frames after it were the renderer's first of the map:
       the denoiser made for it, each entity's model registered as it was
       first seen (d3_model_for) and taken to the GPU, the history empty.
       Now, ready, it stays up d3_load_warm frames more with the world drawn
       UNDER it (SCR_DrawActive, CL_D3_LoadingWarm) and the game held at that
       first view (d3_frame), and the game is heard from the frame it shows
       (d3_frame: quiet while this is up). The menu page draws no world, so
       its frames warm nothing - they count all the same. */
    if (!stopped && ready && !d3.warming && d3_load_warm->integer > 0) {
        d3.warming = true;
        d3.warm_frames = 0;
    }
    if (d3.warming && !stopped && ready && d3.warm_frames < d3_load_warm->integer)
        d3.warm_frames++;
    else if (stopped || ready) {
        Com_Printf("Doom 3: loading screen down after %.1f s%s\n", (Sys_Milliseconds() - d3.loading_start) * 0.001f,
                   d3.warming ? va(" (%d frames drawn under it)", d3.warm_frames) : "");
        d3_loading_clear();
        return false;
    }
    // (no image this frame - a map's registration let it go - black: it is
    // made again before the next, d3_loading_register)
    R_DrawFill8(0, 0, width, height, 0);
    if (d3.loading_pic && !d3.loading_own) {
        float r[4];
        d3_menu_rect(width, height, r);
        R_ClearColor();
        R_DrawStretchPic(Q_rint(r[0]), Q_rint(r[1]), Q_rint(r[2]), Q_rint(r[3]), d3.loading_pic);
    }
    return true;
}

bool CL_D3_Loading(void)
{
    return d3.loading;
}

// LOADING WARM-UP: the loading screen up over a world being drawn under it
// (SCR_DrawActive draws the view, then CL_D3_DrawLoading over it)
bool CL_D3_LoadingWarm(void)
{
    return d3.loading && d3.warming && !CL_D3_Waiting();
}

// the page opens (its push) on game "doom3" or "d3xp": false = it does not
bool CL_D3_MenuOpen(const char *game)
{
    if (d3.state == D3_DEAD) {
        Com_EPrintf("Doom 3: the engine has stopped; restart Q2RTX to play\n");
        return false;
    }
    if (d3.state == D3_OFF) {
        if (!d3_start(game, NULL))
            return false;
        d3.api->menu(1);    // its main menu, without the id logo (d3_start)
    } else if (strcmp(game, d3.game)) {
        // one game per engine: its file system is set up at start
        Com_WPrintf("Doom 3: the engine runs %s; restart Q2RTX to play %s\n", d3.game, game);
        return false;
    } else if (d3_scene()->menu == D3E_MENU_NONE) {
        // (a menu of its own up already - death's - is the one shown)
        d3.api->menu(1);
    }
    // its game goes to a map Quake II follows it to: the map with its game
    if (!d3_game->integer) {
        Com_Printf("Doom 3: d3_game set to 1 - its game runs on the map its menu starts\n");
        Cvar_SetByVar(d3_game, "1", FROM_CODE);
    }
    d3_release_keys();
    d3.menu = true;
    d3.menu_cursor[0] = d3.menu_cursor[1] = -1;
    d3.menu_drawn = -1;
    // a view from before is not where its menu goes next (CL_D3_Frame)
    d3.seen_frame = d3_scene()->frame;
    return true;
}

// the page closes: its pop, or every menu closed
void CL_D3_MenuClosed(void)
{
    if (!d3.menu)
        return;
    d3.menu = false;
    if (d3.state != D3_RUNNING)
        return;
    d3_release_keys();
    const d3e_scene_t *scene = d3_scene();
    // its main menu over the game on this map, our menus closed over it (the
    // console): back to the game, which has the keys again
    if (CL_D3_Active() && scene->menu == D3E_MENU_MAIN && scene->in_game)
        d3.api->menu(0);
    // no map of ours its: no frames run, so its menu's sounds stop
    if (!CL_D3_Active() && !d3.sound_paused) {
        d3.api->pause(1);
        d3.sound_paused = true;
    }
}

// a key on the page, pressed or let go: false = not the engine's, the page
// is left (Escape on its main menu with no game)
bool CL_D3_MenuKey(unsigned key, bool down)
{
    if (!d3.menu || d3.state != D3_RUNNING)
        return false;
    // the left/right copies of the modifiers: K_ALT, K_CTRL, K_SHIFT go too
    if (key >= K_LALT && key <= K_RSHIFT)
        return true;
    if (key == K_ESCAPE) {
        const d3e_scene_t *scene = d3_scene();
        if (scene->menu == D3E_MENU_MAIN && !scene->in_game) {
            // Quake II still on the map that stood in for a game that has
            // ended (its console's "disconnect", say): that goes too, so our
            // menu is not left over Quake II's own player on a Doom 3 map
            // (Matt, 2026-12-02: "I started mc_underground with quake weapons")
            if (CL_D3_Active())
                Cbuf_AddText(&cmd_buffer, "disconnect\n");
            return false;
        }
        // Key_Event passes no release of Escape: pressed and let go here
        if (down) {
            d3_send_key(key, true);
            d3_send_key(key, false);
        }
        return true;
    }
    // OPTIONS on its main menu is ours (Matt, 2026-12-02: "have the options
    // menu option in the doom3 menu open the regular options menu";
    // d3e_menu.cpp OPTIONS IS Q2RTX'S): the press is kept from the engine
    // (its release then is too: d3_send_key sends none for a press it did not)
    // and our options page opens over this one; Escape there comes back here
    if (key == K_MOUSE1 && down && d3.menu_cursor[0] >= 0 &&
        d3.api->menu_button(d3.menu_cursor[0], d3.menu_cursor[1]) == D3E_MENU_BUTTON_OPTIONS) {
        Cbuf_AddText(&cmd_buffer, "pushmenu options\n");
        return true;
    }
    d3_send_key(key, down);
    return true;
}

// a character typed on the page
void CL_D3_MenuChar(int ch)
{
    if (!d3.menu || d3.state != D3_RUNNING)
        return;
    d3e_input_t in = { D3E_INPUT_CHAR };
    in.ch = ch & 255;
    d3.api->input(&in);
}

/*
The page each frame (its draw), in width x height of the 2D's units: the
engine's screen, and the pointer at (mx, my), shares of the window - drawn by
the engine unless ours shows. false = the page is done: Doom 3's game has
the screen again.
*/
bool CL_D3_MenuDraw(float width, float height, float mx, float my, bool our_pointer)
{
    if (!d3.menu || d3.state != D3_RUNNING)
        return false;
    // a map loading: its loading screen, the page up until the game has it -
    // but past its own screen (a new game's story, ITS OWN SCREEN), back to
    // the game: the world warms under the loading screen's black there
    // (SCR_DrawActive), which the page would hide
    const bool past_own = d3.loading && d3.loading_own && d3_scene()->menu == D3E_MENU_NONE;
    if (!past_own && CL_D3_DrawLoading(Q_rint(width), Q_rint(height)))
        return true;
    const d3e_scene_t *scene = d3_scene();
    R_DrawFill8(0, 0, Q_rint(width), Q_rint(height), 0);
    if (scene->menu == D3E_MENU_NONE) {
        // its game on Quake II's map: back to it; one Quake II has not
        // followed it to yet: black until it has (CL_D3_Frame)
        return !CL_D3_Active() || d3.following;
    }

    float r[4];
    d3_menu_rect(width, height, r);
    if (d3.screen_pic) {
        R_ClearColor();
        R_DrawStretchPic(Q_rint(r[0]), Q_rint(r[1]), Q_rint(r[2]), Q_rint(r[3]), d3.screen_pic);
    }

    // the pointer as a place on Doom 3's screen, when it moves
    const float cx = (mx * width - r[0]) / r[2] * 640.0f;
    const float cy = (my * height - r[1]) / r[3] * 480.0f;
    const int drawn = our_pointer ? 0 : 1;
    if (cx != d3.menu_cursor[0] || cy != d3.menu_cursor[1] || drawn != d3.menu_drawn) {
        d3.menu_cursor[0] = cx;
        d3.menu_cursor[1] = cy;
        d3.menu_drawn = drawn;
        d3.api->cursor(cx, cy, drawn);
    }
    return true;
}

/*
===============================================================================

DRAWING THE GAME'S SCENE

===============================================================================
*/

// Quake II's angles for a Doom 3 axis (forward, left, up)
static void d3_axis_to_angles(const float axis[3][3], vec3_t angles)
{
    const float *f = axis[0], *l = axis[1], *u = axis[2];
    angles[YAW] = RAD2DEG(atan2f(f[1], f[0]));
    float s = -f[2];
    clamp(s, -1.f, 1.f);
    angles[PITCH] = RAD2DEG(asinf(s));
    angles[ROLL] = RAD2DEG(atan2f(l[2], u[2]));
}

/*
SMOOTHING (d3_smooth 1). The game moves its camera once a tic, 60 times a
second; drawn faster than that, the view would hold still for a frame or two
and then jump. So the camera is drawn between the game's last two views, as
far along as the time since the newer one came says - a tic behind the game,
as the game itself was behind its own 60 Hz input. Things the game puts on
the view (the weapon) go with it; everything else is drawn where the newest
scene has it. A jump (a teleport, the game's 100 ms hitch) is not smoothed.
*/
typedef struct {
    vec3_t  origin;
    float   axis[3][3];
} d3_frame_t;

static void d3_axis_from_angles(const vec3_t angles, float axis[3][3])
{
    vec3_t f, r, u;
    AngleVectors(angles, f, r, u);
    VectorCopy(f, axis[0]);
    VectorNegate(r, axis[1]);
    VectorCopy(u, axis[2]);
}

// the view to draw: the newest, or between the last two; how far between, -1 = the newest
static float d3_view_smooth(const d3e_scene_t *scene, d3_frame_t *out)
{
    VectorCopy(scene->view.origin, out->origin);
    memcpy(out->axis, scene->view.axis, sizeof(out->axis));

    if (!d3_smooth->integer || d3.numviews < 2 || d3.views[0].frame != scene->frame)
        return -1;
    if (Distance(d3.views[0].origin, d3.views[1].origin) > 64)
        return -1;

    /* A tic behind: the newest view is reached a tic after its tic was due.
       Timed at the last frame(), not now: the screen is drawn a few ms after
       it, by when the next tic can be due and not yet run - the view would
       reach the newest and hold there a frame. THE GAME'S OWN THREAD runs
       the tics apart from our frames: timed now, less how long its thread
       takes to make a scene after its tic (late_us), so the next one is in
       hand before the view gets to it. */
    const int64_t gap = d3.views[0].gap;
    const int64_t at = d3.threaded ? (int64_t)Sys_Microseconds() - d3.late_us : d3.frame_time;
    float frac = (float)(at - d3.views[0].due + gap - D3_TIC_US) / (float)gap;
    clamp(frac, 0.f, 1.f);

    vec3_t a0, a1, angles;
    d3_axis_to_angles(d3.views[1].axis, a0);
    d3_axis_to_angles(d3.views[0].axis, a1);
    LerpAngles(a0, a1, frac, angles);
    LerpVector(d3.views[1].origin, d3.views[0].origin, frac, out->origin);
    d3_axis_from_angles(angles, out->axis);
    return frac;
}

// a - b, -180 .. 180
static float d3_angle_delta(float a, float b)
{
    float d = a - b;
    return d - 360.f * floorf((d + 180.f) / 360.f);
}

/*
LOOK AHEAD (d3_look_ahead 1; the engine's d3e_main.cpp LOOK AHEAD). Matt,
2026-12-04: "The Doom3 camera has never felt great ... when using the mouse it
feels slow. Is there anything we can do to make [it] be more like the quake
cameras?" Smoothed, the view turned a tic (16.7 ms) after the mouse: the game
turns it once a tic, and it is drawn between the last two tics' views. Quake
II turns its view from the mouse every frame. So the view's turn is drawn as
of now: the newest tic's own view angles (not the smoothed ones) plus how far
the motion the game has not taken yet will turn it (look_ahead). The rest of
the view - where it is, the bob, the kicks - stays smoothed, and the gun, its
lights and effects ride the drawn view as before (d3_reframe). Only the axes
the engine sees the game turning as it is told (a cinematic, death, the PDA
turn otherwise); 0 = the view a tic behind, as before.
*/
static void d3_view_look_ahead(const d3e_scene_t *scene, float frac, d3_frame_t *view)
{
    if (!d3_look_ahead->integer || !d3_has_input())
        return;
    /* the turn from the scene drawn, not the engine's newest (API 29): on
       THE GAME'S OWN THREAD a tic can run between sync and here, and its
       motion was in neither this view nor the turn - "juttery" panning
       (Matt, 2026-12-04; gone with d3_thread 0). d3_look_from 0: the old
       turn, from the newest. */
    float turn[2];
    const int look = d3_look_from->integer
        ? d3.api->look_ahead_from(scene->look_taken, scene->view_angles[PITCH], turn)
        : d3.api->look_ahead(turn);
    if (!look)
        return;

    // the smoothed view's own turn back to the newest tic's (frac < 0: it is the newest)
    float yaw = turn[0], pitch = turn[1];
    if (frac >= 0 && d3.views[1].look) {
        const float *va0 = d3.views[0].view_angles, *va1 = d3.views[1].view_angles;
        yaw += (1.f - frac) * d3_angle_delta(va0[YAW], va1[YAW]);
        pitch += (1.f - frac) * (va0[PITCH] - va1[PITCH]);
    }
    vec3_t angles;
    d3_axis_to_angles(view->axis, angles);
    if (look & D3E_LOOK_YAW)
        angles[YAW] += yaw;
    if (look & D3E_LOOK_PITCH)
        angles[PITCH] += pitch;
    d3_axis_from_angles(angles, view->axis);
}

/* An entity as far between the last two scenes as the view is: a lift the
   player rides would shake under a smooth view otherwise. The axes are
   lerped as vectors and squared up again - angles flip near straight up. */
static bool d3_entity_smooth(const d3e_entity_t *ent, float frac, vec3_t origin, float axis[3][3])
{
    if (ent->index < 0 || ent->index >= d3.numentpos)
        return false;
    const d3_entpos_t *a = &d3.entpos[1][ent->index];
    const d3_entpos_t *b = &d3.entpos[0][ent->index];
    if (a->frame != d3.views[1].frame || b->frame != d3.views[0].frame)
        return false;   // new in this scene
    if (a->entity_num != b->entity_num || Distance(a->origin, b->origin) > 64)
        return false;   // the slot went to another, or it jumped

    vec3_t f, u, l;
    LerpVector(a->origin, b->origin, frac, origin);
    LerpVector(a->axis[0], b->axis[0], frac, f);
    LerpVector(a->axis[2], b->axis[2], frac, u);
    if (VectorNormalize(f) < 0.001f)
        return false;
    CrossProduct(u, f, l);              // left = up x forward
    if (VectorNormalize(l) < 0.001f)
        return false;
    CrossProduct(f, l, u);              // up = forward x left
    VectorCopy(f, axis[0]);
    VectorCopy(l, axis[1]);
    VectorCopy(u, axis[2]);
    return true;
}

/* A model's pose as far between the last two scenes as the view is (Matt,
   2026-11-28: "sometimes animations and the camera movement look a little
   choppy even though the renderer is rendering at 80+ FPS" - the game poses
   its models once a tic, and the bodies glided while their limbs stepped).
   Each joint's matrix is lerped and its rotation squared up again (an md5
   joint has no scale); the translation is lerped as it is. Into (out),
   num_joints x 12 floats; false = drawn as the newest scene has it. */
static bool d3_joints_smooth(const d3e_entity_t *ent, float frac, float *out)
{
    if (ent->index < 0 || ent->index >= d3.numentpos || !ent->joints)
        return false;
    const d3_entpos_t *a = &d3.entpos[1][ent->index];
    const d3_entpos_t *b = &d3.entpos[0][ent->index];
    if (a->frame != d3.views[1].frame || b->frame != d3.views[0].frame || a->entity_num != b->entity_num ||
        a->num_joints != ent->num_joints || b->num_joints != ent->num_joints)
        return false;

    const float *from = d3.jointpool[1] + a->joints_at;
    const float *to = ent->joints;
    for (int j = 0; j < ent->num_joints; j++, from += 12, to += 12, out += 12) {
        float m[12];
        for (int k = 0; k < 12; k++)
            m[k] = from[k] + (to[k] - from[k]) * frac;
        // the rotation's columns (rows = model x, y, z: see JOINT)
        vec3_t c0 = { m[0], m[4], m[8] }, c1 = { m[1], m[5], m[9] }, c2 = { m[2], m[6], m[10] }, c;
        if (VectorNormalize(c0) < 1e-4f) {
            memcpy(out, to, 12 * sizeof(float));
            continue;
        }
        VectorMA(c1, -DotProduct(c1, c0), c0, c1);
        if (VectorNormalize(c1) < 1e-4f) {
            memcpy(out, to, 12 * sizeof(float));
            continue;
        }
        CrossProduct(c0, c1, c);
        if (DotProduct(c, c2) < 0)
            VectorNegate(c, c);
        out[0] = c0[0]; out[1] = c1[0]; out[2] = c[0];  out[3] = m[3];
        out[4] = c0[1]; out[5] = c1[1]; out[6] = c[1];  out[7] = m[7];
        out[8] = c0[2]; out[9] = c1[2]; out[10] = c[2]; out[11] = m[11];
    }
    return true;
}

// a point given in (from)'s frame, put in (to)'s
static void d3_reframe_point(const d3_frame_t *from, const d3_frame_t *to, const float *pos, vec3_t out_pos)
{
    vec3_t d, local;
    VectorSubtract(pos, from->origin, d);
    for (int i = 0; i < 3; i++)
        local[i] = DotProduct(d, from->axis[i]);
    VectorCopy(to->origin, out_pos);
    for (int i = 0; i < 3; i++)
        VectorMA(out_pos, local[i], to->axis[i], out_pos);
}

// (pos, axis) given in (from)'s frame, put in (to)'s - the weapon riding the view
static void d3_reframe(const d3_frame_t *from, const d3_frame_t *to,
                       const float *pos, const float axis[3][3], vec3_t out_pos, float out_axis[3][3])
{
    vec3_t d, local;
    VectorSubtract(pos, from->origin, d);
    for (int i = 0; i < 3; i++)
        local[i] = DotProduct(d, from->axis[i]);
    VectorCopy(to->origin, out_pos);
    for (int i = 0; i < 3; i++)
        VectorMA(out_pos, local[i], to->axis[i], out_pos);

    for (int j = 0; j < 3; j++) {
        vec3_t b;
        for (int i = 0; i < 3; i++)
            b[i] = DotProduct(axis[j], from->axis[i]);
        VectorClear(out_axis[j]);
        for (int i = 0; i < 3; i++)
            VectorMA(out_axis[j], b[i], to->axis[i], out_axis[j]);
    }
}

// material `name` (as the scripts write it), number `from`, kept in f if it
// cross-fades (d3material_t.fade_expr), with its second look's number
static void d3_fade_add(d3_fades_t *f, const char *name, int from)
{
    char full[MAX_QPATH * 2], faded[MAX_QPATH * 2];

    if (f->num >= D3_FADES || from <= 0 || !name || !name[0] ||
        Q_concat(full, sizeof(full), d3.game, "/", name) >= sizeof(full))
        return;
    const d3material_t *dm = D3Material_Find(full);
    if (!dm || !dm->fade_expr[0])
        return;
    if (Q_snprintf(faded, sizeof(faded), "%s%c", name, D3_FADED) >= sizeof(faded))
        return;
    const int to = d3_material(faded);
    if (to <= 0)
        return;
    f->from[f->num] = from;
    f->to[f->num] = to;
    Q_strlcpy(f->names[f->num], full, sizeof(f->names[0]));
    f->num++;
}

// (name), material number (mat), to (g) if its glow's colour reads time
// (GLOWS THAT CHANGE) - whether it does for an entity's parms is asked as it
// is drawn (d3_glow_mean)
static void d3_glow_add(d3_glows_t *g, const char *name, int mat)
{
    char full[MAX_QPATH * 2];

    if (g->num >= D3_GLOWS || mat <= 0 || !name || !name[0] ||
        Q_concat(full, sizeof(full), d3.game, "/", name) >= sizeof(full))
        return;
    const d3material_t *dm = D3Material_Find(full);
    if (!dm || !dm->glow[0] || !dm->anim)
        return;
    for (int i = 0; i < g->num; i++)
        if (g->mat[i] == mat)
            return;
    g->mat[g->num] = mat;
    Q_strlcpy(g->names[g->num], full, sizeof(g->names[0]));
    g->num++;
}

/*
AN ENTITY'S MATERIAL SWAPS (entity_t.material_remap): a material over all of
it (its "shader"), else its skin (its "skin": skins/*.skin) - the hazmat
scientist's hidden PDA and flashlight, the intro dropship without its beams -
then its GUI screens (d3_entity_gui_slot).
*/
static const d3_skin_t *d3_skin_for(const char *name)
{
    char key[MAX_QPATH * 2];
    d3_model_name(key, sizeof(key), name);
    unsigned h = Com_HashString(key, D3_SKIN_HASH);
    for (int i = d3.skinhash[h]; i >= 0; i = d3.skins[i].next)
        if (!strcmp(d3.skins[i].name, key))
            return &d3.skins[i];

    if (d3.numskins == d3.allocskins) {
        d3.allocskins = max(32, d3.allocskins * 2);
        d3.skins = Z_Realloc(d3.skins, sizeof(d3_skin_t) * d3.allocskins);
    }
    d3_skin_t *s = &d3.skins[d3.numskins];
    memset(s, 0, sizeof(*s));
    Q_strlcpy(s->name, key, sizeof(s->name));
    s->next = d3.skinhash[h];
    d3.skinhash[h] = d3.numskins++;

    static d3swap_t swaps[D3_MAX_SWAPS];
    const int n = D3Material_Skin(!strcmp(d3.game, "d3xp") ? 2 : 1, key, swaps, D3_MAX_SWAPS);
    for (int i = 0; i < n; i++) {
        const int from = strcmp(swaps[i].from, "*") ? d3_material(swaps[i].from) : -1;
        const int to = d3_material(swaps[i].to);
        if (from && to) {
            s->swaps[s->numswaps][0] = from;
            s->swaps[s->numswaps][1] = to;
            s->numswaps++;
            d3_fade_add(&s->fades, swaps[i].to, to);
            d3_glow_add(&s->glows, swaps[i].to, to);
        }
    }
    if (d3_show->integer == 4)
        Com_Printf("Doom 3 skin %s: %d of %d swaps, %d cross-fading\n", key, s->numswaps, n, s->fades.num);
    return s;
}

static void d3_add_swap(int from, int to)
{
    if (d3_numremap < D3_MAX_REMAP) {
        d3_remap[d3_numremap][0] = from;
        d3_remap[d3_numremap][1] = to;
        d3_numremap++;
    }
}

/*
AN ENTITY IN A MODE (D3_MODE): its shaderParm7, which the game moves - a door
opened, or one with "shaderparm7" 1, has its lock light green, a locked one red
(doorlocklightg, Matt 2026-11-28: "It should be red when it's locked and green
when it's unlocked"). The materials of its model file that read parm7, each
swapped for its copy in the mode. Read from the file once a model (common/
d3model.c); a .proc model, or a file that reads no parm7, has none.
*/

/*
PARTS DRAWN ONLY WHILE ALIVE (Matt, 2026-12-15, a revenant dying: "it's whole
body doesn't burn away when he dies. The metal parts burn away then body
disapears a second after"). A monster's shaderParm 7 is 0 while it lives and
the time its burn began after (idAI::Event_Burn). The revenant wears two
skins: revenant - its armour, skull, hands and feet - with the burning corpse
stages ("if parm7", THE BURN AWAY), and revenant2 - the see-through flesh on
its legs, arms and body - every stage of it "if ( parm7 == 0 )": Doom 3 drops
it the moment the burn begins, and the skeleton under it burns away. Its eyes
(reye) go out with it. Ours drew it through the burn (a burning body's parm7,
a time, is past the modes D3_MODE copies are swapped for, and an .md5mesh's
materials were not read for them), and it vanished when the game took the
body. Now a material of the model that reads parm7, draws, and draws nothing
in mode 1 (its "%1" copy) is swapped for textures/common/nodraw while the
entity burns. d3_burn_alive_parts 0 (live): drawn until the body is taken, as
before.
*/
static cvar_t *d3_burn_alive_parts;

static void d3_alive_add(d3_modal_t *mm, const char *full, const char *material)
{
    if (mm->numalive >= D3_MODAL_MATS)
        return;
    const d3material_t *dm = D3Material_Find(full);
    if (!dm || !dm->reads_mode || dm->no_draw)
        return;
    char dead[MAX_QPATH * 2];
    if (Q_snprintf(dead, sizeof(dead), "%s%c1", full, D3_MODE) >= sizeof(dead))
        return;
    const d3material_t *dd = D3Material_Find(dead);
    if (!dd || !dd->no_draw)
        return;
    const int from = d3_material(material);
    if (from <= 0)
        return;
    for (int k = 0; k < mm->numalive; k++)
        if (mm->alive_from[k] == from)
            return;
    mm->alive_from[mm->numalive++] = from;
}

static d3_modal_t *d3_modal_for(const char *model)
{
    char key[MAX_QPATH * 2];
    d3_model_name(key, sizeof(key), model);
    for (int i = 0; i < d3.nummodals; i++)
        if (!strcmp(d3.modals[i].model, key))
            return &d3.modals[i];

    if (d3.nummodals == d3.allocmodals) {
        d3.allocmodals = max(16, d3.allocmodals * 2);
        d3.modals = Z_Realloc(d3.modals, sizeof(d3_modal_t) * d3.allocmodals);
    }
    d3_modal_t *mm = &d3.modals[d3.nummodals++];
    memset(mm, 0, sizeof(*mm));
    Q_strlcpy(mm->model, key, sizeof(mm->model));

    char path[MAX_OSPATH];
    d3mesh_t mesh;
    if (!COM_FileExtension(key)[0] || Q_concat(path, sizeof(path), d3.game, "/", key) >= sizeof(path))
        return mm;
    // a .md5mesh: its meshes' materials ("shader"), for the glows on a clock
    // only - a monster's eyes (GLOWS THAT CHANGE)
    if (!Q_stricmp(COM_FileExtension(key), ".md5mesh")) {
        char *text = NULL;
        if (FS_LoadFile(path, (void **)&text) < 0 || !text)
            return mm;
        for (const char *t = text; (t = strstr(t, "shader")) != NULL; ) {
            t += 6;
            while (*t == ' ' || *t == '\t')
                t++;
            if (*t != '"')
                continue;
            const char *name = ++t;
            while (*t && *t != '"' && *t != '\n')
                t++;
            char material[MAX_QPATH * 2];
            const size_t len = min((size_t)(t - name), sizeof(material) - 1);
            memcpy(material, name, len);
            material[len] = 0;      // as the renderer names the mesh's (models.c)
            d3_glow_add(&mm->glows, material, d3_material(material));
            /* and its surfaces shown only at times (A SURFACE SHOWN ONLY AT
               TIMES): Matt, 2026-12-15, a revenant - "it's muzzle flashes from
               it's rocket launchers are always lit up". Its shoulder launchers
               (meshes rocketlauncher_fx_R/_L) wear rocketlauncher_fx, 0.4 s
               after each shot (idAI::TriggerWeaponEffects sets parm4); only
               model files (.lwo/.ase) were read for these, so on a .md5mesh
               it was drawn always, lighting its shoulders */
            char full[MAX_QPATH * 2];
            const d3material_t *dm = Q_concat(full, sizeof(full), d3.game, "/", material) < MAX_QPATH ?
                                     D3Material_Find(full) : NULL;
            if (dm && dm->draw_if[0] && mm->numtimed < D3_MODAL_MATS) {
                int k;
                for (k = 0; k < mm->numtimed && strcmp(mm->timed_names[k], full); k++)
                    ;
                if (k == mm->numtimed) {
                    Q_strlcpy(mm->timed_names[mm->numtimed], full, sizeof(mm->timed_names[0]));
                    mm->timed_from[mm->numtimed] = d3_material(material);
                    mm->numtimed++;
                }
            }
            if (dm)
                d3_alive_add(mm, full, material);   // PARTS DRAWN ONLY WHILE ALIVE
            // a lit, translucent skin, drawn solid (HOLES IN A SKIN SUIT; vkpt
            // material.c d3_skin_suit says the same of it)
            if (dm && dm->translucent && dm->overlay == D3OVERLAY_ADD && dm->diffuse[0] && dm->bump[0])
                mm->suit = true;
        }
        FS_FreeFile(text);
        if (d3_show->integer == 4)
            Com_Printf("Doom 3 model %s: %d glow%s on a clock\n", key, mm->glows.num, mm->glows.num == 1 ? "" : "s");
        return mm;
    }
    if (!D3Model_Load(path, &mesh))
        return mm;
    for (int i = 0; i < mesh.nummaterials; i++) {
        char full[MAX_QPATH * 2];
        if (Q_concat(full, sizeof(full), d3.game, "/", mesh.materials[i]) >= MAX_QPATH)
            continue;
        const d3material_t *dm = D3Material_Find(full);
        if (!dm)
            continue;
        if (dm->draw_if[0] && mm->numtimed < D3_MODAL_MATS) {
            Q_strlcpy(mm->timed_names[mm->numtimed], full, sizeof(mm->timed_names[0]));
            mm->timed_from[mm->numtimed] = d3_material(mesh.materials[i]);
            mm->numtimed++;
        }
        d3_alive_add(mm, full, mesh.materials[i]);     // PARTS DRAWN ONLY WHILE ALIVE
        if (dm->fade_expr[0])
            d3_fade_add(&mm->fades, mesh.materials[i], d3_material(mesh.materials[i]));
        d3_glow_add(&mm->glows, mesh.materials[i], d3_material(mesh.materials[i]));
        if (!dm->reads_mode || mm->num >= D3_MODAL_MATS)
            continue;
        Q_strlcpy(mm->names[mm->num], mesh.materials[i], sizeof(mm->names[0]));
        mm->from[mm->num] = d3_material(mesh.materials[i]);
        mm->num++;
    }
    D3Model_Free(&mesh);
    if (d3_show->integer == 4)
        Com_Printf("Doom 3 model %s: %d material%s in modes\n", key, mm->num, mm->num == 1 ? "" : "s");
    return mm;
}

static void d3_mode_swaps(const d3e_entity_t *ent)
{
    const int mode = (int)ent->shader_parms[7];
    if (mode <= 0 || mode >= D3_MAX_MODE || !ent->model || !ent->model[0])
        return;
    d3_modal_t *mm = d3_modal_for(ent->model);
    for (int i = 0; i < mm->num; i++) {
        if (!mm->to[i][mode]) {
            char name[MAX_QPATH * 2];
            Q_snprintf(name, sizeof(name), "%s%c%d", mm->names[i], D3_MODE, mode);
            const int to = d3_material(name);
            mm->to[i][mode] = to ? to : -1;
        }
        if (mm->from[i] > 0 && mm->to[i][mode] > 0)
            d3_add_swap(mm->from[i], mm->to[i][mode]);
    }
}

/*
A SURFACE SHOWN ONLY AT TIMES (d3material_t.draw_if): a gun's muzzle flash on
its world model - the rocket launcher's rocketlauncher_fx, "if ( time + parm4 )
* 2.5 < 1.0", 0.4 s after a shot (parm4 is minus the time it fired) - which
was drawn always: a glowing disc at the muzzle lighting everything round it
(Matt, 2026-11-29: "There is a constant muzzle flash on the rocket launcher
casting light everywhere while not firing"). While its "if" does not hold for
the entity at the scene's time, it is swapped for textures/common/nodraw, which
the renderer leaves out. d3_timed 0 (live): drawn always, as before. Read
from a .md5mesh's meshes too since 2026-12-15 (the revenant's shoulder
launchers, d3_modal_for).
*/
static cvar_t *d3_timed;

static void d3_timed_swaps(const d3e_entity_t *ent, float time)
{
    if (!d3_timed->integer || !ent->model || !ent->model[0])
        return;
    d3_modal_t *mm = d3_modal_for(ent->model);
    for (int i = 0; i < mm->numtimed; i++) {
        if (mm->timed_from[i] <= 0)
            continue;
        if (D3Material_DrawsNow(D3Material_Find(mm->timed_names[i]), time, ent->shader_parms))
            continue;
        if (!d3.nodraw) {
            const int n = d3_material("textures/common/nodraw");
            d3.nodraw = n ? n : -1;
        }
        if (d3.nodraw > 0)
            d3_add_swap(mm->timed_from[i], d3.nodraw);
    }
}

// a burning body's parts drawn only while it lived, left out (PARTS DRAWN ONLY
// WHILE ALIVE)
static void d3_alive_swaps(const d3e_entity_t *ent)
{
    if (!d3_burn_alive_parts->integer || !ent->model || !ent->model[0])
        return;
    d3_modal_t *mm = d3_modal_for(ent->model);
    for (int i = 0; i < mm->numalive; i++) {
        if (!d3.nodraw) {
            const int n = d3_material("textures/common/nodraw");
            d3.nodraw = n ? n : -1;
        }
        if (d3.nodraw > 0)
            d3_add_swap(mm->alive_from[i], d3.nodraw);
    }
}

/*
A CROSS-FADE (d3material_t.fade_expr): a material Doom 3 draws as two looks
at once, each by its share - Poppy's face rotting as the lost soul takes her
in enpro, her skin swapped to poppyfx1 at frame 165 of lostintro1 and faded
over death_fade[(time + Parm4) * .5], two seconds from then (Matt, 2026-12-06:
"this character was turning into a demon. I think the skin was supposed to
change and I didn't see that" - only its first look was drawn, her face as it
was, until lostintro2's poppyfx2). For the entity at the scene's time with
its parms: part of the way, its share goes with it (entity_t.material_fades)
and the renderer mixes each map of the first look toward the second's by it
(vkpt main.c d3_fade_instance, get_material); all the way, the second look
(D3_FADED) is swapped in. Materials of the skin's, then the model's own.
d3_crossfade (live): 1 that fade; 2 the second look swapped in at half, no
fade (12-06 - Matt, 2026-12-07: "The change in her skin is supposed to fade
in but it just switches instantly"); 0 the first look always, as before.
*/
static cvar_t *d3_crossfade;

static void d3_fade_list(const d3_fades_t *f, const d3e_entity_t *ent, float time)
{
    for (int i = 0; i < f->num; i++) {
        const float share = D3Material_Fade(D3Material_Find(f->names[i]), time, ent->shader_parms);
        if (d3_crossfade->integer == 2) {
            if (share >= 0.5f)
                d3_add_swap(f->from[i], f->to[i]);
        } else if (share >= 0.999f) {
            d3_add_swap(f->from[i], f->to[i]);
        } else if (share > 0.001f && d3_numfades < D3_MAX_FADES) {
            d3_fades_now[d3_numfades].from = f->from[i];
            d3_fades_now[d3_numfades].to = f->to[i];
            d3_fades_now[d3_numfades].amount = share;
            d3_numfades++;
        }
    }
}

static void d3_fade_swaps(const d3e_entity_t *ent, const d3_skin_t *skin, float time)
{
    if (!d3_crossfade->integer)
        return;
    if (skin)
        d3_fade_list(&skin->fades, ent, time);
    if (ent->model && ent->model[0])
        d3_fade_list(&d3_modal_for(ent->model)->fades, ent, time);
}

/*
GLOWS THAT CHANGE (entity_t.d3_glow_levels). Matt, 2026-12-09: "make sure all
the emissive lights blink flicker and pulse like they should". A glow on a
model the game draws - a commando's eyes (eyestable[ time * .3 ]), a
cacodemon's brain, a revenant's eyes, an archvile's hands (archtable[ ( time
+ parm4 ) * .8 ]), a security camera's lamp (camblinktable), candles, the
Sabaoth lightning - held still: the map's glows blink by their light styles
(bsp_d3.c find_style), and a model has none. Each such material on the entity,
its skin's then its model's own, at the scene's time with the entity's parms,
as the world's own glows are: its level over its mean (so its average is the
look it had), at most 2, in the entity's colour if the stage is "colored".
That goes in a colour slot of its own (d3sl_tint_rgb), and the renderer lights
the meshes drawn with that material by it, and their light polys (vkpt main.c
d3_glow_slot). A level of about 1 takes no slot. A sound-driven one reads a
steady 0.75, as the world's do unheard. d3_glow_anim 0 (live): held still, as
before.

IN PHOTO MODE, A LONG EXPOSURE (d3_glow_photo, live, 1). Matt, 2026-12-20,
mars_city1's bio scan booth in photo mode: "there should be an alpha texture
of the light beam. It use to be here but I am not seeing it now". The beam
(scan_lazmodel_1/2, bioscanbeam.lwo, textures/sfx/bioscanbeam) is one blend
add stage, "rgb neontable2[ time * 1.5 ]", and neontable2 is a snap table of
1s and 0s (lights.mtr): the beam strobes, on and off each 0.67 s, in Doom 3
and here since the 12-09 build. Photo mode holds one moment of the game's
clock, and 7 of the table's 13 steps are 0: a black slot, and a dark
see-through glow is no surface at all (primary_rays.rgen's mat pick passes
it too). Before 12-09 every such glow was held at its look, so the beam was
always there. A photograph is many frames of one still scene, as a long
exposure is: while photo mode holds the scene, a glow on a clock is drawn at
its mean, its look before 12-09 (no slot), and its light polys light at it.
Playing, it strobes as Doom 3's does. 0: photo mode keeps the moment it
stopped on. */
static cvar_t *d3_glow_anim, *d3_glow_photo;

// photo mode holding the scene: vkpt main.c is_accumulation_rendering_active
static bool d3_photo_still(void)
{
    static cvar_t *accumulation;
    if (!accumulation)
        accumulation = Cvar_FindVar("pt_accumulation_rendering");
    return cl_paused->integer == 2 && sv_paused->integer && accumulation && accumulation->integer > 0;
}

// the glow's level over 16 seconds for (parms), 0 for one that holds still for them
static float d3_glow_mean(int mat, const d3material_t *m, const float *parms)
{
    float p[12];
    memcpy(p, parms, sizeof(p));
    p[4] = 0;       // a time offset: the same 16 seconds, later
    uint32_t h = (uint32_t)mat * 2654435761u;
    for (int k = 0; k < 12; k++) {
        uint32_t b;
        memcpy(&b, &p[k], sizeof(b));
        h = (h ^ b) * 16777619u;
    }
    d3_glow_mean_t *c = &d3_glow_means[(h ^ (h >> 16)) & (D3_GLOW_MEANS - 1)];
    if (c->mat == mat && !memcmp(c->parms, p, sizeof(p)))
        return c->mean;
    float mean, peak, low;
    D3Material_LevelStats(m, p, &mean, &peak, &low);
    c->mat = mat;
    memcpy(c->parms, p, sizeof(p));
    c->mean = peak - low <= 0.02f * peak ? 0.0f : max(mean, 0.01f);
    return c->mean;
}

// `still`: photo mode, the ones on the map's power only (THE POWER)
static void d3_glow_list(const d3_glows_t *g, const d3e_entity_t *ent, float time, bool still)
{
    for (int i = 0; i < g->num && d3_numglow < D3_MAX_GLOW_NOW; i++) {
        const d3material_t *m = D3Material_Find(g->names[i]);
        if (!m || !m->anim)
            continue;
        float level;
        if (m->reads_global) {
            level = CL_D3_PowerShown(D3Material_GlobalLevel(m, time, ent->shader_parms));
        } else {
            if (still)
                continue;
            const float mean = d3_glow_mean(g->mat[i], m, ent->shader_parms);
            if (mean <= 0)
                continue;
            level = D3Material_LevelSound(m, time, ent->shader_parms, 0.75f) / mean;
        }
        clamp(level, 0.0f, 2.0f);
        vec3_t rgb;
        if (m->glow_colored)
            VectorScale(ent->shader_parms, level, rgb);
        else
            VectorSet(rgb, level, level, level);
        if (fabsf(rgb[0] - 1) < 0.004f && fabsf(rgb[1] - 1) < 0.004f && fabsf(rgb[2] - 1) < 0.004f)
            continue;
        const int slot = d3sl_tint_rgb(rgb, false);
        if (!slot)
            continue;
        d3_glow_now[d3_numglow][0] = g->mat[i];
        d3_glow_now[d3_numglow][1] = slot;
        d3_numglow++;
    }
}

static void d3_glow_levels(const d3e_entity_t *ent, const d3_skin_t *skin, float time)
{
    if (!d3_glow_anim->integer)
        return;
    const bool still = d3_glow_photo->integer && d3_photo_still();    // IN PHOTO MODE, A LONG EXPOSURE
    if (skin)
        d3_glow_list(&skin->glows, ent, time, still);
    if (ent->model && ent->model[0])
        d3_glow_list(&d3_modal_for(ent->model)->glows, ent, time, still);
}

/* DOOM 3'S BEAM (d3_flashlight_beam 1, live). Q2RTX's flashlight is a narrow
   hot spot (half as bright 8.5 degrees out) with a faint spill out to 45 and
   more - 90 degrees in all - where Doom 3's is its light's picture
   (lights/flashlight5) projected through its frustum: an even core out to
   about 14 degrees with a sharp edge, a dim ring to 25, and nothing past the
   frustum's edge at atan(640 / 1280) = 26.6 (Matt, 2026-11-29: "Flashlight
   looked even more broken"). Its picture is read here, its brightness averaged
   round circles about its middle into 256 steps of angle out to that edge, and
   given to the spot light as its profile, as Q2RTX's own flashlight_profile is
   (spotlight_falloff in the shaders: the profile's x is the angle over the
   width). Doom 3 used a light's picture as it is (no sRGB), as this does. */
static bool d3_tga_grey(const byte *data, int len, int *w, int *h, float **grey)
{
    if (len < 18)
        return false;
    const int idlen = data[0], cmap = data[1], type = data[2];
    const int width = data[12] | (data[13] << 8), height = data[14] | (data[15] << 8);
    const int bpp = data[16] / 8;
    if (cmap || (type != 2 && type != 10 && type != 3 && type != 11) || width <= 0 || height <= 0 ||
        width > 4096 || height > 4096 || (bpp != 1 && bpp != 3 && bpp != 4))
        return false;
    const byte *p = data + 18 + idlen, *end = data + len;
    const int count = width * height;
    float *out = Z_Malloc(sizeof(float) * count);
    int n = 0;
    while (n < count) {
        int run = 1;
        bool repeat = false;
        if (type >= 9) {
            if (p >= end)
                break;
            run = (*p & 0x7f) + 1;
            repeat = *p++ & 0x80;
        }
        for (int i = 0; i < run && n < count; i++) {
            if (p + bpp > end)
                goto done;
            // BGR(A): brightness as the mean of the three
            out[n++] = bpp == 1 ? p[0] / 255.0f : (p[0] + p[1] + p[2]) / (3.0f * 255.0f);
            if (!repeat || i == run - 1)
                p += bpp;
        }
    }
done:
    if (n < count) {
        Z_Free(out);
        return false;
    }
    *w = width;
    *h = height;
    *grey = out;
    return true;
}

static float d3_grey_at(const float *grey, int w, int h, float x, float y)
{
    x = x * w - 0.5f;
    y = y * h - 0.5f;
    clamp(x, 0.0f, w - 1.001f);
    clamp(y, 0.0f, h - 1.001f);
    const int x0 = (int)x, y0 = (int)y;
    const float fx = x - x0, fy = y - y0;
    const float *r0 = grey + y0 * w + x0, *r1 = r0 + w;
    return (r0[0] * (1 - fx) + r0[1] * fx) * (1 - fy) + (r1[0] * (1 - fx) + r1[1] * fx) * fy;
}

#define D3_BEAM_STEPS   256

// the profile of the light whose material is (shader) over half-width (half),
// radians; 0 when it has none (Q2RTX's own is used)
static qhandle_t d3_beam_profile(const char *shader, float half)
{
    if (!shader || !*shader)
        shader = "lights/flashlight5";
    for (int i = 0; i < (int)q_countof(d3.beams); i++)
        if (d3.beams[i].pic && fabsf(d3.beams[i].half - half) < 1e-4f && !Q_stricmp(d3.beams[i].name, shader))
            return d3.beams[i].pic > 0 ? d3.beams[i].pic : 0;
    const int slot = d3.beam_next++ % (int)q_countof(d3.beams);
    Q_strlcpy(d3.beams[slot].name, shader, sizeof(d3.beams[slot].name));
    d3.beams[slot].half = half;
    d3.beams[slot].pic = -1;

    // the material's own picture (lights/flashlight5 has no material of its
    // own: its name is its picture's)
    char path[MAX_OSPATH], image[MAX_QPATH];
    Q_strlcpy(image, shader, sizeof(image));
    COM_StripExtension(image, image, sizeof(image));
    byte *data = NULL;
    int len = -1;
    path[0] = 0;
    if (Q_concat(path, sizeof(path), d3.game, "/", image, ".tga") < sizeof(path))
        len = FS_LoadFile(path, (void **)&data);
    int w = 0, h = 0;
    float *grey = NULL;
    const bool ok = len > 0 && data && d3_tga_grey(data, len, &w, &h, &grey);
    if (data)
        FS_FreeFile(data);
    if (!ok) {
        Com_WPrintf("Doom 3 flashlight: no picture %s for %s - Q2RTX's beam\n", path, shader);
        return 0;
    }

    float profile[D3_BEAM_STEPS], peak = 0;
    const float tan_half = tanf(half);
    for (int b = 0; b < D3_BEAM_STEPS; b++) {
        // the angle out, and how far out across the picture that falls
        const float angle = half * b / (D3_BEAM_STEPS - 1);
        const float r = tanf(angle) / tan_half;
        float sum = 0;
        const int around = 64;
        for (int a = 0; a < around; a++) {
            const float t = 2 * M_PI * a / around;
            sum += d3_grey_at(grey, w, h, 0.5f + 0.5f * r * cosf(t), 0.5f + 0.5f * r * sinf(t));
        }
        profile[b] = sum / around;
        peak = max(peak, profile[b]);
    }
    Z_Free(grey);
    if (peak <= 0) {
        Com_WPrintf("Doom 3 flashlight: %s is black - Q2RTX's beam\n", path);
        return 0;
    }
    // the brightest as 1 (cl_flashlight_intensity keeps its meaning at the
    // core), and nothing at the frustum's edge
    byte *pixels = Z_Malloc(D3_BEAM_STEPS * 4);
    for (int b = 0; b < D3_BEAM_STEPS; b++) {
        int v = b >= D3_BEAM_STEPS - 2 ? 0 : Q_rint(profile[b] / peak * 255);
        clamp(v, 0, 255);
        pixels[b * 4 + 0] = pixels[b * 4 + 1] = pixels[b * 4 + 2] = v;
        pixels[b * 4 + 3] = 255;
    }
    // a name of its own each time: the image goes with the registration (the
    // next map's, or a renderer restart's - CL_D3_MapLoaded forgets it after)
    const qhandle_t pic = R_RegisterRawImage(va("**d3beam**[%d]", ++d3.beam_serial), D3_BEAM_STEPS, 1, pixels,
                                             IT_PIC, IF_BILERP | IF_NO_MIPMAPS);
    if (!pic) {
        Z_Free(pixels);
        return 0;
    }
    d3.beams[slot].pic = pic;
    Com_DPrintf("Doom 3 flashlight: %s, %.1f degrees out\n", path, RAD2DEG(half));
    return pic;
}

/* A LIGHT EDITOR LIGHT'S BEAM (lightedit.c "beam 1", Matt 2026-12-11, the
   commoutside lift's lamp: "a light on the front of this platform/lift that
   faces forward and behaves like a flashlight"). Doom 3's flashlight picture
   (lights/flashlight5 - the lift's own light_4014 projects it too) over
   (half) degrees from the axis, as the player's beam is drawn; 0 outside a
   Doom 3 map or with no picture: Q2RTX's flashlight_profile (view.c
   V_AddBeamLight). */
qhandle_t CL_D3_BeamProfile(float half)
{
    if (!CL_D3_Active() || half <= 0)
        return 0;
    return d3_beam_profile("lights/flashlight5", DEG2RAD(half));
}

static void d3_entity_remap(const d3e_entity_t *ent, int frame, float time, entity_t *e, bool burning)
{
    const int start = d3_numremap, fades_start = d3_numfades, glows_start = d3_numglow;
    const d3_skin_t *skin = NULL;

    if (ent->shader && ent->shader[0]) {
        char name[MAX_QPATH * 2];
        d3_model_name(name, sizeof(name), ent->shader);
        const int to = d3_material(name);
        if (to)
            d3_add_swap(-1, to);
    } else if (ent->skin && ent->skin[0]) {
        skin = d3_skin_for(ent->skin);
        for (int i = 0; i < skin->numswaps; i++)
            d3_add_swap(skin->swaps[i][0], skin->swaps[i][1]);
    }

    // then its mode's, a group of their own after the skin's
    const int before_modes = d3_numremap;
    if (d3_numremap > start)
        d3_add_swap(0, 0);
    const int after_split = d3_numremap;
    d3_mode_swaps(ent);
    d3_timed_swaps(ent, time);
    if (burning)
        d3_alive_swaps(ent);     // PARTS DRAWN ONLY WHILE ALIVE
    d3_fade_swaps(ent, skin, time);     // after the skin's group: its swapped-in looks too
    if (d3_numremap == after_split)
        d3_numremap = before_modes;     // no mode swaps: take the split back

    bool split = d3_numremap > start;
    for (int i = 0; i < d3.numentguis; i++) {
        if (d3.entguis[i].entity_index != ent->index || !d3.entguis[i].to ||
            frame - d3.entguis[i].frame > D3_ENT_GUI_KEEP)
            continue;
        if (split) {
            d3_add_swap(0, 0);
            split = false;
        }
        d3_add_swap(d3.entguis[i].from, d3.entguis[i].to);
    }

    if (d3_numremap > start) {
        e->material_remap = d3_remap[start];
        e->num_material_remap = d3_numremap - start;
    }
    if (d3_numfades > fades_start) {
        e->material_fades = d3_fades_now + fades_start;
        e->num_material_fades = d3_numfades - fades_start;
    }

    // its glows on a clock (GLOWS THAT CHANGE): not the one material over all
    // of it ("shader"), which is no model's own
    d3_glow_levels(ent, skin, time);
    if (d3_numglow > glows_start) {
        e->d3_glow_levels = d3_glow_now[glows_start];
        e->num_d3_glow_levels = d3_numglow - glows_start;
    }
}

/*
===============================================================================

PICTURES OF VIEWS (d3e_shot_t, API version 9)

Doom 3 draws a view into a file for an objective's picture on the HUD and in
the PDA (idObjective "camShot") and for a savegame's preview, and read it
back from GL, which its engine here does not have: the HUD showed a white box
of pink lines (Matt, 2026-11-28: "this objective graphic looks wrong"). The
engine hands the view over instead (d3e_rendersystem.cpp), and it is drawn
here. A view somewhere other than the game's own - an objective's camera - is
drawn as frames of its own under a black screen (SCR_DrawActive), with no gun
and the player's body seen, for d3_shot_settle seconds: the denoiser and the
exposure need a moment after a cut. The 3D of the last one is taken before
the 2D goes over it (R_GrabView), its middle cut to the view's own shape and
shrunk to the picture's size, as Doom 3 squeezed it. The game's own view (a
savegame's) needs no cut: its next frame is taken. A renderer that cannot
grab (only vkpt can) leaves the picture black.

===============================================================================
*/

/* the picture being drawn, else the next one waiting; NULL none.
   NONE WHILE THE LOADING SCREEN IS UP (Matt, 2026-12-14, mars_city1 started on
   D3D12: "the game is just not starting", a black screen for good; its log: a
   picture of objective2's camera taken twice a second, the scene at frame 7
   throughout). The map asks for objective2's picture in its first frames,
   while the loading screen is up and the game held at its first view for the
   warm-up (LOADING WARM-UP: d3_frame holds it until CL_D3_DrawLoading has
   counted d3_load_warm frames). A picture covers the screen with black
   (SCR_DrawActive) and returns before CL_D3_DrawLoading - so the warm-up never
   counted a frame, the game was never let go, and its held scene listed the
   picture again however often it was taken. D3D12 drew no pictures before
   that day (no R_GrabView), so it never covered; Vulkan could. The picture
   now waits for the loading screen to go, the game's own first view warmed
   under it as it should be. */
static const d3e_shot_t *d3_shot_current(const d3e_scene_t *scene)
{
    if (d3.loading || !scene->has_view || !scene->num_shots)
        return NULL;
    for (int i = 0; i < scene->num_shots; i++)
        if (scene->shots[i].id == d3.shot.id)
            return &scene->shots[i];
    return &scene->shots[0];
}

// a view other than the one the game shows
static bool d3_shot_elsewhere(const d3e_scene_t *scene, const d3e_shot_t *shot)
{
    return Distance(shot->view.origin, scene->view.origin) > 1.0f ||
           DotProduct(shot->view.axis[0], scene->view.axis[0]) < 0.9995f;
}

bool CL_D3_ShotCovers(void)
{
    if (!CL_D3_Active() || !d3_shots->integer || !R_GrabView || !IMG_ReadGrabbedView)
        return false;
    const d3e_scene_t *scene = d3_scene();
    const d3e_shot_t *shot = d3_shot_current(scene);
    return shot && d3_shot_elsewhere(scene, shot);
}

/* This frame's part (CL_D3_RenderView, the game's view set): the picture's
   view in its place when it is elsewhere, and the grab asked for once it has
   settled. Returns the picture being drawn somewhere else, or NULL. */
static const d3e_shot_t *d3_shot_view(const d3e_scene_t *scene)
{
    const d3e_shot_t *shot = d3_shot_current(scene);
    if (!shot) {
        d3.shot.id = 0;
        return NULL;
    }
    if (!d3_shots->integer || !R_GrabView || !IMG_ReadGrabbedView) {
        d3.api->shot_done(shot->id, NULL, 0, 0);     // left black (scene->shots changes)
        d3.shot.id = 0;
        return NULL;
    }
    if (shot->id != d3.shot.id) {
        memset(&d3.shot, 0, sizeof(d3.shot));
        d3.shot.id = shot->id;
        d3.shot.start = cls.realtime;
    }
    d3.shot.elsewhere = d3_shot_elsewhere(scene, shot);
    d3.shot.frames++;

    if (d3.shot.elsewhere) {
        VectorCopy(shot->view.origin, cl.refdef.vieworg);
        d3_axis_to_angles(shot->view.axis, cl.refdef.viewangles);
        AngleVectors(cl.refdef.viewangles, cl.v_forward, cl.v_right, cl.v_up);
        // the view's whole frustum on the screen: its fov on the screen's
        // narrower side, the other widened to the screen's shape
        const float tx = tanf(DEG2RAD(shot->view.fov_x) * 0.5f);
        const float ty = tanf(DEG2RAD(shot->view.fov_y) * 0.5f);
        if (tx > 0 && ty > 0) {
            if ((float)cl.refdef.width / cl.refdef.height >= tx / ty) {
                cl.refdef.fov_y = shot->view.fov_y;
                cl.refdef.fov_x = V_CalcFov(cl.refdef.fov_y, cl.refdef.height, cl.refdef.width);
            } else {
                cl.refdef.fov_x = shot->view.fov_x;
                cl.refdef.fov_y = V_CalcFov(cl.refdef.fov_x, cl.refdef.width, cl.refdef.height);
            }
        }
    }

    const bool settled = !d3.shot.elsewhere ||
        (d3.shot.frames >= 8 && cls.realtime - d3.shot.start >= Cvar_ClampValue(d3_shot_settle, 0, 10) * 1000);
    if (settled) {
        R_GrabView();
        d3.shot.grabbing = true;
    }
    return d3.shot.elsewhere ? shot : NULL;
}

// after the frame: the picture, from the 3D just grabbed
void CL_D3_ShotFrame(void)
{
    static float to_linear[256];
    static bool table_ready;

    if (!d3.shot.grabbing)
        return;
    d3.shot.grabbing = false;
    if (!CL_D3_Active() || !IMG_ReadGrabbedView)
        return;

    int w, h, stride;
    byte *pixels = IMG_ReadGrabbedView(&w, &h, &stride);
    if (!pixels)
        return;             // no 3D reached the screen this frame: asked again next one
    const d3e_scene_t *scene = d3_scene();
    const d3e_shot_t *shot = NULL;
    for (int i = 0; i < scene->num_shots; i++)
        if (scene->shots[i].id == d3.shot.id)
            shot = &scene->shots[i];
    if (!shot || shot->width <= 0 || shot->height <= 0) {
        FS_FreeTempMem(pixels);
        return;
    }

    if (!table_ready) {
        for (int i = 0; i < 256; i++) {
            float c = i / 255.0f;
            to_linear[i] = c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
        }
        table_ready = true;
    }

    // the part of the screen the view covers: all of it on one side, its shape
    // (Doom 3's fov) on the other - cl.refdef's fov is what was drawn
    float fx = 1, fy = 1;
    const float tx = tanf(DEG2RAD(shot->view.fov_x) * 0.5f), ty = tanf(DEG2RAD(shot->view.fov_y) * 0.5f);
    const float rx = tanf(DEG2RAD(cl.refdef.fov_x) * 0.5f), ry = tanf(DEG2RAD(cl.refdef.fov_y) * 0.5f);
    if (tx > 0 && ty > 0 && rx > 0 && ry > 0) {
        fx = min(1.0f, tx / rx);
        fy = min(1.0f, ty / ry);
    }
    const int crop_w = max(1, (int)(w * fx + 0.5f)), crop_h = max(1, (int)(h * fy + 0.5f));
    const int x0 = (w - crop_w) / 2, y0 = (h - crop_h) / 2;

    // shrunk to the picture, each pixel the mean of those it covers in linear
    // light; top row first (the screen's rows came bottom row first)
    const int ow = shot->width, oh = shot->height;
    byte *out = Z_Malloc(ow * oh * 4);
    for (int y = 0; y < oh; y++) {
        const int src_y = oh - 1 - y;   // bottom-up rows
        const int sy0 = y0 + src_y * crop_h / oh;
        const int sy1 = max(y0 + (src_y + 1) * crop_h / oh, sy0 + 1);
        for (int x = 0; x < ow; x++) {
            const int sx0 = x0 + x * crop_w / ow;
            const int sx1 = max(x0 + (x + 1) * crop_w / ow, sx0 + 1);
            float sum[3] = { 0, 0, 0 };
            int n = 0;
            for (int sy = sy0; sy < sy1 && sy < h; sy++) {
                const byte *row = pixels + sy * stride + sx0 * 3;
                for (int sx = sx0; sx < sx1 && sx < w; sx++, row += 3, n++)
                    for (int c = 0; c < 3; c++)
                        sum[c] += to_linear[row[c]];
            }
            byte *o = out + (y * ow + x) * 4;
            for (int c = 0; c < 3; c++) {
                float v = n ? sum[c] / n : 0;
                v = v <= 0.0031308f ? v * 12.92f : 1.055f * powf(v, 1.0f / 2.4f) - 0.055f;
                o[c] = (byte)max(0, min(255, (int)(v * 255.0f + 0.5f)));
            }
            o[3] = 255;
        }
    }
    FS_FreeTempMem(pixels);

    if (d3_show->integer)
        Com_Printf("Doom 3 picture %s: %d frames, %d ms, %s\n", shot->path, d3.shot.frames,
                   (int)(cls.realtime - d3.shot.start), d3.shot.elsewhere ? "its camera" : "the game's view");
    d3.api->shot_done(shot->id, out, ow, oh);
    Z_Free(out);
    d3.shot.id = 0;
}

/*
===============================================================================

EFFECTS - the scene's particles and decals (d3e_quad_t, API 11) as flat
pictures in the renderer's sprite pass (refdef_t.quads; vkpt transparency.c).
Matt, 2026-11-28: "Also we are missing bullet impacts and bullet hole
decales". A bullet's hole (textures/decals/bulleth02: GL_ZERO,
GL_ONE_MINUS_SRC_COLOR) darkens the wall under it, its smoke puff
(barrelpoof) blends by its alpha, its spark flash (boomboom3) adds light.
The engine says which; it fades a decal by its colour (decalInfo: a bullet
hole stays 10 s and fades for 1, as stock).

d3_fx 0: none drawn.

Doom 3's smoke and dust as NVIDIA Flow gas (SMOKE AS GAS, d3_fx_flow; 11-28)
went on 2026-12-07 - Matt: "For flow effects in doom3 we should have
explosions, fire jets and steam. We have another one for dust or something we
can just get rid of that. That never looked right." Flow has Doom 3's rockets'
blasts (D3 ROCKETS AS FLOW), its fire jets (FIRE JETS), its steam vents (VENT
STEAM) and the lost souls' fire (LOST SOULS' FIRE); a BFG to come.

===============================================================================
*/

#define D3_MAX_QUADS        6144    // the engine's D3E_MAX_QUADS
#define D3_MAX_WEAPON_QUADS 256     // on the view weapon: flashes, the plasma gun's canister flames
#define D3_FX_IMAGES        512     // the pictures a map's effects use
#define D3_FX_IMAGE_HASH    256

static cvar_t   *d3_fx;
static cvar_t   *d3_fx_blend_bright;    // a blended particle's colour times this (d3_fx_take)
static cvar_t   *d3_fx_blend_color;     // 1: a blended particle is a colour over the view (R_QUAD_COLOR), 0 the old glow
/* THE HOLOGRAMS (Matt, 2026-12-21, delta1's control room: "It probably shouldn't
   be emissive and just be a full bright transparency"). The models of
   models/mapobjects/delta1/hologram/ are left out, and the engine's triangles
   of them (d3e_scene.cpp THE HOLOGRAMS, D3E_QUADF_SURFACE) drawn as effects:
   added over what is behind them as Doom 3 added them, lighting nothing.
   'mat' tunes one by its picture. d3_holograms 0 (live): the models with their
   glow materials, as before. */
#define D3_HOLOGRAM_PATH    "models/mapobjects/delta1/hologram/"
#define D3_MAX_HOLO         4096    // of their triangles seen from the front only
static cvar_t   *d3_holograms;
static cvar_t   *d3_fx_deform;          // 1: a world gun's added flash is an effect with a material (A GUN'S FLASH IS AN EFFECT TOO)
static cvar_t   *d3_fx_flow_rocket;         // 1: a rocket's blast a Flow fireball (D3 ROCKETS AS FLOW), 0 its particles
static cvar_t   *d3_fx_spark_emit;          // 1: sparks light what is round them (EMISSIVE SPARKS), 0 not
static cvar_t   *d3_fx_flow_rocket_radius;  // the fireball's ball of gas at the start, units
static cvar_t   *d3_fx_flow_rocket_push;    // how fast it throws its gas out, units/s at its edge
static cvar_t   *d3_fx_flow_rocket_burst;   // seconds it pours gas out
static cvar_t   *d3_fx_flow_bfg;            // 1: the BFG's blast Quake II's Flow BFG blast (THE BFG'S BLAST AS FLOW), 0 its particles
static cvar_t   *d3_fx_flow_bfg_scale;      // its size against Quake II's (R_FLOW_BLAST scale)
static cvar_t   *d3_fx_depth_hack;         // a particle drawn its decl's depthHack nearer the view, times this (A PARTICLE'S DEPTH HACK); 0 where the game had it
static cvar_t   *d3_wounds;                 // 1: the wounds on the bodies (WOUNDS); 0 none

static struct {
    r_quad_t    list[D3_MAX_QUADS];
    // the holograms' one-sided triangles: hidden from behind, every frame (the
    // camera may have moved off the scene's: photo mode)
    int             num_holo;
    int             holo_index[D3_MAX_HOLO];    // into list
    qhandle_t       holo_image[D3_MAX_HOLO];
    int         num;
    int         frame;              // the scene they came from (d3e_scene_t.frame), 0 none
    int         skipped;            // without a picture, since the last d3_show line
    // the view weapon's (D3E_QUADF_WEAPON): where the game put them, moved to
    // the drawn view every frame as the gun is (d3_reframe)
    int             weapon_index[D3_MAX_WEAPON_QUADS];     // into list
    float           weapon_corner[D3_MAX_WEAPON_QUADS][4][3];
    qhandle_t       weapon_image[D3_MAX_WEAPON_QUADS];
    int             num_weapon;
    int             deformed;       // D3E_QUAD_DEFORM quads of the last scene, for d3_show
    struct {
        char        path[MAX_QPATH];
        qhandle_t   handle;         // 0: not there (asked once)
        int         next;           // the hash chain, index + 1
    }           images[D3_FX_IMAGES];
    int         numimages;
    int         hash[D3_FX_IMAGE_HASH];     // index + 1, 0 none
} d3fx;

// the pictures go with the registration (d3_clear_models: a new map, or the
// renderer restarted)
/*
D3 ROCKETS AS FLOW. Matt, 2026-11-28: "Are we able to use a flow explosion for
the rocket explosion. Are we able to make the flow explosion for doom3 rockets
faster and more violent than the q2/q3 flow explosions?"

A rocket that goes off becomes its explosion: the projectile's own render
entity takes the particle model rocketExplosion.prt (idProjectile::Explode:
2 units off what it hit, its time offset set to now) - the player's rockets,
and the revenant's, Cyberdemon's and Guardian's. The first scene that has an
entity there with a time offset not seen before hands Flow a fireball there
(R_FLOW_BURST of fire, d3_fx_flow_rocket_*: its own radius, push and time),
and while it burns the system's own fireball (boomboom) and smoke (barrelpoof)
are left out - its shock ring (vpring3) stays. One Flow will not take is
drawn as Doom 3 made it.
*/
#define D3_FX_ROCKETS       32

static struct {
    int     index;          // its render entity's slot, -1 free
    float   time_offset;    // its shader_parms[4] (SHADERPARM_TIMEOFFSET)
    vec3_t  origin;
    int     time;           // the scene's game time it went off, ms
    bool    flow;           // Flow took it
} d3rockets[D3_FX_ROCKETS];
static int d3rocket_next;
// the map and the game time of the last scene looked at (d3_fx_rockets)
static char d3rocket_map[MAX_QPATH];
static int d3rocket_scene_time;

static void d3_fx_rockets_clear(void)
{
    for (int i = 0; i < D3_FX_ROCKETS; i++)
        d3rockets[i].index = -1;
    d3rocket_next = 0;
}

// the view weapon is the plasma gun (models/md5/weapons/plasmagun_view/...)
static bool d3_plasma_gun(const d3e_scene_t *scene)
{
    for (int i = 0; i < scene->num_entities; i++) {
        const d3e_entity_t *ent = &scene->entities[i];
        if ((ent->flags & D3E_ENT_WEAPON) && ent->model && Q_stristr(ent->model, "plasmagun"))
            return true;
    }
    return false;
}

/* a model or a system name, path and extension aside, is one of Doom 3's
   blasts Flow burns: a rocket's, a grenade's, a barrel's or an air tank's
   (the defs' model_detonate). Matt, 2026-11-29: "Lets gid rid of all flow
   effects in this besides the explosions from rocket launchers, grenades or
   barrels." */
static bool d3_fx_rocket_name(const char *name)
{
    static const char *const blasts[] = {
        "rocketexplosion", "grenadeexplosion", "barrelexplosion", "airtankexplosion"
    };
    if (!name)
        return false;
    const char *base = strrchr(name, '/');
    base = base ? base + 1 : name;
    for (int i = 0; i < q_countof(blasts); i++) {
        const size_t n = strlen(blasts[i]);
        if (!Q_strncasecmp(base, blasts[i], n) && (base[n] == 0 || base[n] == '.'))
            return true;
    }
    return false;
}

/*
THE BFG'S BLAST AS FLOW (d3_fx_flow_bfg, live). Matt, 2026-12-14, of the BFG
ball where it lands: "can we use the flow bfg explosion that we have in
quake2? And just make it an option in doom3 effects if users want to turn on
flow for bfg. This should only be the actual explosion I think."

The ball that goes off becomes its blast as a rocket does (projectile_bfg's
model_detonate, bfgExplosion.prt; idProjectile::Explode), found the same way
(d3_fx_rockets) and handed to Flow as Quake II's BFG blast: R_FLOW_BLAST of
plasma (vkpt flow.c flow_emit_blast: a flower of puffs, then lumps and jets,
torn into ragged green smoke, and its light), d3_fx_flow_bfg_scale times
Quake II's size. While Flow burns it Doom 3's own green fireball (boomboom,
boomboom2, boomboom3) is left out (d3_fx_rocket_replaced); its shock rings
(bfgballblast) stay, as a rocket's vpring3 does. Only the blast: the ball in
flight, its charge and its zaps are Doom 3's.

Quake II's blast keeps each piece short of the walls by the client's trace
(tent.c CL_FlowReach), and points its jets where there is room. A Doom 3 map
has no Quake II collision (bsp_d3.c: no brushes), so here the engine's own
(d3e_export_t reach, API 31): D3_BFG_DIRS ways round the blast, asked at once
under one hold of the engine, and each piece takes the way nearest its own.
*/
#define D3_BFG_DIRS     256         // the ways traced round a blast, ~13 degrees apart
#define D3_BFG_REACH    512.0f      // how far, times d3_fx_flow_bfg_scale (Quake II's jets go 211)

static struct {
    vec3_t  dirs[D3_BFG_DIRS];      // unit, evenly round the sphere (made once)
    float   reach[D3_BFG_DIRS];
    float   distance;               // how far they were traced; 0: not, the gas goes anywhere
    bool    made;
} d3bfg;

static bool d3_fx_bfg_name(const char *name)
{
    if (!name)
        return false;
    const char *base = strrchr(name, '/');
    base = base ? base + 1 : name;
    static const char bfg[] = "bfgexplosion";
    const size_t n = sizeof(bfg) - 1;
    return !Q_strncasecmp(base, bfg, n) && (base[n] == 0 || base[n] == '.');
}

// R_FLOW_BLAST's reach (called inside R_FlowEmit, from the blast's origin):
// what the traced way nearest `dir` met, or `distance` if nothing that far
static float d3_bfg_reach(const vec3_t start, const vec3_t dir, float distance)
{
    (void)start;
    if (d3bfg.distance <= 0.0f)
        return distance;
    int best = 0;
    float top = -2.0f;
    for (int i = 0; i < D3_BFG_DIRS; i++) {
        const float d = DotProduct(dir, d3bfg.dirs[i]);
        if (d > top) {
            top = d;
            best = i;
        }
    }
    const float r = d3bfg.reach[best];
    return r >= d3bfg.distance ? distance : min(r, distance);
}

// the BFG's blast at `origin` to Flow: true if Flow took it
static bool d3_fx_bfg_blast(const vec3_t origin)
{
    if (!d3bfg.made) {
        // a golden-angle spiral: even round the sphere
        for (int i = 0; i < D3_BFG_DIRS; i++) {
            const float z = 1.0f - (2.0f * i + 1.0f) / D3_BFG_DIRS;
            const float r = sqrtf(max(1.0f - z * z, 0.0f));
            const float a = i * 2.39996323f;
            VectorSet(d3bfg.dirs[i], r * cosf(a), r * sinf(a), z);
        }
        d3bfg.made = true;
    }

    const float scale = Cvar_ClampValue(d3_fx_flow_bfg_scale, 0.1f, 4.0f);
    const float distance = D3_BFG_REACH * scale;
    d3bfg.distance = 0.0f;
    if (d3.api && d3.api->reach &&
        d3.api->reach(origin, (const float (*)[3])d3bfg.dirs, D3_BFG_DIRS, distance, d3bfg.reach))
        d3bfg.distance = distance;

    r_flow_emit_t emit = {
        .kind = R_FLOW_BLAST,
        .style = R_FLOW_PLASMA,
        .scale = scale,
        .reach = d3_bfg_reach,
    };
    VectorCopy(origin, emit.origin);
    VectorCopy(origin, emit.end);
    const bool drawn = (R_FlowEmit(&emit) & R_FLOW_DRAWN) != 0;
    d3bfg.distance = 0.0f;
    return drawn;
}

// the rockets that went off since the last scene, to Flow
static void d3_fx_rockets(const d3e_scene_t *scene)
{
    /* A new map, or the game's time jumping back (or far on): none kept.
       Matt, 2026-12-06, enpro: the intro's explosions were Flow fire the first
       time, but not after he died and the level restarted. Doom 3 restarted
       the map itself (no autosave), so Quake II never changed maps and nothing
       cleared this list. idGameLocal::LoadMap sets the game time to 0, and
       AddEntityDef reuses the first free slot, so each func_explosion
       (grenadeExplosion.prt) of the replayed intro came back in the same
       render entity slot with the same time offset. It matched the first
       run's entry as already seen, so Flow got nothing. That old entry still
       had `flow` set, so d3_fx_rocket_replaced also hid the explosion's own
       fireball and smoke. A loaded save played the same way again does the
       same. */
    if (Q_stricmp(d3rocket_map, d3.map) || scene->view.time < d3rocket_scene_time ||
        scene->view.time - d3rocket_scene_time > 5000) {
        d3_fx_rockets_clear();
        Q_strlcpy(d3rocket_map, d3.map, sizeof(d3rocket_map));
    }
    d3rocket_scene_time = scene->view.time;

    for (int i = 0; i < scene->num_entities; i++) {
        const d3e_entity_t *ent = &scene->entities[i];
        if (ent->kind != D3E_MODEL_PARTICLE)
            continue;
        // the BFG's (THE BFG'S BLAST AS FLOW) or a rocket's
        const bool bfg = d3_fx_bfg_name(ent->model);
        if (!bfg && !d3_fx_rocket_name(ent->model))
            continue;
        int k;
        for (k = 0; k < D3_FX_ROCKETS; k++)
            if (d3rockets[k].index == ent->index && d3rockets[k].time_offset == ent->shader_parms[4])
                break;
        if (k < D3_FX_ROCKETS)
            continue;       // seen

        k = d3rocket_next;
        d3rocket_next = (d3rocket_next + 1) % D3_FX_ROCKETS;
        d3rockets[k].index = ent->index;
        d3rockets[k].time_offset = ent->shader_parms[4];
        VectorCopy(ent->origin, d3rockets[k].origin);
        d3rockets[k].time = scene->view.time;
        d3rockets[k].flow = false;
        // one already burning out when the map is shown (a save loaded in the
        // middle of one) is left to its particles
        const float age = scene->view.time * 0.001f + ent->shader_parms[4];
        if (!d3_fx->integer || !(bfg ? d3_fx_flow_bfg : d3_fx_flow_rocket)->integer || !R_FlowEmit || age > 0.25f)
            continue;
        if (bfg) {
            d3rockets[k].flow = d3_fx_bfg_blast(ent->origin);
            continue;
        }

        r_flow_emit_t emit = {
            .kind = R_FLOW_BURST,
            .style = R_FLOW_FIRE,
            .scale = 1.0f,
            .radius = max(d3_fx_flow_rocket_radius->value, 1.0f),
            .expansion = max(d3_fx_flow_rocket_push->value, 0.0f),
            .life = max(d3_fx_flow_rocket_burst->value, 0.01f),
        };
        VectorCopy(ent->origin, emit.origin);
        VectorCopy(ent->origin, emit.end);
        d3rockets[k].flow = (R_FlowEmit(&emit) & R_FLOW_DRAWN) != 0;
    }
}

// a particle of a rocket blast that Flow burns in its place: its fireball or
// its smoke, near one Flow took in the last few seconds
static bool d3_fx_rocket_replaced(const d3e_quad_t *in, int now)
{
    if (in->kind != D3E_QUAD_PARTICLE || (!d3_fx_rocket_name(in->system) && !d3_fx_bfg_name(in->system)))
        return false;
    // its fireballs (a barrel's are barrelexpsmall; the BFG's boomboom,
    // boomboom2, boomboom3) and smoke; the shock ring (vpring3, the BFG's
    // bfgballblast) and a barrel's flat ground ring (barrelexpbase1) stay
    if (!Q_stristr(in->image, "boomboom") && !Q_stristr(in->image, "barrelpoof") &&
        !Q_stristr(in->image, "barrelexpsmall"))
        return false;
    vec3_t centre = { 0, 0, 0 };
    for (int k = 0; k < 4; k++)
        VectorAdd(centre, in->corner[k], centre);
    VectorScale(centre, 0.25f, centre);
    for (int k = 0; k < D3_FX_ROCKETS; k++) {
        if (d3rockets[k].index < 0 || !d3rockets[k].flow)
            continue;
        const int age = now - d3rockets[k].time;
        if (age >= 0 && age < 5000 && DistanceSquared(centre, d3rockets[k].origin) < 256.0f * 256.0f)
            return true;
    }
    return false;
}

/*
ROCKETS' FIRE IN FLIGHT. Matt, 2026-12-15, of a revenant's rocket in flight:
"Can we have flow rocket fire and trails on the revenent rocket?" Quake II's
rocket burns at its tail by Flow (cl_rocket_flame 1, effects.c CL_FlowRocket:
an R_FLOW_TRAIL of fire, a little fireball at its nozzle that cools into a
column of smoke). Doom 3 draws a rocket's exhaust as particles: the model's
"zoom" surface is `deform particle2 rocketblast` (boomboom2 sparks a few units
long, quads with the system name "rocketblast"), and the def's smoke_fly trail
comes out of the game's smoke system - revrockettrail.prt for the revenant's
(projectile_rev_rocket), rockettrail.prt for the player's (projectile_rocket):
barrelpoof puffs and rocketbacklit embers left in the world for 1 to 1.2 s,
quads with no system name.

Both fly models/weapons/rocketlauncher/rocket.lwo (d3_fx_flow_rocket_trail_models),
so both burn in Flow. A rocket is a static model the scene moves each game
tick; one that moved at least d3_fx_flow_rocket_trail_speed units/s since the
last scene is flying, and gets Quake II's trail every frame - keyed by its
render entity slot, its nozzle d3_fx_flow_rocket_trail_back units behind its
origin the way it came, d3_fx_flow_rocket_trail_size big (cl_rocket_flame_size's
scale) - until it is gone: it went off (its slot holds rocketExplosion.prt
then, D3 ROCKETS AS FLOW) or stopped. A slot that jumped farther than any
rocket flies in one scene is a new rocket, not a flight. While Flow has a
rocket's fire, its own exhaust (d3_fx_flow_rocket_trail_systems' quads within
D3_FLYING_OWN of it) is not drawn, nor are its trail's puffs: the smoke
system's d3_fx_flow_rocket_trail_hide pictures within
d3_fx_flow_rocket_trail_reach of where its nozzle was while Flow had it, for as
long as a puff lives (D3_FLYING_SMOKE_MS) - as a lost soul's smoke trail is
(LOST SOULS' FIRE). Its light (the def's light_color, 160 units) is a Doom 3
light the game moves with it, and stays. Refused - Flow off, out of sight, past
pt_flow_rocket_budget - its particles are Doom 3's from the next scene.

The Cyberdemon's rocket is another model (cyberdemon/cdrocket.lwo, its exhaust
cyberrocketblast, three times the size) and is not in the lists.

d3_fx_flow_rocket_trail 0 (live): Doom 3's exhaust and trail, as before.
*/
#define D3_FLYING_KEY       0x5d600000      // R_FLOW_TRAIL's key: this + the rocket's render entity slot
#define D3_FLYING           32
#define D3_FLYING_OWN       24.0f           // its exhaust's quads within this of it are its own
#define D3_FLYING_JUMP      6000.0f         // units/s: faster is a slot taken by a new rocket
#define D3_FLYING_SMOKE_MS  1500            // its trail's puffs live 1 to 1.2 s
#define D3_FLYING_TRAIL     1024
#define D3_FLYING_STEP      8.0f            // units its nozzle moves between the trail's points

typedef struct {
    int     index;          // its render entity's slot, -1 free
    vec3_t  origin;         // where it was, the last scene it was in
    vec3_t  heading;        // the way it flies, a unit long
    vec3_t  nozzle;         // the last frame's emit
    vec3_t  last_point;     // its newest point of the trail
    bool    has_point;
    int     time;           // that scene's game time, ms
    bool    seen;           // in this scene
    bool    flying;         // fast enough since the scene before
    bool    flow;           // Flow has its fire: the last frame's emit
    bool    sorted;         // told whose it is, the first scene it flew
    bool    revenant;       // ...a revenant's: slower than d3_fx_flow_rocket_trail_rev_speed
} d3_flying_t;

/* A REVENANT'S ROCKET, ITS OWN SIZE (Matt, 2026-12-15: "Is there a way we
   change the radius on just the revenent missle?"). Its model is the player's
   (rocket.lwo), and the scene names no def, but the defs fly them at their own
   speeds: projectile_rev_rocket 300 units/s (idGuidedProjectile, turning but
   never faster), projectile_rocket 900. So a rocket is told by its speed the
   first scene it flies - under d3_fx_flow_rocket_trail_rev_speed it is a
   revenant's, and keeps that - and burns d3_fx_flow_rocket_trail_rev_size big. */

static struct {
    d3_flying_t rocket[D3_FLYING];
    char        map[MAX_QPATH];
    int         time;       // the last scene's game time, ms
    int         hidden;     // this scene's exhaust and trail quads left out, for d3_show
    struct {
        vec3_t  at;
        int     time;       // the scene's game time, ms
        bool    used;
    }           trail[D3_FLYING_TRAIL];
    int         trail_next;
} d3flying;

static cvar_t   *d3_fx_flow_rocket_trail;           // 1: a flying rocket's fire and trail are Flow's; 0 Doom 3's particles
static cvar_t   *d3_fx_flow_rocket_trail_models;    // words of a rocket's model path
static cvar_t   *d3_fx_flow_rocket_trail_size;      // its trail's scale (cl_rocket_flame_size's)
static cvar_t   *d3_fx_flow_rocket_trail_back;      // how far behind its origin the nozzle is, units
static cvar_t   *d3_fx_flow_rocket_trail_speed;     // units/s it must move to be flying
static cvar_t   *d3_fx_flow_rocket_trail_systems;   // its own exhaust's particle systems, hidden while Flow burns
static cvar_t   *d3_fx_flow_rocket_trail_hide;      // its trail's smoke system pictures, hidden while Flow burns; "" kept
static cvar_t   *d3_fx_flow_rocket_trail_reach;     // how far from its nozzle's way those are its
static cvar_t   *d3_fx_flow_rocket_trail_rev_size;  // a revenant's rocket's trail's scale (A REVENANT'S ROCKET)
static cvar_t   *d3_fx_flow_rocket_trail_rev_speed; // units/s: a rocket slower than this is a revenant's

static bool d3_path_has_word(const char *path, const char *words);
static bool d3_fire_listed(const cvar_t *list, const char *system);

// a new map, or the game's time gone back: no rocket flying, no trail
static void d3_flying_clear(void)
{
    memset(&d3flying, 0, sizeof(d3flying));
    for (int i = 0; i < D3_FLYING; i++)
        d3flying.rocket[i].index = -1;
}

// this scene's rockets, once a scene (d3_fx_take)
static void d3_flying_take(const d3e_scene_t *scene)
{
    if (Q_stricmp(d3flying.map, d3.map) || scene->view.time < d3flying.time) {
        d3_flying_clear();
        Q_strlcpy(d3flying.map, d3.map, sizeof(d3flying.map));
    }
    d3flying.time = scene->view.time;
    d3flying.hidden = 0;
    for (int i = 0; i < D3_FLYING; i++)
        d3flying.rocket[i].seen = false;

    if (d3_fx_flow_rocket_trail->integer) {
        for (int i = 0; i < scene->num_entities; i++) {
            const d3e_entity_t *ent = &scene->entities[i];
            if (ent->kind != D3E_MODEL_STATIC || !d3_path_has_word(ent->model, d3_fx_flow_rocket_trail_models->string))
                continue;
            d3_flying_t *r = NULL, *free_slot = NULL;
            for (int k = 0; k < D3_FLYING && !r; k++) {
                if (d3flying.rocket[k].index == ent->index)
                    r = &d3flying.rocket[k];
                else if (d3flying.rocket[k].index < 0 && !free_slot)
                    free_slot = &d3flying.rocket[k];
            }
            vec3_t origin;
            VectorCopy(ent->origin, origin);
            if (r) {
                const int dt = scene->view.time - r->time;
                if (dt > 0) {
                    vec3_t moved;
                    VectorSubtract(origin, r->origin, moved);
                    const float distance = VectorLength(moved);
                    const float speed = distance * 1000.0f / dt;
                    if (speed > D3_FLYING_JUMP) {
                        // its slot taken by another rocket
                        r->flying = false;
                        r->has_point = false;
                        r->sorted = false;
                        VectorCopy(ent->axis[0], r->heading);
                    } else {
                        r->flying = speed >= d3_fx_flow_rocket_trail_speed->value;
                        if (r->flying && !r->sorted) {
                            r->sorted = true;
                            r->revenant = speed < d3_fx_flow_rocket_trail_rev_speed->value;
                        }
                        if (distance > 0.5f)
                            VectorScale(moved, 1.0f / distance, r->heading);
                    }
                    VectorCopy(origin, r->origin);
                    r->time = scene->view.time;
                }
            } else if (free_slot) {
                // first seen: flying from the next scene, once it has moved
                r = free_slot;
                memset(r, 0, sizeof(*r));
                r->index = ent->index;
                VectorCopy(origin, r->origin);
                VectorCopy(ent->axis[0], r->heading);
                r->time = scene->view.time;
            }
            if (r)
                r->seen = true;
        }
    }
    // gone: went off, or out of the list
    for (int i = 0; i < D3_FLYING; i++)
        if (!d3flying.rocket[i].seen)
            d3flying.rocket[i].index = -1;
}

// a rocket Flow burns for, where its nozzle is now: a point of the trail once
// it has moved a step from its newest
static void d3_flying_trail_add(d3_flying_t *r)
{
    if (r->has_point && DistanceSquared(r->last_point, r->nozzle) < D3_FLYING_STEP * D3_FLYING_STEP)
        return;
    const int k = d3flying.trail_next;
    d3flying.trail_next = (d3flying.trail_next + 1) % D3_FLYING_TRAIL;
    VectorCopy(r->nozzle, d3flying.trail[k].at);
    d3flying.trail[k].time = d3flying.time;
    d3flying.trail[k].used = true;
    VectorCopy(r->nozzle, r->last_point);
    r->has_point = true;
}

// every flying rocket's fire to Flow, every frame (CL_D3_RenderView)
static void d3_flying_emit(void)
{
    const bool on = d3_fx->integer && d3_fx_flow_rocket_trail->integer && R_FlowEmit;
    for (int i = 0; i < D3_FLYING; i++) {
        d3_flying_t *r = &d3flying.rocket[i];
        r->flow = false;
        if (r->index < 0 || !r->flying || !on)
            continue;
        r_flow_emit_t emit = {
            .kind = R_FLOW_TRAIL,
            .style = R_FLOW_FIRE,
            .scale = max((r->revenant ? d3_fx_flow_rocket_trail_rev_size : d3_fx_flow_rocket_trail_size)->value, 0.01f),
            .key = D3_FLYING_KEY + r->index,
        };
        VectorMA(r->origin, -d3_fx_flow_rocket_trail_back->value, r->heading, emit.origin);
        VectorCopy(emit.origin, emit.end);
        VectorCopy(emit.origin, r->nozzle);
        r->flow = (R_FlowEmit(&emit) & R_FLOW_DRAWN) != 0;
        if (r->flow)
            d3_flying_trail_add(r);
    }
}

// a quad Flow's fire stands in for: a rocket's own exhaust by one Flow burns
// for, or a puff of its trail along where Flow had it
static bool d3_flying_hides(const d3e_quad_t *in)
{
    if (!d3_fx_flow_rocket_trail->integer || !in->image)
        return false;
    vec3_t centre = { 0, 0, 0 };
    for (int k = 0; k < 4; k++)
        VectorAdd(centre, in->corner[k], centre);
    VectorScale(centre, 0.25f, centre);

    // its exhaust: the system its model's surface deforms into
    if (in->system && *in->system) {
        if (!d3_fire_listed(d3_fx_flow_rocket_trail_systems, in->system))
            return false;
        for (int i = 0; i < D3_FLYING; i++) {
            const d3_flying_t *r = &d3flying.rocket[i];
            if (r->index >= 0 && r->flow && DistanceSquared(centre, r->origin) < D3_FLYING_OWN * D3_FLYING_OWN)
                return true;
        }
        return false;
    }

    // its trail: the smoke system's puffs and embers, by where they are
    if (in->kind != D3E_QUAD_PARTICLE || !*d3_fx_flow_rocket_trail_hide->string)
        return false;
    const char *name = strrchr(in->image, '/');
    if (!d3_fire_listed(d3_fx_flow_rocket_trail_hide, name ? name + 1 : in->image))
        return false;
    const float reach = max(d3_fx_flow_rocket_trail_reach->value, 0.0f);
    for (int n = 1; n <= D3_FLYING_TRAIL; n++) {
        const int k = (d3flying.trail_next - n + D3_FLYING_TRAIL) % D3_FLYING_TRAIL;
        if (!d3flying.trail[k].used)
            break;
        const int age = d3flying.time - d3flying.trail[k].time;
        if (age < 0 || age >= D3_FLYING_SMOKE_MS)
            break;      // the rest are older
        if (DistanceSquared(centre, d3flying.trail[k].at) <= reach * reach)
            return true;
    }
    return false;
}

// this frame's flying rockets, or (flow) those Flow burns for (d3_show)
static int d3_flying_count(bool flow)
{
    int n = 0;
    for (int i = 0; i < D3_FLYING; i++) {
        const d3_flying_t *r = &d3flying.rocket[i];
        n += r->index >= 0 && r->flying && (!flow || r->flow);
    }
    return n;
}

static void d3_steam_clear(void);
static void d3_soul_clear(void);
static void d3_soul_trail_clear(void);

static void d3_fx_clear(void)
{
    d3fx.num = 0;
    d3fx.num_weapon = 0;
    d3fx.frame = 0;
    d3fx.numimages = 0;
    memset(d3fx.hash, 0, sizeof(d3fx.hash));
    d3_fx_rockets_clear();
    d3_flying_clear();
    d3_steam_clear();
    d3_soul_clear();
    d3_soul_trail_clear();
}

// (name) is the engine's, no extension: "/doom3/<name>.tga", which the image
// loader finds as a Doom 3 material's (common/d3material.c). The leading
// slash keeps R_RegisterImage from putting "pics/" in front.
// `linear`: a map of numbers, not colours - a heat haze's normal map and mask
// (HEAT HAZE), never decoded from sRGB
static qhandle_t d3_fx_image_as(const char *name, bool linear)
{
    char path[MAX_QPATH];

    if (!name || !*name || Q_concat(path, sizeof(path), "/", d3.game, "/", name, ".tga") >= sizeof(path))
        return 0;
    const unsigned h = Com_HashString(path, D3_FX_IMAGE_HASH);
    for (int i = d3fx.hash[h]; i; i = d3fx.images[i - 1].next)
        if (!strcmp(d3fx.images[i - 1].path, path))
            return d3fx.images[i - 1].handle;

    int err = 0;
    const qhandle_t handle = R_RegisterImage(path, IT_SPRITE, linear ? 0 : IF_SRGB, &err);
    // once a picture (the cache below keeps the failure): Com_DPrintf is
    // nothing in a release build, and a scorch went missing unseen (11-28)
    if (!handle)
        Com_WPrintf("Doom 3 effects: no picture %s (%s)\n", path + 1, Q_ErrorString(err));
    if (d3fx.numimages < D3_FX_IMAGES) {
        const int i = d3fx.numimages++;
        Q_strlcpy(d3fx.images[i].path, path, sizeof(d3fx.images[i].path));
        d3fx.images[i].handle = handle;
        d3fx.images[i].next = d3fx.hash[h];
        d3fx.hash[h] = i + 1;
    }
    return handle;
}

static qhandle_t d3_fx_image(const char *name)
{
    return d3_fx_image_as(name, false);
}

static byte d3_fx_byte(float v)
{
    const int b = (int)(v * 255.0f + 0.5f);
    return (byte)max(0, min(255, b));
}


/*
VENT STEAM (d3_steam 1, live). Matt, 2026-11-30, mc_underground's catwalk vents
(mcu_whistletit): "Can we start over with this effect and do this steam
simulation, it should be steam rising and coming out of the vent. There should
be enough to see it and it should be granular enough to look good", and "this
effect should be created out of whole cloth and really simulate what is
supposed to be going on here". Before, the vents' particles went to Flow one
by one as balls or lumps of gas, then each vent as one round nozzle: grey
balls, some 5 ms, then nothing to see.

A steam vent is a func_emitter whose particle system is named in
d3_steam_systems ("*": any steam, vent or whistle system but the red pit
haze). Its render entity is in every scene, standing still with its model's
axes (the map's rotation), seen or not. What it does is read from its
system's decl (particles/<file>.prt, once a map), its first stage:
  - its mouth: where its particles start - the distribution round the
    offset - padded by a quarter of their starting size each way, as they
    start that big; a slot d3_steam_depth deep, d3_steam_out units out
  - the way it blows: where a particle gets to over its life - its speed,
    from and to, along the cone's axis, and its gravity
  - how hard: that distance over the life, times d3_steam_speed
  - its colour: the stage's, brightest channel 1
It blows while it is on (shaderParm 8, the stop time, 0) and within
d3_steam_range of the view, so the steam is there when you turn to it - and,
with d3_steam_route 1 (live), only while there is a way to it from the view
within that range through open portals (API 25 d3e_entity_t.route, d3e_scene.cpp
THE WAY TO THE VIEW): Matt, 2026-12-02, Flow 1.7-2.3 ms GPU + ~1 ms CPU with
nothing on screen, "There is a flow fire simulation in the next room behind the
door". A shut door blocks the way; it opens as the door starts to move, so
what is beyond gets going while it opens. 0: the straight line alone, as it
was. Flow
makes the steam (vkpt flow.c VENT STEAM), d3_steam_thick how much. The
vent's own particles are not drawn while Flow takes it, and are when it will
not (no Flow, its pool full). Its steam is white, for the lights round it to
colour (Matt, 2026-12-04: "Just make the steam a nutral (whitish) color. I
will use lights to color it"); d3_steam_hue 1 (live) gives it its stage's
colour. How much steam a system's vents give: d3_steam_amounts, live
("<system> <amount> ...", 1 unnamed) - mc1_understeam 0.35 ("the steam at the
back of the room looks like it's behaving perfrectly. There just needs to be
less of it"): the density alone, so it moves as before.

STEAM BLASTS (d3_steam_blasts, live). A system named there is a pipe's
high-pressure blast, not a vent (Matt, 2026-12-04, mc2_elevsteamblast: "the
steam from the pipe needs to be high pressure steam coming out in blasts"):
out of the pipe at the speed Doom 3 throws its particles at first (600 units/s,
not their 178 average), as far as they get, from a nozzle as wide as they
start to a tip d3_steam_blast_width of their end size each way (vkpt flow.c
A STEAM BLAST). It blows while the map has it on - the blasts are the script's.

mars_city2 (Matt, 2026-12-04): "this mars_city2 map has red steam coming up
from below the floor in the back of the room and this pipe that shoots out a
huge blast of steam every couple of seconds ... primary rays go from around
1ms to 3ms ... Is there a chance we could make these effects flow effects".
Both are smokepuff, which Doom 3 adds (blend add): glow, unlit by anything,
and a ray goes through every one of them. mc1_understeam rises out of 32-unit
pits under the see-through grate (sflgratetrans1, z 16; pit floor z -8),
24 units/s - as mc_underground's vents blow. mc2_elevsteamblast is
script-pulsed (map_marscity2::loop_steamblast1: on 2 s, off 7 s), 600 units/s
down and out of a pipe.
  - A VENT THAT STOPS: Doom 3 lets the particles of a stopped emitter live out
    their lives (the blast's second stage, 2.75 s). A vent Flow had stays in
    the list as `tail` for its decl's longest stage life after Flow last had
    it: not given to Flow, its last particles still hidden.
  - TWO ON ONE SPOT: the map has each understeam emitter twice
    (mc_understeam1 + mc2_understeam2, mc_understeam2 + mc2_understeam - the
    same system, origin and axes), as it has its exhaust and top vents and
    hot grates. A vent of a system already taken where another stands is one
    vent; its particles are hidden by the first.

FIRE JETS (d3_fire 1, live). Matt, 2026-12-01, mc_underground's fire jets:
"could we do a flow flame for these fire jets. I think the primary ray slowdown
are these alpha effects. Flow should have a fire simulation that will create
smoke too". Before, a jet was Doom 3's particles (firejet: three stages of
fire pictures, two of smoke puffs) under the big dust cloud of firejetsmoke
above it, 250 units across - all alpha the eye's rays go through. A jet is a
func_emitter of a system in d3_fire_systems, taken as a vent is - on, within
d3_steam_range - and given to Flow as R_FLOW_JET (vkpt flow.c FIRE JETS): its
nozzle where the stage of its decl that throws its fire furthest starts (its
offset; smoke stages, by their pictures' names, are not that stage), blowing
along its model's z (the cone's axis) at that stage's speed times
d3_fire_speed, as long as that stage's fire gets plus a quarter of its end
size, its nozzle the distribution padded by a quarter of the start size, its
tip d3_fire_width of the end size wide each way; d3_fire_thick how much. Flow
burns it into smoke. While Flow has a jet its particles are not drawn, nor
those of a system in d3_fire_smoke within d3_fire_smoke_range of it - the
cloud Flow's smoke takes the place of; when Flow will not take it (no Flow,
Doom 3's share of the pool full) both are drawn as they were. 0: Doom 3's
particles (Matt, 11-30, of them: "looks perfect"). Rides on the vents' lists.
*/
#define D3_STEAM_DECLS  16
#define D3_STEAM_VENTS  32
#define D3_STEAM_QUADS  1024
#define D3_STEAM_KEY    0x5d300000      // r_flow_emit_t.key: this + the vent's render entity slot
#define D3_FIRE_KEY     0x5d400000      // a fire jet's: this + its render entity slot

typedef struct {
    char    name[64];       // the system, as d3e_quad_t.system gives it
    bool    found;          // its decl was read
    bool    jet;            // a fire jet's (FIRE JETS): the stage that throws fire furthest, not the first
    vec3_t  dist;           // its distribution's half size along each model axis
    vec3_t  offset;
    float   speed[2];       // units/s along the cone's axis (model z), at birth and at death
    float   size[2];        // a particle's size, at birth and at death
    float   life;           // seconds
    float   longest;        // the longest life of any of its stages, seconds (A VENT THAT STOPS)
    float   far;            // how far from the emitter any stage's particles get, smoke too (A FIRE'S OWN SMOKE)
    float   gravity;       // units/s^2 down its model's z, or the world's
    bool    world_gravity;
    vec3_t  color;
} d3_steam_decl_t;

typedef struct {
    r_flow_emit_t           emit;
    const d3_steam_decl_t   *decl;
    float                   reach;  // how far from its mouth its particles get
    bool                    drawn;  // Flow took it on the last frame
    int                     entity; // a vent's render entity slot (A VENT THAT STOPS)
    vec3_t                  at;     // where that entity stands (TWO ON ONE SPOT)
    // a fire jet's smoke cloud (FIRE JETS, d3_fire_smoke): not given to Flow;
    // `drawn` while a jet near it is Flow's, which hides its particles
    bool                    follows;
    // a vent stopped a moment ago that Flow had (A VENT THAT STOPS): not
    // given to Flow; `drawn`, so its last particles stay hidden
    bool                    tail;
} d3_steam_vent_t;

#define D3_STEAM_HAD    32

static struct {
    d3_steam_decl_t decl[D3_STEAM_DECLS];
    int             num_decls;
    d3_steam_vent_t vent[D3_STEAM_VENTS];      // this scene's
    int             num_vents;
    int             time;                       // this scene's game time, ms
    // the vents Flow had: render entity slot, and the scene time it last did
    struct {
        int         index;
        int         time;
    }               had[D3_STEAM_HAD];
    int             num_had;
    // the scene's particles of the vents' systems, drawn unless a vent of
    // theirs that Flow took is near
    r_quad_t        quads[D3_STEAM_QUADS];
    vec3_t          centre[D3_STEAM_QUADS];
    const d3_steam_decl_t *quad_decl[D3_STEAM_QUADS];
    int             num_quads;
    int             as_gas, hidden;         // the last frame's, for d3_show
} d3steam;

static cvar_t   *d3_steam;          // 1: steam vents are Flow's simulation; 0 their particles
static cvar_t   *d3_steam_systems;  // which: system names, or "*"
static cvar_t   *d3_steam_range;    // units from the view a vent blows within
static cvar_t   *d3_steam_route;    // 1: and a way to it within that, no shut door between (API 25)
static cvar_t   *d3_steam_speed;    // its blow: its particles' average speed times this
static cvar_t   *d3_steam_thick;    // how much steam, 1 as tuned
static cvar_t   *d3_steam_out;      // its mouth this far out from where its particles start
static cvar_t   *d3_steam_depth;    // the mouth's half depth along its blow, units
static cvar_t   *d3_steam_hue;      // 1: the steam its decl's colour; 0 white, for the lights to colour
static cvar_t   *d3_steam_amounts;  // "<system> <amount> ...": how much steam a system's vents give, 1 unnamed
static cvar_t   *d3_steam_blasts;   // systems that are pipes' high-pressure blasts (STEAM BLASTS), not vents
static cvar_t   *d3_steam_blast_width;  // a blast's tip's half width: its particles' end size times this
static cvar_t   *d3_fire;         // 1: fire jets are Flow's fire (FIRE JETS); 0 their particles
static cvar_t   *d3_fire_systems;   // which: system names
static cvar_t   *d3_fire_smoke;     // the systems of their smoke clouds, hidden with them
static cvar_t   *d3_fire_smoke_range;   // units from a jet Flow has that such a cloud is its
static cvar_t   *d3_fire_speed;     // its blow: its fire's average speed times this
static cvar_t   *d3_fire_thick;     // how much it burns, 1 as tuned
static cvar_t   *d3_fire_width;     // its tip's half width: its fire's end size times this
static cvar_t   *d3_fire_lamp;      // 1: a jet's lamp lights while Flow has the jet (FIRE JETS' LAMPS)
static cvar_t   *d3_fire_lamps;     // words of a jet's lamp's material: "fire" (lights/roundfire2)
static cvar_t   *d3_fire_lamp_reach;    // units from a jet's nozzle its lamp stands within

static void d3_steam_clear(void)
{
    d3steam.num_decls = 0;
    d3steam.num_vents = 0;
    d3steam.num_quads = 0;
    d3steam.num_had = 0;
}

// a system made into a vent's steam (d3_steam_systems)
static bool d3_steam_system(const char *system)
{
    static const char *const seps = " ,;";

    if (!system || !*system)
        return false;
    for (const char *list = d3_steam_systems->string; *list; ) {
        const size_t n = strcspn(list, seps);
        if (n == 1 && *list == '*') {
            if (!Q_stristr(system, "reddish") &&
                (Q_stristr(system, "steam") || Q_stristr(system, "vent") || Q_stristr(system, "whistle")))
                return true;
        } else if (n && strlen(system) == n && !Q_strncasecmp(list, system, n)) {
            return true;
        }
        list += n;
        list += strspn(list, seps);
    }
    return false;
}

// a system named in `list` (FIRE JETS: d3_fire_systems, d3_fire_smoke)
static bool d3_fire_listed(const cvar_t *list, const char *system)
{
    static const char *const seps = " ,;";

    if (!system || !*system)
        return false;
    for (const char *s = list->string; *s; ) {
        const size_t n = strcspn(s, seps);
        if (n && strlen(system) == n && !Q_strncasecmp(s, system, n))
            return true;
        s += n;
        s += strspn(s, seps);
    }
    return false;
}

static float d3_steam_number(const char **p)
{
    return (float)atof(COM_Parse(p));
}

// a stage's "<from> [to <to>]"; a table's name reads as 0
static void d3_steam_parm(const char **p, float out[2])
{
    out[0] = out[1] = d3_steam_number(p);
    const char *save = *p;
    if (!Q_stricmp(COM_Parse(p), "to"))
        out[1] = d3_steam_number(p);
    else
        *p = save;
}

// a stage of a particle decl, up to its "}": what VENT STEAM uses of it, and
// its picture's name into `material`
static void d3_steam_stage(d3_steam_decl_t *d, const char **p, char *material, size_t material_size)
{
    *material = 0;
    VectorClear(d->dist);
    VectorClear(d->offset);
    d->speed[0] = d->speed[1] = 0.0f;
    d->size[0] = d->size[1] = 4.0f;
    d->life = 1.0f;
    d->gravity = 0.0f;
    d->world_gravity = false;
    VectorSet(d->color, 1, 1, 1);

    while (*p) {
        const char *tok = COM_Parse(p);
        if (!*tok || !strcmp(tok, "}"))
            return;
        if (!Q_stricmp(tok, "distribution")) {
            COM_Parse(p);       // rect, cylinder or sphere: half sizes each way, near enough
            for (int k = 0; k < 3; k++)
                d->dist[k] = fabsf(d3_steam_number(p));
        } else if (!Q_stricmp(tok, "offset")) {
            for (int k = 0; k < 3; k++)
                d->offset[k] = d3_steam_number(p);
        } else if (!Q_stricmp(tok, "speed")) {
            d3_steam_parm(p, d->speed);
        } else if (!Q_stricmp(tok, "size")) {
            d3_steam_parm(p, d->size);
        } else if (!Q_stricmp(tok, "time")) {
            d->life = d3_steam_number(p);
        } else if (!Q_stricmp(tok, "gravity")) {
            const char *save = *p;
            if (!Q_stricmp(COM_Parse(p), "world"))
                d->world_gravity = true;
            else
                *p = save;
            d->gravity = d3_steam_number(p);
        } else if (!Q_stricmp(tok, "color")) {
            for (int k = 0; k < 3; k++)
                d->color[k] = d3_steam_number(p);
        } else if (!Q_stricmp(tok, "material")) {
            Q_strlcpy(material, COM_Parse(p), material_size);
        }
        // anything else, and what follows it, is passed over
    }
}

/* A FIRE THAT RISES (Matt, 2026-12-05, alphalabs1's EPD Contaminant Purge, the
   fire in the cage: "There is a fire substance in here. Can we override this
   with flow?"). Its func_emitter_46 is hh_fire1small2: flames of pfirebig2
   that do not move (speed 0) and rise on "gravity world -103" - Doom 3 moves a
   particle by -gravity x age^2 (DeclParticle.cpp), 124 units in their 1.1 s.
   A jet's throw was its speed alone, so such a fire was no jet at all. How far
   a stage's particles rise of themselves (a world gravity's up the world's z:
   d3_fire_jet turns a tilted emitter's rising fire upright). */
static float d3_steam_rise(const d3_steam_decl_t *d)
{
    const float life = max(d->life, 0.0f);
    return max(-d->gravity, 0.0f) * life * life;
}

// decl `d->name` in one .prt file's text: "particle <name> { [keys] { stage } ... }".
// A vent's first stage; a fire jet's (d->jet) the one of its fire - not a
// smoke picture - that gets furthest over its life (thrown, or rising: A FIRE
// THAT RISES). And the longest life of all its stages.
static void d3_steam_parse(d3_steam_decl_t *d, const char *text)
{
    const char *p = text;
    while (p) {
        const char *tok = COM_Parse(&p);
        if (!*tok)
            return;
        if (Q_stricmp(tok, "particle"))
            continue;
        if (Q_stricmp(COM_Parse(&p), d->name) || strcmp(COM_Parse(&p), "{"))
            continue;
        float best = -1.0f, longest = 0.0f, ember_best = -1.0f, far = 0.0f;
        d3_steam_decl_t ember_stage;
        memset(&ember_stage, 0, sizeof(ember_stage));
        for (int depth = 1; p && depth > 0; ) {
            tok = COM_Parse(&p);
            if (!*tok)
                break;
            if (!strcmp(tok, "}")) {
                depth--;
            } else if (!strcmp(tok, "{")) {
                d3_steam_decl_t stage = *d;
                char material[MAX_QPATH];
                d3_steam_stage(&stage, &p, material, sizeof(material));
                longest = max(longest, stage.life);
                /* A FIRE'S OWN SMOKE (Matt, 2026-12-19, monorail's crashed car:
                   "when Flow is being used lets turn off the game smoke
                   particles"). pfire's dust stage starts 60 units up and rises
                   on gravity world -40 for 3 s - 360 units, its puffs 100
                   across - and a jet hid its particles only within its flame's
                   reach (206): the smoke reappeared once it had climbed past
                   that. Every stage's furthest: its offset, thrown at its
                   faster speed, carried by its gravity (Doom 3 moves a particle
                   gravity x age^2), spread and half its size. */
                {
                    const float life = max(stage.life, 0.0f);
                    const float spread = max(stage.dist[0], max(stage.dist[1], stage.dist[2]));
                    const float reach_all = VectorLength(stage.offset) +
                        max(fabsf(stage.speed[0]), fabsf(stage.speed[1])) * life +
                        fabsf(stage.gravity) * life * life + spread +
                        0.5f * max(max(stage.size[0], stage.size[1]), 0.0f);
                    far = max(far, reach_all);
                }
                if (!d->jet) {
                    if (!d->found) {
                        *d = stage;
                        d->found = true;
                    }
                    continue;
                }
                const float reach = 0.5f * (stage.speed[0] + stage.speed[1]) * max(stage.life, 0.0f) +
                                    d3_steam_rise(&stage);
                // smoke pictures, and dust: comm_fire2's dust_sort10 cloud
                // rises 79 units in its 1.6 s, past its flames' 53
                if (Q_stristr(material, "smoke") || Q_stristr(material, "dust"))
                    continue;
                /* EMBERS, ONLY WHERE THERE IS NO FLAME (Matt, 2026-12-13, comm1's
                   fire room: "there are 3 fires from flow and one not using flow
                   can we use flow for this fire too?" - comm_fire1, func_emitter_11/12
                   at -3235 2842 192, beside three comm_fire2). Its ember_small rise
                   153 units in their 2 s, past its pfirebig2 flames' 53: the jet
                   would have been shaped after the sparks over the fire. A system
                   with flames takes its flames; enpro_fire is ember_mid and
                   nothing else, so it keeps its embers. */
                if (Q_stristr(material, "ember")) {
                    if (reach > ember_best) {
                        ember_best = reach;
                        ember_stage = stage;
                    }
                } else if (reach > best) {
                    best = reach;
                    *d = stage;
                    d->found = true;
                }
            }
        }
        if (d->jet && !d->found && ember_best >= 0.0f) {
            *d = ember_stage;
            d->found = true;
        }
        d->longest = longest;
        d->far = far;
        return;
    }
}

// the decl of system `name`, read the first time it is asked for - a fire
// jet's if `jet`; NULL when it is not there
static const d3_steam_decl_t *d3_steam_decl(const char *name, bool jet)
{
    for (int i = 0; i < d3steam.num_decls; i++)
        if (!Q_stricmp(d3steam.decl[i].name, name))
            return d3steam.decl[i].found ? &d3steam.decl[i] : NULL;
    if (d3steam.num_decls == D3_STEAM_DECLS)
        return NULL;

    d3_steam_decl_t *d = &d3steam.decl[d3steam.num_decls++];
    memset(d, 0, sizeof(*d));
    Q_strlcpy(d->name, name, sizeof(d->name));
    d->jet = jet;
    int count = 0;
    void **list = FS_Doom3ListFiles(!strcmp(d3.game, "d3xp") ? 2 : 1, "particles", ".prt", &count);
    for (int i = 0; i < count && !d->found; i++) {
        char path[MAX_OSPATH];
        void *buf = NULL;
        if (Q_concat(path, sizeof(path), d3.game, "/", (const char *)list[i]) >= sizeof(path))
            continue;
        FS_LoadFile(path, &buf);
        if (!buf)
            continue;
        if (Q_stristr(buf, name))
            d3_steam_parse(d, buf);
        FS_FreeFile(buf);
    }
    if (list)
        FS_FreeList(list);
    if (d->found)
        Com_DPrintf("Doom 3 %s %s: distribution %.0f %.0f %.0f, offset %.0f %.0f %.0f, speed %.0f to %.0f, "
                    "size %.0f to %.0f, life %.2f, gravity %.0f%s\n", jet ? "fire jet" : "steam vent", name,
                    d->dist[0], d->dist[1], d->dist[2], d->offset[0], d->offset[1], d->offset[2],
                    d->speed[0], d->speed[1], d->size[0], d->size[1], d->life, d->gravity,
                    d->world_gravity ? " (world)" : "");
    else
        Com_WPrintf("Doom 3: no particle decl %s for its %s\n", name, jet ? "fire jet" : "steam vent");
    return d->found ? d : NULL;
}

// how much steam system `name` gives (d3_steam_amounts: "<system> <amount>
// ..."), 1 when it is not named
static float d3_steam_amount(const char *name)
{
    const char *p = d3_steam_amounts->string;
    while (p) {
        const char *tok = COM_Parse(&p);
        if (!*tok)
            break;
        const bool match = !Q_stricmp(tok, name);
        const char *value = COM_Parse(&p);
        if (!*value)
            break;
        if (match)
            return max((float)atof(value), 0.0f);
    }
    return 1.0f;
}

// a vent of system `d` where render entity `ent` stands, as Flow's steam -
// or, `blast`, a pipe's high-pressure blast (STEAM BLASTS)
static void d3_steam_vent(const d3e_entity_t *ent, const d3_steam_decl_t *d, d3_steam_vent_t *v, bool blast)
{
    const float life = max(d->life, 0.1f);
    vec3_t local, drift, blow, mouth;

    // where a particle gets to over its life: along the cone's axis, and down
    // its model's z or the world's
    VectorSet(local, 0, 0, 0.5f * (d->speed[0] + d->speed[1]) * life);
    if (!d->world_gravity)
        local[2] -= d->gravity * life * life;
    for (int k = 0; k < 3; k++)
        drift[k] = local[0] * ent->axis[0][k] + local[1] * ent->axis[1][k] + local[2] * ent->axis[2][k];
    if (d->world_gravity)
        drift[2] -= d->gravity * life * life;
    float distance = VectorNormalize2(drift, blow);
    if (distance < 1.0f) {
        // it only hangs there: its steam rises of itself
        VectorSet(blow, 0, 0, 1);
        distance = 0.0f;
    }

    // its mouth: where they start, padded by a quarter of their size
    vec3_t half;
    for (int k = 0; k < 3; k++)
        half[k] = d->dist[k] + 0.25f * max(d->size[0], 0.0f);
    VectorCopy(ent->origin, mouth);
    for (int k = 0; k < 3; k++)
        VectorMA(mouth, d->offset[k], ent->axis[k], mouth);
    VectorMA(mouth, d3_steam_out->value, blow, mouth);

    // its frame: the blow, the model axis the mouth is widest along with the
    // blow taken out of it, and the one across both
    r_flow_emit_t *e = &v->emit;
    memset(e, 0, sizeof(*e));
    VectorCopy(blow, e->axis[0]);
    float best = -1.0f;
    for (int k = 0; k < 3; k++) {
        vec3_t across;
        VectorMA(ent->axis[k], -DotProduct(ent->axis[k], blow), blow, across);
        const float len = VectorNormalize(across);
        if (len > 0.1f && half[k] * len > best) {
            best = half[k] * len;
            VectorCopy(across, e->axis[1]);
        }
    }
    if (best < 0.0f) {
        vec3_t up;
        MakeNormalVectors(blow, e->axis[1], up);
    }
    CrossProduct(e->axis[0], e->axis[1], e->axis[2]);
    e->half[0] = max(d3_steam_depth->value, 0.5f);
    for (int j = 1; j < 3; j++) {
        e->half[j] = 0.0f;
        for (int k = 0; k < 3; k++)
            e->half[j] += half[k] * fabsf(DotProduct(ent->axis[k], e->axis[j]));
        e->half[j] = max(e->half[j], 1.0f);
    }

    e->kind = R_FLOW_STEAM;
    e->style = R_FLOW_FIRE;
    e->scale = 1.0f;
    e->key = D3_STEAM_KEY + ent->index;
    VectorCopy(mouth, e->origin);
    e->speed = distance / life * max(d3_steam_speed->value, 0.0f);
    e->thickness = max(d3_steam_thick->value, 0.0f) * d3_steam_amount(d->name);
    /* a pipe's blast (STEAM BLASTS): out of the pipe as fast as Doom 3 throws
       its particles at first, not their average; as far as they get, from a
       nozzle as wide as they start to a tip d3_steam_blast_width of their
       end size each way (vkpt flow.c A STEAM BLAST) */
    if (blast) {
        const float spread = max(d->dist[0], d->dist[1]);
        e->blast = true;
        e->half[0] = max(distance, 8.0f);
        e->half[1] = max(spread + 0.5f * max(d->size[0], 0.0f), 1.0f);
        e->half[2] = max(spread + max(d3_steam_blast_width->value, 0.0f) * max(d->size[0], d->size[1]), e->half[1]);
        e->speed = max(fabsf(d->speed[0]), fabsf(d->speed[1])) * max(d3_steam_speed->value, 0.0f);
    }
    // its colour, brightest channel 1 - or toward white (d3_steam_hue)
    const float peak = max(d->color[0], max(d->color[1], d->color[2]));
    const float hue = Cvar_ClampValue(d3_steam_hue, 0.0f, 1.0f);
    VectorSet(e->tint, 1, 1, 1);
    if (peak > 1e-4f)
        for (int k = 0; k < 3; k++)
            e->tint[k] = 1.0f + (d->color[k] / peak - 1.0f) * hue;

    v->decl = d;
    v->reach = distance + 0.5f * max(d->size[0], d->size[1]) + max(half[0], max(half[1], half[2])) + 32.0f;
    v->drawn = false;
    v->follows = false;
    v->tail = false;
}

// a fire jet of system `d` where render entity `ent` stands, as Flow's fire
// (FIRE JETS)
static void d3_fire_jet(const d3e_entity_t *ent, const d3_steam_decl_t *d, d3_steam_vent_t *v)
{
    const float life = max(d->life, 0.1f);
    // as far as its fire gets, along the cone's axis - thrown, or rising (A
    // FIRE THAT RISES); Flow's fire rises of itself
    const float distance = max(0.5f * (d->speed[0] + d->speed[1]) * life + d3_steam_rise(d), 0.0f);
    const float end_size = max(max(d->size[0], d->size[1]), 0.0f);

    r_flow_emit_t *e = &v->emit;
    memset(e, 0, sizeof(*e));
    VectorCopy(ent->axis[2], e->axis[0]);
    if (VectorNormalize(e->axis[0]) < 0.1f)
        VectorSet(e->axis[0], 0, 0, 1);
    /* A FIRE THAT RISES, ON A TILTED EMITTER: enpro's lift shaft fires
       (comm_fire2, func_emitter_51/53/63 by the pipes, Matt 2026-12-06:
       "the top 2 flames from the pipes had flow however these two do not")
       stand 32 degrees off upright, but their flames are not thrown (0.5
       units/s) - they rise on the world's gravity, straight up. Where it
       rises more than it is thrown, it burns the way it goes: the throw
       along the cone's axis plus the rise up the world's z. A jet thrown
       further than it rises (firejet's) keeps its cone's axis. */
    const float throw_dist = 0.5f * (d->speed[0] + d->speed[1]) * life;
    const float rise = d3_steam_rise(d);
    if (d->world_gravity && rise > fabsf(throw_dist)) {
        vec3_t way;
        VectorScale(e->axis[0], throw_dist, way);
        way[2] += rise;
        if (VectorNormalize(way) > 0.1f)
            VectorCopy(way, e->axis[0]);
    }
    vec3_t up;
    MakeNormalVectors(e->axis[0], e->axis[1], up);
    CrossProduct(e->axis[0], e->axis[1], e->axis[2]);

    // its nozzle: where they start
    VectorCopy(ent->origin, e->origin);
    for (int k = 0; k < 3; k++)
        VectorMA(e->origin, d->offset[k], ent->axis[k], e->origin);
    const float spread = max(d->dist[0], d->dist[1]);
    e->half[0] = max(distance + 0.25f * end_size, 8.0f);
    e->half[1] = max(spread + 0.25f * max(d->size[0], 0.0f), 1.0f);
    e->half[2] = max(spread + max(d3_fire_width->value, 0.0f) * max(d->size[1], 0.0f), e->half[1]);

    e->kind = R_FLOW_JET;
    e->style = R_FLOW_FIRE;
    e->scale = 1.0f;
    e->key = D3_FIRE_KEY + ent->index;
    e->speed = distance / life * max(d3_fire_speed->value, 0.0f);
    e->thickness = max(d3_fire_thick->value, 0.0f);
    VectorSet(e->tint, 1, 1, 1);

    v->decl = d;
    // its particles: every stage's, smoke too, near the nozzle and along it -
    // and wherever its smoke drifts (A FIRE'S OWN SMOKE: from the nozzle, the
    // way back to the emitter and out to the furthest any stage's get)
    v->reach = max(e->half[0] + 0.5f * end_size, VectorLength(d->offset) + d->far) + 32.0f;
    v->drawn = false;
    v->follows = false;
    v->tail = false;
}

// a fire jet's smoke cloud of system `d` where render entity `ent` stands
// (FIRE JETS, d3_fire_smoke): its particles, hidden while a jet near it is Flow's
static void d3_fire_smoke_cloud(const d3e_entity_t *ent, const d3_steam_decl_t *d, d3_steam_vent_t *v)
{
    memset(&v->emit, 0, sizeof(v->emit));
    VectorCopy(ent->origin, v->emit.origin);
    for (int k = 0; k < 3; k++)
        VectorMA(v->emit.origin, d->offset[k], ent->axis[k], v->emit.origin);
    v->decl = d;
    /* how far its puffs get: thrown, spread, as wide as they grow - and as far
       as their gravity carries them, which Doom 3 moves by gravity x age^2 (A
       FIRE THAT RISES). Matt, 2026-12-06, enpro's burning rod: "black cloud
       smoke puffs ... the really dark ones near the fire" with Flow's fire on.
       enpro_smoke rises on gravity world -200 for 1.5 s - 450 units, its puffs
       300 across by then - and the reach was 311 without the rise: hidden by
       the tube, drawn again once they had climbed past it. firejetsmoke
       (gravity 27) never went far enough to show it. */
    const float life = max(d->life, 0.0f);
    v->reach = 0.5f * max(d->size[0], d->size[1]) + 0.5f * max(d->speed[0], d->speed[1]) * life
        + fabsf(d->gravity) * life * life
        + max(d->dist[0], max(d->dist[1], d->dist[2])) + 32.0f;
    v->drawn = false;
    v->follows = true;
    v->tail = false;
}

// the scene time Flow last had the vent of render entity slot `index` into
// *time; false when it has not
static bool d3_steam_had(int index, int *time)
{
    for (int i = 0; i < d3steam.num_had; i++) {
        if (d3steam.had[i].index == index) {
            *time = d3steam.had[i].time;
            return true;
        }
    }
    return false;
}

static void d3_steam_note_had(int index, int time)
{
    int i;
    for (i = 0; i < d3steam.num_had; i++)
        if (d3steam.had[i].index == index)
            break;
    if (i == d3steam.num_had) {
        if (d3steam.num_had < D3_STEAM_HAD) {
            d3steam.num_had++;
        } else {
            // the one Flow had longest ago makes room
            i = 0;
            for (int j = 1; j < D3_STEAM_HAD; j++)
                if (d3steam.had[j].time < d3steam.had[i].time)
                    i = j;
        }
        d3steam.had[i].index = index;
    }
    d3steam.had[i].time = time;
}

// a vent of system `decl` already taken this scene stands where `ent` does
// (TWO ON ONE SPOT)
static bool d3_steam_stacked(const d3e_entity_t *ent, const d3_steam_decl_t *decl)
{
    for (int i = 0; i < d3steam.num_vents; i++) {
        const d3_steam_vent_t *v = &d3steam.vent[i];
        if (v->decl == decl && !v->follows && v->emit.kind == R_FLOW_STEAM &&
            DistanceSquared(v->at, ent->origin) < 1.0f)
            return true;
    }
    return false;
}

// this scene's vents: on, near enough, of a system in d3_steam_systems - and
// those stopped while Flow had them, until their last particles are gone; and
// its fire jets and their smoke clouds, of d3_fire_systems and d3_fire_smoke
static void d3_steam_take(const d3e_scene_t *scene)
{
    d3steam.num_vents = 0;
    d3steam.num_quads = 0;
    d3steam.time = scene->view.time;
    const bool steam = d3_steam->integer > 0, fire = d3_fire->integer > 0;
    if ((!steam && !fire) || !R_FlowEmit)
        return;
    const float range = max(d3_steam_range->value, 0.0f);
    for (int i = 0; i < scene->num_entities && d3steam.num_vents < D3_STEAM_VENTS; i++) {
        const d3e_entity_t *ent = &scene->entities[i];
        if (ent->kind != D3E_MODEL_PARTICLE || !ent->model)
            continue;       // not a particle system
        // stopped (SHADERPARM_PARTICLE_STOPTIME): its particles live out their lives
        const bool stopped = ent->shader_parms[8] != 0.0f;
        if (DistanceSquared(ent->origin, scene->view.origin) > range * range)
            continue;
        // no way to it, or a longer one: a shut door between (VENT STEAM)
        if (d3_steam_route->integer && (ent->route < 0.0f || ent->route > range))
            continue;
        char name[64];
        COM_StripExtension(name, COM_SkipPath(ent->model), sizeof(name));
        const bool blast = steam && d3_fire_listed(d3_steam_blasts, name);
        if (steam && (blast || d3_steam_system(name))) {
            const d3_steam_decl_t *decl = d3_steam_decl(name, false);
            if (!decl || d3_steam_stacked(ent, decl))
                continue;
            int had;
            if (stopped && !(d3_steam_had(ent->index, &had) && d3steam.time >= had &&
                             d3steam.time - had <= (int)(decl->longest * 1000.0f) + 100))
                continue;
            d3_steam_vent_t *v = &d3steam.vent[d3steam.num_vents++];
            d3_steam_vent(ent, decl, v, blast);
            v->entity = ent->index;
            VectorCopy(ent->origin, v->at);
            if (stopped)
                v->tail = v->drawn = true;
        } else if (stopped) {
            continue;
        } else if (fire && d3_fire_listed(d3_fire_systems, name)) {
            const d3_steam_decl_t *decl = d3_steam_decl(name, true);
            if (decl) {
                d3_steam_vent_t *v = &d3steam.vent[d3steam.num_vents++];
                d3_fire_jet(ent, decl, v);
                // where it stands: what finds its own settings (FLOW EDIT)
                v->entity = ent->index;
                VectorCopy(ent->origin, v->at);
            }
        } else if (fire && d3_fire_listed(d3_fire_smoke, name)) {
            const d3_steam_decl_t *decl = d3_steam_decl(name, false);
            if (decl) {
                d3_steam_vent_t *v = &d3steam.vent[d3steam.num_vents++];
                d3_fire_smoke_cloud(ent, decl, v);
                v->entity = ent->index;
                VectorCopy(ent->origin, v->at);
            }
        }
    }
}

// the vents and fire jets to Flow, and which smoke clouds go with the jets it took
static void d3_steam_emit(void)
{
    d3steam.as_gas = d3steam.hidden = 0;
    for (int v = 0; v < d3steam.num_vents; v++) {
        d3_steam_vent_t *vent = &d3steam.vent[v];
        if (vent->follows || vent->tail)
            continue;
        // its own settings, if it has any (FLOW EDIT): on a copy, as this
        // scene's emit is given again every frame until the next
        r_flow_emit_t emit = vent->emit;
        CL_FlowEditApply(vent->decl->name, vent->at, &emit);
        vent->drawn = R_FlowEmit && (R_FlowEmit(&emit) & R_FLOW_DRAWN);
        d3steam.as_gas += vent->drawn;
        if (vent->drawn && vent->emit.kind == R_FLOW_STEAM)
            d3_steam_note_had(vent->entity, d3steam.time);
    }
    const float near = max(d3_fire_smoke_range->value, 0.0f);
    for (int v = 0; v < d3steam.num_vents; v++) {
        d3_steam_vent_t *cloud = &d3steam.vent[v];
        if (!cloud->follows)
            continue;
        cloud->drawn = false;
        for (int j = 0; j < d3steam.num_vents && !cloud->drawn; j++) {
            const d3_steam_vent_t *jet = &d3steam.vent[j];
            cloud->drawn = jet->drawn && jet->emit.kind == R_FLOW_JET &&
                DistanceSquared(jet->emit.origin, cloud->emit.origin) < near * near;
        }
    }
}

/*
===============================================================================

LOST SOULS' FIRE (vkpt flow.c, the same title). Matt, 2026-12-07: "Can we try
to implement a flow fire effect for the lost soul fire ... I figure with last
lights optimizations if we make it no high res and it's a small fire it could
work. Cany you create it and make sure I can edit it with the flow editor. I
should be able to control the cell size and resolution for this effect only."

A lost soul - a .md5mesh of d3_soul_models with the joint d3_soul_joint -
burns in Flow: each frame, an R_FLOW_SOUL a soul, by its game entity number,
so Flow keeps its fire going while it lives and lets what is left burn out
when it goes. It is a fire jet (Matt, 2026-12-07: "The lsot soul should be a
flame jet just possibly with a different cell size"; vkpt flow.c LOST SOULS'
FIRE): its nozzle d3_soul_fire_back behind its flame joint (lost_flame1, in the
middle of the skull, where Doom 3's own come from - ktest.prt lost_flame1:
pfiresmall2, boomboom3 and fbeam, round the joint), blowing straight out of the
back of its head, away from its face (Matt, 2026-12-07: "it should still be
coming out of the back of the skull or the back part of the head"; flow edit's
"out the back"), d3_soul_fire_length long, d3_soul_fire_width across at the
nozzle and d3_soul_fire_tip at the tip, at d3_soul_fire_speed. Its light is the
fire's, where the fire glows, behind the head (flow_soul_light).
While Flow has a soul's fire, Doom 3's pictures of it (d3_soul_fire_hide)
within d3_soul_fire_reach of its joint are not drawn; its embers and its haze
are. Neither is its smoke trail - Matt, 2026-12-07: "If the flow fire on the
lost souls is turned on can we turn off the fake black doom3 particle smoke
they put off". That is the def's smokeParticleSystem2, lost_flame2: dark
barrelpoof puffs (d3_soul_smoke_hide) the game's smoke system leaves in
the world for 2 s, so a soul on the move draws a long line of them, far past
any reach of the joint. The smoke system's quads have no system name, so a
puff is the soul's by where it is: within d3_soul_smoke_reach of the trail of
points its joint left while Flow had its fire, for as long as a puff lives
(D3_SOUL_SMOKE_MS) - a soul that dies does not leave its last smoke behind. Its
death puff (lostsoul_pop.prt, a model of its own) stays. Refused - Flow off, or its
pool past pt_flow_d3_budget - the soul's flames are Doom 3's, that frame. Only
a soul the view could get to within d3_soul_fire_range (d3e_entity_t.route): one
behind a shut door keeps Doom 3's flames, which nobody sees, and costs Flow
nothing.

Flow edit picks a soul as it picks a jet. Its settings are the map's for EVERY
soul - souls fly about and come and go, so there is no place to keep one's own:
"soul lost_flame1  0.0 0.0 0.0  size 0.8" - and so are its cells and the
resolution it is drawn at, as a jet's: "every soul  res 0.5  cell 1".

RoE's (Matt, 2026-12-13: "Can we use the flow fire simulation on these lost
souls like we did for the regular doom3 lost souls?"): its lost souls are the
Forgotten Ones - monster_flying_forgotten(2), forgotten.md5mesh - burning from
their joint "head" (lost_flame1-head; d3xp ships no lostsoul2 mesh), a joint
square to lost_flame1, so d3_soul_models and d3_soul_joint are lists (the
first joint a model has) and each soul's back comes from its own mesh's bind
pose (d3_jointnames_t.face). Their fire is the base souls': one flow edit
record for all.

d3_soul_fire 0 (live): Doom 3's flames, as before, lit as pt_fx_light_inside has
them.

===============================================================================
*/

#define D3_SOUL_KEY     0x5d500000      // R_FLOW_SOUL's key: this + the entity number
#define D3_MAX_SOULS    32
#define D3_SOUL_QUADS   1024
#define D3_SOUL_SYSTEM  "lost_flame1"   // flow edit's name for every soul: its flames' system

typedef struct {
    int         entity;     // the game's entity number
    vec3_t      joint;      // its flame joint, this scene
    vec3_t      axis[3];
    vec3_t      back;       // out of the back of its skull, a unit long
    bool        drawn;      // Flow has its fire this frame
    bool        lit;        // ...and a light for it (R_FLOW_LIT): not with every kept slot taken
} d3_soul_t;

static struct {
    d3_soul_t   soul[D3_MAX_SOULS];
    int         num;
    // Doom 3's flames near a soul's joint, this scene: drawn unless Flow has
    // that soul's fire
    r_quad_t    quads[D3_SOUL_QUADS];
    int         quad_soul[D3_SOUL_QUADS];
    int         num_quads;
    int         hidden;     // the last frame's, for d3_show
    int         smoke_hidden;   // this scene's smoke trail puffs left out, for d3_show
    int         time;       // this scene's game time, ms
} d3soul;

/* where the souls' joints were while Flow had their fire, newest last: the
   line their smoke trail (lost_flame2) is along */
#define D3_SOUL_TRAIL       1024
#define D3_SOUL_SMOKE_MS    2500        // a lost_flame2 puff lives 2 s (ktest.prt)
#define D3_SOUL_TRAIL_STEP  8.0f        // units a soul moves between its points
#define D3_SOUL_TRAIL_HOLD  1000        // ms a soul that does not move keeps a point

static struct {
    vec3_t      at;
    int         time;       // the scene's game time, ms
    int         entity;
    bool        used;
} d3soul_trail[D3_SOUL_TRAIL];
static int d3soul_trail_next;

static cvar_t   *d3_soul_fire;          // 1: the lost souls' fire is Flow's; 0 Doom 3's flames
static cvar_t   *d3_soul_fire_length;   // its jet's length, units
static cvar_t   *d3_soul_fire_width;    // ...how wide each way at the nozzle
static cvar_t   *d3_soul_fire_tip;      // ...and at the tip
static cvar_t   *d3_soul_fire_speed;    // ...its blow, units/s (x pt_flow_d3_jet_exit)
static cvar_t   *d3_soul_fire_amount;   // ...how much of it (thickness; flow edit's "amount" x this)
static cvar_t   *d3_soul_fire_back;     // how far behind the flame joint its nozzle is, units
static cvar_t   *d3_soul_fire_hide;     // Doom 3's pictures of it, hidden while Flow has it
static cvar_t   *d3_soul_fire_reach;    // how far from the joint those are its
static cvar_t   *d3_soul_fire_range;    // the farthest a soul is the view's way to burn in Flow; 0 any
static cvar_t   *d3_soul_models;        // words of a lost soul's model path
static cvar_t   *d3_soul_joint;         // its flame joint: the first of these its model has
static cvar_t   *d3_soul_smoke_hide;    // its smoke trail's pictures, hidden while Flow has its fire; "" kept
static cvar_t   *d3_soul_smoke_reach;   // how far from its joint's trail those are its

static const d3_jointnames_t *d3_joint_names(const char *model);
static int d3_joint_index(const d3_jointnames_t *jn, const char *joint);
static void d3_joint_world(const d3e_entity_t *ent, int j, vec3_t origin, vec3_t axis[3]);
static bool d3_path_has_word(const char *path, const char *words);

static void d3_soul_clear(void)
{
    d3soul.num = 0;
    d3soul.num_quads = 0;
    d3soul.hidden = 0;
    d3soul.smoke_hidden = 0;
}

// a new map: no soul has been anywhere (d3_fx_clear)
static void d3_soul_trail_clear(void)
{
    memset(d3soul_trail, 0, sizeof(d3soul_trail));
    d3soul_trail_next = 0;
}

// the trail's point n back from the newest (1 the newest), or NULL past the
// points a puff could still be at: unused, too old, or from before the game's
// time went back (a map restarted, a save loaded)
static const vec_t *d3_soul_trail_at(int n, int *entity)
{
    const int k = (d3soul_trail_next - n + D3_SOUL_TRAIL) % D3_SOUL_TRAIL;
    if (n > D3_SOUL_TRAIL || !d3soul_trail[k].used)
        return NULL;
    const int age = d3soul.time - d3soul_trail[k].time;
    if (age < 0 || age >= D3_SOUL_SMOKE_MS)
        return NULL;
    *entity = d3soul_trail[k].entity;
    return d3soul_trail[k].at;
}

// a soul Flow has the fire of, where it is now: a point of the trail once it
// has moved a step from its newest, or that one is old
static void d3_soul_trail_add(const d3_soul_t *soul)
{
    int entity;
    const vec_t *at;
    for (int n = 1; (at = d3_soul_trail_at(n, &entity)) != NULL; n++) {
        if (entity != soul->entity)
            continue;
        const int k = (d3soul_trail_next - n + D3_SOUL_TRAIL) % D3_SOUL_TRAIL;
        if (DistanceSquared(at, soul->joint) < D3_SOUL_TRAIL_STEP * D3_SOUL_TRAIL_STEP &&
            d3soul.time - d3soul_trail[k].time < D3_SOUL_TRAIL_HOLD)
            return;
        break;
    }
    const int k = d3soul_trail_next;
    d3soul_trail_next = (d3soul_trail_next + 1) % D3_SOUL_TRAIL;
    VectorCopy(soul->joint, d3soul_trail[k].at);
    d3soul_trail[k].time = d3soul.time;
    d3soul_trail[k].entity = soul->entity;
    d3soul_trail[k].used = true;
}

// a puff of a soul's smoke trail Flow's fire stands in for: one of
// d3_soul_smoke_hide's pictures from the game's smoke system (no system name),
// within d3_soul_smoke_reach of where a soul's joint was while Flow had its fire
static bool d3_soul_smoke_hidden(const d3e_quad_t *in)
{
    if (!d3_soul_fire->integer || !*d3_soul_smoke_hide->string || in->kind != D3E_QUAD_PARTICLE ||
        !in->image || (in->system && *in->system))
        return false;
    const char *name = strrchr(in->image, '/');
    if (!d3_fire_listed(d3_soul_smoke_hide, name ? name + 1 : in->image))
        return false;
    vec3_t centre = { 0, 0, 0 };
    for (int k = 0; k < 4; k++)
        VectorAdd(centre, in->corner[k], centre);
    VectorScale(centre, 0.25f, centre);
    const float reach = max(d3_soul_smoke_reach->value, 0.0f);
    int entity;
    const vec_t *at;
    for (int n = 1; (at = d3_soul_trail_at(n, &entity)) != NULL; n++)
        if (DistanceSquared(centre, at) <= reach * reach)
            return true;
    return false;
}

/* a lost soul's flame joint: the first joint d3_soul_joint names that its
   model has - lost_flame1 the base game's lost soul's, head the Forgotten
   One's (RoE) - or -1 */
static int d3_soul_joint_of(const d3_jointnames_t *jn)
{
    static const char *const seps = " ,;";
    if (!jn)
        return -1;
    for (const char *s = d3_soul_joint->string; *s; ) {
        const size_t n = strcspn(s, seps);
        if (n && n < MAX_QPATH) {
            char joint[MAX_QPATH];
            memcpy(joint, s, n);
            joint[n] = 0;
            const int j = d3_joint_index(jn, joint);
            if (j >= 0)
                return j;
        }
        s += n;
        s += strspn(s, seps);
    }
    return -1;
}

// this scene's lost souls, once a scene (d3_fx_take)
static void d3_soul_take(const d3e_scene_t *scene)
{
    d3_soul_clear();
    d3soul.time = scene->view.time;
    if (!d3_soul_fire->integer || !R_FlowEmit)
        return;
    const float range = d3_soul_fire_range->value;
    for (int i = 0; i < scene->num_entities && d3soul.num < D3_MAX_SOULS; i++) {
        const d3e_entity_t *ent = &scene->entities[i];
        if (ent->kind != D3E_MODEL_MD5 || !ent->joints || ent->num_joints <= 0 || !ent->model)
            continue;
        if (!d3_path_has_word(ent->model, d3_soul_models->string))
            continue;
        if (range > 0.0f && (ent->route < 0.0f || ent->route > range))
            continue;
        // its flame joint: the first of d3_soul_joint's its model has
        const d3_jointnames_t *jn = d3_joint_names(ent->model);
        const int j = d3_soul_joint_of(jn);
        if (j < 0 || j >= ent->num_joints)
            continue;
        d3_soul_t *soul = &d3soul.soul[d3soul.num++];
        soul->entity = ent->entity_num;
        d3_joint_world(ent, j, soul->joint, soul->axis);
        /* its face: the model's +X (a Doom 3 model faces +X) in the joint's
           own frame at the .md5mesh's bind pose (d3_jointnames_t.face), the
           same in every .md5anim - the joint is the skull's own and never
           moves on it. lost_flame1's is (0.911 0.413 0), the brows at x 8.6
           (and so it was written here before); the Forgotten One's head's
           (0 -0.013 1), its eyes at x 7.2. Out of the back: the other way. */
        const vec_t *face = jn && jn->face ? jn->face[j] : NULL;
        vec3_t f;
        if (face && VectorLength(face) > 0.5f)
            VectorCopy(face, f);
        else
            VectorSet(f, 0.911f, 0.413f, 0.0f);
        for (int k = 0; k < 3; k++)
            soul->back[k] = -(f[0] * soul->axis[0][k] + f[1] * soul->axis[1][k] + f[2] * soul->axis[2][k]);
        VectorNormalize(soul->back);
        soul->drawn = false;
    }
}

// the soul whose flame particle `in` is, or -1: one of d3_soul_fire_hide's
// pictures, within d3_soul_fire_reach of the nearest soul's joint
static int d3_soul_quad(const d3e_quad_t *in)
{
    if (!d3soul.num || d3soul.num_quads >= D3_SOUL_QUADS || in->kind != D3E_QUAD_PARTICLE || !in->image)
        return -1;
    const char *name = strrchr(in->image, '/');
    if (!d3_fire_listed(d3_soul_fire_hide, name ? name + 1 : in->image))
        return -1;
    vec3_t centre = { 0, 0, 0 };
    for (int k = 0; k < 4; k++)
        VectorAdd(centre, in->corner[k], centre);
    VectorScale(centre, 0.25f, centre);
    const float reach = max(d3_soul_fire_reach->value, 0.0f);
    int best = -1;
    float best_d = reach * reach;
    for (int i = 0; i < d3soul.num; i++) {
        const float d = DistanceSquared(centre, d3soul.soul[i].joint);
        if (d <= best_d) {
            best = i;
            best_d = d;
        }
    }
    return best;
}

// a soul's emit, before flow edit's settings: a fire jet out of the back of
// its skull, as a FIRE JETS' one (R_FLOW_JET) - its nozzle d3_soul_fire_back
// behind the flame joint, blowing away from the face; its light in the
// skull's middle
static void d3_soul_emit_of(const d3_soul_t *soul, r_flow_emit_t *emit)
{
    memset(emit, 0, sizeof(*emit));
    emit->kind = R_FLOW_SOUL;
    emit->style = R_FLOW_FIRE;
    emit->scale = 1.0f;
    emit->key = D3_SOUL_KEY + soul->entity;
    VectorMA(soul->joint, d3_soul_fire_back->value, soul->back, emit->origin);
    VectorCopy(soul->joint, emit->end);
    // along the jet, then across it: the joint's third axis is square to
    // both of the two the back is made of (d3_soul_take), and the last
    VectorCopy(soul->back, emit->axis[0]);
    VectorCopy(soul->axis[2], emit->axis[1]);
    VectorNormalize(emit->axis[1]);
    CrossProduct(emit->axis[0], emit->axis[1], emit->axis[2]);
    VectorSet(emit->half, max(d3_soul_fire_length->value, 1.0f), max(d3_soul_fire_width->value, 0.5f),
              max(d3_soul_fire_tip->value, 0.5f));
    emit->speed = max(d3_soul_fire_speed->value, 0.0f);
    emit->thickness = max(d3_soul_fire_amount->value, 0.0f);
}

// every soul's fire to Flow, every frame (CL_D3_RenderView)
static void d3_soul_emit(void)
{
    for (int i = 0; i < d3soul.num; i++) {
        d3_soul_t *soul = &d3soul.soul[i];
        r_flow_emit_t emit;
        d3_soul_emit_of(soul, &emit);
        CL_FlowEditApply(D3_SOUL_SYSTEM, vec3_origin, &emit);
        // flow edit's "out the back", in place of d3_soul_fire_back
        if (emit.tune.set & (1u << R_FLOW_TUNE_SOUL_BACK))
            VectorMA(soul->joint, emit.tune.value[R_FLOW_TUNE_SOUL_BACK], soul->back, emit.origin);
        const int got = d3_soul_fire->integer && R_FlowEmit ? R_FlowEmit(&emit) : 0;
        soul->drawn = (got & R_FLOW_DRAWN) != 0;
        soul->lit = (got & R_FLOW_LIT) != 0;
        if (soul->drawn)
            d3_soul_trail_add(soul);    // its smoke trail is left out along it
    }
}

// this frame's souls Flow has the fire of, or (lit) that have its light too (d3_show)
static int d3_soul_count(bool lit)
{
    int n = 0;
    for (int i = 0; i < d3soul.num; i++)
        n += lit ? d3soul.soul[i].lit : d3soul.soul[i].drawn;
    return n;
}

/*
FLOW EDIT (flowedit.c): this scene's vents, fire jets and steam blasts - not a
jet's smoke cloud or a stopped vent's tail, which are not given to Flow - and
its lost souls (LOST SOULS' FIRE), as their emits stand before their own
settings, for the editor to pick from. Every soul is the one record, at no
place (D3_SOUL_SYSTEM at 0 0 0): what is set on one is set on all.
*/
int CL_D3_FlowTargets(cl_flow_target_t *out, int max)
{
    int n = 0;
    for (int i = 0; i < d3steam.num_vents && n < max; i++) {
        const d3_steam_vent_t *v = &d3steam.vent[i];
        if (v->follows || v->tail || !v->decl)
            continue;
        cl_flow_target_t *t = &out[n++];
        Q_strlcpy(t->system, v->decl->name, sizeof(t->system));
        VectorCopy(v->at, t->at);
        t->emit = v->emit;
        t->drawn = v->drawn;
    }
    for (int i = 0; i < d3soul.num && n < max; i++) {
        cl_flow_target_t *t = &out[n++];
        Q_strlcpy(t->system, D3_SOUL_SYSTEM, sizeof(t->system));
        VectorClear(t->at);
        d3_soul_emit_of(&d3soul.soul[i], &t->emit);
        t->drawn = d3soul.soul[i].drawn;
    }
    return n;
}

/*
FIRE JETS' LAMPS (d3_fire_lamp 1, live). Matt, 2026-12-02, of the Flow jets:
"the fire is not casting any light". Doom 3 lights a jet with a lamp of its own
beside it - mc_underground's tim_light_1, light_51529 and light_51555, all
lights/roundfire2, a flickering orange - and with no glowing surface near it,
it is one of the map's fill lights, which are dormant here (bsp_d3.c): its
particles' own glow (an is_light quad is a light, transparency.c) was what lit
the room, and while Flow has the jet those are not drawn. So the lamp is made
a live light at load, as a bound one is (lightedit.c LE_D3BoundLights) - in
the light editor, to move, retune or delete (mapdormant) - lit by the game's
own level for it (LIVE LIGHTS: roundfire2's flicker) while Flow has a jet
within d3_fire_lamp_reach of it, and dark while the jet is its particles, so
the two never light it twice. A jet's lamp: a light with no fixture of its own,
whose material holds a word of d3_fire_lamps, beside a func_emitter of a system
in d3_fire_systems (bspd3light_t.emitter). 0: dark, as it was.
*/
static bool d3_path_has_word(const char *path, const char *words);

bool CL_D3_LightFireLamp(int live)
{
    const bsp_t *bsp = cl.bsp;
    if (live <= 0 || !bsp || !bsp->d3 || live > bsp->numd3lights || !d3_fire_lamps)
        return false;
    const bspd3light_t *l = &bsp->d3lights[live - 1];
    return l->emitter[0] && !(l->flags & BSP_D3LIGHT_FIXTURE) &&
           d3_fire_listed(d3_fire_systems, l->emitter) &&
           d3_path_has_word(l->material, d3_fire_lamps->string);
}

bool CL_D3_FireLampLit(int live)
{
    if (!CL_D3_LightFireLamp(live))
        return true;
    if (!d3_fire_lamp->integer || !d3_fire->integer)
        return false;
    // the jets of the last scene (this frame's lights are added before it)
    const bspd3light_t *l = &cl.bsp->d3lights[live - 1];
    const float reach = max(d3_fire_lamp_reach->value, 0.0f);
    for (int v = 0; v < d3steam.num_vents; v++) {
        const d3_steam_vent_t *jet = &d3steam.vent[v];
        if (jet->drawn && !jet->follows && jet->emit.kind == R_FLOW_JET &&
            DistanceSquared(jet->emit.origin, l->origin) <= reach * reach)
            return true;
    }
    return false;
}

// a vent of this scene is of the particle's system: its decl, or NULL
static const d3_steam_decl_t *d3_steam_quad(const d3e_quad_t *in)
{
    if (in->kind != D3E_QUAD_PARTICLE || !in->system || !*in->system)
        return NULL;
    for (int i = 0; i < d3steam.num_vents; i++)
        if (!Q_stricmp(d3steam.vent[i].decl->name, in->system))
            return d3steam.vent[i].decl;
    return NULL;
}

// particle `q` of the scene's is near a vent of its system that Flow took
static bool d3_steam_hides(int q)
{
    for (int i = 0; i < d3steam.num_vents; i++) {
        const d3_steam_vent_t *v = &d3steam.vent[i];
        if (v->drawn && v->decl == d3steam.quad_decl[q] &&
            DistanceSquared(v->emit.origin, d3steam.centre[q]) < v->reach * v->reach)
            return true;
    }
    return false;
}

/*
A PARTICLE'S DEPTH HACK (API 21, d3e_quad_t.depth_hack). Matt, 2026-12-01:
"On Doom3 when you shoot a monster there should be a blood particle/sprite
effect where your shot lands. With it missing it kind of removes a lot of the
feedback in shooting." The blood was there - burstysquirt's droplets
(bloodspray1/4, "blend blend"), ~10 a hit, measured with d3host on a fat
zombie (alphalabs1) - but thrown from where the shot met the body's collision
boxes, under the skin the host draws, and half of it inward. Its decl asks for
it drawn 20 units nearer the view (depthHack 20), which Doom 3 did only for a
.prt model's particles, never for its smoke system (which throws the blood);
the engine gives the smoke's too (d3e_scene.cpp SmokeDepthHack).
Here a particle is put where Doom 3's depth test put it, with its decl's
depthHack times d3_fx_depth_hack (live; 0 = where the game had it), scaled
about the eye so it covers the same part of the screen. Doom 3 (tr_light.cpp,
tr_render.cpp RB_EnterModelDepthHack) took hack * (1 - ndc z) off clip z, its
near plane 3 (r_znear): seen at d, that is drawn at d / (1 + hack/d +
hack * 0.001 / 6) - about hack units nearer, never past the eye.
*/
#define D3_ZNEAR    3.0f    // Doom 3's r_znear
static void d3_fx_pull(float corner[4][3], const float eye[3], float hack)
{
    if (hack <= 0.0f)
        return;
    vec3_t centre = { 0, 0, 0 };
    for (int k = 0; k < 4; k++)
        VectorAdd(centre, corner[k], centre);
    VectorScale(centre, 0.25f, centre);
    const float d = Distance(centre, eye);
    if (d < 1.0f)
        return;
    const float f = 1.0f / (1.0f + hack / d + hack * 0.001f / (2.0f * D3_ZNEAR));
    for (int k = 0; k < 4; k++)
        for (int c = 0; c < 3; c++)
            corner[k][c] = eye[c] + (corner[k][c] - eye[c]) * f;
}

/* AN EFFECT'S OWN ENTRY (r_quad_t system). Matt, 2026-12-01, the imp's
   fireball: "The imp fireball is a smoke puff re colored. lets make it it's own
   material or entry so I can make it emissive without making the smoke
   emisisve." An added particle carries its system's name to the renderer,
   whose picture then has an entry for that system alone (vkpt transparency.c
   EFFECT MATERIALS). The engine's string is the scene's and gone next frame;
   the renderer and 'mat' keep pointers, so each name is copied once, lower
   case, and kept for the run. */
#define D3_FX_SYSTEMS       1024
#define D3_FX_SYSTEM_HASH   2048    // a power of two, over twice the names

static struct {
    char    name[D3_FX_SYSTEMS][64];
    int     count;
    int     slot[D3_FX_SYSTEM_HASH];    // 1 + its index in name[], 0 free
} d3fxsys;

/* A SPARK IS A SPARK'S PICTURE (Matt, 2026-12-10, commoutside's burning rubble:
   "I want to change the color of this fire texture/light/material. It's more of
   a red color on the real game"). EMISSIVE SPARKS took every added particle of
   a system with "spark" in its name - and hell_lavasparks, the rubble's fire
   (commo_hellgoo2.lwo's textures/hell/emitfrompoly_sparks: "deform particle
   hell_lavasparks"), is dustcloud puffs, 0.49 0.14 0 rising for 6 s: drawn as
   sparks, the generic way, far brighter than Doom 3 adds them (the orange
   clipped to yellow) and lighting the room at that, with no entry 'mat' could
   pick or tint. So did the smoke and fireball puffs of the guns' impacts
   (sgsmokeandspark, cgsmokeandspark: barrelpoof, boomboom). Now only a picture
   that is a spark's (spark3, spark_colorme, tracer) in such a system is one;
   its other pictures are effects as any added particle is - drawn as Doom 3
   added them, with their system's own entry ('mat tint', 'is_light',
   'light_factor'; vkpt material.c: a fire's or lava's system lights by
   default). */
static bool d3_fx_spark(const d3e_quad_t *in)
{
    return in->system && Q_stristr(in->system, "spark") && in->image &&
           (Q_stristr(in->image, "spark") || Q_stristr(in->image, "tracer"));
}

static const char *d3_fx_system_name(const char *system)
{
    if (!system || !*system)
        return NULL;
    char lower[64];
    size_t len = 0;
    for (; system[len]; len++) {
        if (len + 1 >= sizeof(lower))
            return NULL;    // no decl's name is that long
        lower[len] = Q_tolower(system[len]);
    }
    lower[len] = 0;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++)
        h = (h ^ (byte)lower[i]) * 16777619u;
    for (uint32_t k = 0; k < D3_FX_SYSTEM_HASH; k++) {
        int *slot = &d3fxsys.slot[(h + k) & (D3_FX_SYSTEM_HASH - 1)];
        if (!*slot) {
            if (d3fxsys.count >= D3_FX_SYSTEMS)
                return NULL;    // the picture's own entry, as before
            memcpy(d3fxsys.name[d3fxsys.count], lower, len + 1);
            *slot = ++d3fxsys.count;
            return d3fxsys.name[*slot - 1];
        }
        if (!strcmp(d3fxsys.name[*slot - 1], lower))
            return d3fxsys.name[*slot - 1];
    }
    return NULL;
}

/*
===============================================================================

THE BLOODY MELT (2026-12-02)

Matt: "enemies should have a gibbing effect where instead of their bodies
burning up they kind of bloodly melt away. Lets implement that too." A dead
monster burns away in Doom 3 (THE BURN AWAY, vkpt main.c): from the moment
the game sets its shaderParm 7, its skin is eaten away over ~3 s with fire
at the hole's edge, the game's burn_imp smoke system throws smoke, an orange
glow and embers, and the body is removed. With d3_melt 1 it melts instead:
 - it goes from the top down, sinking into its blood (entity_t d3_melt: the
   floor it lies on and its height; pt_d3_melt_height), the edge wet blood
   in place of the fire and the skin ahead of it wet (pt_d3_melt_wet);
 - blood drips off it where it is melting, down to that floor (Doom 3's
   blooddrop, a colour over the view as its blood particles are;
   d3_melt_drips);
 - a pool spreads under it on the floor (Doom 3's bloodpool01_jim as a
   stain: the floor's albedo multiplied toward dark red by the pool's
   shape, R_QUAD_STAIN), staying d3_melt_pool_time seconds after the body
   is gone, then fading;
 - burn_imp's smoke, glow and embers (barrelpoof, rocketbacklit, ember_small)
   near a melting body are left out - the smoke system's particles name no
   system, so by picture and place.
The floor is the map's collision, from the engine (floor_below, API 23): the
map Quake II stands in has none. The timing is the burn's: the game removes
the body when it always did. 0: Doom 3's burn.

===============================================================================
*/

#define D3_MELTS            32
#define D3_MELT_DROPS       512
#define D3_MELT_POOL_GROW   4.0f    // seconds the pool takes to spread
#define D3_MELT_FADE        5.0f    // and to fade, once its time is up
#define D3_MELT_GRAVITY     800.0f
#define D3_MELT_DOWN        3.2f    // seconds the level takes from the top to the floor (the burn's 0.3 a second)
#define D3_MELT_FIRE_LINGER 2.5f    // burn_imp's particles live 2 s

typedef struct {
    bool    used;
    int     entity_num, index;
    float   start;          // game seconds the melt began (its shaderParm 7)
    float   seen;           // game seconds the body was last drawn melting
    vec3_t  mins, maxs;     // its joints' box, last seen
    vec3_t  floor, normal;  // the pool's middle on the floor, and the floor's normal
    float   z0, height;     // the melt's level: the floor, and the body's top above it
    float   radius;         // the pool's full size
    float   angle;          // its turn
    float   drip_time;      // game seconds the drops were made up to
} d3_melt_t;

typedef struct {
    vec3_t  org, vel;
    float   size, floor_z;
} d3_melt_drop_t;

static struct {
    d3_melt_t       melt[D3_MELTS];
    d3_melt_drop_t  drop[D3_MELT_DROPS];
    int             num_drops;
    float           time;           // game seconds of the last scene moved on to
    char            map[MAX_QPATH];
    r_quad_t        quads[D3_MELTS + D3_MELT_DROPS];
    int             num_quads;
    int             fire_hidden;    // burn_imp's quads left out, the last scene
} d3melt;

static void d3_melt_clear(void)
{
    memset(d3melt.melt, 0, sizeof(d3melt.melt));
    d3melt.num_drops = 0;
    d3melt.num_quads = 0;
}

// a new map, or a load (the game's time jumping back, or far on): none kept
static void d3_melt_begin(const d3e_scene_t *scene)
{
    const float now = scene->view.time * 0.001f;
    if (Q_stricmp(d3melt.map, d3.map) || now < d3melt.time || now - d3melt.time > 5.0f) {
        d3_melt_clear();
        Q_strlcpy(d3melt.map, d3.map, sizeof(d3melt.map));
        d3melt.time = now;
    }
}

// joint j of a posed entity, in the world
static void d3_melt_joint(const d3e_entity_t *ent, int j, vec3_t out)
{
    const float *m = ent->joints + j * 12;
    for (int c = 0; c < 3; c++)
        out[c] = ent->origin[c] + m[3] * ent->axis[0][c] + m[7] * ent->axis[1][c] + m[11] * ent->axis[2][c];
}

// a burning monster drawn this scene (entity e): it melts instead
static void d3_melt_note(const d3e_scene_t *scene, const d3e_entity_t *ent, entity_t *e)
{
    if (!d3_melt->integer || ent->kind != D3E_MODEL_MD5 || !ent->joints || ent->num_joints <= 0)
        return;
    const float now = scene->view.time * 0.001f;

    vec3_t mins = { 1e9f, 1e9f, 1e9f }, maxs = { -1e9f, -1e9f, -1e9f }, p;
    for (int j = 0; j < ent->num_joints; j++) {
        d3_melt_joint(ent, j, p);
        for (int c = 0; c < 3; c++) {
            mins[c] = min(mins[c], p[c]);
            maxs[c] = max(maxs[c], p[c]);
        }
    }

    d3_melt_t *m = NULL;
    for (int i = 0; i < D3_MELTS && !m; i++) {
        d3_melt_t *k = &d3melt.melt[i];
        if (k->used && k->entity_num == ent->entity_num && k->index == ent->index)
            m = k;
    }
    if (!m) {
        // a free one, else the pool whose body went longest ago
        for (int i = 0; i < D3_MELTS; i++) {
            d3_melt_t *k = &d3melt.melt[i];
            if (!k->used) {
                m = k;
                break;
            }
            if (!m || k->seen < m->seen)
                m = k;
        }
        memset(m, 0, sizeof(*m));
        m->used = true;
        m->entity_num = ent->entity_num;
        m->index = ent->index;
        m->start = ent->shader_parms[7];
        m->drip_time = now;
        // the floor under its middle, from above its top down past its bottom
        vec3_t from, hit, normal;
        from[0] = (mins[0] + maxs[0]) * 0.5f;
        from[1] = (mins[1] + maxs[1]) * 0.5f;
        from[2] = maxs[2] + 8.0f;
        if (d3.api->floor_below && d3.api->floor_below(from, maxs[2] - mins[2] + 72.0f, hit, normal) &&
            normal[2] > 0.3f) {
            VectorCopy(hit, m->floor);
            VectorCopy(normal, m->normal);
        } else {
            VectorSet(m->floor, from[0], from[1], mins[2] - 4.0f);
            VectorSet(m->normal, 0, 0, 1);
        }
        m->z0 = m->floor[2];
        const float half = max(maxs[0] - mins[0], maxs[1] - mins[1]) * 0.5f;
        m->radius = max(18.0f, min(56.0f, half + 10.0f));
        m->angle = frand() * 2.0f * M_PI;
    }
    m->seen = now;
    VectorCopy(mins, m->mins);
    VectorCopy(maxs, m->maxs);
    // its top only grows: a body settling melts on from where it was
    m->height = max(m->height, max(maxs[2] + 6.0f - m->z0, 8.0f));
    e->d3_melt = true;
    e->d3_melt_z0 = m->z0;
    e->d3_melt_height = m->height;

    // blood running off it where it melts now: the level coming down from
    // its top to the floor in the burn's time
    const float into = now - m->start;
    const float rate = 60.0f * max(d3_melt_drips->value, 0.0f);
    if (rate > 0.0f && into >= 0.0f && into < D3_MELT_DOWN + 0.3f && now > m->drip_time) {
        const float since = min(now - m->drip_time, 0.1f);
        const int count = (int)(since * rate + frand());
        const float front = m->z0 + m->height * (1.0f - min(into / D3_MELT_DOWN, 1.0f));
        for (int k = 0; k < count && d3melt.num_drops < D3_MELT_DROPS; k++) {
            // a joint at the melting level, or as near it as four tries come
            vec3_t at, best;
            float best_z = -1e9f;
            for (int t = 0; t < 4; t++) {
                d3_melt_joint(ent, (int)(frand() * ent->num_joints) % ent->num_joints, at);
                if (best_z < front - 8.0f ? at[2] > best_z : (at[2] >= front - 8.0f && at[2] < best_z)) {
                    VectorCopy(at, best);
                    best_z = at[2];
                }
            }
            d3_melt_drop_t *d = &d3melt.drop[d3melt.num_drops++];
            VectorSet(d->org, best[0] + crand() * 3.0f, best[1] + crand() * 3.0f, best[2] + crand() * 2.0f);
            VectorSet(d->vel, crand() * 25.0f, crand() * 25.0f, frand() * 40.0f - 5.0f);
            d->size = 0.8f + frand() * 1.4f;
            d->floor_z = m->floor[2] + 0.5f;
        }
    }
    m->drip_time = now;
}

// one of burn_imp's particles near a melting body: left out (d3_fx_take)
static bool d3_melt_hides(const d3e_quad_t *in, float now)
{
    if (!d3_melt->integer || in->kind != D3E_QUAD_PARTICLE || !in->image)
        return false;
    const char *base = strrchr(in->image, '/');
    base = base ? base + 1 : in->image;
    if (Q_stricmp(base, "barrelpoof") && Q_stricmp(base, "rocketbacklit") && Q_stricmp(base, "ember_small"))
        return false;
    vec3_t c;
    VectorClear(c);
    for (int k = 0; k < 4; k++)
        VectorAdd(c, in->corner[k], c);
    VectorScale(c, 0.25f, c);
    for (int i = 0; i < D3_MELTS; i++) {
        const d3_melt_t *m = &d3melt.melt[i];
        if (!m->used || now - m->seen > D3_MELT_FIRE_LINGER || now < m->start - 0.1f)
            continue;
        if (c[0] > m->mins[0] - 56 && c[0] < m->maxs[0] + 56 && c[1] > m->mins[1] - 56 && c[1] < m->maxs[1] + 56 &&
            c[2] > m->mins[2] - 32 && c[2] < m->maxs[2] + 96) {
            d3melt.fire_hidden++;
            return true;
        }
    }
    return false;
}

// the drops fallen on, and the drops and the pools as quads, facing the view
// (axis: forward, left, up)
static void d3_melt_frame(const d3e_scene_t *scene)
{
    const float now = scene->view.time * 0.001f;
    const float dt = min(max(now - d3melt.time, 0.0f), 0.1f);
    d3melt.time = now;
    d3melt.num_quads = 0;
    if (!d3_melt->integer) {
        d3_melt_clear();
        return;
    }

    // the drops fall to the floor they came off over, and are gone there
    for (int i = 0; i < d3melt.num_drops; ) {
        d3_melt_drop_t *d = &d3melt.drop[i];
        d->vel[2] -= D3_MELT_GRAVITY * dt;
        VectorMA(d->org, dt, d->vel, d->org);
        if (d->org[2] <= d->floor_z) {
            *d = d3melt.drop[--d3melt.num_drops];
            continue;
        }
        i++;
    }

    // the pools on the floor, spreading as the body goes, fading in the end
    const qhandle_t pool = d3_fx_image("textures/decals/bloodpool01_jim");
    const float keep = max(d3_melt_pool_time->value, 0.0f);
    for (int i = 0; i < D3_MELTS; i++) {
        d3_melt_t *m = &d3melt.melt[i];
        if (!m->used)
            continue;
        float alpha = 1.0f;
        if (now - m->seen > keep) {
            alpha = 1.0f - (now - m->seen - keep) / D3_MELT_FADE;
            if (alpha <= 0.0f) {
                m->used = false;
                continue;
            }
        }
        if (!pool)
            continue;
        float g = min(max((now - m->start) / D3_MELT_POOL_GROW, 0.0f), 1.0f);
        g = g * g * (3.0f - 2.0f * g);
        const float r = m->radius * (0.2f + 0.8f * g);
        // two ways along the floor, turned by its angle
        vec3_t s, t, ref = { 1, 0, 0 };
        if (fabsf(m->normal[0]) > 0.9f)
            VectorSet(ref, 0, 1, 0);
        CrossProduct(m->normal, ref, s);
        VectorNormalize(s);
        CrossProduct(m->normal, s, t);
        vec3_t a, b, mid;
        const float cs = cosf(m->angle) * r, sn = sinf(m->angle) * r;
        for (int c = 0; c < 3; c++) {
            a[c] = s[c] * cs + t[c] * sn;
            b[c] = t[c] * cs - s[c] * sn;
        }
        VectorMA(m->floor, 0.3f, m->normal, mid);
        r_quad_t *q = &d3melt.quads[d3melt.num_quads++];
        memset(q, 0, sizeof(*q));
        // the picture's (0, 1), (0, 0), (1, 0), (1, 1) corners
        for (int c = 0; c < 3; c++) {
            q->corner[0][c] = mid[c] - a[c] - b[c];
            q->corner[1][c] = mid[c] - a[c] + b[c];
            q->corner[2][c] = mid[c] + a[c] + b[c];
            q->corner[3][c] = mid[c] + a[c] - b[c];
        }
        q->image = pool;
        q->rgba = (77u << 24) | (6u << 16) | (5u << 8) | 0xffu;     // the floor times dark red, linear
        q->alpha = alpha;
        q->blend = DECAL_DARKEN;
        q->flags = R_QUAD_FILTER | R_QUAD_STAIN;
    }

    // the drops: blood, a colour over the view (as Doom 3's blood particles,
    // R_QUAD_COLOR), drawn long along their fall
    const qhandle_t drop = d3melt.num_drops ? d3_fx_image("textures/particles/blooddrop") : 0;
    if (!drop)
        return;
    const float *fwd = scene->view.axis[0], *left = scene->view.axis[1], *up = scene->view.axis[2];
    const float bright = max(0.0f, d3_fx_blend_bright->value);
    const byte b8 = d3_fx_byte(bright);
    for (int i = 0; i < d3melt.num_drops && d3melt.num_quads < D3_MELTS + D3_MELT_DROPS; i++) {
        const d3_melt_drop_t *d = &d3melt.drop[i];
        vec3_t a, b, along;
        VectorScale(left, d->size, a);
        VectorScale(up, d->size, b);
        VectorMA(d->vel, -DotProduct(d->vel, fwd), fwd, along);
        const float len = VectorNormalize(along);
        if (len > 1.0f) {
            VectorScale(along, d->size * (1.0f + len / 250.0f), b);
            CrossProduct(fwd, along, a);
            VectorNormalize(a);
            VectorScale(a, d->size, a);
        }
        r_quad_t *q = &d3melt.quads[d3melt.num_quads++];
        memset(q, 0, sizeof(*q));
        for (int c = 0; c < 3; c++) {
            q->corner[0][c] = d->org[c] - a[c] - b[c];
            q->corner[1][c] = d->org[c] - a[c] + b[c];
            q->corner[2][c] = d->org[c] + a[c] + b[c];
            q->corner[3][c] = d->org[c] + a[c] - b[c];
        }
        q->image = drop;
        q->rgba = ((uint32_t)b8 << 24) | ((uint32_t)b8 << 16) | ((uint32_t)b8 << 8) | 0xffu;
        q->alpha = 1.0f;
        q->blend = DECAL_BLEND;
        q->flags = R_QUAD_COLOR;
    }
}

/* THE SENTRY'S LENS FLARE (Matt, 2026-12-06, enpro): "can we not draw the fake
   lens flare, it z fights with the body and looks cheesy anyway". The
   flashlight's flare (models/items/flashlight/flare: deform sprite, blend add,
   def/weapon_flashlight.def) is a quad turned to the view at the sentry's head,
   and it cuts into the head. Doom 3's spot light is the light editor's now
   (lightedit.c CARRIED LIGHTS). Only the sentry's flare is left out, picked by
   distance from its "light" joint. The player's flashlight is unchanged.
   d3_sentry_flare 1 (live): drawn as Doom 3 drew it. */
#define D3_SENTRY_MODEL         "models/md5/monsters/sentry/sentry.md5mesh"
#define D3_SENTRY_FLARES        8
#define D3_SENTRY_FLARE_REACH   24.0f

static cvar_t   *d3_sentry_flare;

static bool d3_sentry_flare_hidden(const d3e_quad_t *in, const vec3_t *lights, int num_lights)
{
    if (in->kind != D3E_QUAD_DEFORM || (in->flags & D3E_QUADF_WEAPON) || !in->image ||
        Q_stricmp(in->image, "models/items/flashlight/flare"))
        return false;
    vec3_t centre = { 0, 0, 0 };
    for (int k = 0; k < 4; k++)
        VectorAdd(centre, in->corner[k], centre);
    VectorScale(centre, 0.25f, centre);
    for (int i = 0; i < num_lights; i++)
        if (DistanceSquared(centre, lights[i]) < D3_SENTRY_FLARE_REACH * D3_SENTRY_FLARE_REACH)
            return true;
    return false;
}

// the scene's quads as the renderer's, once a scene; its vents', fire jets'
// and lost souls' particles kept apart, drawn only where Flow will not have
// them (CL_D3_RenderView)
static void d3_fx_take(const d3e_scene_t *scene)
{
    if (scene->frame == d3fx.frame)
        return;
    d3fx.frame = scene->frame;
    d3fx.num = 0;
    d3fx.num_weapon = 0;
    d3fx.num_holo = 0;
    d3fx.deformed = 0;
    d3melt.fire_hidden = 0;
    d3_fx_rockets(scene);
    d3_flying_take(scene);
    d3_steam_take(scene);
    d3_soul_take(scene);
    if (!scene->quads)
        return;

    // where each sentry's flashlight is (THE SENTRY'S LENS FLARE)
    vec3_t sentry_lights[D3_SENTRY_FLARES], sentry_axes[D3_SENTRY_FLARES][3];
    const int num_sentry_lights = d3_sentry_flare->integer ? 0 :
        CL_D3_JointPoses(D3_SENTRY_MODEL, NULL, "light", sentry_lights, sentry_axes, D3_SENTRY_FLARES);

    for (int i = 0; i < scene->num_quads && d3fx.num < D3_MAX_QUADS; i++) {
        const d3e_quad_t *in = &scene->quads[i];
        if ((in->flags & D3E_QUADF_SURFACE) && !d3_holograms->integer)
            continue;       // its model is drawn (THE HOLOGRAMS)
        if (d3_fx_rocket_replaced(in, scene->view.time))
            continue;       // Flow's fireball burns in its place (D3 ROCKETS AS FLOW)
        if (d3_flying_hides(in)) {
            d3flying.hidden++;
            continue;       // a flying rocket's exhaust or trail, its fire Flow's (ROCKETS' FIRE IN FLIGHT)
        }
        if (num_sentry_lights && d3_sentry_flare_hidden(in, sentry_lights, num_sentry_lights))
            continue;       // the sentry's lens flare (THE SENTRY'S LENS FLARE)
        if (d3_melt_hides(in, scene->view.time * 0.001f))
            continue;       // a melting body's burn smoke and embers (THE BLOODY MELT)
        if (d3_soul_smoke_hidden(in)) {
            d3soul.smoke_hidden++;
            continue;       // a lost soul's smoke trail, its fire Flow's (LOST SOULS' FIRE)
        }
        /* HEAT HAZE (API 20; Matt, 2026-11-29: "Doom3 has an effect that shows
           something is hot if the air around is kind of wavy", "I was thinking
           bending the primary rays"): not drawn - the renderer bends the eye's
           rays through it (R_QUAD_HAZE; vkpt transparency.c vkpt_haze_fill_ubo,
           primary_rays.rgen bend_through_haze, pt_heat_haze). Its normal map and
           mask are numbers, loaded linear. */
        if (in->blend == D3E_QUAD_HAZE) {
            const qhandle_t normals = d3_fx_image_as(in->image, true);
            if (!normals) {
                d3fx.skipped++;
                continue;
            }
            r_quad_t *out = &d3fx.list[d3fx.num++];
            memset(out, 0, sizeof(*out));
            memcpy(out->corner, in->corner, sizeof(out->corner));
            out->image = normals;
            out->mask = in->mask && *in->mask ? d3_fx_image_as(in->mask, true) : 0;
            memcpy(out->haze, in->haze, sizeof(out->haze));
            out->flags = R_QUAD_HAZE;
            if (in->flags & D3E_QUADF_ST) {
                out->flags |= R_QUAD_ST;
                memcpy(out->st, in->st, sizeof(out->st));
            }
            out->rgba = 0xffffffffu;
            out->alpha = 1.0f;
            out->blend = DECAL_ADD;
            continue;
        }
        const qhandle_t image = d3_fx_image(in->image);
        if (!image) {
            d3fx.skipped++;
            continue;
        }
        r_quad_t *out = &d3fx.list[d3fx.num];
        const d3_steam_decl_t *steam = NULL;
        int soul = -1;
        if (d3steam.num_quads < D3_STEAM_QUADS && (steam = d3_steam_quad(in)) != NULL) {
            // a vent's (VENT STEAM): drawn unless Flow takes the vent
            const int q = d3steam.num_quads++;
            d3steam.quad_decl[q] = steam;
            VectorClear(d3steam.centre[q]);
            for (int k = 0; k < 4; k++)
                VectorAdd(d3steam.centre[q], in->corner[k], d3steam.centre[q]);
            VectorScale(d3steam.centre[q], 0.25f, d3steam.centre[q]);
            out = &d3steam.quads[q];
        } else if ((soul = d3_soul_quad(in)) >= 0) {
            // a lost soul's flame (LOST SOULS' FIRE): drawn unless Flow has its fire
            const int q = d3soul.num_quads++;
            d3soul.quad_soul[q] = soul;
            out = &d3soul.quads[q];
        } else
            d3fx.num++;
        memcpy(out->corner, in->corner, sizeof(out->corner));
        // nearer the view by its decl's depthHack (A PARTICLE'S DEPTH HACK):
        // a shot's blood out of the body it starts in. Not a vent's steam, and
        // not on the gun (moved to the drawn gun below)
        if (in->kind == D3E_QUAD_PARTICLE && !steam && !(in->flags & D3E_QUADF_WEAPON))
            d3_fx_pull(out->corner, scene->view.origin, in->depth_hack * d3_fx_depth_hack->value);
        out->image = image;
        out->system = NULL;
        // its corners' own texture coordinates (API 14): a frame of a strip
        out->flags = 0;
        if (in->flags & D3E_QUADF_ST) {
            out->flags = R_QUAD_ST | ((in->flags & D3E_QUADF_CLAMP) ? R_QUAD_CLAMP : 0);
            memcpy(out->st, in->st, sizeof(out->st));
        }
        if (in->kind == D3E_QUAD_DEFORM)
            d3fx.deformed++;
        // a hologram's, seen from its front only (THE HOLOGRAMS)
        if ((in->flags & D3E_QUADF_FRONT) && out == &d3fx.list[d3fx.num - 1] && d3fx.num_holo < D3_MAX_HOLO) {
            d3fx.holo_index[d3fx.num_holo] = d3fx.num - 1;
            d3fx.holo_image[d3fx.num_holo++] = image;
        }
        // on the view weapon: moved with the gun every frame (CL_D3_RenderView)
        if ((in->flags & D3E_QUADF_WEAPON) && out == &d3fx.list[d3fx.num - 1] &&
            d3fx.num_weapon < D3_MAX_WEAPON_QUADS) {
            const int w = d3fx.num_weapon++;
            d3fx.weapon_index[w] = d3fx.num - 1;
            d3fx.weapon_image[w] = image;
            memcpy(d3fx.weapon_corner[w], in->corner, sizeof(in->corner));
        }
        /* A BLENDED PARTICLE IS A COLOUR, NOT A LIGHT: dust, or smoke not taken
           as gas, laid over the view at its alpha (R_QUAD_COLOR; the sprite
           path drew it as a glow - mars_city1's red-brown mc_blowdust came out
           white puffs 13 times as bright as the sky behind them, 11-29). Its
           colour times d3_fx_blend_bright (live; the shader takes it to the
           2.2). Added glows and decals stay. */
        float bright = 1.0f;
        if (in->kind == D3E_QUAD_PARTICLE && in->blend == D3E_QUAD_BLEND && d3_fx_blend_color->integer) {
            out->flags |= R_QUAD_COLOR;
            bright = max(0.0f, d3_fx_blend_bright->value);
        }
        out->rgba = ((uint32_t)d3_fx_byte(in->color[0] * bright) << 24) |
                    ((uint32_t)d3_fx_byte(in->color[1] * bright) << 16) |
                    ((uint32_t)d3_fx_byte(in->color[2] * bright) << 8) | 0xffu;
        // an added or darkening one carries its fade in its colour; a blended
        // one in its alpha
        switch (in->blend) {
        case D3E_QUAD_ADD:
            out->blend = DECAL_ADD;
            out->alpha = 1.0f;
            /* an added particle - fire, sparks - drawn as Doom 3 added it, by
               its picture's material: brightness, tint, the light it casts,
               hidden ('mat' on it; vkpt transparency.c EFFECT MATERIALS).
               Matt, 2026-11-30, the pipe fire: "not emissive and I am unable
               to edit it the material editor so it looks wrong". Not a spark
               system's: the sparks keep the look and the light they were
               given on 11-29 (EMISSIVE SPARKS, below) */
            if (in->kind == D3E_QUAD_PARTICLE && !d3_fx_spark(in)) {
                out->flags |= R_QUAD_FX;
                // and its system's entry for the picture (AN EFFECT'S OWN ENTRY)
                out->system = d3_fx_system_name(in->system);
            }
            /* A GUN'S FLASH IS AN EFFECT TOO (Matt, 2026-12-05, a Z-Sec's
               machine-gun flash: "I want to override this muzzle flash
               texture so it's emissive. I can't select it in the material
               editor", "I need to be able to mark it is_light and tweak the
               emissive_factor, light_factor and default_radiance"). A world
               gun's flash - machinegun_mflash: "deform sprite", added - came
               as a deform quad, drawn the generic way (2000 times the
               exposure) with no material of its own, so 'mat' had nothing to
               pick or tune. Now an added deform quad is an effect as an added
               particle is: drawn as Doom 3 added it, and its picture's
               material ("doom3/textures/particles/pistol_mflash_strip") takes
               'mat' at the crosshair (vkpt transparency.c A FLASH UNDER THE
               CROSSHAIR). Not the gun in your hands: it moves with the view
               and has its own muzzle light. d3_fx_deform 0 (live): as before. */
            else if (in->kind == D3E_QUAD_DEFORM && !(in->flags & D3E_QUADF_WEAPON) &&
                     (d3_fx_deform->integer || (in->flags & D3E_QUADF_SURFACE))) {
                out->flags |= R_QUAD_FX;
                if (in->flags & D3E_QUADF_SURFACE)
                    out->flags |= R_QUAD_NO_LIGHT;
                out->system = NULL;
            }
            break;
        case D3E_QUAD_BLEND:
            out->blend = DECAL_BLEND;
            out->alpha = max(0.0f, min(1.0f, in->color[3]));
            break;
        default:
            out->blend = DECAL_DARKEN;
            out->alpha = 1.0f;
            break;
        }
        /* EMISSIVE SPARKS (Matt, 2026-11-29: "these spark particles should
           give off light", "Can we make the sparks emissive?"): an added
           particle of a spark system (sparks.prt, the broken lamps' fx/sparks)
           lights what is round it, at its colour (R_QUAD_EMIT; vkpt
           transparency.c vkpt_build_quad_lights, pt_spark_lights). */
        if (in->kind == D3E_QUAD_PARTICLE && in->blend == D3E_QUAD_ADD && d3_fx_spark(in) &&
            d3_fx_spark_emit->integer)
            out->flags |= R_QUAD_EMIT;
    }
}

/*
WOUNDS (API 21, d3e_wound_t). Matt, 2026-12-01: "I believe doom3 monsters
get blood spots on the actual monster where you shoot them. That should be
implemented." Doom 3 projects one onto the body a shot hits (the damage
def's mtr_wound_flesh: textures/decals/hurt02, 20 units across, along the
shot through the whole body - GL_DST_COLOR GL_ZERO, what is under it times
the picture: a dark hole in a reddened ring). The engine gives each wound's
triangles as the .md5mesh's own vertices with their (s, t) in it; here they
are put on the body's pose as it is drawn this frame - its joints, smoothed
or not (e.joints), skinned as the renderer skins it (MD5_SkinVertices, the
GL renderer's own) - so the wound stays on the skin as the body moves, and
laid D3_WOUND_LIFT off it toward the view as a quad of the sprite pass, its
last corner doubled. A wound multiplies (R_QUAD_FILTER): the renderer puts
it on the albedo of the skin under it, as the blood splats' darkening is
(pt_decal_filter). d3_wounds 0: none (live).
*/
#define D3_MAX_WOUND_QUADS  4096
#define D3_MAX_WOUND_POSES  1024
#define D3_WOUND_LIFT       0.3f

/*
HOLES IN A SKIN SUIT. Matt, 2026-12-15, of the revenant's skin (revenant2,
translucent in Doom 3, drawn solid here because "it looks better not
transparent"): "It would be cool if it could lose skin as it takes damage",
"or just where ever you hit it the skin disapears where the bullet holes are",
"Instead of a blood decal could we just create a patch of transparency on the
skin suit?" Doom 3 put no wound on the suit - no overlay on a translucent
surface without forceOverlays (Material.cpp) - but on the bones under it
(revenant: forceOverlays), each wound a parallel projection along the shot
whose image's middle, (s, t) (0.5, 0.5), is where the shot crossed that
surface (idEntity::ProjectOverlay; its (s, t) run 1 across its size, 20 units
for hurt02). So each wound triangle holding (0.5, 0.5) gives a hole there, on
the body as drawn this frame: a capsule from just under the bone out along its
face (its corners' skinned normals) d3_suit_hole_depth units - past the suit
over it, wherever that lies - d3_suit_hole_size of the wound's half-width
round (its size: the smaller stretch of its (s, t) on that triangle, which a
slant only lengthens). Two within half a radius are one. The renderer cuts each
of the body's skin-suit meshes through them (entity_t.d3_holes; vkpt main.c
d3_holes_instance, masked_test.h), for every ray, so light comes through as
the eye sees through; the blood on the bone under it is the wound's own. Only
a model that wears a suit (d3_modal_t.suit) and only while its wounds last -
Doom 3 keeps 16 a material, and takes them all when the body burns, as the
suit goes then (PARTS DRAWN ONLY WHILE ALIVE). d3_suit_holes 0 (live): the
suit whole, as before.
*/
#define D3_MAX_HOLES        256     // the frame's: vkpt MAX_D3_HOLES
#define D3_HOLES_PER_BODY   32      // vkpt D3_HOLES_PER_INSTANCE
#define D3_HOLE_FLOATS      8

static struct {
    float       list[D3_MAX_HOLES][D3_HOLE_FLOATS];
    int         num;
} d3holes;

static cvar_t   *d3_suit_holes;         // 1: a skin suit has holes where its body was hit; 0 whole
static cvar_t   *d3_suit_hole_size;     // a hole's radius against its wound's half-width: 1 = the decal's size
static cvar_t   *d3_suit_hole_depth;    // how far out from the bone a hole reaches, units

/* wound triangle (p, vn: its corners in the world and their normals; st its
   image's coordinates) holding its image's middle: a hole there, for the body
   whose holes start at `first` */
static void d3_hole_add(const vec3_t p[3], const vec3_t vn[3], const float st[3][2], int first)
{
    // (0.5, 0.5) in the triangle's (s, t)
    const float e1s = st[1][0] - st[0][0], e1t = st[1][1] - st[0][1];
    const float e2s = st[2][0] - st[0][0], e2t = st[2][1] - st[0][1];
    const float det = e1s * e2t - e2s * e1t;
    if (fabsf(det) < 1e-8f)
        return;
    const float cs = 0.5f - st[0][0], ct = 0.5f - st[0][1];
    const float l1 = (cs * e2t - e2s * ct) / det, l2 = (e1s * ct - cs * e1t) / det, l0 = 1.0f - l1 - l2;
    const float eps = -0.01f;
    if (l0 < eps || l1 < eps || l2 < eps)
        return;

    vec3_t centre, n, e1, e2, ps, pt;
    for (int k = 0; k < 3; k++) {
        centre[k] = l0 * p[0][k] + l1 * p[1][k] + l2 * p[2][k];
        n[k] = l0 * vn[0][k] + l1 * vn[1][k] + l2 * vn[2][k];
    }
    // its size: (s, t) to the world on this triangle, its smaller stretch
    VectorSubtract(p[1], p[0], e1);
    VectorSubtract(p[2], p[0], e2);
    for (int k = 0; k < 3; k++) {
        ps[k] = (e2t * e1[k] - e1t * e2[k]) / det;
        pt[k] = (e1s * e2[k] - e2s * e1[k]) / det;
    }
    const float a = DotProduct(ps, ps), b = DotProduct(ps, pt), c = DotProduct(pt, pt);
    const float small = 0.5f * ((a + c) - sqrtf(max((a - c) * (a - c) + 4.0f * b * b, 0.0f)));
    const float size = sqrtf(max(small, 0.0f));
    const float radius = max(d3_suit_hole_size->value, 0.0f) * 0.5f * size;
    if (radius < 0.25f || radius > 64.0f)
        return;
    // out along its face: the corners' normals, else the triangle's toward them
    if (VectorNormalize(n) < 0.5f) {
        vec3_t sum;
        VectorAdd(vn[0], vn[1], sum);
        VectorAdd(sum, vn[2], sum);
        CrossProduct(e1, e2, n);
        if (VectorNormalize(n) < 1e-6f)
            return;
        if (DotProduct(n, sum) < 0)
            VectorInverse(n);
    }
    // one already here
    for (int h = first; h < d3holes.num; h++) {
        const float *o = d3holes.list[h];
        vec3_t d = { centre[0] - (o[0] + o[4] / max(d3_suit_hole_depth->value + 1.0f, 1.0f)),
                     centre[1] - (o[1] + o[5] / max(d3_suit_hole_depth->value + 1.0f, 1.0f)),
                     centre[2] - (o[2] + o[6] / max(d3_suit_hole_depth->value + 1.0f, 1.0f)) };
        if (DotProduct(d, d) < 0.25f * radius * radius)
            return;
    }
    if (d3holes.num >= D3_MAX_HOLES || d3holes.num - first >= D3_HOLES_PER_BODY)
        return;
    const float depth = max(d3_suit_hole_depth->value, 0.0f);
    float *h = d3holes.list[d3holes.num++];
    VectorMA(centre, -1.0f, n, h);          // from just under the bone
    h[3] = radius;
    VectorScale(n, depth + 1.0f, h + 4);    // out past the suit
    h[7] = 0.0f;
}

static struct {
    r_quad_t    quads[D3_MAX_WOUND_QUADS];
    int         num;
    int         next;                           // the scene's next wound: they come in entity order
    float       pose[D3_MAX_WOUND_POSES * 12];  // R_ComputeIQMTransforms' bone matrices
} d3wound;

static void d3_wounds_begin(void)
{
    d3wound.num = 0;
    d3wound.next = 0;
    d3holes.num = 0;
}

static void d3_wounds_put(const d3e_wound_t *list, int count, entity_t *e, bool suit);

// scene entity i's wounds, on its pose as drawn (e), and the holes in its
// skin suit they make (HOLES IN A SKIN SUIT)
static void d3_wounds_add(const d3e_scene_t *scene, int i, entity_t *e)
{
    // past those of the entities not drawn before it
    while (d3wound.next < scene->num_wounds && scene->wounds[d3wound.next].entity < i)
        d3wound.next++;
    const int first = d3wound.next;
    while (d3wound.next < scene->num_wounds && scene->wounds[d3wound.next].entity == i)
        d3wound.next++;
    const char *model = scene->entities[i].model;
    d3_wounds_put(scene->wounds + first, d3wound.next - first, e, model && *model && d3_modal_for(model)->suit);
}

// wounds on the body drawn as e (its pose, place and turn)
static void d3_wounds_put(const d3e_wound_t *list, int count, entity_t *e, bool suit)
{
    e->d3_holes = NULL;
    e->d3_num_holes = 0;
    const bool marks = d3_wounds->integer != 0;
    // a body that wears a skin suit, not yet burning (HOLES IN A SKIN SUIT)
    const bool holes = suit && d3_suit_holes->integer && !e->d3_burning;
    if (count <= 0 || (!marks && !holes) || !e->joints)
        return;
    const int first_hole = d3holes.num;

    const model_t *model = MOD_ForHandle(e->model);
    const iqm_model_t *iqm = model ? model->iqmData : NULL;
    if (!iqm || !iqm->positions || !iqm->meshes || iqm->num_poses > D3_MAX_WOUND_POSES ||
        !R_ComputeIQMTransforms(iqm, e, d3wound.pose))
        return;
    // model space is X forward, Y left, Z up (entities.c CL_ModelToWorld)
    vec3_t f, r, u;
    AngleVectors(e->angles, f, r, u);
    const float scale = e->scale ? e->scale : 1.0f;

    for (int w = 0; w < count; w++) {
        if ((!marks || d3wound.num >= D3_MAX_WOUND_QUADS) && !holes)
            break;
        const d3e_wound_t *in = &list[w];
        if (in->mesh < 0 || in->mesh >= (int)iqm->num_meshes)
            continue;
        const iqm_mesh_t *mesh = &iqm->meshes[in->mesh];
        vec3_t p[3], vn[3];
        bool ok = true;
        for (int k = 0; k < 3 && ok; k++) {
            if (in->vert[k] < 0 || (uint32_t)in->vert[k] >= mesh->num_vertexes) {
                ok = false;
                break;
            }
            vec3_t local, local_n;
            MD5_SkinVertices(iqm, d3wound.pose, mesh->first_vertex + in->vert[k], 1, local, local_n);
            VectorScale(local, scale, local);
            VectorCopy(e->origin, p[k]);
            VectorMA(p[k],  local[0], f, p[k]);
            VectorMA(p[k], -local[1], r, p[k]);
            VectorMA(p[k],  local[2], u, p[k]);
            VectorScale(f, local_n[0], vn[k]);
            VectorMA(vn[k], -local_n[1], r, vn[k]);
            VectorMA(vn[k],  local_n[2], u, vn[k]);
        }
        if (!ok)
            continue;
        // the hole in the suit over it, at its middle (HOLES IN A SKIN SUIT)
        if (holes) {
            vec3_t vnu[3];
            for (int k = 0; k < 3; k++) {
                VectorCopy(vn[k], vnu[k]);
                VectorNormalize(vnu[k]);
            }
            d3_hole_add(p, vnu, in->st, first_hole);
        }
        if (!marks || d3wound.num >= D3_MAX_WOUND_QUADS)
            continue;
        const qhandle_t image = d3_fx_image(in->image);
        if (!image)
            continue;
        // off the skin, toward the side the view sees
        vec3_t a, b, n, mid, to;
        VectorSubtract(p[1], p[0], a);
        VectorSubtract(p[2], p[0], b);
        CrossProduct(a, b, n);
        if (VectorNormalize(n) < 1e-6f)
            continue;
        VectorAdd(p[0], p[1], mid);
        VectorAdd(mid, p[2], mid);
        VectorScale(mid, 1.0f / 3.0f, mid);
        VectorSubtract(cl.refdef.vieworg, mid, to);
        if (DotProduct(n, to) < 0)
            VectorInverse(n);

        /* Each corner off the skin along ITS OWN normal (the vertex's, skinned
           and welded smooth: model_md5.c, outward - measured 12-01, 91% of
           h2's head and 71-75% of whole bodies point away from the middle),
           so the triangles of a wound that share a corner share its lifted
           point too. Lifted along each triangle's own normal, neighbours on a
           curve parted along every shared edge - a ray through the crack
           met the bare skin, untinted - and crossed in hollows (tinted
           twice): the body's triangles drawn in light lines over every wound
           (Matt, 12-01: "I can see the triangles on the model"). A vertex
           with no normal, or one pointing away from the side the view sees
           of its triangle, keeps the triangle's. */
        vec3_t lift[3];
        for (int k = 0; k < 3; k++) {
            if (VectorNormalize(vn[k]) > 0.5f && DotProduct(vn[k], n) > 0.0f)
                VectorCopy(vn[k], lift[k]);
            else
                VectorCopy(n, lift[k]);
        }

        r_quad_t *q = &d3wound.quads[d3wound.num++];
        memset(q, 0, sizeof(*q));
        for (int k = 0; k < 4; k++) {
            const int c = min(k, 2);
            // and past a smoothed head's curve (model_md5.c MD5_TessellateHeads)
            VectorMA(p[c], D3_WOUND_LIFT + mesh->bulge * scale, lift[c], q->corner[k]);
            q->st[k][0] = in->st[c][0];
            q->st[k][1] = in->st[c][1];
        }
        q->image = image;
        q->flags = R_QUAD_ST | ((in->flags & D3E_QUADF_CLAMP) ? R_QUAD_CLAMP : 0);
        q->rgba = ((uint32_t)d3_fx_byte(in->color[0]) << 24) | ((uint32_t)d3_fx_byte(in->color[1]) << 16) |
                  ((uint32_t)d3_fx_byte(in->color[2]) << 8) | 0xffu;
        q->alpha = 1.0f;
        switch (in->blend) {
        case D3E_QUAD_FILTER:
            q->blend = DECAL_DARKEN;
            q->flags |= R_QUAD_FILTER;
            break;
        case D3E_QUAD_ADD:
            q->blend = DECAL_ADD;
            break;
        case D3E_QUAD_BLEND:
            q->blend = DECAL_BLEND;
            q->alpha = max(0.0f, min(1.0f, in->color[3]));
            break;
        default:
            q->blend = DECAL_DARKEN;
            break;
        }
    }
    // its holes, this frame's (HOLES IN A SKIN SUIT)
    if (d3holes.num > first_hole) {
        e->d3_holes = d3holes.list[first_hole];
        e->d3_num_holes = d3holes.num - first_hole;
    }
}

/*
THE EYES, MEASURED ("d3_eyes", once). Matt, 2026-12-03, 12-05, 12-06: the
player's eyes white, no iris - in photo mode, and "it's in reflections too".
Offline, the .md5mesh, its materials, images and the mirror split all check
out, and the engine's poses headless give a centred iris; what the game draws
was never measured. For each Doom 3 eye on the next scene's bodies, drawn as
they are (their joints, smoothed or not), this does what the renderer does
and prints it: the pieces the loader finds (vkpt models.c d3_eyeball_texcoords
- three, or no iris at all), and where the iris lands on the eyeball laid on
from the posed markers (instance_geometry.comp d3_eye, pt_d3_eye_project 1)
and from the bind pose (0): the eyeball's span in the image, and the image's
middle - the pupil - on it or not.
*/
static int d3_eyes_pending;     // scenes left to measure

static void D3_Eyes_f(void)
{
    if (!CL_D3_Active()) {
        Com_Printf("d3_eyes: no Doom 3 game is running\n");
        return;
    }
    d3_eyes_pending = 1;
}

// the middle of three corners' bounds (Doom 3's island bounds.GetCenter())
static void d3_eye_mid(const float *p0, const float *p1, const float *p2, vec3_t mid)
{
    for (int k = 0; k < 3; k++)
        mid[k] = 0.5f * (min(min(p0[k], p1[k]), p2[k]) + max(max(p0[k], p1[k]), p2[k]));
}

static int d3_eye_root(int *parent, int v)
{
    while (parent[v] != v)
        v = parent[v] = parent[parent[v]];
    return v;
}

// the iris laid on the eyeball (piece) from marker triangles o and f, corners
// at pos (mesh local): the eyeball's span in the image and its middle's place
static void d3_eye_lay(const float *pos, const int *tris, const int *piece_of, int eyeball, int numtris,
                       int o, int f, const float scale[2], const char *what)
{
    const int *ot = tris + o * 3, *ft = tris + f * 3;
    vec3_t origin, focus, dir, v1, v2, up, side, centre = { 0, 0, 0 };
    d3_eye_mid(pos + ot[0] * 3, pos + ot[1] * 3, pos + ot[2] * 3, origin);
    d3_eye_mid(pos + ft[0] * 3, pos + ft[1] * 3, pos + ft[2] * 3, focus);
    VectorSubtract(focus, origin, dir);
    const float reach = VectorNormalize(dir);
    VectorSubtract(pos + ot[1] * 3, pos + ot[2] * 3, v1);
    VectorSubtract(pos + ot[0] * 3, pos + ot[2] * 3, v2);
    VectorNormalize(v1);
    VectorNormalize(v2);
    CrossProduct(v1, v2, up);
    CrossProduct(up, dir, side);
    VectorMA(up, -DotProduct(up, dir), dir, up);
    VectorMA(side, -DotProduct(side, dir), dir, side);
    VectorNormalize(up);
    VectorNormalize(side);

    float lo[2] = { 1e9f, 1e9f }, hi[2] = { -1e9f, -1e9f };
    int corners = 0;
    for (int t = 0; t < numtris; t++) {
        if (piece_of[t] != eyeball)
            continue;
        for (int k = 0; k < 3; k++) {
            const float *p = pos + tris[t * 3 + k] * 3;
            vec3_t local;
            VectorSubtract(p, origin, local);
            const float st[2] = { 0.5f + scale[0] * DotProduct(local, up), 0.5f + scale[1] * DotProduct(local, side) };
            for (int j = 0; j < 2; j++) {
                lo[j] = min(lo[j], st[j]);
                hi[j] = max(hi[j], st[j]);
            }
            VectorAdd(centre, p, centre);
            corners++;
        }
    }
    if (!corners)
        return;
    VectorScale(centre, 1.0f / corners, centre);
    vec3_t facing;
    VectorSubtract(centre, origin, facing);
    VectorNormalize(facing);
    const float cosine = max(-1.0f, min(1.0f, DotProduct(facing, dir)));
    const float off = RAD2DEG(acosf(cosine));
    const bool pupil = lo[0] <= 0.5f && hi[0] >= 0.5f && lo[1] <= 0.5f && hi[1] >= 0.5f;
    // where pt_d3_eye_keep puts the pupil in the opening (instance_geometry.comp d3_eye)
    const float keep = Cvar_VariableValue("pt_d3_eye_keep");
    char kept[64] = "";
    if (keep > 0.0f) {
        float at[2];
        for (int j = 0; j < 2; j++) {
            const float margin = min(keep, (hi[j] - lo[j]) * 0.5f);
            at[j] = max(lo[j] + margin, min(hi[j] - margin, 0.5f));
        }
        Q_snprintf(kept, sizeof(kept), "; kept at s %.2f t %.2f", at[0], at[1]);
    }
    Com_Printf("    %s: eyeball spans s %.2f..%.2f, t %.2f..%.2f - pupil %s; looks %.0f deg off its facing, focus %.1f u away%s\n",
               what, lo[0], hi[0], lo[1], hi[1], pupil ? "ON it" : "OFF it", off, reach, kept);
}

// the eyes of body e (drawn so), if it has any (THE EYES, MEASURED)
static void d3_eyes_measure(const entity_t *e, const d3e_entity_t *ent)
{
    static float pose[D3_MAX_WOUND_POSES * 12];
    const model_t *model = MOD_ForHandle(e->model);
    const iqm_model_t *iqm = model ? model->iqmData : NULL;
    if (!iqm || !iqm->positions || !iqm->meshes || !iqm->indices)
        return;
    bool posed = e->joints && iqm->num_poses <= D3_MAX_WOUND_POSES && R_ComputeIQMTransforms(iqm, e, pose);
    bool named = false;

    for (uint32_t m = 0; m < iqm->num_meshes; m++) {
        const iqm_mesh_t *mesh = &iqm->meshes[m];
        char name[MAX_QPATH * 2];
        Q_concat(name, sizeof(name), d3.game, "/", mesh->material);
        const d3material_t *d3m = D3Material_Find(name);
        if (!d3m || !d3m->eyeball || !mesh->num_triangles || !mesh->num_vertexes)
            continue;
        if (!named) {
            Com_Printf("d3_eyes: %s (entity %d)%s%s, %d joints given, %u in the model%s\n", ent->model, ent->entity_num,
                       (e->flags & RF_VIEWERMODEL) ? ", your own (seen only in reflections)" : "",
                       (ent->flags & D3E_ENT_NOT_IN_VIEW) && !(e->flags & RF_VIEWERMODEL) ? ", your own (photo mode's camera)" : "",
                       e->num_joints, iqm->num_joints, posed ? "" : " - NOT POSED (bind pose)");
            named = true;
        }
        const int nt = (int)mesh->num_triangles, nv = (int)mesh->num_vertexes;
        int *tris = Z_Malloc(sizeof(int) * 3 * nt);
        int *parent = Z_Malloc(sizeof(int) * nv);
        int *piece_of = Z_Malloc(sizeof(int) * nt);
        float *bind = Z_Malloc(sizeof(float) * 3 * nv);
        float *now = Z_Malloc(sizeof(float) * 3 * nv);
        // mesh local, winding reversed, as the renderer has them: vkpt models.c
        // rewrites iqmData->indices so IN PLACE (the loader's are global, in the
        // file's winding) - all under the mesh's corner count = already done
        const uint32_t *src = iqm->indices + mesh->first_triangle * 3;
        bool rewritten = mesh->first_vertex > 0;
        for (int t = 0; t < nt * 3 && rewritten; t++)
            rewritten = src[t] < mesh->num_vertexes;
        for (int t = 0; t < nt; t++)
            for (int k = 0; k < 3; k++)
                tris[t * 3 + k] = rewritten ? (int)src[t * 3 + k]
                                            : (int)src[t * 3 + 2 - k] - (int)mesh->first_vertex;
        memcpy(bind, iqm->positions + mesh->first_vertex * 3, sizeof(float) * 3 * nv);
        if (posed)
            MD5_SkinVertices(iqm, pose, mesh->first_vertex, mesh->num_vertexes, now, NULL);
        else
            memcpy(now, bind, sizeof(float) * 3 * nv);

        bool bad = false;
        for (int t = 0; t < nt * 3; t++)
            bad |= tris[t] < 0 || tris[t] >= nv;
        int numpieces = 0, first[8] = { 0 }, count[8] = { 0 }, roots[8];
        if (!bad) {
            for (int v = 0; v < nv; v++)
                parent[v] = v;
            for (int t = 0; t < nt; t++)
                for (int k = 1; k < 3; k++) {
                    const int a = d3_eye_root(parent, tris[t * 3]), b = d3_eye_root(parent, tris[t * 3 + k]);
                    if (a != b)
                        parent[b] = a;
                }
            for (int t = 0; t < nt && numpieces <= 8; t++) {
                const int r = d3_eye_root(parent, tris[t * 3]);
                int p = 0;
                while (p < numpieces && roots[p] != r)
                    p++;
                if (p == numpieces) {
                    if (numpieces == 8) {
                        numpieces++;
                        break;
                    }
                    roots[p] = r;
                    first[p] = t;
                    numpieces++;
                }
                piece_of[t] = p;
                count[p]++;
            }
        }
        Com_Printf("  mesh %u %s: %d triangles, %d corners, %d pieces%s%s\n", m, mesh->material, nt, nv, numpieces,
                   bad ? " - CORNERS OUT OF RANGE" : numpieces != 3 ? " - the loader lays NO iris (its image's cut corner)" : "",
                   nt > 127 ? " - over 127: laid on once, in the bind pose" : "");
        if (!bad && numpieces == 3) {
            int eyeball = -1;
            for (int p = 0; p < 3; p++)
                if (count[p] >= 2)
                    eyeball = p;
            if (eyeball >= 0) {
                // the markers, nearer first, by the bind pose (as the loader picks them)
                vec3_t mid[3];
                for (int p = 0; p < 3; p++) {
                    vec3_t lo = { 1e9f, 1e9f, 1e9f }, hi = { -1e9f, -1e9f, -1e9f };
                    for (int t = 0; t < nt; t++)
                        if (piece_of[t] == p)
                            for (int k = 0; k < 3; k++)
                                for (int j = 0; j < 3; j++) {
                                    lo[j] = min(lo[j], bind[tris[t * 3 + k] * 3 + j]);
                                    hi[j] = max(hi[j], bind[tris[t * 3 + k] * 3 + j]);
                                }
                    for (int j = 0; j < 3; j++)
                        mid[p][j] = 0.5f * (lo[j] + hi[j]);
                }
                int a = (eyeball + 1) % 3, b = (eyeball + 2) % 3;
                if (Distance(mid[b], mid[eyeball]) < Distance(mid[a], mid[eyeball])) {
                    const int s = a;
                    a = b;
                    b = s;
                }
                Com_Printf("    markers: turning point triangle %d (%d tris), looked-at triangle %d (%d tris), "
                           "%.1f u apart in the bind pose\n", first[a], count[a], first[b], count[b], Distance(mid[a], mid[b]));
                d3_eye_lay(now, tris, piece_of, eyeball, nt, first[a], first[b], d3m->eye_scale,
                           posed ? "posed (pt_d3_eye_project 1)" : "unposed");
                d3_eye_lay(bind, tris, piece_of, eyeball, nt, first[a], first[b], d3m->eye_scale,
                           "bind pose (pt_d3_eye_project 0)");
            }
        }
        Z_Free(tris);
        Z_Free(parent);
        Z_Free(piece_of);
        Z_Free(bind);
        Z_Free(now);
    }
}

/*
The view and the entities of the game's last scene, in place of Quake II's
(V_RenderView, after its fov). The fov is the game's vertical one, widened
to our screen; the entities replace Quake II's own (its player and gun).
*/
/*
===============================================================================

KEPT BODIES (d3_keep_bodies, live). Matt, 2026-12-01: "add an option to not
despawn the humanoid bodies and turn that on for me so just the monsters have
the burn up effect and the humanoids don't". Doom 3 takes every dead monster
away (script/ai_monster_base.script state_Dead: burn if its def says
"burnaway", wait 3 s, remove()), zombies and Z-Secs too. Its scripts are not
changed for it: a savegame holds their checksum, and a save made with other
scripts will not load (idProgram::Restore) - so the game still takes the body
away, and here the last of it stays drawn: its model, skin, pose and wounds
as the game last had them, where it lay, with no collision. A humanoid is a body
whose model's path holds a word of d3_keep_bodies_models (zombies, the
commandos, the fat zombie, the bony one, people, heads). It is dead when it
burns (shaderParm 7 set - its burn is not drawn: humanoids do not burn while
this is on) or lies: its joints within d3_keep_bodies_height units up and
down. A head goes with a body kept in the same frame within 96 units of it.
At most d3_keep_bodies_max, the oldest going first; gone with the map, or a
load (the game's time jumping). 0: the game's way - taken away, burning first
where its def says so.

ONLY ONE THAT FELL (Matt, 2026-12-13, RoE erebus1: after the blood rises and
drains, "This model was left floating. I think it's supposed to disapear").
A map's own dead - env_ragdoll_maint_5, _6 and _7, shown by trigger_relay_452
to _454 as the blood comes up and taken away with the blood pool and the
doors they lay on by func_remove_8 at 6.5 s - lie from the moment they are
there, and the game's taking them away is the scene's, not a death's: kept,
one hung in the air where the pool had been. A body is kept only if it was
seen standing while the game had it (D3_STOOD: by its render slot and its
model) or burning - a monster or a man who fell; a prop that was only ever
lying goes as the game has it. d3_keep_bodies_props 1: those too, as before.
Live.
===============================================================================
*/
#define D3_BODIES       256
#define D3_STOOD        4096    // render slots remembered standing (ONLY ONE THAT FELL)
#define D3_BODY_TEXT    128

typedef struct {
    bool            used, kept, head;
    bool            fell;           // seen standing, or burning, while the game had it (ONLY ONE THAT FELL)
    int             index;          // its render slot while the game had it
    int             seen;           // the scene frame it was last in
    int             kept_at;        // the scene frame it was kept in
    unsigned        order;          // kept: in what order, the oldest first to go
    d3e_entity_t    ent;            // as last seen, its strings and joints our own
    char            model[D3_BODY_TEXT], skin[D3_BODY_TEXT], shader[D3_BODY_TEXT];
    float           *joints;
    int             alloc_joints;
    d3e_wound_t     *wounds;        // its wounds (WOUNDS), their images' names after them
    int             num_wounds, alloc_wounds;
} d3_body_t;

static struct {
    d3_body_t       body[D3_BODIES];
    unsigned        order;
    int             time;           // the last scene's game time, ms
    char            map[MAX_QPATH];
    // per render slot: the model of the humanoid last seen standing in it
    // (d3_body_model_key), 0 none (ONLY ONE THAT FELL)
    unsigned        stood[D3_STOOD];
} d3bodies;

static cvar_t   *d3_keep_bodies_props;  // 1: a body only ever seen lying is kept too
static cvar_t   *d3_keep_bodies;
static cvar_t   *d3_keep_bodies_models;
static cvar_t   *d3_keep_bodies_height;
static cvar_t   *d3_keep_bodies_max;

static void d3_body_free(d3_body_t *b)
{
    Z_Free(b->joints);
    Z_Free(b->wounds);
    memset(b, 0, sizeof(*b));
}

static void d3_bodies_clear(void)
{
    for (int i = 0; i < D3_BODIES; i++)
        if (d3bodies.body[i].used || d3bodies.body[i].joints || d3bodies.body[i].wounds)
            d3_body_free(&d3bodies.body[i]);
    d3bodies.order = 0;
    memset(d3bodies.stood, 0, sizeof(d3bodies.stood));
}

// a model's key in d3bodies.stood: never 0
static unsigned d3_body_model_key(const char *model)
{
    return Com_HashString(model ? model : "", 0x7fffffffu) + 1u;
}

// (path) holds a word of (words): "zombie, commando" - space, comma or ;
static bool d3_path_has_word(const char *path, const char *words)
{
    static const char *const seps = " ,;";
    if (!path || !*path || !words)
        return false;
    for (const char *s = words; *s; ) {
        const size_t n = strcspn(s, seps);
        if (n && n < 64) {
            char word[64];
            memcpy(word, s, n);
            word[n] = 0;
            if (Q_stristr(path, word))
                return true;
        }
        s += n;
        s += strspn(s, seps);
    }
    return false;
}

// a humanoid's model: its path holds a word of d3_keep_bodies_models
static bool d3_body_humanoid(const char *model)
{
    return d3_path_has_word(model, d3_keep_bodies_models->string);
}

// lying down: its joints within d3_keep_bodies_height units up and down
static bool d3_body_lying(const d3e_entity_t *ent)
{
    if (!ent->joints || ent->num_joints <= 0)
        return false;
    float lo = 1e9f, hi = -1e9f;
    for (int j = 0; j < ent->num_joints; j++) {
        const float *m = ent->joints + j * 12;
        const float z = ent->origin[2] + m[3] * ent->axis[0][2] + m[7] * ent->axis[1][2] + m[11] * ent->axis[2][2];
        lo = min(lo, z);
        hi = max(hi, z);
    }
    return hi - lo < max(d3_keep_bodies_height->value, 1.0f);
}

/*
GIBBED: Doom 3's way, kept bodies or not. Matt, 2026-12-02: "when monsters are
gibbed they are suppose to do a think where they turn into a bloody skelton
and fade out", "I just want to do what the base game is doing ... aside from
the option I have set to not have the humanoid bodies disapear unless they are
gibbed". Gib (AFEntity.cpp idAFEntity_Gibbable::Gib, SpawnGibs) sets the
body's shaderParm 7 to the game's time and gives the very same time to every
piece it makes - its skeleton (model_gib: a second entity, a copy of the
body's), the gib items (models/gibs/*_pork) and gib AFs (models/md5/gibs) -
and removes them all 4 s later; the flesh's parm7 stage burns it off the
bloody skeleton (dsecurity: 1.5 a second), the skeleton's after it
(skeleton01: 0.3). A death's burn (the def's "burnaway") sets the body's
parm 7 alone. noShadow, which Gib sets too, will not do: the Z-Secs and the
chaingun commando have it from their defs, and the commando burns. So a body
is gibbed when a piece - a model named gib or skeleton - within
D3_GIB_REACH carries its parm 7.
*/
#define D3_GIB_PIECES   64
#define D3_GIB_REACH    512.0f

static struct {
    int     count;
    int     index[D3_GIB_PIECES];       // scene entity
    float   parm7[D3_GIB_PIECES];
    vec3_t  origin[D3_GIB_PIECES];
} d3gibs;

static void d3_gib_pieces_find(const d3e_scene_t *scene)
{
    d3gibs.count = 0;
    for (int i = 0; i < scene->num_entities && d3gibs.count < D3_GIB_PIECES; i++) {
        const d3e_entity_t *ent = &scene->entities[i];
        if ((ent->kind != D3E_MODEL_MD5 && ent->kind != D3E_MODEL_STATIC) || !ent->model ||
            ent->shader_parms[7] < D3_MAX_MODE)
            continue;
        if (!Q_stristr(ent->model, "gib") && !Q_stristr(ent->model, "skeleton"))
            continue;
        d3gibs.index[d3gibs.count] = i;
        d3gibs.parm7[d3gibs.count] = ent->shader_parms[7];
        VectorCopy(ent->origin, d3gibs.origin[d3gibs.count]);
        d3gibs.count++;
    }
}

// scene entity i (ent) was gibbed: a piece of it is in the scene (d3_gib_pieces_find)
static bool d3_gibbed(const d3e_entity_t *ent, int i)
{
    if (ent->shader_parms[7] < D3_MAX_MODE)
        return false;
    for (int k = 0; k < d3gibs.count; k++) {
        if (d3gibs.index[k] == i || fabsf(d3gibs.parm7[k] - ent->shader_parms[7]) > 0.0005f)
            continue;
        if (Distance(d3gibs.origin[k], ent->origin) <= D3_GIB_REACH)
            return true;
    }
    return false;
}

// a humanoid in this scene (entity i): kept track of while it looks dead
// (`dead`), let go of when it does not
static void d3_body_note(const d3e_scene_t *scene, int i_ent, bool dead)
{
    const d3e_entity_t *ent = &scene->entities[i_ent];
    const int frame = scene->frame;
    d3_body_t *b = NULL, *free_slot = NULL;
    for (int i = 0; i < D3_BODIES; i++) {
        d3_body_t *s = &d3bodies.body[i];
        if (s->used && !s->kept && s->index == ent->index) {
            // its slot another's now (Doom 3 hands a freed one to the next
            // entity): the one it was went this frame
            if (Q_stricmp(s->model, ent->model)) {
                s->index = -1;
                continue;
            }
            b = s;
            break;
        }
        if (!s->used && !free_slot)
            free_slot = s;
    }
    const unsigned key = d3_body_model_key(ent->model);
    const bool slot = ent->index >= 0 && ent->index < D3_STOOD;
    if (!dead) {
        if (b)
            d3_body_free(b);
        if (slot)       // standing: one that falls is a death (ONLY ONE THAT FELL)
            d3bodies.stood[ent->index] = key;
        return;
    }
    if (!b) {
        if (!free_slot)
            return;
        b = free_slot;
        b->used = true;
        b->index = ent->index;
    }
    if ((slot && d3bodies.stood[ent->index] == key) || ent->shader_parms[7] >= D3_MAX_MODE)
        b->fell = true;
    if (ent->num_joints > b->alloc_joints) {
        Z_Free(b->joints);
        b->joints = Z_Malloc(ent->num_joints * 12 * sizeof(float));
        b->alloc_joints = ent->num_joints;
    }
    memcpy(b->joints, ent->joints, ent->num_joints * 12 * sizeof(float));
    b->ent = *ent;
    Q_strlcpy(b->model, ent->model, sizeof(b->model));
    Q_strlcpy(b->skin, ent->skin ? ent->skin : "", sizeof(b->skin));
    Q_strlcpy(b->shader, ent->shader ? ent->shader : "", sizeof(b->shader));
    b->ent.model = b->model;
    b->ent.skin = b->skin[0] ? b->skin : NULL;
    b->ent.shader = b->shader[0] ? b->shader : NULL;
    b->ent.joints = b->joints;
    b->ent.index = -2;              // no screen of a live entity's is its
    b->ent.shader_parms[7] = 0;     // no burn, no mode
    b->ent.flags &= ~(D3E_ENT_IN_VIEW | D3E_ENT_NO_SHADOW);
    b->head = Q_stristr(b->model, "head") != NULL;
    b->seen = frame;

    // its wounds, to go on with it (they come in entity order)
    int first = 0, count = 0;
    while (first < scene->num_wounds && scene->wounds[first].entity < i_ent)
        first++;
    while (first + count < scene->num_wounds && scene->wounds[first + count].entity == i_ent)
        count++;
    if (count > b->alloc_wounds) {
        Z_Free(b->wounds);
        b->wounds = Z_Malloc(count * (sizeof(d3e_wound_t) + MAX_QPATH));
        b->alloc_wounds = count;
    }
    char *images = (char *)(b->wounds + b->alloc_wounds);
    for (int w = 0; w < count; w++) {
        const d3e_wound_t *in = &scene->wounds[first + w];
        b->wounds[w] = *in;
        Q_strlcpy(images + w * MAX_QPATH, in->image ? in->image : "", MAX_QPATH);
        b->wounds[w].image = images + w * MAX_QPATH;
    }
    b->num_wounds = count;
}

// after a scene's entities: the bodies the game took away since are kept
static void d3_bodies_end(int frame)
{
    // the bodies first, then the heads that go with them
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < D3_BODIES; i++) {
            d3_body_t *b = &d3bodies.body[i];
            if (!b->used || b->kept || b->seen == frame || b->head != (pass == 1))
                continue;
            // a prop only ever seen lying goes as the game has it (ONLY ONE THAT FELL)
            if (!b->head && !b->fell && !d3_keep_bodies_props->integer) {
                d3_body_free(b);
                continue;
            }
            const d3_body_t *with = NULL;
            if (b->head) {
                for (int j = 0; j < D3_BODIES && !with; j++) {
                    const d3_body_t *o = &d3bodies.body[j];
                    if (o->used && o->kept && !o->head && o->kept_at == frame &&
                        Distance(o->ent.origin, b->ent.origin) < 96.0f)
                        with = o;
                }
                if (!with) {
                    d3_body_free(b);
                    continue;
                }
            }
            b->kept = true;
            b->kept_at = frame;
            b->order = with ? with->order : ++d3bodies.order;   // a head goes with its body
        }
    }

    // no more than d3_keep_bodies_max, bodies and heads together
    const int most = Cvar_ClampInteger(d3_keep_bodies_max, 0, D3_BODIES);
    for (;;) {
        int count = 0;
        d3_body_t *oldest = NULL;
        for (int i = 0; i < D3_BODIES; i++) {
            d3_body_t *b = &d3bodies.body[i];
            if (!b->used || !b->kept)
                continue;
            count++;
            if (!oldest || b->order < oldest->order)
                oldest = b;
        }
        if (count <= most || !oldest)
            break;
        d3_body_free(oldest);
    }
}

// the kept bodies, drawn where they lay
static void d3_bodies_draw(int frame, float time)
{
    for (int i = 0; i < D3_BODIES; i++) {
        d3_body_t *b = &d3bodies.body[i];
        if (!b->used || !b->kept)
            continue;
        const d3_model_t *m = d3_model_for(&b->ent);
        if (!m->handle)
            continue;
        entity_t e;
        memset(&e, 0, sizeof(e));
        e.model = m->handle;
        VectorCopy(b->ent.origin, e.origin);
        VectorCopy(e.origin, e.oldorigin);
        d3_axis_to_angles(b->ent.axis, e.angles);
        e.alpha = 1;
        e.scale = 1;
        e.id = 16383 - i;       // clear of the live entities' 1 + slot
        e.joints = b->joints;
        e.num_joints = b->ent.num_joints;
        d3_entity_remap(&b->ent, frame, time, &e, false);
        e.d3_tint = d3sl_entity_tint(&b->ent);
        V_AddEntity(&e);
        d3_wounds_put(b->wounds, b->num_wounds, &e, false);    // dead: no suit to hole
    }
}

// a new map, or a load (the game's time jumping): none kept
static void d3_bodies_begin(const d3e_scene_t *scene)
{
    if (Q_stricmp(d3bodies.map, d3.map) || scene->view.time < d3bodies.time ||
        scene->view.time - d3bodies.time > 5000 || !d3_keep_bodies->integer) {
        bool any = false;
        for (int i = 0; i < D3_BODIES && !any; i++)
            any = d3bodies.body[i].used;
        if (any)
            d3_bodies_clear();
        else
            memset(d3bodies.stood, 0, sizeof(d3bodies.stood));   // render slots are the new map's
        Q_strlcpy(d3bodies.map, d3.map, sizeof(d3bodies.map));
    }
    d3bodies.time = scene->view.time;
}

/*
===============================================================================

KEPT CASINGS (d3_keep_brass, live). Matt, 2026-12-02: "can we have the bullet
and shell casings stay on the ground and not disapear". A gun's spent casing
is an idDebris (def/debris.def debris_brass, weapon_shotgun.def
debris_shotgunbrass): "fuse" 3, "detonate_on_fuse" 1 - three seconds after it
is thrown the game hides it and takes it away (game/Projectile.cpp idDebris::
Launch, Explode). Its def is not changed to keep it: every casing would stay
one of the game's entities, 4096 at most with the map's own, and a long fight
would end the game on "no free entities". As a body is (KEPT BODIES), the last
of it stays drawn instead: its model where it lay, with no collision (a kick
does not move it). A casing is a static model whose path holds a word of
d3_keep_brass_models; one the game takes away is kept - every model the
engine has is in its scene each frame, in view or not (d3e_scene.cpp), so one
missing is gone. At most d3_keep_brass_max, the oldest going first; gone with
the map, or a load (the game's time jumping). 0: Doom 3's way.

KEPT GIBS (d3_keep_gibs, live). Matt, 2026-12-05: "can we also have an option
to make gibs not disapear". A gibbed zombie's pieces are idMoveableItems, the
def's def_dropGibItem1..9 (moveable_item_*_pork: static models
models/gibs/*_pork.lwo, skin models/gibs/pork). idAFEntity_Gibbable::SpawnGibs
(game/AFEntity.cpp) gives each the gib's time as shaderParm 7 and removes it
4 s later; the skin's "burning corpse effect" stage (alphaTest 0.05 + 0.2 *
(time - parm7)) burns it away over those 4 s. With it on, a piece whose path
holds a word of d3_keep_gibs_models and whose parm 7 is set (one a gib threw,
not a map's own gore) does not burn, and when the game takes it
away it is kept as a casing is - in a ring of its own, so a long fight's
casings never push a gib out. The bloody skeleton the body leaves (model_gib)
still burns off and goes, as Doom 3's (GIBBED). At most d3_keep_gibs_max.
0: Doom 3's way.
===============================================================================
*/
#define D3_BRASS_LIVE   256     // the game's still: in the air, or on the ground under 3 s
#define D3_BRASS        2048    // kept, a ring: the oldest written over
#define D3_BRASS_ID     12288   // entity_t.id of kept slot 0: clear of the bodies' 16128 up
#define D3_GIBS_KEPT    512     // kept gibs, a ring of their own
#define D3_GIBS_ID      14400   // entity_t.id of kept gib 0: past the shards' 14336 + 32, under 16128

typedef struct {
    bool            used;
    int             index;      // live: its render slot (d3e_entity_t.index)
    int             seen;       // live: the scene frame it was last in
    d3e_entity_t    ent;        // as last seen, its strings our own
    char            model[D3_BODY_TEXT], skin[D3_BODY_TEXT];
} d3_casing_t;

// what keeps one kind of thing the game takes away: the casings, the gibs
typedef struct {
    d3_casing_t     live[D3_BRASS_LIVE];
    d3_casing_t     *kept;      // a ring of `size`
    int             size;
    int             id;         // entity_t.id of kept slot 0
    int             next;       // the kept slot the next one takes
    int             count;      // kept, `size` at most
    int             time;       // the last scene's game time, ms
    char            map[MAX_QPATH];
} d3_keeper_t;

static d3_casing_t  d3brass_kept[D3_BRASS];
static d3_casing_t  d3gibs_kept[D3_GIBS_KEPT];
static d3_keeper_t  d3brass = { .kept = d3brass_kept, .size = D3_BRASS, .id = D3_BRASS_ID };
static d3_keeper_t  d3gibkeep = { .kept = d3gibs_kept, .size = D3_GIBS_KEPT, .id = D3_GIBS_ID };

static cvar_t   *d3_keep_brass;
static cvar_t   *d3_keep_brass_models;
static cvar_t   *d3_keep_brass_max;
static cvar_t   *d3_keep_gibs;
static cvar_t   *d3_keep_gibs_models;
static cvar_t   *d3_keep_gibs_max;

static void d3_keeper_clear(d3_keeper_t *k)
{
    for (int i = 0; i < D3_BRASS_LIVE; i++)
        k->live[i].used = false;
    for (int i = 0; i < k->size; i++)
        k->kept[i].used = false;
    k->next = k->count = 0;
}

// (c)'s strings its own again, after a copy
static void d3_brass_own(d3_casing_t *c)
{
    c->ent.model = c->model;
    c->ent.skin = c->skin[0] ? c->skin : NULL;
    c->ent.shader = NULL;
    c->ent.joints = NULL;
    c->ent.num_joints = 0;
}

// a live one gone: kept where it lay
static void d3_keeper_keep(d3_keeper_t *k, d3_casing_t *c)
{
    d3_casing_t *kc = &k->kept[k->next];
    *kc = *c;
    d3_brass_own(kc);
    kc->used = true;
    kc->index = -2;                 // no screen of a live entity's is its
    kc->ent.index = -2;
    kc->ent.flags &= ~(D3E_ENT_IN_VIEW | D3E_ENT_NO_SHADOW);
    k->next = (k->next + 1) % k->size;
    k->count = min(k->count + 1, k->size);
    c->used = false;
}

// one in this scene (the game's): kept track of
static void d3_keeper_note(d3_keeper_t *k, const d3e_scene_t *scene, const d3e_entity_t *ent)
{
    d3_casing_t *c = NULL, *free_slot = NULL;
    for (int i = 0; i < D3_BRASS_LIVE; i++) {
        d3_casing_t *s = &k->live[i];
        if (!s->used) {
            if (!free_slot)
                free_slot = s;
            continue;
        }
        if (s->index != ent->index)
            continue;
        // its slot another's now (Doom 3 hands a freed one to the next
        // entity, in the same tic): the one it was went
        if (Q_stricmp(s->model, ent->model)) {
            d3_keeper_keep(k, s);
            if (!free_slot)
                free_slot = s;
            continue;
        }
        c = s;
        break;
    }
    if (!c) {
        if (!free_slot)
            return;
        c = free_slot;
        c->used = true;
        c->index = ent->index;
    }
    c->ent = *ent;
    Q_strlcpy(c->model, ent->model, sizeof(c->model));
    Q_strlcpy(c->skin, ent->skin ? ent->skin : "", sizeof(c->skin));
    d3_brass_own(c);
    c->seen = scene->frame;
}

// after a scene's entities: the ones the game took away since are kept
static void d3_keeper_end(d3_keeper_t *k, int frame)
{
    for (int i = 0; i < D3_BRASS_LIVE; i++) {
        d3_casing_t *c = &k->live[i];
        if (c->used && c->seen != frame)
            d3_keeper_keep(k, c);
    }
}

// the kept ones, the newest `most_cvar`, where they lay - never burning (the
// burn is only ever set on a scene entity's own drawing)
static void d3_keeper_draw(const d3_keeper_t *k, cvar_t *most_cvar, int frame, float time)
{
    const int most = min(Cvar_ClampInteger(most_cvar, 0, k->size), k->count);
    for (int n = 0; n < most; n++) {
        const int slot = (k->next - 1 - n + 2 * k->size) % k->size;
        const d3_casing_t *kc = &k->kept[slot];
        if (!kc->used)
            continue;
        const d3_model_t *m = d3_model_for(&kc->ent);
        if (!m->handle)
            continue;
        entity_t e;
        memset(&e, 0, sizeof(e));
        e.model = m->handle;
        VectorCopy(kc->ent.origin, e.origin);
        VectorCopy(e.origin, e.oldorigin);
        d3_axis_to_angles(kc->ent.axis, e.angles);
        e.alpha = 1;
        e.scale = 1;
        e.id = k->id + slot;
        d3_entity_remap(&kc->ent, frame, time, &e, false);
        e.d3_tint = d3sl_entity_tint(&kc->ent);
        V_AddEntity(&e);
    }
}

// a new map, or a load (the game's time jumping), or turned off: none kept
static void d3_keeper_begin(d3_keeper_t *k, const d3e_scene_t *scene, bool on)
{
    if (Q_stricmp(k->map, d3.map) || scene->view.time < k->time ||
        scene->view.time - k->time > 5000 || !on) {
        if (k->count || k->next)
            d3_keeper_clear(k);
        else
            for (int i = 0; i < D3_BRASS_LIVE; i++)
                k->live[i].used = false;
        Q_strlcpy(k->map, d3.map, sizeof(k->map));
    }
    k->time = scene->view.time;
}

/*
===============================================================================

GLASS SHARDS (d3_shards, d3_keep_shards, live; API 30, d3e_shard_t). Matt,
2026-12-05: "I am not sure I saw the broken glass effect when the glass was
broken (with the breakable glass) Like the glass disapeared but there should
be shards of glass, in the original game they disapear but can we keep them
in this port so the glass stays on the floor?" A broken pane's shards came as
quads - its heat haze and a faint added shine (d3e_scene.cpp), next to
nothing - and Doom 3 fades a fallen shard from 2 s and takes it away at 5 s
(game/BrittleFracture.cpp). Now the engine sends every triangle of every
broken pane's shards where it is, and each is drawn as the pane's glass, path
traced, through D3_SHARD_MODEL: 255 triangles with a joint each, the joint's
3x4 matrix (affine: R_ComputeIQMTransforms takes it times the inverse bind)
putting its triangle anywhere - the corners bound at the joint's origin, its y
and its x go to the triangle's three, its z is the face's normal (the
skinning moves normals by the same matrix). A batch is one entity of it: up to
255 triangles of one material in one cluster of the map, the entity's origin
in that cluster (its light list: vkpt looks the origin up), the pane's
material swapped onto the mesh's. No fade: a shard stays whole until it goes.

A fallen shard is kept where it came to rest: once Doom 3 is fading it (2 s
after it fell) and it has lain still for D3_SHARD_STILL scenes of the game's
time moving, a copy of it stays - drawn in its place from then on, and after
the game takes it away too. No collision: a kick does not move it. At most
d3_keep_shards_max (archived), the oldest going first; gone with the map, or
a load (the game's time jumping), as the kept casings are. d3_keep_shards 0:
Doom 3's way, gone at 5 s; d3_shards 0: none drawn (d3e_shardTris 0 in the
engine: its quads, as before).
===============================================================================
*/
#define D3_SHARD_TRIS       255     // D3_SHARD_MODEL: a joint a triangle
#define D3_SHARD_BATCHES    32      // entities of it a frame: 8160 triangles, as many joint matrices
#define D3_SHARD_KEPT       8192    // kept, a ring: the oldest written over
#define D3_SHARD_HASH       16384   // the tables below (a power of 2, twice what goes in)
#define D3_SHARD_STILL      3       // scenes a fading shard lies still before it is kept
#define D3_SHARD_ID         14336   // entity_t.id of batch 0: past the casings' 12288 + 2048
#define D3_SHARD_MODEL      "models/d3/shards.md5mesh"

typedef struct {
    float       corner[3][3];
    float       normal[3];
    float       at[3];          // a point beside it in its cluster
    int         cluster;
    int         material;       // R_D3Material's number, 0 none
    unsigned    key;            // its corners (d3_shard_key)
} d3_shard_t;

typedef struct {
    unsigned    key;
    int         value;          // the still table: scenes lain still
    int         gen;            // in the table while it is the table's
} d3_shard_slot_t;

static struct {
    d3_shard_t      kept[D3_SHARD_KEPT];
    int             next;           // the kept slot the next one takes
    int             count;          // kept, D3_SHARD_KEPT at most
    d3_shard_slot_t still[2][D3_SHARD_HASH];    // fading ones by their corners: last scene's, this one's
    int             still_gen[2];
    int             still_cur;
    d3_shard_slot_t keptset[D3_SHARD_HASH];     // the kept drawn, by their corners
    int             kept_gen;
    int             frame;          // the scene the batches are of, -1 none
    int             time;           // its game time, ms
    char            map[MAX_QPATH];
    qhandle_t       model;          // D3_SHARD_MODEL, registered with the map
    bool            model_tried;
    // what is drawn: made from each new scene
    int             numbatches;
    int             dropped;        // triangles no batch had room for
    struct {
        int         material;
        int         cluster;
        int         count;
        vec3_t      origin;
        int         remap[2];
    } batch[D3_SHARD_BATCHES];
    float           joints[D3_SHARD_BATCHES][D3_SHARD_TRIS * 12];
    // material names to numbers, the last few looked up
    char            matname[8][MAX_QPATH];
    int             matnum[8];
    int             matnext;
} d3shard;

static cvar_t   *d3_keep_shards;
static cvar_t   *d3_keep_shards_max;

// with the map (d3_clear_models): the model again, and the names' numbers
static void d3_shards_forget(void)
{
    d3shard.model = 0;
    d3shard.model_tried = false;
    d3shard.frame = -1;
    d3shard.numbatches = 0;
    memset(d3shard.matname, 0, sizeof(d3shard.matname));
    d3shard.matnext = 0;
}

static void d3_shards_register(void)
{
    if (!d3shard.model_tried) {
        d3shard.model_tried = true;
        d3shard.model = R_RegisterModel(D3_SHARD_MODEL);
        if (!d3shard.model)
            Com_WPrintf("Doom 3: %s did not load: broken glass is not drawn\n", D3_SHARD_MODEL);
    }
}

static int d3_shard_material(const char *name)
{
    char lower[MAX_QPATH];
    if (!name || !name[0])
        return 0;
    d3_model_name(lower, sizeof(lower), name);
    for (int i = 0; i < 8; i++)
        if (d3shard.matname[i][0] && !strcmp(d3shard.matname[i], lower))
            return d3shard.matnum[i];
    const int i = d3shard.matnext;
    d3shard.matnext = (i + 1) & 7;
    Q_strlcpy(d3shard.matname[i], lower, sizeof(d3shard.matname[i]));
    d3shard.matnum[i] = d3_material(lower);
    return d3shard.matnum[i];
}

// its corners, to 1/64 of a unit
static unsigned d3_shard_key(const float corner[3][3])
{
    unsigned h = 2166136261u;
    for (int k = 0; k < 3; k++)
        for (int c = 0; c < 3; c++)
            h = (h ^ (unsigned)(int)floorf(corner[k][c] * 64.0f + 0.5f)) * 16777619u;
    return h;
}

// (key)'s slot in (table) of generation (gen); added if (add), else NULL if not there
static d3_shard_slot_t *d3_shard_slot(d3_shard_slot_t *table, int gen, unsigned key, bool add)
{
    unsigned i = (key * 2654435761u) & (D3_SHARD_HASH - 1);
    for (int n = 0; n < D3_SHARD_HASH; n++, i = (i + 1) & (D3_SHARD_HASH - 1)) {
        d3_shard_slot_t *s = &table[i];
        if (s->gen != gen) {
            if (!add)
                return NULL;
            s->gen = gen;
            s->key = key;
            s->value = 0;
            return s;
        }
        if (s->key == key)
            return s;
    }
    return NULL;
}

// its cluster, from a point beside it: over it, then off either face
static int d3_shard_cluster(const float corner[3][3], const float normal[3], vec3_t at)
{
    vec3_t mid;
    for (int c = 0; c < 3; c++)
        mid[c] = (corner[0][c] + corner[1][c] + corner[2][c]) * (1.0f / 3.0f);
    const float lift[4] = { 2, 2, -2, 8 };
    for (int i = 0; i < 4; i++) {
        if (i == 1 || i == 2)
            VectorMA(mid, lift[i], normal, at);
        else
            VectorSet(at, mid[0], mid[1], mid[2] + lift[i]);
        if (!cl.bsp || !cl.bsp->nodes)
            return -1;
        const mleaf_t *leaf = BSP_PointLeaf(cl.bsp->nodes, at);
        if (leaf && leaf->cluster >= 0)
            return leaf->cluster;
    }
    VectorSet(at, mid[0], mid[1], mid[2] + 2);
    return -1;
}

// a triangle into the batch of its material and cluster
static void d3_shard_add(const float corner[3][3], const float normal[3], int material, int cluster,
                         const vec3_t at)
{
    int b;
    for (b = 0; b < d3shard.numbatches; b++)
        if (d3shard.batch[b].material == material && d3shard.batch[b].cluster == cluster &&
            d3shard.batch[b].count < D3_SHARD_TRIS)
            break;
    if (b == d3shard.numbatches) {
        if (b == D3_SHARD_BATCHES) {
            d3shard.dropped++;
            return;
        }
        d3shard.numbatches++;
        d3shard.batch[b].material = material;
        d3shard.batch[b].cluster = cluster;
        d3shard.batch[b].count = 0;
        VectorCopy(at, d3shard.batch[b].origin);
        d3shard.batch[b].remap[0] = -1;
        d3shard.batch[b].remap[1] = material;
    }
    // rows x, y, z; columns: to corner 1 (the joint's x), to corner 2 (its
    // y), the normal (its z), corner 0 from the entity's origin
    float *m = d3shard.joints[b] + d3shard.batch[b].count++ * 12;
    for (int r = 0; r < 3; r++) {
        m[r * 4 + 0] = corner[1][r] - corner[0][r];
        m[r * 4 + 1] = corner[2][r] - corner[0][r];
        m[r * 4 + 2] = normal[r];
        m[r * 4 + 3] = corner[0][r] - d3shard.batch[b].origin[r];
    }
}

// a fallen shard lying still: kept
static void d3_shard_keep(const d3e_shard_t *s, unsigned key)
{
    d3_shard_t *k = &d3shard.kept[d3shard.next];
    memcpy(k->corner, s->corner, sizeof(k->corner));
    VectorCopy(s->normal, k->normal);
    k->material = d3_shard_material(s->material);
    k->cluster = d3_shard_cluster(k->corner, k->normal, k->at);
    k->key = key;
    d3shard.next = (d3shard.next + 1) % D3_SHARD_KEPT;
    d3shard.count = min(d3shard.count + 1, D3_SHARD_KEPT);
}

// a new scene: what is kept, then the batches
static void d3_shards_update(const d3e_scene_t *scene)
{
    static int live[D3_SHARD_BATCHES * D3_SHARD_TRIS];
    const bool keep = d3_keep_shards->integer != 0;

    // a new map, or a load (the game's time jumping): none kept
    if (Q_stricmp(d3shard.map, d3.map) || scene->view.time < d3shard.time ||
        scene->view.time - d3shard.time > 5000 || !keep) {
        d3shard.next = d3shard.count = 0;
        d3shard.still_gen[0]++;
        d3shard.still_gen[1]++;
        Q_strlcpy(d3shard.map, d3.map, sizeof(d3shard.map));
    }
    const bool moved = scene->view.time != d3shard.time;
    d3shard.time = scene->view.time;

    // the kept to draw, the newest d3_keep_shards_max
    const int most = keep ? min(Cvar_ClampInteger(d3_keep_shards_max, 0, D3_SHARD_KEPT), d3shard.count) : 0;
    d3shard.kept_gen++;
    for (int n = 0; n < most; n++) {
        const d3_shard_t *k = &d3shard.kept[(d3shard.next - 1 - n + 2 * D3_SHARD_KEPT) % D3_SHARD_KEPT];
        d3_shard_slot(d3shard.keptset, d3shard.kept_gen, k->key, true);
    }

    // the game's: those kept already are drawn as kept; a fading one lying
    // still long enough is kept now
    const int last = d3shard.still_cur, cur = last ^ 1;
    d3shard.still_gen[cur]++;
    d3shard.still_cur = cur;
    int numlive = 0, newly = 0, fading = 0;
    for (int i = 0; i < scene->num_shards && numlive < (int)q_countof(live); i++) {
        const d3e_shard_t *s = &scene->shards[i];
        const unsigned key = d3_shard_key(s->corner);
        if (most && d3_shard_slot(d3shard.keptset, d3shard.kept_gen, key, false))
            continue;
        // (the table half full at most)
        if (keep && s->fade < 0.999f && fading < D3_SHARD_HASH / 2) {
            const d3_shard_slot_t *was = d3_shard_slot(d3shard.still[last], d3shard.still_gen[last], key, false);
            d3_shard_slot_t *now = d3_shard_slot(d3shard.still[cur], d3shard.still_gen[cur], key, true);
            fading++;
            if (now) {
                now->value = was ? was->value + moved : 0;
                if (now->value >= D3_SHARD_STILL) {
                    d3_shard_keep(s, key);
                    newly++;
                    continue;   // drawn as kept, below
                }
            }
        }
        live[numlive++] = i;
    }

    d3shard.numbatches = 0;
    d3shard.dropped = 0;
    // the kept, newest first (the ones just kept with them)...
    const int kept = keep ? min(Cvar_ClampInteger(d3_keep_shards_max, 0, D3_SHARD_KEPT), d3shard.count) : 0;
    for (int n = 0; n < kept; n++) {
        const d3_shard_t *k = &d3shard.kept[(d3shard.next - 1 - n + 2 * D3_SHARD_KEPT) % D3_SHARD_KEPT];
        d3_shard_add(k->corner, k->normal, k->material, k->cluster, k->at);
    }
    // ...and the game's, falling or still in their panes
    for (int n = 0; n < numlive; n++) {
        const d3e_shard_t *s = &scene->shards[live[n]];
        vec3_t at;
        const int cluster = d3_shard_cluster(s->corner, s->normal, at);
        d3_shard_add(s->corner, s->normal, d3_shard_material(s->material), cluster, at);
    }
    // a batch's unused joints: their triangles a speck at its origin, facing up
    for (int b = 0; b < d3shard.numbatches; b++) {
        for (int t = d3shard.batch[b].count; t < D3_SHARD_TRIS; t++) {
            float *m = d3shard.joints[b] + t * 12;
            memset(m, 0, sizeof(float) * 12);
            m[0] = m[5] = 0.001f;
            m[10] = 1.0f;
        }
    }
    if (d3_show->integer > 1 && (d3shard.numbatches || d3shard.dropped))
        Com_Printf("Doom 3 shards: %d from the game (%d live), %d kept (%d new), %d batches, %d not drawn\n",
                   scene->num_shards, numlive, kept, newly, d3shard.numbatches, d3shard.dropped);
}

// the broken panes' glass, as of the newest scene
static void d3_shards_draw(const d3e_scene_t *scene)
{
    if (!d3_shards->integer) {
        d3shard.frame = -1;
        return;
    }
    d3_shards_register();
    if (!d3shard.model)
        return;
    if (scene->frame != d3shard.frame) {
        d3shard.frame = scene->frame;
        d3_shards_update(scene);
    }
    for (int b = 0; b < d3shard.numbatches; b++) {
        entity_t e;
        memset(&e, 0, sizeof(e));
        e.model = d3shard.model;
        VectorCopy(d3shard.batch[b].origin, e.origin);
        VectorCopy(e.origin, e.oldorigin);
        e.alpha = 1;
        e.scale = 1;
        e.id = D3_SHARD_ID + b;
        e.joints = d3shard.joints[b];
        e.num_joints = D3_SHARD_TRIS;
        if (d3shard.batch[b].material > 0) {
            e.material_remap = d3shard.batch[b].remap;
            e.num_material_remap = 1;
        }
        V_AddEntity(&e);
    }
}

// the first posed model with (flag) that has a "flash" joint - the view gun
// (D3E_ENT_WEAPON), or the gun in your body's hand (D3E_ENT_NOT_IN_VIEW: your
// body and head have none) - and that joint in the game's world; NULL none
static const d3e_entity_t *d3_flash_joint(const d3e_scene_t *scene, int flag, vec3_t origin)
{
    for (int i = 0; i < scene->num_entities; i++) {
        const d3e_entity_t *ent = &scene->entities[i];
        if (ent->kind != D3E_MODEL_MD5 || !(ent->flags & flag) || !ent->joints || ent->num_joints <= 0 ||
            !ent->model || !ent->model[0])
            continue;
        const int j = d3_joint_index(d3_joint_names(ent->model), "flash");
        if (j < 0 || j >= ent->num_joints)
            continue;
        vec3_t axis[3];
        d3_joint_world(ent, j, origin, axis);
        return ent;
    }
    return NULL;
}

void CL_D3_RenderView(void)
{
    if (!CL_D3_Active())
        return;

    const d3e_scene_t *scene = d3_scene();
    if (!scene->has_view)
        return;

    d3_frame_t game_view, view;
    VectorCopy(scene->view.origin, game_view.origin);
    memcpy(game_view.axis, scene->view.axis, sizeof(game_view.axis));
    const float frac = d3_view_smooth(scene, &view);
    d3_view_look_ahead(scene, frac, &view);

    VectorCopy(view.origin, cl.refdef.vieworg);
    d3_axis_to_angles(view.axis, cl.refdef.viewangles);
    // and the directions everything after aims along (screen.c, blood_film.c,
    // the light editor's commands): still Quake II's player's until now
    AngleVectors(cl.refdef.viewangles, cl.v_forward, cl.v_right, cl.v_up);
    if (d3_show->integer == 3) {
        vec3_t raw;
        d3_axis_to_angles(game_view.axis, raw);
        Com_Printf("D3VIEW %d %.3f %.2f %.2f %.2f %.2f raw %.2f yaw %.3f frac %.3f\n", scene->frame, Sys_Microseconds() * 0.001,
                   view.origin[0], view.origin[1], view.origin[2], cl.refdef.viewangles[YAW],
                   scene->view.origin[1], raw[YAW], frac);
    }
    if (scene->view.fov_y > 1 && scene->view.fov_y < 179) {
        cl.refdef.fov_y = scene->view.fov_y;
        cl.refdef.fov_x = V_CalcFov(cl.refdef.fov_y, cl.refdef.height, cl.refdef.width);
    }

    // a picture the game wants of a view: drawn in this frame's place when it
    // is somewhere else, with no gun and the player's body seen
    const bool shot_elsewhere = d3_shot_view(scene) != NULL;
    // and photo mode holds no gun either - its hands, its flashes and glows -
    // unless 'mat author' paints it (client.h NO GUN IN PHOTO MODE); its lights
    // (the flashlight's beam, a flash) stay
    const bool no_gun = shot_elsewhere || cl_photo_no_gun;

    r_numentities = 0;
    d3_numremap = 0;
    d3_numfades = 0;
    d3_numglow = 0;
    if (!d3_draw_entities->integer)
        return;

    // room for this frame's in-between poses, before any is pointed at
    int lerp_used = 0;
    if (frac >= 0 && d3_smooth_joints->integer) {
        int need = 0;
        for (int i = 0; i < scene->num_entities; i++)
            if (scene->entities[i].kind == D3E_MODEL_MD5 && scene->entities[i].joints)
                need += max(0, scene->entities[i].num_joints) * 12;
        if (need > d3.lerpjoints_alloc) {
            d3.lerpjoints_alloc = max(need, d3.lerpjoints_alloc * 2);
            Z_Free(d3.lerpjoints);
            d3.lerpjoints = Z_Malloc(d3.lerpjoints_alloc * sizeof(float));
        }
    }

    int drawn = 0, md5 = 0, baked = 0, undrawn = 0;
    bool traced = false;
    // the map's lights now, before the models they colour (LIGHTS' OWN LAMPS);
    // the one below then finds this scene's already read
    d3sl_update(scene);
    d3sl.numtints = 0;
    d3_wounds_begin();
    d3_bodies_begin(scene);
    d3_keeper_begin(&d3brass, scene, d3_keep_brass->integer);
    d3_keeper_begin(&d3gibkeep, scene, d3_keep_gibs->integer);
    d3_melt_begin(scene);
    if (d3_keep_bodies->integer)
        d3_gib_pieces_find(scene);
    const bool keep_brass = d3_keep_brass->integer && !shot_elsewhere;
    const bool keep_gibs = d3_keep_gibs->integer && !shot_elsewhere;
    for (int i = 0; i < scene->num_entities; i++) {
        const d3e_entity_t *ent = &scene->entities[i];
        if (ent->kind != D3E_MODEL_MD5 && ent->kind != D3E_MODEL_STATIC)
            continue;   // particles, beams, sprites: not yet
        if (!ent->model || !ent->model[0])
            continue;
        if (ent->kind == D3E_MODEL_MD5 && (!ent->joints || ent->num_joints <= 0))
            continue;   // never posed: it would stand in its bind pose
        if (no_gun && (ent->flags & D3E_ENT_WEAPON))
            continue;   // a picture's camera holds no gun, nor photo mode's
        if (ent->kind == D3E_MODEL_STATIC && d3_fx->integer && d3_holograms->integer &&
            !Q_strncasecmp(ent->model, D3_HOLOGRAM_PATH, sizeof(D3_HOLOGRAM_PATH) - 1))
            continue;   // drawn as effects (THE HOLOGRAMS)

        // burning away (THE BURN AWAY, vkpt main.c): shaderParm 7 the time it
        // started, past the modes' 1 to 7 - but a humanoid's not while its body
        // is kept (KEPT BODIES)
        const bool humanoid_model = d3_keep_bodies->integer && ent->kind == D3E_MODEL_MD5 &&
            !(ent->flags & (D3E_ENT_WEAPON | D3E_ENT_NOT_IN_VIEW)) && d3_body_humanoid(ent->model);
        // a gibbed humanoid is not kept, and burns as Doom 3's (GIBBED, above);
        // one kept already is let go
        const bool gibbed = humanoid_model && d3_gibbed(ent, i);
        const bool humanoid = humanoid_model && !gibbed;
        // a gib piece, kept when it goes (KEPT GIBS): it does not burn either.
        // Thrown by a gib = the gib's time in its parm 7 (SpawnGibs), so a
        // map's own gore from the same folder is never tracked
        const bool kept_gib = d3_keep_gibs->integer && ent->kind == D3E_MODEL_STATIC &&
            !(ent->flags & D3E_ENT_WEAPON) && ent->shader_parms[7] >= D3_MAX_MODE &&
            d3_path_has_word(ent->model, d3_keep_gibs_models->string);
        const bool burning = ent->shader_parms[7] >= D3_MAX_MODE && !humanoid && !kept_gib;
        if (humanoid_model && !shot_elsewhere) {
            const bool head = Q_stristr(ent->model, "head") != NULL;
            const bool dead = head || (ent->num_joints >= 20 &&
                                       (ent->shader_parms[7] >= D3_MAX_MODE || d3_body_lying(ent)));
            d3_body_note(scene, i, dead && !gibbed);
        }
        // a casing the game has (KEPT CASINGS): to stay when it goes
        if (keep_brass && ent->kind == D3E_MODEL_STATIC && !(ent->flags & D3E_ENT_WEAPON) &&
            d3_path_has_word(ent->model, d3_keep_brass_models->string))
            d3_keeper_note(&d3brass, scene, ent);
        // ...and a gib piece (KEPT GIBS)
        if (keep_gibs && kept_gib)
            d3_keeper_note(&d3gibkeep, scene, ent);

        const d3_model_t *m = d3_model_for(ent);
        if (!m->handle) {
            undrawn++;
            continue;
        }
        if (m->baked_count && d3_is_baked(m, ent->origin)) {
            baked++;
            continue;
        }

        entity_t e;
        memset(&e, 0, sizeof(e));
        e.model = m->handle;
        float axis[3][3];
        if (ent->flags & D3E_ENT_WEAPON) {
            // on the view: it goes where the view is drawn
            d3_reframe(&game_view, &view, ent->origin, ent->axis, e.origin, axis);
            d3_axis_to_angles(axis, e.angles);
        } else if (frac >= 0 && d3_entity_smooth(ent, frac, e.origin, axis)) {
            d3_axis_to_angles(axis, e.angles);
            if (d3_show->integer == 3 && ent->entity_num == 0 && ent->kind == D3E_MODEL_MD5)
                Com_Printf("D3ENT %d %.2f raw %.2f\n", scene->frame, e.origin[1], ent->origin[1]);
        } else {
            VectorCopy(ent->origin, e.origin);
            d3_axis_to_angles(ent->axis, e.angles);
        }
        VectorCopy(e.origin, e.oldorigin);
        e.alpha = 1;
        e.scale = 1;
        /* Stable while it lives: its render world slot. The renderer finds an
           instance's last frame by id + model (vkpt entity_hash_t, 14 bits of
           id), so no two may share one: "& 0x3ffe" gave slots 2k and 2k+1 the
           same id, and of two crates spawned together one was redrawn from the
           other's history - a smear (Matt, 2026-11-27, mars_city1). */
        e.id = 1 + ent->index % 16383;
        if (ent->flags & D3E_ENT_WEAPON)
            e.flags |= RF_WEAPONMODEL;
        // your own body and head (Doom 3 hides them from your view): seen only
        // by shadow and bounce rays - unless photo mode's camera has moved off
        // (CL_PlayerModel third person), where they are drawn like anyone's, as
        // the Quake games' player is (Matt, 2026-11-28)
        if ((ent->flags & D3E_ENT_NOT_IN_VIEW) && CL_PlayerModel() != CL_PLAYER_MODEL_THIRD_PERSON &&
            !shot_elsewhere)
            e.flags |= RF_VIEWERMODEL;
        if (ent->kind == D3E_MODEL_MD5) {
            e.joints = ent->joints;
            e.num_joints = ent->num_joints;
            if (frac >= 0 && d3_smooth_joints->integer && d3.lerpjoints &&
                lerp_used + ent->num_joints * 12 <= d3.lerpjoints_alloc &&
                d3_joints_smooth(ent, frac, d3.lerpjoints + lerp_used)) {
                e.joints = d3.lerpjoints + lerp_used;
                lerp_used += ent->num_joints * 12;
            }
            // d3_show 3: one model that moves, its middle joint drawn and as the scene has it
            if (d3_show->integer == 3 && !traced && !(ent->flags & D3E_ENT_WEAPON) && ent->num_joints > 20 &&
                ent->index >= 0 && ent->index < d3.numentpos && d3.entpos[1][ent->index].num_joints == ent->num_joints) {
                const int j = ent->num_joints / 2 * 12;
                const float *prev = d3.jointpool[1] + d3.entpos[1][ent->index].joints_at + j;
                const float *raw = ent->joints + j;
                if (fabsf(prev[3] - raw[3]) + fabsf(prev[7] - raw[7]) + fabsf(prev[11] - raw[11]) > 0.01f) {
                    traced = true;
                    Com_Printf("D3JOINT %d %.3f ent %d frac %.2f drawn %.3f %.3f %.3f raw %.3f %.3f %.3f\n", scene->frame,
                               Sys_Microseconds() * 0.001, ent->entity_num, frac, e.joints[j + 3], e.joints[j + 7],
                               e.joints[j + 11], raw[3], raw[7], raw[11]);
                }
            }
            md5++;
        }
        d3_entity_remap(ent, scene->frame, scene->view.time * 0.001f, &e, burning);
        // a brush model (.proc, "*N") in mode 1 - its shaderParm7, a locked
        // door's lock lights red - draws its faces' other texinfo, their
        // materials' "%1" copies (bsp_d3.c BRUSH MODELS IN A MODE, vkpt
        // process_bsp_entity); the remap above reaches model files only
        if (ent->kind == D3E_MODEL_STATIC && !COM_FileExtension(m->name)[0] && (int)ent->shader_parms[7] == 1)
            e.frame = 1;
        // its colour now, for its "colored" glows (LIVE LIGHTS) - a light's
        // own lamp's flickering with it (LIGHTS' OWN LAMPS)
        e.d3_tint = d3sl_entity_tint(ent);
        if (burning && !(e.flags & (RF_VIEWERMODEL | RF_WEAPONMODEL))) {
            e.d3_burning = true;
            e.d3_burn_time = scene->view.time * 0.001f - ent->shader_parms[7];
            d3_melt_note(scene, ent, &e);   // melting instead (THE BLOODY MELT)
        }
        // its wounds, on the pose it is drawn in (WOUNDS) - not on your own
        // hidden body or the gun
        if (ent->kind == D3E_MODEL_MD5 && !(e.flags & (RF_VIEWERMODEL | RF_WEAPONMODEL)))
            d3_wounds_add(scene, i, &e);
        // its eyes, as drawn (THE EYES, MEASURED: "d3_eyes")
        if (d3_eyes_pending && ent->kind == D3E_MODEL_MD5 && !(e.flags & RF_WEAPONMODEL))
            d3_eyes_measure(&e, ent);
        /* ARCHITECTURE IN THE SKY BAKE (Matt, 2026-12-17, mars_city1's hangar:
           "It looks like the fog and dust is leaking inside"). A cinematic's
           own model - models/md5/cinematics/: the hangar's roof and its doors,
           a bridge, the rover - is part of the place, though the game poses
           it; the hangar's doors stand shut but while the shuttle lands. The
           fog's sky bake counts it as solid (pt_fog_sky_exposure_arch), so
           the haze under the shut roof sees no sky. */
        e.d3_sky_bake = ent->kind == D3E_MODEL_MD5 && !(ent->flags & D3E_ENT_WEAPON) &&
            !Q_strncasecmp(ent->model, "models/md5/cinematics/", 22);
        V_AddEntity(&e);
        drawn++;
    }
    if (d3_eyes_pending) {
        d3_eyes_pending = 0;
        Com_Printf("d3_eyes: done (pupil ON it = the image's middle lies on the eyeball)\n");
    }

    // the humanoids the game took away this frame, kept where they lay
    if (!shot_elsewhere)
        d3_bodies_end(scene->frame);
    d3_bodies_draw(scene->frame, scene->view.time * 0.001f);
    // ...and the casings (KEPT CASINGS)
    if (keep_brass)
        d3_keeper_end(&d3brass, scene->frame);
    if (d3_keep_brass->integer)
        d3_keeper_draw(&d3brass, d3_keep_brass_max, scene->frame, scene->view.time * 0.001f);
    // ...and the gibs (KEPT GIBS)
    if (keep_gibs)
        d3_keeper_end(&d3gibkeep, scene->frame);
    if (d3_keep_gibs->integer)
        d3_keeper_draw(&d3gibkeep, d3_keep_gibs_max, scene->frame, scene->view.time * 0.001f);
    // ...and the broken panes' glass, falling and fallen (GLASS SHARDS)
    d3_shards_draw(scene);

    /* DOOM 3'S FLASHLIGHT (d3_flashlight): the view weapon's projected light
       (d3e_light_t) as Q2RTX's flashlight beam, from where Doom 3 puts it
       (the flashlight model's lens), along its aim, a little ahead so the
       model does not shade it - and riding the drawn view as the weapon does.
       A gun's flash (a point light) is not drawn. Doom 3's lights were all
       left out (the emissives light the world), and the flashlight with them
       (Matt, 2026-11-28: "The flashlight isn't casting light"). */
    for (int i = 0; d3_flashlight->integer && !shot_elsewhere && i < scene->num_lights; i++) {
        const d3e_light_t *l = &scene->lights[i];
        vec3_t dir;
        VectorCopy(l->target, dir);
        if (l->point || VectorNormalize(dir) < 1.0f)
            continue;
        const float axis[3][3] = { { dir[0], dir[1], dir[2] } };
        float drawn_axis[3][3];
        vec3_t org, at;
        VectorMA(l->origin, 8.0f, dir, at);
        d3_reframe(&game_view, &view, at, axis, org, drawn_axis);
        /* AN EMISSIVE FLASHLIGHT (d3_flashlight_emissive 1, live; GitHub #46,
           markusdev: "flashlights to be truly emissive, such that light
           accurately bounces"). No beam: the flashlight's lens - the view
           model's models/items/flashlight/bulb, a small square at its front -
           glows and lights the room as any glowing surface does, all round the
           way it faces (vkpt main.c d3_lens_lights). Matt, 2026-12-08: he
           tried it early and it was noisy and the light went everywhere, and
           the flashlight's own sequences broke - so it is off by default, and
           it goes by this light: it glows only while the game has the light on
           (the script's flashlight( false ) in a cinematic, or the light
           toggled off, takes this light away) and as bright as the light's
           material makes it now (shade: weapons.def lights/flashlight5's
           "rgb bathroomtable[ time * .05 ] * parm3" - alphalabs2's plasma
           discharges dim it by parm3, global_flashlight_intensity). Power 1:
           straight ahead as bright as the beam (cl_flashlight_intensity, as
           the spot light's on its axis: 2 x intensity / 25). Only the view
           model has the lens: none in third person. */
        if (d3_flashlight_emissive->integer) {
            const float k = 2.0f * Cvar_VariableValue("cl_flashlight_intensity") / 25.0f *
                            max(d3_flashlight_emissive_power->value, 0.0f);
            VectorScale(l->shade, k, cl.refdef.d3_lens_glow);
            VectorCopy(drawn_axis[0], cl.refdef.d3_lens_dir);
            break;
        }
        // Doom 3's width: its frustum's half-width at the target (flashTarget
        // 1280, flashRight and flashUp 640: 26.6 degrees), and its picture
        // (d3_beam_profile); 0 = Q2RTX's 90 degrees
        float half = 0;
        qhandle_t profile = 0;
        if (d3_flashlight_beam->integer) {
            const float along = VectorLength(l->target);
            const float across = max(VectorLength(l->right), VectorLength(l->up));
            if (along > 1.0f && across > 0.0f) {
                half = atanf(across / along);
                profile = d3_beam_profile(l->shader, half);
            }
            if (!profile)
                half = 0;
        }
        // its shadow rays pass through the player's body and gun (Doom 3:
        // g_showPlayerShadow 0)
        V_AddFlashlightAt(org, drawn_axis[0], l->color[0], l->color[1], l->color[2],
                          0xD3F10000u | (uint32_t)(l->id & 0xffff), RAD2DEG(half), profile);
    }

    /* A GUN'S FLASH OF LIGHT (d3_muzzle_light): the view weapon's point light
       (d3e_light_t, idWeapon's muzzleFlash: the plasma gun's 0.18 0.70 0.82 at
       radius 120, a quarter of a second a shot) as a light of Q2RTX's, as bright
       as its material makes it this frame (shade: weapons.mtr muzzleflash fades
       it by its table) - the blue the plasma gun throws on the floor and walls
       as it fires (Matt, 2026-11-28, stock's #97). Its intensity is the light's
       radius times d3_muzzle_light; 0 = none (as before). Live. */
    const bool plasma_gun = d3_plasma_gun(scene);
    const bool plasma_light = plasma_gun && d3_plasma_light->integer;
    /* ... AN EDITOR LIGHT (lightedit.c A GUN'S FLASH OF LIGHT; Matt, 2026-12-10:
       "can we make the muzzle flash lights show up in light debug_on so I can
       change their size and positioning?"). Handed over each frame the gun is
       up, lit or not, so its marker can be picked between shots: the view
       gun's model names it; it goes from where the game has the flash - its
       light while it has one, else the view gun's "flash" joint (Weapon.cpp
       UpdateFlashPosition: the light sits on that joint, backed off a wall) -
       or with photo mode's camera moved off (third person) the "flash" joint
       of the gun in the body's hand (worldMuzzleFlash's place; the view
       gun's was in front of the player's face, lighting it - his shot). Its
       offset is in the drawn view's frame. Not taken (light_d3_muzzle 0): as
       below. */
    bool muzzle_taken = false;
    if (d3_muzzle_light->value > 0 && !shot_elsewhere && !plasma_light) {
        const d3e_light_t *flash = NULL;
        for (int i = 0; i < scene->num_lights && !flash; i++)
            if (scene->lights[i].point && scene->lights[i].id)
                flash = &scene->lights[i];
        vec3_t view_joint, world_joint, anchor, shade = { 0, 0, 0 };
        const d3e_entity_t *gun = d3_flash_joint(scene, D3E_ENT_WEAPON, view_joint);
        if (gun) {
            char weapon[MAX_QPATH * 2];
            d3_model_name(weapon, sizeof(weapon), gun->model);
            float radius = 0;
            if (flash) {
                VectorCopy(flash->shade, shade);
                radius = (flash->radius[0] + flash->radius[1] + flash->radius[2]) * (1.0f / 3.0f);
            }
            if (CL_PlayerModel() == CL_PLAYER_MODEL_THIRD_PERSON &&
                d3_flash_joint(scene, D3E_ENT_NOT_IN_VIEW, world_joint))
                VectorCopy(world_joint, anchor);
            else
                d3_reframe_point(&game_view, &view, flash ? flash->origin : view_joint, anchor);
            muzzle_taken = LE_D3Muzzle(weapon, anchor, view.axis, shade, radius);
        }
    }
    for (int i = 0; !muzzle_taken && d3_muzzle_light->value > 0 && !shot_elsewhere && !plasma_light &&
                    i < scene->num_lights; i++) {
        const d3e_light_t *l = &scene->lights[i];
        if (!l->point || !l->id)
            continue;   // (API 15: id 0 is a glow's, below)
        if (max(l->shade[0], max(l->shade[1], l->shade[2])) <= 1.0f / 255.0f)
            continue;
        vec3_t org;
        d3_reframe_point(&game_view, &view, l->origin, org);
        const float radius = (l->radius[0] + l->radius[1] + l->radius[2]) * (1.0f / 3.0f);
        V_AddLight(org, radius * d3_muzzle_light->value, l->shade[0], l->shade[1], l->shade[2]);
        V_SetLightCarried();    // no shadow of the player's own gun or body
    }

    /* THE PLASMA GUN'S LIGHT FROM WHAT GLOWS (d3_plasma_light 1, live). Matt,
       2026-11-28: "Instead of spawning a dynamic light when the plasma gun
       fires can we just make the blue and plasma balls emissive and let the
       light come from that instead." Its flash's light (above) is left out, and
       the light comes from:
         - each ball in flight (the projectile's plasma_bolt.lwo, drawn as two
           added sprites): a sphere light the size of its core where it is,
           as strong as the flash was at its peak (120 x 1.5 from a sphere of
           radius 10) times d3_plasma_ball_light - so it goes down the hall
           with the ball and is gone where it bursts. Stock gives a ball no
           light at all (its def's light keys are commented out).
         - the canisters: Doom 3's nozzle glow (API 15, at the gun's vent joint,
           dimmed for a moment after each shot) as a small sphere light there,
           times d3_plasma_canister_light on the same scale.
       Sphere lights are radiance: the same power from a smaller one takes the
       square of the radii more. The colour is the gun's own (weapon_plasmagun
       flashColor and nozzleGlowColor, 0.18 0.70 0.82). */
    // (a ball keeps its light when the gun is put away; the canisters are the
    // gun's)
    if (d3_plasma_light->integer) {
        static const vec3_t plasma = { 0.18f, 0.70f, 0.82f };
        const float flash_peak = 120.0f * 1.5f;     // V_AddLight's intensity, from a sphere of radius 10
        const float ball = max(d3_plasma_ball_light->value, 0.0f);
        const float ball_radius = 4.0f;
        for (int i = 0; ball > 0 && i < scene->num_entities; i++) {
            const d3e_entity_t *ent = &scene->entities[i];
            if (!ent->model || !Q_stristr(ent->model, "plasma_bolt"))
                continue;
            // the light editor's "plasma_bolt" (lightedit.c A PROJECTILE'S LIGHT)
            CL_ProjectileLight("plasma_bolt", ent->origin, NULL,
                               flash_peak * ball * (10.0f / ball_radius) * (10.0f / ball_radius),
                               ball_radius, plasma[0], plasma[1], plasma[2]);
        }
        const float canister = max(d3_plasma_canister_light->value, 0.0f);
        const float canister_radius = 2.0f;
        for (int i = 0; canister > 0 && plasma_gun && !shot_elsewhere && i < scene->num_lights; i++) {
            const d3e_light_t *l = &scene->lights[i];
            if (l->id || !l->shader || !Q_stristr(l->shader, "plasmaglow"))
                continue;
            if (max(l->shade[0], max(l->shade[1], l->shade[2])) <= 1.0f / 255.0f)
                continue;
            vec3_t org;
            d3_reframe_point(&game_view, &view, l->origin, org);
            V_AddSphereLight(org, flash_peak * canister * (10.0f / canister_radius) * (10.0f / canister_radius),
                             l->shade[0], l->shade[1], l->shade[2], canister_radius);
        }
    }

    // the map's lights as the game has them now (SCRIPTED LIGHTS, LIVE
    // LIGHTS), and the lights that ride things
    d3sl_update(scene);
    d3sl_give_renderer();
    d3_spectrum_give_renderer();    // and where the spectra show (SPECTRUM LIGHTS' REACH)
    d3sl_add_bound(scene);

    // the particles and decals (EFFECTS above): world-space, as the game left
    // them; its smoke given to Flow again this frame, and drawn as particles
    // after the rest where Flow will not have it
    d3_fx_take(scene);
    // the view weapon's flashes and glows (API 14), where the gun is drawn this
    // frame; none in a picture's camera, which holds no gun
    for (int i = 0; i < d3fx.num_weapon; i++) {
        r_quad_t *q = &d3fx.list[d3fx.weapon_index[i]];
        q->image = no_gun ? 0 : d3fx.weapon_image[i];
        for (int k = 0; k < 4; k++)
            d3_reframe_point(&game_view, &view, d3fx.weapon_corner[i][k], q->corner[k]);
    }
    // the holograms' triangles facing away from this frame's view
    for (int i = 0; i < d3fx.num_holo; i++) {
        r_quad_t *q = &d3fx.list[d3fx.holo_index[i]];
        vec3_t e1, e2, normal, to_eye;
        VectorSubtract(q->corner[1], q->corner[0], e1);
        VectorSubtract(q->corner[2], q->corner[0], e2);
        CrossProduct(e2, e1, normal);
        VectorSubtract(cl.refdef.vieworg, q->corner[0], to_eye);
        q->image = DotProduct(normal, to_eye) > 0 ? d3fx.holo_image[i] : 0;
    }
    if (d3_fx->integer) {
        int nquads = d3fx.num;
        // the flying rockets' fire (ROCKETS' FIRE IN FLIGHT)
        d3_flying_emit();
        // the lost souls' fire (LOST SOULS' FIRE), and Doom 3's flames where
        // Flow will not take a soul's
        d3_soul_emit();
        d3soul.hidden = 0;
        for (int q = 0; q < d3soul.num_quads && nquads < D3_MAX_QUADS; q++) {
            if (d3soul.soul[d3soul.quad_soul[q]].drawn)
                d3soul.hidden++;
            else
                d3fx.list[nquads++] = d3soul.quads[q];
        }
        // the vents' steam (VENT STEAM) and the fire jets (FIRE JETS), and
        // their particles where Flow will not take them
        d3_steam_emit();
        for (int q = 0; q < d3steam.num_quads && nquads < D3_MAX_QUADS; q++) {
            if (d3_steam_hides(q))
                d3steam.hidden++;
            else
                d3fx.list[nquads++] = d3steam.quads[q];
        }
        // the wounds on the bodies (WOUNDS), as their bodies are drawn this frame
        for (int q = 0; q < d3wound.num && nquads < D3_MAX_QUADS; q++)
            d3fx.list[nquads++] = d3wound.quads[q];
        // melting bodies' drips and pools (THE BLOODY MELT)
        d3_melt_frame(scene);
        for (int q = 0; q < d3melt.num_quads && nquads < D3_MAX_QUADS; q++)
            d3fx.list[nquads++] = d3melt.quads[q];
        if (nquads) {
            cl.refdef.num_quads = nquads;
            cl.refdef.quads = d3fx.list;
        }
    }

    if (d3_show->integer && cls.realtime - d3.show_time >= 1000) {
        d3.show_time = cls.realtime;
        Com_Printf("Doom 3 scene %d: view (%.0f %.0f %.0f), %d entities: %d drawn (%d md5), "
                   "%d baked, %d without a model, %d models; %d GUIs seen, %d screens given, %d unmatched; "
                   "%d effect quads (%d drawn, %d without a picture, "
                   "%d deformed, %d on the gun; %d of %d steam vents and fire jets as Flow, %d of their particles hidden; "
                   "%d lost souls (%d as Flow fire, %d with its light), %d of their flames and %d smoke trail puffs hidden)\n",
                   scene->frame, scene->view.origin[0], scene->view.origin[1], scene->view.origin[2],
                   scene->num_entities, drawn, md5, baked, undrawn, d3.nummodels,
                   scene->num_guis, d3.guis_given, d3.guis_unmatched,
                   scene->num_quads, d3fx.num, d3fx.skipped,
                   d3fx.deformed, d3fx.num_weapon, d3steam.as_gas, d3steam.num_vents, d3steam.hidden,
                   d3soul.num, d3_soul_count(false), d3_soul_count(true), d3soul.hidden, d3soul.smoke_hidden);
        // ROCKETS' FIRE IN FLIGHT
        int revenants = 0;
        for (int i = 0; i < D3_FLYING; i++)
            revenants += d3flying.rocket[i].index >= 0 && d3flying.rocket[i].flying && d3flying.rocket[i].revenant;
        Com_Printf("  %d rockets flying (%d as Flow fire, %d a revenant's), %d of their exhaust and trail quads hidden\n",
                   d3_flying_count(false), d3_flying_count(true), revenants, d3flying.hidden);
        // HOLES IN A SKIN SUIT: the wounds the engine gave, and the holes they cut
        Com_Printf("  %d wound triangles on the bodies in view, %d holes in skin suits (d3_suit_hole_size %.2f)\n",
                   scene->num_wounds, d3holes.num, d3_suit_hole_size->value);
        // each steam vent (VENT STEAM) and fire jet (FIRE JETS): its mouth
        // and blow, and where its own particles are this scene, drawn or not
        for (int v = 0; v < d3steam.num_vents && v < 8; v++) {
            const d3_steam_vent_t *vent = &d3steam.vent[v];
            const r_flow_emit_t *e = &vent->emit;
            vec3_t mean = { 0, 0, 0 };
            int n = 0;
            for (int q = 0; q < d3steam.num_quads; q++) {
                if (d3steam.quad_decl[q] == vent->decl &&
                    DistanceSquared(d3steam.centre[q], e->origin) < vent->reach * vent->reach) {
                    VectorAdd(mean, d3steam.centre[q], mean);
                    n++;
                }
            }
            if (n)
                VectorScale(mean, 1.0f / n, mean);
            Com_Printf("  %s %s: mouth (%.0f %.0f %.0f) blows (%.2f %.2f %.2f) at %.0f units/s, "
                       "%.0f x %.0f, %s; %d of its particles, round (%.0f %.0f %.0f)\n",
                       vent->follows ? "jet smoke" : e->kind == R_FLOW_JET ? "fire jet" :
                       vent->tail ? "stopped vent" : e->blast ? "steam blast" : "steam vent",
                       vent->decl->name, e->origin[0], e->origin[1], e->origin[2],
                       e->axis[0][0], e->axis[0][1], e->axis[0][2], e->speed,
                       2.0f * e->half[1], 2.0f * e->half[2], vent->drawn ? "Flow" : "particles",
                       n, mean[0], mean[1], mean[2]);
        }
        d3.guis_given = d3.guis_unmatched = 0;
        d3fx.skipped = 0;
    }
}

/*
===============================================================================

JOINTS - lights riding a model the game moves (lightedit.c "attach": the
dropship's headlights, Matt 2026-11-28: "The spot lights you attached to ship
should be editable in the light editor tool")

===============================================================================
*/

// (model)'s joint names, from its .md5mesh's joints block, once a model; NULL
// for a model that is no .md5mesh or has none
static const d3_jointnames_t *d3_joint_names(const char *model)
{
    char key[MAX_QPATH * 2];
    d3_model_name(key, sizeof(key), model);
    for (int i = 0; i < d3.numjointnames; i++)
        if (!strcmp(d3.jointnames[i].model, key))
            return d3.jointnames[i].num ? &d3.jointnames[i] : NULL;

    if (d3.numjointnames == d3.allocjointnames) {
        d3.allocjointnames = max(8, d3.allocjointnames * 2);
        d3.jointnames = Z_Realloc(d3.jointnames, sizeof(d3_jointnames_t) * d3.allocjointnames);
    }
    d3_jointnames_t *jn = &d3.jointnames[d3.numjointnames++];
    memset(jn, 0, sizeof(*jn));
    Q_strlcpy(jn->model, key, sizeof(jn->model));

    char path[MAX_OSPATH];
    char *text = NULL;
    if (Q_stricmp(COM_FileExtension(key), ".md5mesh") ||
        Q_concat(path, sizeof(path), d3.game, "/", key) >= sizeof(path) ||
        FS_LoadFile(path, (void **)&text) < 0 || !text)
        return NULL;

    // joints { "name" parent ( x y z ) ( qx qy qz ) ... }
    const char *s = strstr(text, "joints");
    s = s ? strchr(s, '{') : NULL;
    int alloc = 0;
    while (s && *++s) {
        while (*s && *s != '"' && *s != '}')
            s++;
        if (*s != '"')
            break;
        const char *name = ++s;
        while (*s && *s != '"')
            s++;
        if (!*s)
            break;
        if (jn->num == alloc) {
            alloc = max(32, alloc * 2);
            jn->names = Z_Realloc(jn->names, sizeof(jn->names[0]) * alloc);
            jn->face = Z_Realloc(jn->face, sizeof(jn->face[0]) * alloc);
        }
        const size_t len = min((size_t)(s - name), sizeof(jn->names[0]) - 1);
        memcpy(jn->names[jn->num], name, len);
        jn->names[jn->num][len] = 0;
        /* the rest of the line: its parent and its pose, ( x y z ) ( qx qy qz )
           in the model's space. Its face: the model's +X in the joint's frame,
           column 0 of idQuat::ToMat3 (w = sqrt(1 - x2 - y2 - z2), as
           idCQuat::ToQuat); 0 0 0 unread */
        {
            int parent;
            float o[3], q[3];
            vec_t *face = jn->face[jn->num];
            VectorClear(face);
            if (sscanf(s + 1, " %d ( %f %f %f ) ( %f %f %f )", &parent, &o[0], &o[1], &o[2],
                       &q[0], &q[1], &q[2]) == 7) {
                const float w = sqrtf(fabsf(1.0f - (q[0] * q[0] + q[1] * q[1] + q[2] * q[2])));
                face[0] = 1.0f - 2.0f * (q[1] * q[1] + q[2] * q[2]);
                face[1] = 2.0f * (q[0] * q[1] + w * q[2]);
                face[2] = 2.0f * (q[0] * q[2] - w * q[1]);
            }
        }
        jn->num++;
        while (*s && *s != '\n')    // to the end of the line
            s++;
        if (!*s)
            break;
    }
    FS_FreeFile(text);
    return jn->num ? jn : NULL;
}

static int d3_joint_index(const d3_jointnames_t *jn, const char *joint)
{
    for (int i = 0; jn && i < jn->num; i++)
        if (!Q_stricmp(jn->names[i], joint))
            return i;
    return -1;
}

// (ent)'s joint (j) in the world: its origin and its axes, rows (d3engine.h
// JOINT: model-space point = M * (joint-space point, 1))
static void d3_joint_world(const d3e_entity_t *ent, int j, vec3_t origin, vec3_t axis[3])
{
    const float *m = ent->joints + j * 12;
    VectorCopy(ent->origin, origin);
    for (int r = 0; r < 3; r++)
        VectorMA(origin, m[r * 4 + 3], ent->axis[r], origin);
    for (int c = 0; c < 3; c++) {
        VectorClear(axis[c]);
        for (int r = 0; r < 3; r++)
            VectorMA(axis[c], m[r * 4 + c], ent->axis[r], axis[c]);
    }
}

int CL_D3_JointPoses(const char *model, const char *skin, const char *joint, vec3_t *origins,
                     vec3_t (*axes)[3], int max_poses)
{
    if (!CL_D3_Active() || !model || !model[0])
        return 0;
    const d3e_scene_t *scene = d3_scene();
    if (!scene->has_view)
        return 0;
    char key[MAX_QPATH * 2], name[MAX_QPATH * 2];
    d3_model_name(key, sizeof(key), model);
    int count = 0;
    for (int i = 0; i < scene->num_entities && count < max_poses; i++) {
        const d3e_entity_t *ent = &scene->entities[i];
        if (ent->kind != D3E_MODEL_MD5 || !ent->joints || ent->num_joints <= 0 || !ent->model)
            continue;
        d3_model_name(name, sizeof(name), ent->model);
        if (strcmp(name, key))
            continue;
        // a light the game has on only with that skin (the sentry's beam)
        if (skin && skin[0] && (!ent->skin || Q_stricmp(ent->skin, skin)))
            continue;
        const int j = d3_joint_index(d3_joint_names(key), joint);
        if (j < 0 || j >= ent->num_joints)
            continue;
        d3_joint_world(ent, j, origins[count], axes[count]);
        count++;
    }
    return count;
}

bool CL_D3_NearestJoint(const vec3_t point, const char *joint, char *model, size_t size)
{
    if (!CL_D3_Active())
        return false;
    const d3e_scene_t *scene = d3_scene();
    float best = -1;
    for (int i = 0; i < scene->num_entities; i++) {
        const d3e_entity_t *ent = &scene->entities[i];
        if (ent->kind != D3E_MODEL_MD5 || !ent->joints || ent->num_joints <= 0 || !ent->model)
            continue;
        const d3_jointnames_t *jn = d3_joint_names(ent->model);
        if (!joint || !joint[0]) {
            // no joint named: the nearest such model's joints, listed
            const float d = Distance(point, ent->origin);
            if (jn && (best < 0 || d < best)) {
                best = d;
                Q_strlcpy(model, jn->model, size);
            }
            continue;
        }
        const int j = d3_joint_index(jn, joint);
        if (j < 0 || j >= ent->num_joints)
            continue;
        vec3_t origin, axis[3];
        d3_joint_world(ent, j, origin, axis);
        const float d = Distance(point, origin);
        if (best < 0 || d < best) {
            best = d;
            d3_model_name(model, size, ent->model);
        }
    }
    if (best >= 0 && (!joint || !joint[0])) {
        const d3_jointnames_t *jn = d3_joint_names(model);
        Com_Printf("%s, %d joints:\n", model, jn ? jn->num : 0);
        for (int i = 0; jn && i < jn->num; i++)
            Com_Printf("%s%s", jn->names[i], (i % 6 == 5 || i == jn->num - 1) ? "\n" : "  ");
    }
    return best >= 0;
}

/*
===============================================================================

COMMANDS - for test scripts, which cannot press keys

===============================================================================
*/

// d3_cmd <text>: a line for Doom 3's console ("god", "noclip", "getviewpos")
static void D3_Cmd_f(void)
{
    char cmd[MAX_STRING_CHARS];
    if (!CL_D3_Active()) {
        Com_Printf("Doom 3's game is not running\n");
        return;
    }
    Q_concat(cmd, sizeof(cmd), Cmd_RawArgs(), "\n");
    d3.api->command(cmd);
}

// d3_key <key> <1|0>: a key pressed or let go, as if typed (Quake II key names)
static void D3_Key_f(void)
{
    if (Cmd_Argc() != 3) {
        Com_Printf("Usage: %s <key> <1|0>\n", Cmd_Argv(0));
        return;
    }
    int key = Key_StringToKeynum(Cmd_Argv(1));
    if (key < 0 || !CL_D3_Active()) {
        Com_Printf("no such key, or Doom 3's game is not running\n");
        return;
    }
    if (key >= 'A' && key <= 'Z')
        key += 'a' - 'A';
    d3e_input_t in = { D3E_INPUT_KEY, key, atoi(Cmd_Argv(2)) ? 1 : 0 };
    d3.api->input(&in);
    d3.held[key & 255] = in.down;
    if (in.down)
        d3.any_held = true;
}

// d3_turn <dx> [dy]: mouse motion, in counts (sent in steps, as a mouse would)
static void D3_Turn_f(void)
{
    if (Cmd_Argc() < 2 || !CL_D3_Active()) {
        Com_Printf("Usage: %s <dx> [dy] (in Doom 3's game)\n", Cmd_Argv(0));
        return;
    }
    int dx = atoi(Cmd_Argv(1)), dy = Cmd_Argc() > 2 ? atoi(Cmd_Argv(2)) : 0;
    while (dx || dy) {
        d3e_input_t in = { D3E_INPUT_MOUSE };
        in.dx = dx > 40 ? 40 : dx < -40 ? -40 : dx;
        in.dy = dy > 40 ? 40 : dy < -40 ? -40 : dy;
        d3.api->input(&in);
        dx -= in.dx;
        dy -= in.dy;
    }
}

// d3_skip: Escape as the game takes it (skips a cinematic)
static void D3_Skip_f(void)
{
    if (CL_D3_Active())
        Com_Printf("Doom 3: escape %s\n", d3.api->escape() ? "taken" : "not taken");
}

static const cmdreg_t c_d3[] = {
    { "d3_cmd", D3_Cmd_f },
    { "d3_key", D3_Key_f },
    { "d3_turn", D3_Turn_f },
    { "d3_skip", D3_Skip_f },
    { "d3_eyes", D3_Eyes_f },     // THE EYES, MEASURED
    { NULL }
};

void CL_D3_Init(void)
{
    Cmd_Register(c_d3);
    d3_game = Cvar_Get("d3_game", "1", CVAR_ARCHIVE);
    d3_engine_dir = Cvar_Get("d3_engine_dir", "d3engine", 0);
    d3_draw_entities = Cvar_Get("d3_draw_entities", "1", 0);
    d3_show = Cvar_Get("d3_show", "0", 0);
    d3_smooth = Cvar_Get("d3_smooth", "1", 0);
    d3_smooth_joints = Cvar_Get("d3_smooth_joints", "1", 0);
    d3_volume_dB = Cvar_Get("d3_volume_dB", "9.5", CVAR_ARCHIVE);
    d3_flashlight = Cvar_Get("d3_flashlight", "1", 0);
    d3_flashlight_beam = Cvar_Get("d3_flashlight_beam", "1", 0);
    d3_flashlight_emissive = Cvar_Get("d3_flashlight_emissive", "0", CVAR_ARCHIVE);
    d3_flashlight_emissive_power = Cvar_Get("d3_flashlight_emissive_power", "1", CVAR_ARCHIVE);
    d3_muzzle_light = Cvar_Get("d3_muzzle_light", "1.5", CVAR_ARCHIVE);
    d3_mouse_pace = Cvar_Get("d3_mouse_pace", "1", 0);
    d3_look_ahead = Cvar_Get("d3_look_ahead", "1", 0);
    d3_look_from = Cvar_Get("d3_look_from", "1", 0);
    d3_gl_front_end = Cvar_Get("d3_gl_front_end", "0", 0);
    d3_thread = Cvar_Get("d3_thread", "1", 0);
    // BURN DELAY (Matt, 2026-12-02: "before the imp bodies burn up I think
    // there needs to be a slight delay so it doesn't happen right as soon as
    // they hit the floor"): seconds on top of each def's "burnaway" (the
    // imp's 0.5); 0 = as Doom 3. Live for monsters spawned after a change.
    // Default 0 since 2026-12-02 (Matt: "The default should be exactly what
    // doom3 does"); his 1 is archived in his config.
    d3_burn_delay = Cvar_Get("d3_burn_delay", "0", CVAR_ARCHIVE);
    // LOADING WARM-UP (CL_D3_DrawLoading): 0 = the loading screen goes with
    // the game's first view, as before
    d3_load_warm = Cvar_Get("d3_load_warm", "10", 0);
    // THE BLOODY MELT, off by default since 2026-12-02 (Matt, playing it: "the
    // imps are not burning away. they are bleeding away into a blood spot. You
    // had them burning away before correctly. I just wanted it delayed a little
    // tiny bit") - a death burns away as Doom 3's, later by d3_burn_delay
    d3_melt = Cvar_Get("d3_melt", "0", CVAR_ARCHIVE);
    d3_melt_drips = Cvar_Get("d3_melt_drips", "1", 0);
    d3_melt_pool_time = Cvar_Get("d3_melt_pool_time", "90", 0);
    d3_gui = Cvar_Get("d3_gui", "1", 0);
    // THE ARCADE MACHINE'S TUBE (Matt, 2026-12-09: "Would it be possible to add
    // the CRT filter just on the arcade machine screen?" ... "lets make that an
    // option under the arcade game selection"): pt_crt's tube on the cabinet's
    // screen alone, in the path tracer (path_tracer_rgen.h crt_screen) - 1 its
    // TV (240 lines), 2 its VGA monitor (480). Whatever the cabinet shows:
    // Quake, Quake II or Doom 3's own game. Live.
    d3_arcade_crt = Cvar_Get("d3_arcade_crt", "0", CVAR_ARCHIVE);
    d3_shots = Cvar_Get("d3_shots", "1", 0);
    d3_shot_settle = Cvar_Get("d3_shot_settle", "0.5", 0);
    d3_fx = Cvar_Get("d3_fx", "1", 0);
    // THE SENTRY'S LENS FLARE: 0 not drawn (its light is the light editor's
    // spot), 1 Doom 3's. Live.
    d3_sentry_flare = Cvar_Get("d3_sentry_flare", "0", 0);
    // LOST SOULS' FIRE, all live: on, the box its flames are in (the skull
    // is some 19 units long, Doom 3's flames 13 across round the joint),
    // Doom 3's pictures of it Flow's fire takes the place of and how far from
    // the joint, how far the view's way a soul burns in Flow, and what a lost
    // soul is.
    d3_soul_fire = Cvar_Get("d3_soul_fire", "1", CVAR_ARCHIVE);
    d3_soul_fire_hide = Cvar_Get("d3_soul_fire_hide", "pfiresmall2 boomboom3 fbeam", 0);
    d3_soul_fire_reach = Cvar_Get("d3_soul_fire_reach", "64", 0);
    // its jet (LOST SOULS' FIRE), as Matt tuned it on enpro (flow edit,
    // 2026-12-07: "I think this should be the default this looks more or less
    // perfect" - size 0.725 of 24 long, 3 and 8 wide, amount 0.85, out the
    // back 6; the back of the skull is 11.5 units behind lost_flame1), 60
    // units/s x pt_flow_d3_jet_exit 2.5 out of the nozzle. The rest of his:
    // vkpt flow.c pt_flow_d3_soul_*.
    d3_soul_fire_back = Cvar_Get("d3_soul_fire_back", "6", 0);
    d3_soul_fire_length = Cvar_Get("d3_soul_fire_length", "17.4", 0);
    d3_soul_fire_width = Cvar_Get("d3_soul_fire_width", "2.175", 0);
    d3_soul_fire_tip = Cvar_Get("d3_soul_fire_tip", "5.8", 0);
    d3_soul_fire_speed = Cvar_Get("d3_soul_fire_speed", "60", 0);
    d3_soul_fire_amount = Cvar_Get("d3_soul_fire_amount", "0.85", 0);
    // its smoke trail's puffs: the IMAGE's name - the quads carry the stage's
    // image (textures/particles/barrelpoof), not the material's
    // (barrelpoof_sort), which matched nothing (Matt, 12-07: "I still think I
    // am seeing the doom3 black smoke particle textures")
    d3_soul_smoke_hide = Cvar_Get("d3_soul_smoke_hide", "barrelpoof", 0);
    d3_soul_smoke_reach = Cvar_Get("d3_soul_smoke_reach", "40", 0);
    d3_soul_fire_range = Cvar_Get("d3_soul_fire_range", "3000", 0);
    // the base game's lost souls and RoE's Forgotten Ones (forgotten,
    // forgotten2): their flame joints, the first of the list a model has
    d3_soul_models = Cvar_Get("d3_soul_models", "lostsoul forgotten", 0);
    d3_soul_joint = Cvar_Get("d3_soul_joint", "lost_flame1 head", 0);
    // VENT STEAM, all live: mc_underground's catwalk vents, which Matt asked
    // for (2026-11-30); "*" for every steam, vent or whistle system. Their
    // particles drift out at some 22 units/s on average (mcu_whistletit,
    // 90 units over 4.1 s), and so does the steam: what carries it out now is
    // the new volume the vent puts out (pt_flow_d3_steam_expand) - blown at
    // 77 units/s through the open grille it came out as a fog round the vent
    // (Matt, 12-01). The mouth 8 units deep each way: at 1.5 the pressure
    // solve took the push back and the steam stayed in the louvres (vkpt
    // flow.c VENT STEAM). The steam starts where Doom 3's particles do -
    // inside the vent, 16 units behind the louvres - and is held by the walls
    // (Matt, 12-01: "it should start inside the vent and float out"), so
    // d3_steam_out 0.
    d3_steam = Cvar_Get("d3_steam", "1", CVAR_ARCHIVE);
    d3_steam_systems = Cvar_Get("d3_steam_systems", "mcu_whistletit mc1_understeam", 0);
    // enpro_pipeburst: enpro's two burst pipes (func_emitter_45/46, a 600 unit/s
    // jet then a 2.75 s plume, smokepuff added at 0.28 0.28 0.23) glowed a bright
    // cream in a pitch-dark room (Matt, 2026-12-14: "is there a way to make the
    // doom3 particle steam jets take light from the environment ... If not maybe
    // we can override these with flow"). Flow's steam takes the world's light.
    d3_steam_blasts = Cvar_Get("d3_steam_blasts", "mc2_elevsteamblast enpro_pipeburst", 0);
    d3_steam_blast_width = Cvar_Get("d3_steam_blast_width", "0.15", 0);
    d3_steam_amounts = Cvar_Get("d3_steam_amounts", "mc1_understeam 0.35", 0);
    d3_steam_range = Cvar_Get("d3_steam_range", "1536", 0);
    d3_steam_route = Cvar_Get("d3_steam_route", "1", 0);
    d3_steam_speed = Cvar_Get("d3_steam_speed", "1", 0);
    d3_steam_thick = Cvar_Get("d3_steam_thick", "1", 0);
    d3_steam_out = Cvar_Get("d3_steam_out", "0", 0);
    d3_steam_depth = Cvar_Get("d3_steam_depth", "8", 0);
    d3_steam_hue = Cvar_Get("d3_steam_hue", "0", 0);
    // FIRE JETS, all live (Matt, 2026-12-01: "could we do a flow flame for
    // these fire jets"): mc_underground's firejet, its smoke cloud above it
    // (func_emitter_2 at 908 1040 262, 86 units from firejet1's nozzle) hidden
    // with it. firejet's furthest fire stage: 86 to 129 units/s for 0.9 s,
    // 9 to 71.5 across - a flame some 115 units long, 25 each way at its tip.
    d3_fire = Cvar_Get("d3_fire", "1", CVAR_ARCHIVE);
    // and hh_fire1small2, alphalabs1's caged fire (A FIRE THAT RISES; also 5 on
    // hell1, 4 on hellhole). The other hellhole fires (hh_fire1, _small,
    // _tiny, _huge, ...) can be added here live.
    // And enpro_fire (Matt, 2026-12-06: "Can we make this tub on fire here in
    // enpro a flow fire with smoke"): the broken coolant rod's fire
    // (map_enpro.script rod_replace), rod_fire_emitter1 at -296 360 -3682,
    // bound to the rod - three big ember_mid sprites thrown 400 units/s for
    // 0.2 s along its cone, 45 degrees up and out through the front of the
    // tube, where its glass is broken (enproplasmatube_broke.lwo's glass
    // differs from the whole tube's on its +x half only). Its speed is four
    // times firejet's, so the map's own setting slows its gas
    // (rerelease/maps/flow/d3/enpro.cfg, FLOW EDIT: exit 1 = Doom 3's own
    // 400 units/s, where firejet's 2.5 is tuned for ~107). The script hides
    // the emitter when the rod is swapped out, which ends the jet.
    // + firejet_small (Matt, 2026-12-06, enpro's burst pipe by -2418 2283
    // -284: "a couple fire vents here that should be flow jets"): caverns.prt's
    // smaller firejet - the same four stages, its fire thrown 86 to 300 units/s
    // for 0.9 s, 4 to 40 across. Its jets are func_emitter_47/48 there, 66/67
    // down the shaft below enproburst2 at 438 -2288 -1216, and the cinematic's
    // pipeburstfire1; caverns1, cpu, recycling1, site3 and RoE's erebus3-5 and
    // phobos3 have it too.
    // + comm_fire2 (Matt, 2026-12-06, going down enpro's lift shaft: "the top
    // 2 flames from the pipes had flow however these two do not"): ktest.prt's
    // standing fire - pfirebig2 flames that do not move (0.5 units/s) and
    // rise on "gravity world -94", 53 units in their 0.75 s, as hh_fire1small2
    // (A FIRE THAT RISES). func_emitter_51/53/63 down the shaft below
    // firejet_small's 66/67, func_emitter_59 at 1960 2080 700, and the
    // cinematic's pipeburstfire2.
    // + comm_fire1 (Matt, 2026-12-13, comm1's fire room, "one not using flow"):
    // comm_fire2's sibling in ktest.prt - the same rising pfirebig2 flames and
    // dust, with a ball of flame and embers over it (EMBERS, ONLY WHERE THERE
    // IS NO FLAME). comm1 4, cpu 7, delta1 1, hell1 4, site3 3.
    // + pfire and monounderfire (Matt, 2026-12-19, the crashed monorail car:
    // "can we use the flow fire effect that we have been using for the rest
    // of the fires"): monorail's fire_particle_1/3 (pfire, in and under the
    // car) and fire_particle_2 (monounderfire), hidden until
    // map_monorail.script shows them after the crash. Rising pfirebig2 flames
    // (gravity world -94, 1.1 s: 114 units, A FIRE THAT RISES) - alphalabs1's
    // hh_fire1small2 cage fire again - with a dust cloud and embers over them.
    d3_fire_systems = Cvar_Get("d3_fire_systems", "firejet firejet_small hh_fire1small2 enpro_fire comm_fire2 comm_fire1 pfire monounderfire", 0);
    // FIRE JETS' LAMPS: the map's lamp for a jet, live while Flow has it. Off:
    // the flame lights the room itself now (vkpt flow.c A FIRE JET'S LIGHT,
    // pt_flow_d3_jet_light) - Matt, 2026-12-02: "the actual effect should be
    // emissive not add a point light"
    d3_fire_lamp = Cvar_Get("d3_fire_lamp", "0", 0);
    d3_fire_lamps = Cvar_Get("d3_fire_lamps", "fire", 0);
    d3_fire_lamp_reach = Cvar_Get("d3_fire_lamp_reach", "192", 0);
    // + the rod's smoke (rod_fire_emitter2, enpro_smoke: a dark cloud blown out
    // of the tube's front, 24 units from enpro_fire's nozzle): Flow's jet makes
    // its own smoke from its burning (pt_flow_d3_jet_smoke_per_burn)
    // + the lift shaft's (enpro_elev_smoke: a dark barrelpoof cloud 48-56
    // units over each comm_fire2, func_emitter_52/58/64)
    // + enpro's burst pipes' (Matt, 2026-12-06: "Can we get rid of this doom3
    // particle smoke here at this fire jet if flow is on"): pipeburstsmoke1,
    // flamejetsmoke, at 3924 1044 -70 - 16 units from pipeburstfire1's
    // firejet_small at 3920 1059 -72
    d3_fire_smoke = Cvar_Get("d3_fire_smoke", "firejetsmoke flamejetsmoke enpro_smoke enpro_elev_smoke", 0);
    d3_fire_smoke_range = Cvar_Get("d3_fire_smoke_range", "192", 0);
    d3_fire_speed = Cvar_Get("d3_fire_speed", "1", 0);
    d3_fire_thick = Cvar_Get("d3_fire_thick", "1", 0);
    d3_fire_width = Cvar_Get("d3_fire_width", "0.3", 0);
    d3_fx_spark_emit = Cvar_Get("d3_fx_spark_emit", "1", 0);
    d3_fx_blend_bright = Cvar_Get("d3_fx_blend_bright", "1", 0);
    d3_fx_blend_color = Cvar_Get("d3_fx_blend_color", "1", 0);
    d3_fx_deform = Cvar_Get("d3_fx_deform", "1", 0);
    d3_holograms = Cvar_Get("d3_holograms", "1", 0);
    d3_power = Cvar_Get("d3_power", "1", 0);
    d3_power_gamma = Cvar_Get("d3_power_gamma", "2.2", 0);
    d3_power_dark = Cvar_Get("d3_power_dark", "0.25", 0);
    d3_fx_depth_hack = Cvar_Get("d3_fx_depth_hack", "1", 0);
    d3_wounds = Cvar_Get("d3_wounds", "1", CVAR_ARCHIVE);
    // HOLES IN A SKIN SUIT (Matt, 2026-12-15): on; a hole as wide as the wound's
    // blood decal (hurt02, 20 across: 10 units round - Matt, 12-16: "Damage
    // should poke large holes in the skin the size of the blood decales"; 0.5,
    // 10 across, was too small to see), reaching 12 out from the bone (the
    // suit lies a median 2 units over the revenant's bones, 93% within 13)
    d3_suit_holes = Cvar_Get("d3_suit_holes", "1", 0);
    d3_suit_hole_size = Cvar_Get("d3_suit_hole_size", "1", 0);
    d3_suit_hole_depth = Cvar_Get("d3_suit_hole_depth", "12", 0);
    // KEPT BODIES: the humanoids' bodies stay (and do not burn)
    d3_keep_bodies = Cvar_Get("d3_keep_bodies", "0", CVAR_ARCHIVE);
    d3_keep_bodies_models = Cvar_Get("d3_keep_bodies_models",
        "monsters/zombies monsters/zcc monsters/zct monsters/zfat monsters/skeleton characters/ chars/ heads/", 0);
    d3_keep_bodies_height = Cvar_Get("d3_keep_bodies_height", "36", 0);
    d3_keep_bodies_max = Cvar_Get("d3_keep_bodies_max", "64", 0);
    // ... but not a map's own lying dead it takes away (ONLY ONE THAT FELL); 1: those too
    d3_keep_bodies_props = Cvar_Get("d3_keep_bodies_props", "0", 0);
    // KEPT CASINGS: the guns' spent casings stay where they fell (Matt, 12-02).
    // Default 0 = Doom 3's ("The default should be exactly what doom3 does");
    // his 1 is archived in his config.
    d3_keep_brass = Cvar_Get("d3_keep_brass", "0", CVAR_ARCHIVE);
    d3_keep_brass_models = Cvar_Get("d3_keep_brass_models", "weapons/shell", 0);
    d3_keep_brass_max = Cvar_Get("d3_keep_brass_max", "1024", CVAR_ARCHIVE);
    // KEPT GIBS: a gibbed zombie's pieces stay (Matt, 12-05). 0 = Doom 3's.
    d3_keep_gibs = Cvar_Get("d3_keep_gibs", "0", CVAR_ARCHIVE);
    d3_keep_gibs_models = Cvar_Get("d3_keep_gibs_models", "models/gibs/", 0);
    d3_keep_gibs_max = Cvar_Get("d3_keep_gibs_max", "512", CVAR_ARCHIVE);
    d3_shards = Cvar_Get("d3_shards", "1", 0);
    d3_keep_shards = Cvar_Get("d3_keep_shards", "1", CVAR_ARCHIVE);
    d3_keep_shards_max = Cvar_Get("d3_keep_shards_max", "4096", CVAR_ARCHIVE);
    // HEAD + SHOULDER TESSELLATION (refresh/model_md5.c MD5_TessellateHumans,
    // read when a model loads). Matt, 12-06: on the Doom 3 Effects menu,
    // default off. Registered here so the menu and the config find them
    // before the first Doom 3 model loads.
    Cvar_Get("d3_tess_heads", "0", CVAR_ARCHIVE);
    Cvar_Get("d3_tess_shoulders", "0", CVAR_ARCHIVE);
    // Quake II's rocket is radius 24, push 350, 0.12 s (pt_flow_radius,
    // pt_flow_expansion, pt_flow_burst): Doom 3's a bigger, harder, shorter
    // shove, and its maps' fire burns out sooner (pt_flow_d3_cooling)
    // the one Flow kept (Matt, 2026-11-29: "besides the explosions from rocket
    // launchers, grenades or barrels"): rocket, grenade, barrel, air tank
    d3_fx_flow_rocket = Cvar_Get("d3_fx_flow_rocket", "1", CVAR_ARCHIVE);
    d3_fx_flow_rocket_radius = Cvar_Get("d3_fx_flow_rocket_radius", "30", 0);
    d3_fx_flow_rocket_push = Cvar_Get("d3_fx_flow_rocket_push", "800", 0);
    d3_fx_flow_rocket_burst = Cvar_Get("d3_fx_flow_rocket_burst", "0.08", 0);
    // THE BFG'S BLAST AS FLOW (Matt, 2026-12-14): on, as the page's other
    // Flow rows are; the Doom 3 Effects page turns it off
    d3_fx_flow_bfg = Cvar_Get("d3_fx_flow_bfg", "1", CVAR_ARCHIVE);
    d3_fx_flow_bfg_scale = Cvar_Get("d3_fx_flow_bfg_scale", "1", 0);
    // ROCKETS' FIRE IN FLIGHT (Matt, 2026-12-15): on, as the page's other Flow rows are
    d3_fx_flow_rocket_trail = Cvar_Get("d3_fx_flow_rocket_trail", "1", CVAR_ARCHIVE);
    d3_fx_flow_rocket_trail_models = Cvar_Get("d3_fx_flow_rocket_trail_models", "rocketlauncher/rocket.lwo", 0);
    /* Half Quake II's (Matt, 2026-12-15: at 1 "it's basically engulfing the
       entire rocket"): a puff is pt_flow_rocket_radius (8) x this, made for
       Quake II's rocket, ~18 units long; rocket.lwo is ~8.7. At 0.5 the puff
       (4, Flow's cells 3) is to it what Quake II's is to its own, and 6 behind
       its middle puts the ball at its tail, not round it. */
    d3_fx_flow_rocket_trail_size = Cvar_Get("d3_fx_flow_rocket_trail_size", "0.5", 0);
    d3_fx_flow_rocket_trail_back = Cvar_Get("d3_fx_flow_rocket_trail_back", "6", 0);
    d3_fx_flow_rocket_trail_speed = Cvar_Get("d3_fx_flow_rocket_trail_speed", "100", 0);
    d3_fx_flow_rocket_trail_systems = Cvar_Get("d3_fx_flow_rocket_trail_systems", "rocketblast", 0);
    d3_fx_flow_rocket_trail_hide = Cvar_Get("d3_fx_flow_rocket_trail_hide", "barrelpoof rocketbacklit", 0);
    d3_fx_flow_rocket_trail_reach = Cvar_Get("d3_fx_flow_rocket_trail_reach", "24", 0);
    // A REVENANT'S ROCKET: its own size, as the player's until Matt sets it
    d3_fx_flow_rocket_trail_rev_size = Cvar_Get("d3_fx_flow_rocket_trail_rev_size", "0.5", 0);
    d3_fx_flow_rocket_trail_rev_speed = Cvar_Get("d3_fx_flow_rocket_trail_rev_speed", "600", 0);
    d3_timed =Cvar_Get("d3_timed", "1", 0);
    // PARTS DRAWN ONLY WHILE ALIVE: gone when the burn begins (0: until the body is taken)
    d3_burn_alive_parts = Cvar_Get("d3_burn_alive_parts", "1", 0);
    // GLOWS THAT CHANGE: a model's glows on a clock blink and pulse (0: held still)
    d3_glow_anim = Cvar_Get("d3_glow_anim", "1", 0);
    // IN PHOTO MODE, A LONG EXPOSURE: those glows at their mean (0: the moment it stopped on)
    d3_glow_photo = Cvar_Get("d3_glow_photo", "1", 0);
    d3_crossfade = Cvar_Get("d3_crossfade", "1", 0);
    d3_plasma_light = Cvar_Get("d3_plasma_light", "1", 0);
    d3_plasma_ball_light = Cvar_Get("d3_plasma_ball_light", "1", CVAR_ARCHIVE);
    // 0: the canisters cast no light (Matt, 2026-11-29: "I wanted the muzzle
    // flash dynamic light from the plasma gun gone and replaced with just
    // emissive plasma projectiles. It looks like the muzzle flash dynamic light
    // is on all the time now" - this, at 0.25, lit the gun white, always)
    d3_plasma_canister_light = Cvar_Get("d3_plasma_canister_light", "0", 0);
    d3_scripted_lights = Cvar_Get("d3_scripted_lights", "1", 0);
    // LIGHTS' OWN LAMPS: a light's own model flickers with it (0: its colour only)
    d3_lamp_flicker = Cvar_Get("d3_lamp_flicker", "1", 0);
    // A LAMP FLICKERS WHATEVER ITS FIXTURES DO (0: not under OWN_FLICKER)
    d3_lamp_own_flicker = Cvar_Get("d3_lamp_own_flicker", "1", 0);
    d3_flicker_depth = Cvar_Get("d3_flicker_depth", "2", 0);
    // 0 since 2026-11-29: lights the light editor never saw (LIGHTS THAT RIDE)
    d3_bound_light = Cvar_Get("d3_bound_light", "0", 0);
    d3_bound_light_size = Cvar_Get("d3_bound_light_size", "20", 0);
    for (int i = 0; i < D3_MODEL_HASH; i++)
        d3.hash[i] = -1;
}
