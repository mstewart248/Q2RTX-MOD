/*
The interface between a host - Q2RTX, or the headless test host - and the
Doom 3 engine DLL (d3engine.dll: dhewm3's engine behind our own platform
layer, src/doom3/sys/d3e_main.cpp).

Written fresh for Q2RTX. Plain C so either side can include it. Nothing
here comes from Doom 3: the engine and everything derived from it stays in
the Doom 3 DLLs (license rule, 2026-11-27).

The engine runs on the host's thread: init, frame, command and shutdown are
called from one thread only, which becomes Doom 3's main thread. Text the
engine prints from its own threads is held and handed to print() on that
thread during the next frame. Since version 28 its frames can run on a
thread of their own (threaded(), THE GAME'S OWN THREAD below); the host still
makes every call from its one thread.
*/

#ifndef D3ENGINE_H
#define D3ENGINE_H

#ifdef __cplusplus
extern "C" {
#endif

#define D3E_API_VERSION     32

/*
THE SCENE (version 2, M3): what the engine's renderer front end saw in the
frame just run - the player's view, and every entity in the render world, so
the host draws them with its own renderer. The world itself (the .proc's
areas) is not in it: the host loads that from the map file.

Coordinates are Doom 3's world units. An axis is three rows: the entity's
forward (x), left (y) and up (z) directions in world space.

A JOINT is a 3x4 row-major matrix, rows = model-space x, y, z, the 4th
column the translation: model-space point = M * (joint-space point, 1). They
are in the order of the model's .md5mesh joints - the absolute pose, before
any inverse bind.

Everything a scene points at stays valid until the next frame() or
shutdown().
*/

// d3e_entity_t.kind
#define D3E_MODEL_STATIC    1       // a mesh that does not move: .lwo, .ase, .ma, or a .proc model
#define D3E_MODEL_MD5       2       // a skinned .md5mesh: joints[] is its pose
#define D3E_MODEL_PARTICLE  3       // a .prt particle system
#define D3E_MODEL_OTHER     4       // beams, sprites, liquids... (not drawn by the host yet)

// d3e_entity_t.flags
#define D3E_ENT_IN_VIEW     0x0001  // seen through the portals this frame (its pose is this frame's)
#define D3E_ENT_WEAPON      0x0002  // the player's view weapon (depth hack)
#define D3E_ENT_NO_SHADOW   0x0004
#define D3E_ENT_NOT_IN_VIEW 0x0008  // hidden from the player's own view (his body, his shadow-only parts)

typedef struct d3e_view_s {
    float       origin[3];
    float       axis[3][3];         // forward, left, up
    float       fov_x, fov_y;       // degrees, for the engine's own screen shape
    int         time;               // game time, ms
    int         view_id;
} d3e_view_t;

typedef struct d3e_entity_s {
    const char  *model;             // the render model's name: a file path, or a .proc model's
    const char  *skin;              // the entity's skin decl, or NULL
    const char  *shader;            // a material over every surface, or NULL
    int         kind;               // D3E_MODEL_*
    int         flags;              // D3E_ENT_*
    int         entity_num;         // the game's entity number
    int         index;              // its slot in the render world: stable while it lives
    float       origin[3];
    float       axis[3][3];
    float       shader_parms[12];
    int         num_joints;
    const float *joints;            // num_joints x 12 floats, see JOINT above
    // version 25: how far the view is from it the way one could go - through
    // the portals no shut door blocks (PS_BLOCK_VIEW), portal centre to portal
    // centre; -1: no such way (a shut door, a sealed area). The straight line
    // when the view is in no area (noclip in a wall). d3e_scene.cpp THE WAY TO
    // THE VIEW
    float       route;
} d3e_entity_t;

/*
GUI SCREENS (version 4): the GUIs the frame drew on surfaces in the world - a
console's screen, a door's panel, a video on a monitor - each drawn by the
engine into an image of its own: the GUI's 640 x 480 drawing area, top row
first. On its surface the image covers the texture coordinates from the
floor of their midpoint to +1, top row at t = 0, as Doom 3 lays a GUI on a
surface (renderer/tr_guisurf.cpp R_SurfaceToTextureAxis).
*/
typedef struct d3e_gui_s {
    const char  *model;             // the model the surface is on: a brush model's (= its entity's name), a file's path, "_area<n>"
    const char  *material;          // the surface's material (the one with the guiSurf)
    int         entity_index;       // its render entity's slot (d3e_entity_t.index), -1 = none
    float       origin[3];          // its render entity's origin
    float       center[3];          // the surface's centre, world space
    float       local_center[3];    // the same in its model's space
    int         width, height;
    const unsigned char *rgba;      // width x height x 4 bytes, display (sRGB) values over black; alpha = how much the GUI covers
    int         serial;             // changes whenever the pixels do
} d3e_gui_t;

/*
A LIGHT THE VIEW WEAPON CARRIES (version 8): idWeapon's muzzleFlash render
light - the flashlight's beam (always on while it is up), a gun's flash -
which the game tags lightId 100 + the player's entity number (game/Weapon.h
LIGHTID_VIEW_MUZZLE_FLASH). In the world: its origin, and a projected one's
frustum vectors from there (renderLight_t target, right, up through its axis).
*/
typedef struct d3e_light_s {
    float       origin[3];
    int         point;              // 1 a point light (radius), 0 projected (target, right, up)
    float       radius[3];
    float       target[3], right[3], up[3];
    float       color[3];           // its shaderParms 0-2
    int         id;                 // renderLight_t lightId
    // version 14: its colour as its material makes it now - the first stage
    // that is on, its rgb from the light's registers (a gun's flash fading by
    // its table over the flash's time; 0 when no stage is on)
    float       shade[3];
    // version 15: its material's name ("lights/plasmaglow"). The list holds,
    // besides the tagged lights above (id 100 + ...), the view weapon's
    // untagged ones only the player's view has (id 0, always point lights):
    // the plasma gun's nozzle glow at its canisters (idWeapon::UpdateNozzleFx,
    // its colour dimmed for a moment after each shot), a gun display's light
    const char  *shader;
} d3e_light_t;

/*
A PICTURE THE GAME WANTS OF A VIEW (version 9). Doom 3 draws a view into a
file now and then - an objective's camera shot, shown on the HUD and in the
PDA (idObjective "camShot": maps/game/<map>/<screenshot>.tga), a savegame's
preview - by reading it back from GL, which the engine does not have. So each
one waits here, its file holding a black picture, until the host draws the
view and hands the picture over (shot_done); then the file is written, and
the HUD and the PDA load it again. One a file: a newer request replaces one
still waiting. Requests of another map than the scene's are dropped.
*/
typedef struct d3e_shot_s {
    int         id;                 // what shot_done takes
    const char  *path;              // the file, relative to the game's folder
    d3e_view_t  view;               // the view, its fov for Doom 3's 640 x 480 screen
    int         width, height;      // the picture: Doom 3 squeezes the 4:3 view into it
} d3e_shot_t;

/*
DOOM 3'S OWN MENUS (version 10): the full-screen GUI its session shows in
place of the game - the main menu (New Game, Load Game, Save Game; the rest of
it hidden, src/doom3/sys/d3e_menu.cpp), the story text a new game starts with,
a message box. While one is up it takes all the input, the pointer where the
host puts it (cursor), and the game does not run under it: the scene's 2D is
that GUI. The engine opens its main menu by itself when it starts without a
map.
*/
#define D3E_MENU_NONE       0       // the game, or nothing
#define D3E_MENU_MAIN       1       // the main menu (or a message box over it)
#define D3E_MENU_OTHER      2       // another: the new game's story text, a message box

// version 22: the main menu's button that is the host's (menu_button)
#define D3E_MENU_BUTTON_NONE    0
#define D3E_MENU_BUTTON_OPTIONS 1   // OPTIONS: the host opens its own options

/*
EFFECTS (version 11): what the frame drew that is no model the host loads, as
flat textured quads in world space at Doom 3's colours for the view's time -
  - PARTICLES: every particle of the particle systems in the view (.prt
    models: a bullet's smoke and sparks where it hit, steam, fire) and of the
    game's smoke system (smoke trails, impact puffs), each the quad Doom 3
    made of it this frame - facing the view, or along its motion
  - DECALS: what the game projected onto the world - bullet holes, scorches,
    blood - each the square it projected, on the surface it hit, faded as its
    material's decalInfo says, gone when that is over
  - DEFORMED SURFACES (version 14): the "deform sprite" and "deform tube"
    surfaces of the models in view, as the front end turned them to face the
    view this frame - a gun's muzzle flash, a plasma bolt, the plasma gun's
    canister flames - which the host's own models cannot be
The image is its material's stage's, as the engine names it (no extension:
"textures/particles/spark3"); the blend that stage's. A decal or a deformed
surface gives a quad for each of its stages that is on (a scorch's dark mark
and its glow); a particle, its first. A stage the host cannot draw is left out.
*/
#define D3E_QUAD_ADD        0       // its light added (GL_ONE, GL_ONE)
#define D3E_QUAD_BLEND      1       // over what is behind by its alpha (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA)
#define D3E_QUAD_DARKEN     2       // what is behind darkened by its brightness (GL_ZERO, GL_ONE_MINUS_SRC_COLOR)
// version 20: a HEAT HAZE (heatHaze.vfp, heatHazeWithMask.vfp, ...WithMaskAndVertex):
// nothing of its own drawn, what is behind it bent by a normal map - `image`
// that map (fragmentMap 1), `mask` how much (fragmentMap 2, "" all of it),
// `haze` its scroll (vertexParm 0's s, t, added to its corners' (s, t)) and
// magnitude (vertexParm 1)
#define D3E_QUAD_HAZE       3
// version 21: what is behind multiplied by the image (GL_DST_COLOR, GL_ZERO) -
// a wound on a body (d3e_wound_t); no quad has it
#define D3E_QUAD_FILTER     4

#define D3E_QUAD_PARTICLE   0
#define D3E_QUAD_DECAL      1       // (D3E_QUAD_DEFORM: version 14, below)

typedef struct d3e_quad_s {
    float       corner[4][3];       // the image's (s, t) (0, 1), (0, 0), (1, 0), (1, 1) corners
    float       color[4];           // rgb times the image's; a its alpha (0..1)
    const char  *image;
    int         blend;              // D3E_QUAD_ADD, _BLEND, _DARKEN
    int         kind;               // D3E_QUAD_PARTICLE, _DECAL
    // version 12: a particle's system - its particle decl, the .prt model's
    // name without the extension ("mc1_understeam") - or "" for the game's
    // smoke system (impact puffs, smoke trails) and for decals
    const char  *system;
    // version 14: D3E_QUADF_*; with D3E_QUADF_ST, st[] is the image's (s, t)
    // at each corner (in place of the fixed ones above), the stage's texture
    // matrix applied - one frame of a strip, scrolled, rotated
    int         flags;
    float       st[4][2];
    // version 20: a D3E_QUAD_HAZE's mask image ("" none) and its scroll s,
    // scroll t, magnitude, 0; for the others "" and 0
    const char  *mask;
    float       haze[4];
    // version 21: its particle decl's depthHack - how many units nearer the
    // view Doom 3 means it drawn, so a spray that starts inside a body is seen
    // (burstysquirt, a shot's blood: 20); 0 none. Doom 3 itself used it for a
    // .prt model's particles only, never its smoke system's (where the blood
    // is); it is given for both (a model's deform particles 0, as Doom 3 had
    // them), the corners left where Doom 3 had them
    float       depth_hack;
} d3e_quad_t;

#define D3E_QUAD_DEFORM     2       // (kind) a deform sprite / tube surface: a muzzle flash, a plasma bolt, a gun's glow

#define D3E_QUADF_WEAPON    0x0001  // on the view weapon: drawn where the host draws the gun (d3e_entity_t D3E_ENT_WEAPON)
#define D3E_QUADF_ST        0x0002  // st[] holds its corners' texture coordinates
#define D3E_QUADF_CLAMP     0x0004  // the image clamped past 0..1, not repeated
// THE HOLOGRAMS (version 32, d3e_scene.cpp): a triangle
// (its last corner doubled) of a model's own surface that only adds light. The
// host leaves its model out and draws these (client/doom3.c d3_holograms)
#define D3E_QUADF_SURFACE   0x0008
#define D3E_QUADF_FRONT     0x0010  // seen from its front only: (c2 - c0) x (c1 - c0) points at who sees it

/*
WOUNDS (version 21): what Doom 3 projected onto a body a shot hit - its
damage def's mtr_wound_flesh (textures/decals/hurt02, 20 units across, along
the shot through the whole body; game/Entity.cpp AddLocalDamageEffect) - as
the triangles of the body it covers, each corner one of the .md5mesh's own
vertices with its (s, t) in the wound. They move with the body's vertices,
so the host puts them on its own pose of the model. `mesh` is the mesh's
number in the .md5mesh (in file order); `vert` the mesh's vertices as the
file numbers them. The entity's wounds follow one another in the list, in
the order of the scene's entities; only an entity in the view has them.
*/
typedef struct d3e_wound_s {
    int         entity;             // its scene->entities index
    int         mesh;
    int         vert[3];
    float       st[3][2];           // the image's (s, t) at each corner
    const char  *image;             // as d3e_quad_t's
    int         blend;              // D3E_QUAD_*: hurt02's is D3E_QUAD_FILTER
    float       color[4];           // as d3e_quad_t's
    int         flags;              // D3E_QUADF_CLAMP
} d3e_wound_t;

/*
GLASS SHARDS (version 30): the pieces of every breakable pane that is broken
(func_fracture, game/BrittleFracture.cpp), each triangle of each shard where
it is now in the world: those still in the pane, those falling, and those
lying where they fell - in view or not. A pane still whole is not here (its
entity is its own .proc model then). Corners go counter-clockwise seen from
the front: (corner[1] - corner[0]) x (corner[2] - corner[0]) points along
`normal`. Doom 3 fades a shard that fell from 2 s after it fell to nothing at
5 s, and then takes it away (SHARD_FADE_START, SHARD_ALIVE_TIME): `fade` is
that, 1 until then. The host draws them as glass and keeps the fallen ones
(client/doom3.c GLASS SHARDS).
*/
typedef struct d3e_shard_s {
    float       corner[3][3];
    float       st[3][2];           // the material's (s, t) at each corner
    float       normal[3];
    float       fade;               // 1 whole .. 0 about to be taken away
    int         pane;               // its pane's render slot (d3e_entity_t.index)
    const char  *material;          // its glass's material ("textures/glass/glass1")
} d3e_shard_t;

/*
A LIGHT'S SOUND (version 13): how loud the sound a world light plays is now -
its renderLight_t referenceSound's CurrentAmplitude, 0..1 - which a light's
material reads as "sound" (lights/squarelight1_snd_mod: red ( 0.75 + ( 0.25 *
sound ) ) * Parm0): a fluorescent tube flickers with its own hum. Every world
light with a sound emitter (not the view weapon's), at its origin.
*/
typedef struct d3e_light_sound_s {
    float       origin[3];
    float       amplitude;
} d3e_light_sound_t;

/*
A LIGHT OF A SPECTRUM (version 17): a world light whose material says
"spectrum N" (lights/biground1_snd_spectrum, roundfire_spectrumLight). A
surface whose material has the same spectrum is seen only in such a light -
mc_underground's hell writing, which the invasion's light shows in a flash.
How lit it is now: its colour as its material makes it this frame (the first
stage that is on, its rgb from the light's registers: sound * parm0 ...),
and its own colour (shaderParms 0-2), 0 while it is off.
*/
typedef struct d3e_spectrum_light_s {
    float       origin[3];
    float       radius[3];
    float       color[3];
    float       shade[3];
    int         spectrum;
} d3e_spectrum_light_t;

/*
A WORLD LIGHT AS IT IS NOW (version 18). Matt, 2026-11-29: "Lots of lights
flicker, strobe and change colors. that should all be scripted to work" - the
map's lights the game turns on and off, fades (target_light_fadein/out, the
script's fadeOutLight), recolours (target_entity_setcolor) and breaks, and the
lights that ride things (the hell skulls' fire, bound to their joint). Every
light of the render world but the view weapon's: where it is now, its own
colour (shaderParms 0-2: the game's light level times its _color, 0 while it
is off), its colour as its material makes it this frame (the first stage that
is on: a flicker's table, a hum's sound), its radius (a point light's, else
half its box) and its material's name.
*/
#define D3E_WLF_POINT       0x0001  // a point light (lightRadius), else projected
#define D3E_WLF_NOSHADOWS   0x0002
typedef struct d3e_world_light_s {
    float       origin[3];
    float       radius[3];
    float       color[3];
    float       shade[3];
    int         flags;              // D3E_WLF_*
    char        material[64];       // "lights/roundfire2", lower case
} d3e_world_light_t;

typedef struct d3e_scene_s {
    int                 frame;          // counts the scenes made
    int                 has_view;       // 0 = no 3D view this frame (loading, a menu)
    const char          *map;           // the render world's .proc: "maps/game/<map>.proc"
    d3e_view_t          view;
    int                 num_entities;
    const d3e_entity_t  *entities;
    // version 4
    int                 num_guis;
    const d3e_gui_t     *guis;
    // version 5: the 2D the game draws over its view - the HUD and its
    // crosshair, the PDA, the GUI cursor, fades, blood on the screen - as an
    // image of Doom 3's 640 x 480 virtual screen, top row first, stretched
    // over the whole view. Display (sRGB) values; alpha is how much of the
    // view each pixel covers. Since version 26 the colours are straight (as
    // the pixel shows where it covers: laid over with an ordinary blend), not
    // composited over black, and 0 0 0 0 where nothing covers. NULL until the
    // first frame.
    const unsigned char *screen_rgba;
    int                 screen_width, screen_height;
    int                 screen_serial;  // changes whenever the pixels do
    // version 7
    int                 screen_frame;   // the frame (above) whose 2D they are; 0 none yet
    // version 8: the lights the player's view weapon carries (d3e_light_t)
    int                 num_lights;
    const d3e_light_t   *lights;
    // version 9: the pictures waiting to be drawn (d3e_shot_t)
    int                 num_shots;
    const d3e_shot_t    *shots;
    // version 10: D3E_MENU_*, the session's menu up after the frame; and
    // whether a game is loaded under it (the main menu offers Save Game then)
    int                 menu;
    int                 in_game;
    // version 11: the particles and decals of the view (d3e_quad_t)
    int                 num_quads;
    const d3e_quad_t    *quads;
    // version 13: the world lights' sounds (d3e_light_sound_t)
    int                 num_light_sounds;
    const d3e_light_sound_t *light_sounds;
    // version 17: the lights of a spectrum (d3e_spectrum_light_t)
    int                 num_spectrum_lights;
    const d3e_spectrum_light_t *spectrum_lights;
    // version 18: every world light as it is now (d3e_world_light_t)
    int                 num_world_lights;
    const d3e_world_light_t *world_lights;
    // version 21: the wounds on the bodies in view (d3e_wound_t)
    int                 num_wounds;
    const d3e_wound_t   *wounds;
    // version 24: the ways out of the main menu taken since the engine
    // started - its QUIT CURRENT GAME and EXIT, each confirmed (the game, if
    // one was up, ended; its main menu up, out of a game). The host leaves
    // its page of the menus for its attract loop when this changes
    // (src/doom3/sys/d3e_menu.cpp THE WAYS OUT, client/doom3.c)
    int                 menu_exits;
    // version 26: 1 when any pixel of screen_rgba covers the view; 0 = there
    // is nothing to lay over it (the host need not look at the pixels)
    int                 screen_covered;
    // version 27 (LOOK AHEAD, look_ahead()): the player's own view angles
    // after the tic - pitch, yaw, roll in degrees, Doom 3's (pitch down +,
    // yaw left +), without the bob and kicks the view adds - and D3E_LOOK_*:
    // the axes the game turned as the mouse told it, while the view is the
    // player's eye (0: a cinematic's camera, the PDA, death, no player)
    float               view_angles[3];
    int                 look;
    // version 28 (THE GAME'S OWN THREAD): how long after its tic was due the
    // frame that made this scene was done - the host draws that much later
    float               late_ms;
    // version 29 (LOOK AHEAD on THE GAME'S OWN THREAD): the mouse counts (x,
    // y) the game's tics had taken, all told, by this scene's tic -
    // look_ahead_from() adds what the tics after it took to the turn
    double              look_taken[2];
    // version 30: the broken panes' glass, a triangle each (d3e_shard_t)
    int                 num_shards;
    const d3e_shard_t   *shards;
    // version 32: the game's global shader parms (global0..global7) - a map's
    // power level (client/doom3.c THE POWER). The holograms' quads too
    // (D3E_QUADF_SURFACE)
    float               globals[8];
} d3e_scene_t;

// d3e_scene_t.look, look_ahead()
#define D3E_LOOK_YAW        1
#define D3E_LOOK_PITCH      2

/*
INPUT (version 2): what the player does while the engine has the input, as
the host forwards it. A key is printable ASCII as itself (letters in lower
case) or one of D3E_K_* - numbered as Quake II numbers its keys, so a Quake II
host passes its own. Mouse buttons and the wheel are keys too.
*/
#define D3E_INPUT_KEY       1       // key, down (1 pressed, 0 released)
#define D3E_INPUT_CHAR      2       // ch, a character typed (Latin-1)
#define D3E_INPUT_MOUSE     3       // dx, dy: relative motion, mouse counts

#define D3E_K_BACKSPACE     8
#define D3E_K_TAB           9
#define D3E_K_ENTER         13
#define D3E_K_PAUSE         19
#define D3E_K_ESCAPE        27
#define D3E_K_SPACE         32
#define D3E_K_DEL           127
#define D3E_K_UPARROW       128
#define D3E_K_DOWNARROW     129
#define D3E_K_LEFTARROW     130
#define D3E_K_RIGHTARROW    131
#define D3E_K_ALT           132
#define D3E_K_CTRL          133
#define D3E_K_SHIFT         134
#define D3E_K_F1            135     // .. D3E_K_F1 + 11 = F12
#define D3E_K_INS           147
#define D3E_K_PGDN          148
#define D3E_K_PGUP          149
#define D3E_K_HOME          150
#define D3E_K_END           151
#define D3E_K_CAPSLOCK      154
#define D3E_K_KP_HOME       160     // the keypad: 7 8 9 4 5 6 1 2 3 enter 0 . / - + *
#define D3E_K_KP_UPARROW    161
#define D3E_K_KP_PGUP       162
#define D3E_K_KP_LEFTARROW  163
#define D3E_K_KP_5          164
#define D3E_K_KP_RIGHTARROW 165
#define D3E_K_KP_END        166
#define D3E_K_KP_DOWNARROW  167
#define D3E_K_KP_PGDN       168
#define D3E_K_KP_ENTER      169
#define D3E_K_KP_INS        170
#define D3E_K_KP_DEL        171
#define D3E_K_KP_SLASH      172
#define D3E_K_KP_MINUS      173
#define D3E_K_KP_PLUS       174
#define D3E_K_KP_MULTIPLY   175
#define D3E_K_MOUSE1        200     // left, right, middle, 4, 5
#define D3E_K_MOUSE2        201
#define D3E_K_MOUSE3        202
#define D3E_K_MOUSE4        203
#define D3E_K_MOUSE5        204
#define D3E_K_MWHEELDOWN    210     // a press only: the release is ignored
#define D3E_K_MWHEELUP      211

typedef struct d3e_input_s {
    int         type;               // D3E_INPUT_*
    int         key;                // KEY
    int         down;               // KEY
    int         ch;                 // CHAR
    int         dx, dy;             // MOUSE
} d3e_input_t;

typedef struct d3e_import_s {
    int         api_version;        // D3E_API_VERSION
    const char  *base_path;         // the folder holding base/ (and d3xp/)
    const char  *save_path;         // configs and savegames; made if missing
    void        (*print)(const char *text);    // console text, host thread
    // version 16: Doom 3's loading screen - the map's picture, its name and
    // blurb, LOADING and its bar (guis/map/<map>.gui) - drawn again while a
    // map loads. A map loads within one frame(), seconds that hold the host's
    // thread, so the host shows it now, before returning: width x height x 4,
    // top row first, display (sRGB) values over black, as screen_rgba (alpha
    // the coverage). Host thread. NULL: the host wants none.
    void        (*loading)(const unsigned char *rgba, int width, int height);
} d3e_import_t;

// what frame() returns
#define D3E_RUNNING     0
#define D3E_QUIT        1           // the engine quit (the "quit" command)
#define D3E_FATAL       (-1)        // a fatal error: error() says it; the engine is dead

typedef struct d3e_export_s {
    int         api_version;        // D3E_API_VERSION

    // Doom 3's command line, e.g. "+set" "fs_game" "d3xp" "+map" "game/hell"
    int         (*init)(int argc, const char **argv);
    // one engine frame: input, game tics due by the clock, sound, screen -
    // only when its 60 Hz tic has come; otherwise it returns at once and the
    // last scene stands. It never waits: call it every host frame.
    int         (*frame)(void);
    // console text, appended to the command buffer
    void        (*command)(const char *text);
    // the fatal error's text, or ""
    const char  *(*error)(void);
    // writes the config and shuts the engine down; it cannot be started again
    void        (*shutdown)(void);

    // version 2
    // the scene the last frame() made (has_view 0 until a map is up)
    const d3e_scene_t *(*scene)(void);
    // input (see INPUT): the engine handles it in the next frame()
    void        (*input)(const d3e_input_t *in);
    // Escape, as the game takes it before its menu would open: skips a
    // cinematic or puts the PDA away and returns 1; 0 = nothing to put away
    // (the host opens its own menu; Doom 3's opens only through menu())
    int         (*escape)(void);

    // version 3
    // ms until the game's next tic is due (its 60 Hz clock; < 0 = overdue,
    // the next frame() runs it); the scene came from the tic before it
    float       (*next_tic)(void);

    // version 6
    // 1: the host stops calling frame() for a while (its menu, console, or
    // pause): the game's sounds, which play on by themselves, stop where they
    // are; 0: they go on from there
    void        (*pause)(int paused);

    // version 9
    // a waiting picture (d3e_shot_t) drawn: width x height x 4 bytes, top row
    // first, display (sRGB) values. Written to its file, which the HUD and the
    // PDA then load again. NULL rgba: the host cannot draw it - it is dropped,
    // its file left black.
    void        (*shot_done)(int id, const unsigned char *rgba, int width, int height);

    // version 10 (DOOM 3'S OWN MENUS)
    // 1: the main menu opens - over the game, which stops, when one is
    // loaded; 0: it closes, back to the game (none loaded: it stays)
    void        (*menu)(int open);
    // the pointer over a menu at x, y of Doom 3's 640 x 480 screen; drawn 0:
    // the engine draws none (the host's own pointer shows)
    void        (*cursor)(float x, float y, int drawn);

    // version 19: where an entity of the map is now, by its name
    // ("light_2381"): its origin and axis (rows: its x, y, z in the world);
    // 1, or 0 when there is none now (not spawned yet, removed). Host thread,
    // between frame() calls. The client rides the lights bound to things -
    // a lift's lamp, a skull's fire - and the light editor's lights standing
    // in for them, with it (client/doom3.c LIGHTS THAT RIDE).
    int         (*entity_place)(const char *name, float origin[3], float axis[3][3]);

    // version 22: the main menu's button under x, y of its 640 x 480 screen
    // that the host takes itself (D3E_MENU_BUTTON_*): OPTIONS, whose click
    // the host keeps (the engine is not given it) and opens its own options.
    // NONE when the main menu is not up or the pointer is over no such button.
    int         (*menu_button)(float x, float y);

    // version 23: the floor under a point - the map's collision, straight
    // down at most `depth` units: 1 and where it was met and its normal, or 0
    // (nothing solid that far, no map). Host thread, between frame() calls.
    // A melting body's blood pool lies on it (client/doom3.c THE BLOODY MELT).
    int         (*floor_below)(const float point[3], float depth, float hit[3], float normal[3]);

    // version 27 (LOOK AHEAD): how far the mouse motion the game has not taken
    // yet - held for its next tic, or given and not yet read - will turn the
    // player's view: yaw, pitch in degrees (Doom 3's, as view_angles), from
    // the scene's view_angles, the pitch kept within the game's limits. Returns
    // the scene's look (D3E_LOOK_*); an axis not in it gets 0. Host thread,
    // between frame() calls: the host draws the newest view turned by it, as
    // Quake II draws its own view from the mouse every frame.
    int         (*look_ahead)(float turn[2]);

    /* version 28 (THE GAME'S OWN THREAD, src/doom3/sys/d3e_main.cpp): the
       engine's frames on a thread of its own, each when its 60 Hz tic is due,
       not inside frame() on the host's. With it on:
       - frame() runs nothing: the game runs for a while after each call
         (hold() stops it at once), and the call hands over what the engine
         printed. A map the engine loads holds frame() as before, the loading
         screen given to loading() on the host's thread.
       - the scene changes under the host: it reads scene() (and whatever the
         scene points at) only between sync() and unsync(), and keeps a copy.
       - every other call waits while the engine's thread runs a frame, but
         input(), command() (queued for its next frame), cursor(),
         look_ahead() and error(). Host thread; not threaded(), shutdown()
         or another sync() inside a sync.
       Off (the start): everything as before. */
    void        (*threaded)(int on);
    // hold the engine between its thread's frames: 1 held; 0 (wait 0) a
    // frame is running - try again later. Always 1 with threaded off
    int         (*sync)(int wait);
    void        (*unsync)(void);
    // the game stops after the frame its thread is in, until the next frame()
    void        (*hold)(void);

    /* version 29 (LOOK AHEAD on THE GAME'S OWN THREAD): look_ahead() for the
       scene the host draws, which is not always the newest - the engine's
       thread can run a tic between sync() and the drawing, taking motion
       into a view the host has not read. Matt, 2026-12-04: "The camera
       movement in panning feels juttery even thoug my framerate isn't
       dropping below 60", gone with d3_thread 0: such a tic's motion was in
       neither the drawn view nor the turn, so the view fell short by it and
       caught up at the next scene. The turn here is look_ahead()'s plus
       what the tics after that scene took (its look_taken, from `taken`),
       the pitch kept within the game's limits from that scene's (`pitch`,
       its view_angles[0]). NULL `taken`: look_ahead() as it is. Host thread,
       as look_ahead(). */
    int         (*look_ahead_from)(const double taken[2], float pitch, float turn[2]);

    /* version 31 (THE BFG'S BLAST AS FLOW, client/doom3.c): how far the map
       lets gas go from `start` along each of `count` unit directions, up to
       `distance` - its collision, as floor_below traces it: the first solid
       wall, floor or ceiling; not monsters, players or doors - into `reach`,
       `distance` where nothing is met. 1 done, 0 not (no map: `reach` left
       as it was). All of them under one hold of the engine, so the host asks
       once for a whole blast. Host thread, as floor_below. */
    int         (*reach)(const float start[3], const float (*dirs)[3], int count, float distance, float *reach);
} d3e_export_t;

// d3engine.dll's one export; NULL if the api_version is not this one. The
// engine keeps the import pointer: it must live as long as the engine does.
typedef const d3e_export_t *(*d3e_get_api_t)(const d3e_import_t *import);
#define D3E_GET_API_NAME    "D3E_GetAPI"

#ifdef __cplusplus
}
#endif

#endif // D3ENGINE_H
