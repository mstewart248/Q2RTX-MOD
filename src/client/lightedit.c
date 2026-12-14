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

You should have received a copy of the GNU General Public License along
with this program; if not, write to the Free Software Foundation, Inc.,
51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
*/

//
// lightedit.c -- placing dynamic lights from inside the game
//
// A level-design tool rather than a game feature. The rerelease's own lighting
// is the dynamic_light entities baked into each BSP (dynamiclights.c); these
// are the same kind of light - an analytic light handed to the path tracer -
// but placed by hand from the console and kept in a per-map text file instead
// of in the map. That is the whole point: a light can be placed, judged,
// retuned and deleted while looking at the room it lights, with no map compile
// in between.
//
//   light place   <r> <g> <b> <brightness> [radius] [volscale]
//                                    put a new light just in front of whatever
//                                    the crosshair is on, on the crosshair's
//                                    line (sky or nothing: light_place_dist
//                                    in front of the eye)
//   light replace [<r> <g> <b> <brightness> [radius] [volscale]]
//                                    put a new light there, the same way, that
//                                    STANDS IN for the map light under the
//                                    crosshair. Anything not typed is inherited
//                                    from that entity.
//   light edit <attribute> <value>   change one attribute of the light under the
//                                    crosshair - see the list below
//   light edit <r> <g> <b> <brightness> [radius] [volscale]
//                                    the older all-at-once form, still works
//   light vol  <scale|default>       shorthand for "light edit vol"
//   light print                      the light under the crosshair in full, or
//                                    the whole list
//   light styles                     enumerate the lightstyles this map has
//   light delete                     remove the light under the crosshair
//   light attach  <joint|off>        the light under the crosshair onto that
//                                    joint of the nearest model Doom 3's game
//                                    moves, where it is - it rides it from then
//                                    on, as the dropship's headlights do; bare,
//                                    the nearest model's joints (LE_Attach_f)
//   light debug_on / light debug_off show the lights as spheres
//                                    (Doom 3: each gun's flash of light is one
//                                    while the gun is up - edit it as any other;
//                                    every map's, in maps/lights/d3_muzzle.cfg)
//   light reload                     re-read the file from disk
//   light probe [targetname]         same as probe_trigger, below
//
//   probe_trigger [targetname]       what the button / trigger under the
//                                    crosshair fires, followed down the whole
//                                    chain of relays with their delays, and
//                                    which of those names switch lights - the
//                                    names "light edit trigger_on" takes. Given
//                                    a name, starts the chain from that instead.
//
// r, g, b are 0..255, as typed. brightness is on the same scale - 255 is
// light_scale engine units - but is a real number and is NOT capped at 255, so a
// big, barely-there light can be "brightness .1" and a lamp behind glass
// "brightness 2000". radius is in world units
// and is the size of the emitter sphere, which is what softens the shadow
// edge; it also sets the size of the debug marker and of the crosshair pick
// target, so what is on screen in debug mode is exactly what gets picked.
//
// volscale is the light's VOLUMETRIC SCALE - how much it scatters into the
// fog relative to how much it lights surfaces, which is RTX Remix's per-light
// volumetricRadianceScale. 1 is "the same as its surface lighting", 0 is "lights
// the room but makes no fog at all", and above 1 is a light that is mostly there
// for its beam. Omitting it - or "light vol default" - leaves the light on the
// pt_fog_scale_dynamic class default, and that is what the file stores: the
// column is only written for lights that were actually given one, so raising the
// cvar still moves every light that never had an opinion.
//
// ATTRIBUTES, for "light edit <attribute> <value>"
//
// One at a time, so nothing has to be retyped to change one number:
//
//   rgb <r> <g> <b>        colour, 0..255 each   (also "color", "colour")
//   red <n> / green <n> / blue <n>
//                          one channel of the colour
//   brightness <n>         255 = light_scale units; fractions (.5) and more
//                          than 255 allowed                  (also "bright")
//   radius <n>             emitter size in world units   (also "size")
//   vol <n>                volumetric scale      (also "volume", "volscale")
//   cone <deg|off>         spot cone, a FULL angle; "off" makes it a point
//                          light                 (also "angle")
//   style <n>              lightstyle index - 0 is steady, see "light styles"
//                                                (also "lightstyle")
//   aim                    point it where the camera is looking
//                                                (also "direction")
//   origin                 move it to just in front of what the crosshair is
//                          on, as "place" puts one          (also "move")
//   x <n> / y <n> / z <n>  nudge it <n> units along that world axis (negative
//                          goes back); "x =<n>" sets the coordinate outright.
//                          With the crosshair on no light these move the light
//                          last placed or moved, which a nudge can carry off
//                          the crosshair
//   trigger_on <name>      dark until the game fires <name>, then lit
//   trigger_off <name>     lit until the game fires <name>, then dark
//                          ("light edit trigger_on default" clears either)
//   glow <n|off>           draw a glowing core the size of the emitter, so the
//                          light itself can be SEEN - the lights are otherwise
//                          invisible, and a lamp in a glass bulb looks empty.
//                          1 = as bright as a debug marker at brightness 255,
//                          scaled with brightness; drawn only, lights nothing
//   beam <1|0>             a spot (cone) shines as a FLASHLIGHT's beam: Doom 3's
//                          flashlight picture across its cone in a Doom 3 map,
//                          Q2RTX's flashlight elsewhere. 0 = a plain soft spot.
//                          Brightness 2550 = the player's flashlight
//
// Every INHERITABLE attribute also takes "default", which unstates it and sends
// it back where it came from: the entity for a replacement light, or the plain
// default for a placed one. origin, x, y and z are the light's own and have no
// default. Setting one colour channel of an inherited colour materialises the
// other two from the entity first, so "light edit red 255" means what it looks
// like.
//
// Every light has all of these - a hand-placed light can be given a cone and a
// lightstyle too - and a light that has never been given one behaves exactly as
// it always did: a steady point light.
//
// THE MAP'S OWN LIGHTS
//
// The rerelease's dynamic_light entities no longer light anything themselves.
// They are DORMANT: with debug on they draw as BLACK spheres marking a position,
// and "light print" on one dumps everything the entity says. "light replace"
// then builds a real light that stands in for it - the entity stops emitting for
// good and the new light is drawn instead.
//
// The replacement is a NORMAL light in its own right, placed in front of what
// the crosshair is on rather than at the entity, so its position is yours to
// choose. What it
// takes from the entity is every attribute you did not type: colour, brightness,
// cone, lightstyle, aim - and its SWITCHABILITY, so a light the game turns on and
// off goes on doing that. Anything the entity does not specify falls back to the
// ordinary default, which is what happens with the volumetric scale.
//
// A replaced entity keeps a half-size black marker while debug is on, so a glance
// at a room says which map lights have been dealt with. Deleting the replacement
// puts the entity back to dormant.
//
// A replacement is linked to its entity by the ENTITY's origin, stored as its own
// column: that is the one identity these entities have, it is readable, and it
// survives a recompile as long as the light has not moved. The replacement's own
// origin is separate, because it is allowed to be somewhere else entirely.
//
// Only debug mode makes a dormant map light pickable. With the markers off there
// is nothing on screen to aim at.
//
// light_dormant_markers 0 hides the map lights' markers, dormant and replaced
// alike, and takes them out of picking, while your own lights stay drawn and
// pickable. A light placed right on top of a dormant one is otherwise hard to
// select: the black disc covers it and can win the pick (Matt, 2026-11-24).
//
// LIGHTS THE GAME SWITCHES
//
// The rerelease switches its baked lighting with lightstyles: every "light"
// entity with a targetname gets a style of 32 or above, qrad bakes it into its
// own lightmap layer, and firing the targetname makes light_use flip
// CS_LIGHTS+style between "m" and "a". This renderer never draws lightmaps, so
// a switched room goes dark and then stays dark - mgu4m1's red emergency lights
// (rect_light_02, style 34) are exactly that. But the configstring still flips.
//
// So "trigger_on <name>" looks <name> up among the map's light entities, takes
// their style, and makes this light follow it - INVERTED when those lights start
// on, because "on when fired" of a light that starts lit means "on when it goes
// out". trigger_off is the same with the sense reversed. The name is what is
// stored, not the style, so it reads in the file and survives a recompile that
// renumbers styles. Only names that switch light entities work: nothing else the
// game fires is visible to the client. probe_trigger shows which ones those are.
//
// A switched light toggles each time its name fires, exactly like the map's
// own, and a light_use style_on flicker pattern carries through un-inverted.
//
// The file is <gamedir>/maps/lights/<mapname>.cfg, rewritten in full after
// every change - edit and delete need a rewrite anyway, so append would only
// be a second code path to get wrong. It is read back through the normal
// search path, so a finished set can be packed into a .pkz.
//
// These lights are deliberately NOT gated by cl_dynamic_lights. That cvar
// exists to turn the map's own lighting on for comparison, and a hand-placed
// light has to stay lit while exactly that comparison is being made.
// light_enable is its own switch.
//

#include "client.h"

// Half the renderer's frame budget, MAX_DLIGHTS (512): the other half is for
// the map's own dynamic_lights and the game's flashes, added before these.
#define MAX_EDIT_LIGHTS     256

// Which attributes this light states for itself. Anything not flagged is
// inherited - from the entity for a replacement, from the plain default
// otherwise - and that is what makes "everything I did not type comes from the
// entity" work, and what keeps a light written before an attribute existed
// behaving the way it always did.
#define LE_HAVE_RGB         (1u << 0)
#define LE_HAVE_BRIGHT      (1u << 1)
#define LE_HAVE_RADIUS      (1u << 2)
#define LE_HAVE_VOL         (1u << 3)
#define LE_HAVE_CONE        (1u << 4)
#define LE_HAVE_STYLE       (1u << 5)
#define LE_HAVE_AIM         (1u << 6)
#define LE_HAVE_TRIGGER     (1u << 7)
// A VISIBLE core: the lights here are analytic, and no camera, reflection or
// refraction ray ever sees one - a lamp in a clear glass bulb lights the room
// while the bulb itself looks empty (Matt, 2026-11-16). With a glow the light
// also draws a glowing ball of its emitter radius, in its colour, which those
// rays do see - through glass and refracted by thick glass. Only drawn, never
// lighting anything; the light itself still does that.
#define LE_HAVE_GLOW        (1u << 8)
// A FLASHLIGHT'S BEAM (Matt, 2026-12-11, the commoutside lift's lamp: "a light
// on the front of this platform/lift that faces forward and behaves like a
// flashlight"): a spot whose brightness across its cone is a flashlight's
// picture - Doom 3's lights/flashlight5, which the lift's own light_4014
// projects and the player's beam is drawn with (doom3.c CL_D3_BeamProfile) -
// rather than V_AddSpotLight's even disc with a soft rim. Only a spot.
#define LE_HAVE_BEAM        (1u << 9)

// Longest targetname kept. The game's own are unbounded, but nothing in a
// shipped map comes near this.
#define LE_NAME_LEN         64

typedef struct {
    vec3_t      origin;
    byte        rgb[3];         // 0..255, exactly as typed
    float       brightness;     // 255 = LE_LightScale(), fractions and > 255 allowed
    float       glow;           // LE_HAVE_GLOW: visible core, 1 = matches brightness
    float       radius;         // world units - emitter size, marker, pick size
    float       vol_scale;      // LIGHT_VOLUMETRIC_SCALE_UNSET = class default
    float       cone;           // FULL cone angle in degrees; 0 = point light
    bool        beam;           // LE_HAVE_BEAM: a spot shines as a flashlight's beam
    int         style;          // lightstyle index; 0 = steady
    vec3_t      aim;            // unit vector, only meaningful for a spot

    unsigned    have;           // LE_HAVE_* actually stated by this light

    // >= 0 means this light STANDS IN for that dynamic_light entity: the entity
    // stops emitting and everything not in `have` is inherited from it.
    int         ent_index;
    vec3_t      ent_origin;     // the link key, as stored in the file

    // LE_HAVE_TRIGGER: the targetname this light is switched by. trigger_on
    // means dark until it fires; false is trigger_off, lit until it fires.
    char        trigger[LE_NAME_LEN];
    bool        trigger_on;

    // what `trigger` resolved to, cached by LE_BindTrigger so the per-frame path
    // never searches the lump: the lightstyle to follow (-1 = the name switches
    // no light, and the trigger is ignored), and whether to follow it inverted
    int         trigger_style;
    bool        trigger_invert;

    // ATTACHED to a joint of a model Doom 3's game moves ("attach <model>
    // <joint>", LE_UpdateAttached): local_origin and local_aim are in that
    // joint's frame - what the file holds - and origin and aim the world's,
    // worked out each frame from the first copy of the model in the scene. A
    // light is lit on every copy; with none in the scene it is neither lit,
    // drawn nor pickable. "" = a light that stays put.
    char        attach_model[MAX_QPATH * 2];
    char        attach_joint[LE_NAME_LEN];
    vec3_t      local_origin;
    vec3_t      local_aim;
    bool        attach_live;
    // ... and lit only on the copies wearing this skin ("skin <name>" in the
    // file): a light the game has on only with that skin - the sentry's
    // flashlight, on with skins/models/monsters/sentrybeam. "" every copy.
    char        attach_skin[MAX_QPATH];
    // one of the CARRIED LIGHTS (le_d3_carried[carried - 1]), 0 none: made at
    // map load with `automatic`, written once changed
    int         carried;

    // RIDING with the Doom 3 light it stands in for (ent_index >= 0), one
    // bound to something (doom3.c LIGHTS THAT RIDE): its "_d3light", 0 none.
    // local_origin and local_aim are its place and aim as the map stood -
    // what the file holds - and origin and aim where the game has it now
    // (Matt, 2026-11-29: "I need to be able to edit those bound lights").
    int         ride;
    // made at map load for a bound Doom 3 light (LE_D3BoundLights): written to
    // the file only once it differs from what it was made as
    bool        automatic;

    // A GUN'S FLASH (LE_D3Muzzle): the view weapon's model this light is the
    // flash of, "" none. local_origin and local_aim are in the flash's frame -
    // forward, left, up from where Doom 3 has it - and these are from the last
    // frame the gun was up: that place and frame, the flash's colour then (0
    // between shots), and its last hue and radius as the game made them
    char        muzzle[MAX_QPATH * 2];
    vec3_t      muzzle_anchor;
    vec3_t      muzzle_axis[3];
    vec3_t      muzzle_shade;
    vec3_t      muzzle_hue;
    float       muzzle_game_radius;
    unsigned    muzzle_frame;   // le_frame then; 0 never
    unsigned    muzzle_lit;     // cls.realtime its flash last gave light; 0 never
    // A QUAKE GUN'S FLASH (LE_Q1MuzzleFlash) rather than a Doom 3 one: kept in
    // q1_muzzle.cfg, and the entity it last flashed on, which it follows
    bool        muzzle_q1;
    int         muzzle_entity;
    // A PROJECTILE'S LIGHT (LE_ProjectileLight) rather than a gun's flash: its
    // kind ("rocket", "blaster" ...) is `muzzle`, kept in projectiles.cfg; the
    // frame is the projectile's (forward along its flight, left, up), and the
    // emitter size the game gave it (0: LIGHT_DEFAULT_RADIUS)
    bool        muzzle_proj;
    float       muzzle_game_size;
    float       muzzle_pick;    // how far off the crosshair's ray the one it stands at this frame is

    // each copy's place when it last came to rest, and since when
    // (cls.realtime, 0 = not yet seen): LE_AttachedAtRest
    vec3_t      rest_origin[4];
    unsigned    rest_since[4];
} editlight_t;

// copies of an attached light's model lit at once
#define LE_MAX_ATTACHED_COPIES  4
typedef char le_rest_slots_match[(q_countof(((editlight_t *)0)->rest_since) == LE_MAX_ATTACHED_COPIES) ? 1 : -1];

// An attached light rides the froxel fog's long history once its copy has
// stayed within LE_REST_DRIFT units of one place for LE_REST_MS
#define LE_REST_DRIFT   8.0f
#define LE_REST_MS      500

static editlight_t  *le_lights;
static int          le_num_lights;
static bool         le_debug;

// The light last placed or moved, -1 for none: "light edit x / y / z" fall back
// to it when the crosshair is on no light, since a nudge can carry a light off
// the crosshair and the next nudge would otherwise find nothing. An index, so
// LE_Delete_f and LE_FreeLights keep it in step with the array.
static int          le_moved = -1;

/* A GUN'S FLASH OF LIGHT IS AN EDITOR LIGHT (Matt, 2026-12-10: "In doom3 can we
   make the muzzle flash lights show up in light debug_on so I can change their
   size and positioning?" - with a photo-mode shot of the pistol's flash lighting
   his face and arm from just in front of his eyes). doom3.c hands each frame's
   flash here (LE_D3Muzzle): one light per gun, keyed by its view model, made
   the first time it is seen. Its marker shows only while it gives light (ONLY
   WHILE IT FIRES, 12-11), and it can be picked for a while after a shot; it is
   lit only while the game's flash is, as bright as the flash's material makes
   it at that moment. Where it is: an
   offset in the flash's frame (forward, left, up) from where Doom 3 has the
   flash - the view gun's "flash" joint, or with photo mode's camera moved off
   (third person) the "flash" joint of the gun in the body's hand, which is
   where the shot comes from in that picture. Not stated: as before - the
   game's colour, its radius times d3_muzzle_light, an emitter of 10. Kept for
   every Doom 3 map in maps/lights/d3_muzzle.cfg, once changed; deleted, kept
   off there ("muzzleoff <model>"). light_d3_muzzle 0: the old hidden light. */
static cvar_t       *light_d3_muzzle;
// LE_AddLightsToScene's count, which a flash's light is stamped with when the
// gun is up (editlight_t muzzle_frame) - and the light the pick had then
static unsigned     le_frame = 1;
static int          le_frame_picked = -1;
#define LE_MAX_MUZZLE_OFF   64
static char         le_muzzle_off[LE_MAX_MUZZLE_OFF][MAX_QPATH * 2];
static byte         le_muzzle_off_fam[LE_MAX_MUZZLE_OFF];   // its file: LE_FAM_*
static int          le_num_muzzle_off;

// the files the guns' flashes and the projectiles' lights are kept in, for every
// map of a game (LE_MuzzleFileName). D3 and Q1 match the bool they once were.
enum { LE_FAM_D3, LE_FAM_Q1, LE_FAM_PROJ };

// a gun's flash light whose gun was up a moment ago
static bool LE_MuzzleLive(const editlight_t *l)
{
    return l->muzzle_frame && le_frame - l->muzzle_frame <= 2;
}

/* ONLY WHILE IT FIRES (Matt, 2026-12-11, Image #3 - a big yellow ball over
   the crosshair whenever the gun was up: "it should only show up when the gun
   is actually firing and casting light"). Its marker is drawn only on the
   frames its flash gives light (LE_D3Muzzle). It can be picked while its gun
   is up and for LE_MUZZLE_PICK_MS after its last flash - long enough to open
   the console and type "light edit ..." after a shot - and not otherwise, so
   between fights it no longer sits on the crosshair in front of every other
   light. */
#define LE_MUZZLE_PICK_MS   10000
static bool LE_MuzzlePickable(const editlight_t *l)
{
    return LE_MuzzleLive(l) && l->muzzle_lit && cls.realtime - l->muzzle_lit <= LE_MUZZLE_PICK_MS;
}

/* QUAKE'S FLASHES OF LIGHT ARE EDITOR LIGHTS TOO (Matt, 2026-12-13: "show the
   Q1 muzzle flash lights with light debug_on so I can change their
   size/brightness and everything else ... make the light sizes small radius,
   tweak the volumetrics and position of the muzzle flash light" - with a
   photo-mode shot of the Ranger's shot as a big yellow ball in a fog glow).
   tent.c hands each EF_MUZZLEFLASH here (LE_Q1MuzzleFlash) instead of making
   its own light. One light per gun, made at its first flash: yours by your
   view model (progs/v_shot.mdl, progs/v_rock.mdl ...), anyone else's by their
   own model (progs/soldier.mdl, progs/enforcer.mdl, progs/player.mdl).
   The SAME light in every episode (LE_Q1MuzzleName): the game names its
   models by episode - id1/id1/progs/v_shot.mdl, id1/hipnotic/progs/
   v_shot.mdl, id1/rogue/... - and keyed by that, a gun changed on one
   episode's map (or demo: the attract loop goes from id1 to hipnotic to
   rogue) came back as the game has it on the next episode's (Matt
   2026-12-13: "my changes might not be saving").
   Where: an offset - forward, left, up - from the game's place, 16 up and 18
   along the shooter's facing, in the shooter's frame; it follows the shooter
   for the flash's tenth of a second. Not stated: as before - (1, 0.85, 0.6),
   the shot's 200..231, an emitter of 10, the class's fog. Its marker shows
   while it flashes; yours can be picked while that gun is up and for
   LE_MUZZLE_PICK_MS after its last flash, a monster's while it is in view
   for as long. Kept for every Quake map in id1/maps/lights/q1_muzzle.cfg,
   once changed; deleted, kept off there. light_q1_muzzle 0, or a renderer
   that is not path traced: the old light (tent.c). */
static cvar_t       *light_q1_muzzle;

// a Quake flash giving light now: one per shooter
typedef struct {
    char    gun[MAX_QPATH];     // its light's key (LE_MuzzleFor), "" none
    int     entnum;
    int     die;                // cl.time it goes out (lit while cl.time <= die)
    float   game_radius;        // the shot's brightness as tent.c made it
} leq1flash_t;

#define LE_MAX_Q1_FLASHES   64
static leq1flash_t  le_q1_flashes[LE_MAX_Q1_FLASHES];

static void LE_Q1MuzzleTrack(void);
static void LE_Q1MuzzleDraw(void);

/* A PROJECTILE'S LIGHT IS AN EDITOR LIGHT TOO (Matt, 2026-12-13: "Can we also
   have lights from projectiles modifiable in the light system. They should
   show debug markers when light debug is on and I should be able to change
   them just like the muzzle flashes" - a photo-mode shot of a soldier's
   blaster bolt in flight down a Quake II corridor). The client hands each
   projectile's light here every frame (LE_ProjectileLight) instead of adding
   its own: Quake II's and Quake 1's and Quake III's by their effect (entities.c
   CL_ProjectileLight - rocket, lavaball, blaster, blaster2, hyperblaster,
   hyperblaster2, blueblaster, ionripper, plasma, bfg, bfg_explosion; Quake's
   enforcer laser), Quake III's plasma balls (q3weapons.c), Doom 3's plasma
   balls (doom3.c, "plasma_bolt"). One light per kind, made the first time one
   is seen, lit on every one of that kind in flight. Where: an offset - forward,
   left, up - from the projectile, in its frame (forward = the way it faces,
   which for these is the way it flies). Not stated: as before - each one's
   own colour and brightness as the game gives it that frame, the game's
   emitter size (10, the BFG's 20, Doom 3's ball 4), the class's fog. Its
   marker shows on each one in flight; it can be picked - the one nearest the
   crosshair - while one is in view, and for LE_MUZZLE_PICK_MS after (photo
   mode holds them still). Kept for every map of the game in
   <game>/maps/lights/projectiles.cfg (Doom 3's d3_projectiles.cfg), once
   changed; deleted, kept off there. light_projectiles 0, light_enable 0, or a
   renderer that is not path traced: the old lights. */
static cvar_t       *light_projectiles;

// The map's entity lump, cut down to what probe_trigger and the trigger lookup
// need. Parsed once per map in LE_LoadLights; the lump is never large enough
// (mgu4m1 is 1540 entities) for a linear search per command to matter, and the
// per-frame path only ever uses the style cached in the light's resolve.
typedef struct {
    char    classname[LE_NAME_LEN];
    char    targetname[LE_NAME_LEN];
    char    target[LE_NAME_LEN];
    char    killtarget[LE_NAME_LEN];
    char    pathtarget[LE_NAME_LEN];
    char    message[LE_NAME_LEN];
    vec3_t  origin;
    float   delay;
    float   wait;
    int     model;          // N of "*N", or -1 for a point entity
    int     style;
    int     spawnflags;
} leent_t;

static leent_t      *le_ents;
static int          le_num_ents;

static cvar_t   *light_enable;
static cvar_t   *light_scale;
static cvar_t   *light_place_dist;
static cvar_t   *light_pick_size;
static cvar_t   *light_debug_brightness;
static cvar_t   *light_marker_opacity;
static cvar_t   *light_dormant_markers;

/* BOUND DOOM 3 LIGHTS ARE LIVE LIGHTS (Matt, 2026-11-29: "I need to be able
   to edit those bound lights", "I am still not seeing the d3 bound lights in
   the light debugger", "I turned off the dormant lights and I still wasn't
   seeing them"). Every light of a Doom 3 map bound to something - a lift's
   lamp, the bridge's floor lights, the crane's, a skull's fire - is made a
   light of this editor's as the map loads: lit, its marker coloured, editable
   and deletable like any other, standing in for its map light and riding with
   it (doom3.c LIGHTS THAT RIDE), as lit as the game has it (LIVE LIGHTS). One
   per place: lights standing on one spot get one. It is written to the file
   only once it differs from what it was made as; deleted, the file keeps its
   map light dormant ("mapdormant <entity x y z>"). light_d3_bound 0 (at map
   load): they stay dormant, to replace by hand.
   But not a swinging fixture's or a desk lamp's (bsp_d3.c LAMPS LIGHT
   THEMSELVES, Matt 2026-12-02): their own glow lights the room, and they stay
   dormant. light_d3_lamps 1 (at map load): made like the rest, as before. */
static cvar_t   *light_d3_bound;
static cvar_t   *light_d3_lamps;
#define LE_MAX_KEPT_DORMANT 256
static vec3_t   le_kept_dormant[LE_MAX_KEPT_DORMANT];
static int      le_num_kept_dormant;
static cvar_t   *light_attached_fog;

// Emitter size for a light that does not name one. 10 is what V_AddLight uses
// for an ordinary point light.
#define LIGHT_DEFAULT_RADIUS    10.0f

// Marker size of a DORMANT map light. It has no emitter of its own, and this
// doubles as its crosshair pick size, so it wants to be a comfortable target
// rather than physically meaningful.
#define LE_DORMANT_MARKER_RADIUS    12.0f

// A replaced entity still gets a marker, at this fraction of the dormant size,
// so it reads as "dealt with" rather than as another light to place.
#define LE_REPLACED_MARKER_SCALE    0.5f

// How close a stored entity origin has to be to a candidate's to count as the
// same light. These come out of the BSP with exact origins and the file is
// written at %.1f, so this only has to absorb that rounding; it must stay well
// under the spacing between neighbouring lights.
#define LE_LINK_EPSILON         4.0f

// "light print" lists every map light individually up to this many, and only
// the interesting ones above it.
#define LE_PRINT_ALL_LIMIT      24

/*
=================================================================

  value parsing

=================================================================
*/

// Whether a value means "put this attribute back where it came from".
static bool LE_IsDefaultWord(const char *s)
{
    return !s || !*s || !strcmp(s, "default") || !strcmp(s, "-") ||
           !strcmp(s, "entity");
}

// A typed 0..255 value. Out of range is clamped rather than rejected - a 256
// typed for brightness is obviously meant to be full brightness.
static byte LE_ParseByte(const char *s)
{
    int v = atoi(s);

    clamp(v, 0, 255);
    return v;
}

// A typed brightness. On the colour's 0..255 scale - 255 is LE_LightScale()
// engine units - but a real number, and NOT capped at 255: at a small radius
// even 1 is plenty bright and a big soft light that is barely there needs .5,
// but a lamp inside glass or a fixture wants more than 255 (Matt, 2026-11-16).
// The ceiling is only there to keep a typo from making an infinite light.
#define LE_MAX_BRIGHTNESS   100000.0f

static float LE_ParseBrightness(const char *s)
{
    float v = atof(s);

    clamp(v, 0.0f, LE_MAX_BRIGHTNESS);
    return v;
}

// A typed glow (see LE_HAVE_GLOW): "off" is 0, otherwise any non-negative
// multiplier.
static float LE_ParseGlow(const char *s)
{
    float v = Q_stricmp(s, "off") ? (float)atof(s) : 0.0f;

    clamp(v, 0.0f, LE_MAX_BRIGHTNESS);
    return v;
}

// A typed radius, falling back to the default for a missing or nonsense one.
static float LE_ParseRadius(const char *s)
{
    float r = s ? atof(s) : 0.0f;

    return r > 0.0f ? r : LIGHT_DEFAULT_RADIUS;
}

// A typed volumetric scale. 0 is a real value here - "lights the room, makes no
// fog" - so it must not be confused with absent, which is why this is not just
// atof().
static float LE_ParseVolScale(const char *s)
{
    float v;

    if (LE_IsDefaultWord(s))
        return LIGHT_VOLUMETRIC_SCALE_UNSET;

    v = atof(s);

    return v >= 0.0f ? v : LIGHT_VOLUMETRIC_SCALE_UNSET;
}

/*
=================
LE_Active

Every subcommand that touches the list needs a loaded map: the file name comes
from cl.mapname and the placement trace needs cl.bsp.
=================
*/
static bool LE_Active(void)
{
    if (cls.state != ca_active || !cl.bsp || !cl.mapname[0]) {
        Com_Printf("Must be in a level.\n");
        return false;
    }

    if (!le_lights)
        le_lights = Z_Mallocz(sizeof(editlight_t) * MAX_EDIT_LIGHTS);

    return true;
}

// The 0..255 brightness -> engine light units mapping. The map's own lights come
// out around 128..2048 after cl_dynamic_light_scale, so full brightness here is
// comparable to a bright one of those.
// Where a map's light file lives: a Quake III map's in baseq3/, a Quake 1
// map's in <basedir>/id1/ (files.c reads and writes "id1/" there), anything
// else in the gamedir.
static const char *LE_GamePrefix(void)
{
    if (cl.bsp && cl.bsp->q3)
        return "baseq3/";
    if (cl.bsp && cl.bsp->q1)
        return "id1/";
    return "";
}

static float LE_LightScale(void)
{
    return light_scale ? light_scale->value : 2000.0f;
}

/*
=================================================================

  the entity lump

  Everything the client can know about what the game fires. The
  targetname graph is static, so it can be read straight out of the
  BSP; what is live is only the lightstyle configstrings, and those
  are what a triggered light actually follows.

=================================================================
*/

// advances (data) past one { ... } block. false at the end of the lump or on
// anything malformed, the same contract as CL_ParseEntityBlock.
static bool LE_ParseEnt(const char **data, leent_t *out)
{
    char        key[LE_NAME_LEN];
    const char  *token;

    memset(out, 0, sizeof(*out));
    out->model = -1;

    token = COM_Parse(data);
    if (!*data && !*token)
        return false;
    if (strcmp(token, "{"))
        return false;

    while (1) {
        token = COM_Parse(data);
        if (!*data && !*token)
            return false;
        if (!strcmp(token, "}"))
            break;

        Q_strlcpy(key, token, sizeof(key));

        token = COM_Parse(data);
        if (!*data && !*token)
            return false;

        if (!strcmp(key, "classname"))
            Q_strlcpy(out->classname, token, sizeof(out->classname));
        else if (!strcmp(key, "targetname"))
            Q_strlcpy(out->targetname, token, sizeof(out->targetname));
        else if (!strcmp(key, "target"))
            Q_strlcpy(out->target, token, sizeof(out->target));
        else if (!strcmp(key, "killtarget"))
            Q_strlcpy(out->killtarget, token, sizeof(out->killtarget));
        else if (!strcmp(key, "pathtarget"))
            Q_strlcpy(out->pathtarget, token, sizeof(out->pathtarget));
        else if (!strcmp(key, "message"))
            Q_strlcpy(out->message, token, sizeof(out->message));
        else if (!strcmp(key, "origin"))
            sscanf(token, "%f %f %f", &out->origin[0], &out->origin[1], &out->origin[2]);
        else if (!strcmp(key, "model") && token[0] == '*')
            out->model = atoi(token + 1);
        else if (!strcmp(key, "delay"))
            out->delay = atof(token);
        else if (!strcmp(key, "wait"))
            out->wait = atof(token);
        else if (!strcmp(key, "style"))
            out->style = atoi(token);
        else if (!strcmp(key, "spawnflags"))
            out->spawnflags = atoi(token);
    }

    return true;
}

static void LE_FreeEnts(void)
{
    Z_Free(le_ents);
    le_ents = NULL;
    le_num_ents = 0;
}

static void LE_LoadEnts(void)
{
    const char  *data;
    leent_t     ent;
    int         count = 0;

    LE_FreeEnts();

    if (!cl.bsp || !cl.bsp->entitystring)
        return;

    data = cl.bsp->entitystring;
    while (LE_ParseEnt(&data, &ent))
        count++;

    if (!count)
        return;

    le_ents = Z_Mallocz(sizeof(leent_t) * count);

    data = cl.bsp->entitystring;
    while (le_num_ents < count && LE_ParseEnt(&data, &le_ents[le_num_ents]))
        le_num_ents++;
}

// What a targetname switches, as far as lighting goes.
typedef struct {
    int     style;          // -1 = no switchable light has that name
    int     count;          // how many light entities it switches
    bool    starts_on;
    bool    mixed;          // those lights disagree on style or start state
} leswitch_t;

// Whether this lump entry is a light the game can switch. SP_light only hooks
// light_use for a targetnamed light on style 32 or above - below that the style
// is a shared animation (flicker, pulse) that firing the name cannot change.
// A Quake 1 map's light_fluoro, light_globe... too: g_q1.c spawns a switched
// one as Quake II's light
static bool LE_IsSwitchLight(const leent_t *e)
{
    if (!e->targetname[0] || e->style < 32 || e->style >= MAX_LIGHTSTYLES)
        return false;
    if (!strcmp(e->classname, "light"))
        return true;
    return cl.bsp && cl.bsp->q1 && !strncmp(e->classname, "light_", 6);
}

static bool LE_FindSwitch(const char *name, leswitch_t *out)
{
    memset(out, 0, sizeof(*out));
    out->style = -1;

    if (!name || !*name)
        return false;

    for (int i = 0; i < le_num_ents; i++) {
        const leent_t *e = &le_ents[i];
        bool on = !(e->spawnflags & 1);     // START_OFF

        if (!LE_IsSwitchLight(e) || strcmp(e->targetname, name))
            continue;

        if (!out->count) {
            out->style = e->style;
            out->starts_on = on;
        } else if (e->style != out->style || on != out->starts_on) {
            out->mixed = true;
        }
        out->count++;
    }

    return out->count > 0;
}

/*
=================
LE_BindTrigger

Resolves a light's trigger name to the style it follows. Called whenever the name
or the entity lump changes - on load, and after every edit - never per frame.

"trigger_on" is dark until the name fires. If the lights with that name start
OFF, firing turns them on, so following their style directly is right; if they
start ON, firing turns them off, and this light has to be their inverse.
trigger_off is the same with the sense reversed.
=================
*/
static void LE_BindTrigger(editlight_t *l)
{
    leswitch_t sw;

    l->trigger_style = -1;
    l->trigger_invert = false;

    if (!(l->have & LE_HAVE_TRIGGER))
        return;

    if (!LE_FindSwitch(l->trigger, &sw))
        return;

    l->trigger_style = sw.style;
    l->trigger_invert = l->trigger_on ? sw.starts_on : !sw.starts_on;
}

// How lit a light's trigger has it right now, as a multiplier. 1 for a light
// with no trigger, or one whose name switches nothing.
static float LE_TriggerValue(const editlight_t *l)
{
    float v;

    if (!(l->have & LE_HAVE_TRIGGER) || l->trigger_style < 0)
        return 1.0f;

    // 'a' is 0. A non-inverted light keeps any style_on flicker the map gave
    // its switch; an inverted one can only be on or off.
    v = CL_LightStyleValue(l->trigger_style);
    if (l->trigger_invert)
        v = v > 0.0f ? 0.0f : 1.0f;

    return v;
}

/*
=================================================================

  inheritance

  A light states some attributes and inherits the rest. LE_Resolve is
  the single place that decides what a light actually is, so the
  renderer, the printout and the file all agree.

=================================================================
*/

// The entity a replacement light stands in for, or NULL for a plain one.
static cdynamiclight_t *LE_Entity(const editlight_t *l)
{
    if (l->ent_index < 0)
        return NULL;

    return CL_GetDynamicLight(l->ent_index);
}

/*
=================
LE_EntityBrightness

The entity's own brightness expressed on the editor's 0..255 scale.

This has to be converted, not copied. A dynamic_light's intensity is
shadowlightintensity * shadowlightradius and it reached the tracer multiplied by
cl_dynamic_light_scale, while a light here is 0..255 through LE_LightScale(). So
this is the brightness that reproduces what "cl_dynamic_lights 1" shows for that
entity, which makes replacing one a visually neutral act and every change after
it deliberate.

Note that a small light lands very low on this scale - a shadowlightradius of 100
comes out around 5 - which is faithful but leaves little room to tune downwards.
light_scale is the knob if that becomes annoying.
=================
*/
static float LE_EntityBrightness(const cdynamiclight_t *c)
{
    float scale = LE_LightScale();
    float bright = 0.0f;

    // a Quake 1 light is on this scale already (dynamiclights.c), and a bright
    // one is past 255 (light 2500 = 253)
    if (c->q1_brightness > 0.0f)
        return max(c->q1_brightness, 0.01f);

    if (scale > 0.0f)
        bright = c->intensity * Cvar_VariableValue("cl_dynamic_light_scale")
                 / scale * 255.0f;

    // a light that resolves to 0 would be invisible and read as a bug, so it
    // gets a small floor - dim, but lit. Brightness is a float now, so a small
    // entity keeps its fraction instead of rounding up to a whole step.
    clamp(bright, 0.01f, 255.0f);
    return bright;
}

typedef struct {
    float   color[3];
    float   intensity;      // engine units, before the lightstyle
    float   radius;
    float   vol_scale;
    float   cone;           // FULL degrees; 0 with is_spot means "engine default"
    int     style;
    vec3_t  aim;
    bool    is_spot;
    bool    switched_on;    // the game may have the source entity turned off
    int     d3light;        // the Doom 3 light it stands for (LIVE LIGHTS), 0 none
} leresolved_t;

static void LE_Resolve(const editlight_t *l, leresolved_t *out)
{
    const cdynamiclight_t *c = LE_Entity(l);

    memset(out, 0, sizeof(*out));
    out->switched_on = true;

    // colour
    if (l->have & LE_HAVE_RGB) {
        for (int i = 0; i < 3; i++)
            out->color[i] = l->rgb[i] / 255.0f;
    } else if (c) {
        VectorCopy(c->color, out->color);
    } else if (l->muzzle[0]) {
        // a gun's flash: its hue as the game made it last (A GUN'S FLASH OF LIGHT)
        VectorCopy(l->muzzle_hue, out->color);
    } else {
        VectorSet(out->color, 1.0f, 1.0f, 1.0f);
    }

    // brightness
    if (l->have & LE_HAVE_BRIGHT)
        out->intensity = (l->brightness / 255.0f) * LE_LightScale();
    else if (c)
        out->intensity = (LE_EntityBrightness(c) / 255.0f) * LE_LightScale();
    else if (l->muzzle[0] && (l->muzzle_q1 || l->muzzle_proj))
        // as tent.c lit it: the shot's 200..231 (LE_Q1MuzzleDraw uses each shot's
        // own); a projectile's as the game lit the last one (LE_ProjectileLight
        // uses each one's own)
        out->intensity = l->muzzle_game_radius;
    else if (l->muzzle[0])
        // as doom3.c lit it: the flash's radius times d3_muzzle_light, at the
        // peak of the flash (LE_D3Muzzle scales it by the flash now)
        out->intensity = l->muzzle_game_radius * max(Cvar_VariableValue("d3_muzzle_light"), 0.0f);
    else
        out->intensity = LE_LightScale();

    // emitter size. The entity has no emitter size of its own - its
    // shadowlightradius is reach, and that is already folded into its intensity
    // - so this falls straight through to the default for a replacement too.
    // A Quake 1 light is the exception: its replacement keeps the 4 its old
    // import had (cdynamiclight_t.emitter_radius).
    // A projectile's keeps the one the game gave it (A PROJECTILE'S LIGHT).
    out->radius = (l->have & LE_HAVE_RADIUS) ? l->radius
                : (c && c->emitter_radius > 0.0f) ? c->emitter_radius
                : (l->muzzle[0] && l->muzzle_game_size > 0.0f) ? l->muzzle_game_size : LIGHT_DEFAULT_RADIUS;

    // volumetric scale. The entity may carry one; if it does not, the class
    // default is the answer, which is the sentinel either way.
    if (l->have & LE_HAVE_VOL)
        out->vol_scale = l->vol_scale;
    else if (c)
        out->vol_scale = c->vol_scale;
    else
        out->vol_scale = LIGHT_VOLUMETRIC_SCALE_UNSET;

    // shape. A stated cone of 0 means "point light" - that is the whole reason
    // `have` exists rather than a sentinel value.
    if (l->have & LE_HAVE_CONE) {
        out->cone = l->cone;
        out->is_spot = l->cone > 0.0f;
    } else if (c) {
        out->cone = c->cone_angle;
        out->is_spot = c->is_spot;
    }

    // lightstyle
    if (l->have & LE_HAVE_STYLE)
        out->style = l->style;
    else if (c)
        out->style = c->style;

    // aim
    if (l->have & LE_HAVE_AIM)
        VectorCopy(l->aim, out->aim);
    else if (c)
        VectorCopy(c->direction, out->aim);
    else
        VectorClear(out->aim);

    // A POINT dynamic_light has no direction at all, so inheriting from one and
    // then giving the light a cone would hand V_AddSpotLight a zero vector.
    // Straight down is the fallback: it is where a ceiling fixture points, and
    // it is at least a direction. "light edit aim" is how to mean something else.
    if (out->is_spot && VectorLength(out->aim) < 0.001f)
        VectorSet(out->aim, 0.0f, 0.0f, -1.0f);

    // and whether the game currently has the source entity lit
    if (c)
        out->switched_on = CL_DynamicLightSwitchedOn(c);
    // and a Doom 3 light, how lit (LIVE LIGHTS)
    if (c)
        out->d3light = c->d3light;
}

/*
=================================================================

  attached lights

  A light on a joint of a model Doom 3's game moves: the dropship's
  headlights ride it as it lifts off (Matt 2026-11-28: "The spot
  lights you attached to ship should be editable in the light editor
  tool"). The file holds its place and aim in the joint's frame; each
  frame they are put in the world from the first copy of the model in
  the scene, so everything that reads origin and aim - the marker,
  the pick, "light edit x / origin / aim" - works on it as on any
  light, and LE_StoreAttached takes an edit back into the joint's
  frame.

=================================================================
*/

// (local) in the frame (origin, axis rows) -> the world
static void LE_FromJoint(const vec3_t origin, const vec3_t axis[3], const vec3_t local, vec3_t out)
{
    VectorCopy(origin, out);
    for (int c = 0; c < 3; c++)
        VectorMA(out, local[c], axis[c], out);
}

static void LE_DirFromJoint(const vec3_t axis[3], const vec3_t local, vec3_t out)
{
    VectorClear(out);
    for (int c = 0; c < 3; c++)
        VectorMA(out, local[c], axis[c], out);
    VectorNormalize(out);
}

// the world's place and aim of each copy of an attached light's model; how many
static int LE_AttachedCopies(const editlight_t *l, vec3_t origins[LE_MAX_ATTACHED_COPIES],
                             vec3_t aims[LE_MAX_ATTACHED_COPIES])
{
    vec3_t  joints[LE_MAX_ATTACHED_COPIES], axes[LE_MAX_ATTACHED_COPIES][3];
    int     n = CL_D3_JointPoses(l->attach_model, l->attach_skin, l->attach_joint, joints, axes,
                                 LE_MAX_ATTACHED_COPIES);

    for (int i = 0; i < n; i++) {
        LE_FromJoint(joints[i], axes[i], l->local_origin, origins[i]);
        LE_DirFromJoint(axes[i], l->local_aim, aims[i]);
    }
    return n;
}

/*
Whether copy k of an attached light, now at `origin`, has stood still long
enough to ride the froxel fog's long history, as a light that stays put does
(V_MarkLightFixture). Matt, 11-28, at the ship in mars_city1's hangar: "can we
put these placed lights on the front of the ship on the long froxel history.
The fog is too noisy here". The long history (pt_fog_froxel_history, ~1.7 s)
would drag a flying ship's fog behind it, so with light_attached_fog 1 a copy
rides it only once it has stayed within LE_REST_DRIFT units of one place for
LE_REST_MS, and goes back to the short one the moment it leaves. 2 = always
long, 0 = always short (the old rule).
*/
static bool LE_AttachedAtRest(editlight_t *l, int k, const vec3_t origin)
{
    if (light_attached_fog->integer >= 2)
        return true;
    if (light_attached_fog->integer <= 0 || k < 0 || k >= LE_MAX_ATTACHED_COPIES)
        return false;

    if (!l->rest_since[k] ||
        DistanceSquared(origin, l->rest_origin[k]) > LE_REST_DRIFT * LE_REST_DRIFT) {
        VectorCopy(origin, l->rest_origin[k]);
        l->rest_since[k] = cls.realtime ? cls.realtime : 1;
        return false;
    }
    return cls.realtime - l->rest_since[k] >= LE_REST_MS;
}

// each attached light's world place and aim, from the first copy; each riding
// one's from where its Doom 3 light is now
static void LE_UpdateAttached(void)
{
    CL_RideDynamicLights();
    for (int i = 0; i < le_num_lights; i++) {
        editlight_t *l = &le_lights[i];
        vec3_t      origins[LE_MAX_ATTACHED_COPIES], aims[LE_MAX_ATTACHED_COPIES];

        if (l->ride) {
            CL_D3_LightRide(l->ride, l->local_origin, l->origin, 0);
            if ((l->have & LE_HAVE_AIM) &&
                CL_D3_LightRide(l->ride, l->local_aim, l->aim, RIDE_DIR))
                VectorNormalize(l->aim);
            continue;
        }
        if (!l->attach_model[0])
            continue;
        l->attach_live = LE_AttachedCopies(l, origins, aims) > 0;
        if (!l->attach_live)
            continue;
        VectorCopy(origins[0], l->origin);
        if (l->have & LE_HAVE_AIM)
            VectorCopy(aims[0], l->aim);
    }
}

// an edit of an attached light's world place or aim, back into its joint's
// frame (the first copy's, as LE_UpdateAttached put it in the world)
static void LE_StoreAttached(editlight_t *l)
{
    vec3_t  joints[1], axes[1][3], delta;

    // a gun's flash: into the flash's frame as it last was (LE_D3Muzzle)
    if (l->muzzle[0]) {
        VectorSubtract(l->origin, l->muzzle_anchor, delta);
        for (int c = 0; c < 3; c++) {
            l->local_origin[c] = DotProduct(delta, l->muzzle_axis[c]);
            l->local_aim[c] = (l->have & LE_HAVE_AIM) ? DotProduct(l->aim, l->muzzle_axis[c]) : 0.0f;
        }
        return;
    }
    if (l->ride) {
        CL_D3_LightRide(l->ride, l->origin, l->local_origin, RIDE_BACK);
        if (l->have & LE_HAVE_AIM)
            CL_D3_LightRide(l->ride, l->aim, l->local_aim, RIDE_BACK | RIDE_DIR);
        else
            VectorClear(l->local_aim);
        return;
    }
    if (!l->attach_model[0] ||
        CL_D3_JointPoses(l->attach_model, l->attach_skin, l->attach_joint, joints, axes, 1) < 1)
        return;
    VectorSubtract(l->origin, joints[0], delta);
    for (int c = 0; c < 3; c++) {
        l->local_origin[c] = DotProduct(delta, axes[0][c]);
        l->local_aim[c] = (l->have & LE_HAVE_AIM) ? DotProduct(l->aim, axes[0][c]) : 0.0f;
    }
    l->attach_live = true;
}

/*
=================================================================

  the file

=================================================================
*/

// Applies one "<key> <value...>" attribute from a file line. Returns how many
// tokens it consumed, or 0 if the key is not one of ours.
static int LE_ApplyKeyedToken(editlight_t *l, int argc, int i)
{
    const char *key = Cmd_Argv(i);

#define NEED(n) do { if (i + (n) >= argc) return 0; } while (0)

    if (!strcmp(key, "rgb")) {
        NEED(3);
        for (int c = 0; c < 3; c++)
            l->rgb[c] = LE_ParseByte(Cmd_Argv(i + 1 + c));
        l->have |= LE_HAVE_RGB;
        return 4;
    }
    if (!strcmp(key, "bright")) {
        NEED(1);
        l->brightness = LE_ParseBrightness(Cmd_Argv(i + 1));
        l->have |= LE_HAVE_BRIGHT;
        return 2;
    }
    if (!strcmp(key, "radius")) {
        NEED(1);
        l->radius = LE_ParseRadius(Cmd_Argv(i + 1));
        l->have |= LE_HAVE_RADIUS;
        return 2;
    }
    if (!strcmp(key, "glow")) {
        NEED(1);
        l->glow = LE_ParseGlow(Cmd_Argv(i + 1));
        l->have |= LE_HAVE_GLOW;
        return 2;
    }
    if (!strcmp(key, "beam")) {
        NEED(1);
        l->beam = atoi(Cmd_Argv(i + 1)) != 0;
        l->have |= LE_HAVE_BEAM;
        return 2;
    }
    if (!strcmp(key, "vol")) {
        NEED(1);
        if (!LE_IsDefaultWord(Cmd_Argv(i + 1))) {
            l->vol_scale = LE_ParseVolScale(Cmd_Argv(i + 1));
            l->have |= LE_HAVE_VOL;
        }
        return 2;
    }
    if (!strcmp(key, "cone")) {
        NEED(1);
        if (!LE_IsDefaultWord(Cmd_Argv(i + 1))) {
            l->cone = max(0.0f, (float)atof(Cmd_Argv(i + 1)));
            l->have |= LE_HAVE_CONE;
        }
        return 2;
    }
    if (!strcmp(key, "style")) {
        NEED(1);
        if (!LE_IsDefaultWord(Cmd_Argv(i + 1))) {
            l->style = atoi(Cmd_Argv(i + 1));
            clamp(l->style, 0, MAX_LIGHTSTYLES - 1);
            l->have |= LE_HAVE_STYLE;
        }
        return 2;
    }
    if (!strcmp(key, "aim")) {
        NEED(3);
        for (int c = 0; c < 3; c++)
            l->aim[c] = atof(Cmd_Argv(i + 1 + c));
        if (VectorNormalize(l->aim) > 0.0f)
            l->have |= LE_HAVE_AIM;
        return 4;
    }
    if (!strcmp(key, "trigger_on") || !strcmp(key, "trigger_off")) {
        NEED(1);
        Q_strlcpy(l->trigger, Cmd_Argv(i + 1), sizeof(l->trigger));
        l->trigger_on = !strcmp(key, "trigger_on");
        l->have |= LE_HAVE_TRIGGER;
        return 2;
    }
    if (!strcmp(key, "attach")) {
        NEED(2);
        Q_strlcpy(l->attach_model, Cmd_Argv(i + 1), sizeof(l->attach_model));
        Q_strlcpy(l->attach_joint, Cmd_Argv(i + 2), sizeof(l->attach_joint));
        return 3;
    }
    if (!strcmp(key, "skin")) {
        NEED(1);
        Q_strlcpy(l->attach_skin, Cmd_Argv(i + 1), sizeof(l->attach_skin));
        return 2;
    }

#undef NEED

    return 0;
}

/*
=================
LE_Q1EntityLights

A QUAKE 1 MAP WITH NO LIGHT FILE (light_q1_entities 1): its own light
entities, as the lights a file would have held. Quake put them only into its
lightmaps, which the path tracer does not use, so a map Matt has not lit in
Remix was black but for its fullbright textures and its sky (q1/dm3,
2026-11-20). They come in exactly as tools/q1matdev.py writes the ones he left
alone on his Remix maps - "on there at QuakeSpasm's strength": white unless
_color says otherwise, radius 4, and brightness = QuakeSpasm-RTX's sphere light
(5.073e-4 x light^2) x K (1/40) over lightedit's 2000 / (255 x 25) - light^2 x
4.0426e-5, so the usual "light 300" is 3.64. A light with a targetname follows
it (trigger_on if it starts off, trigger_off if not); styles 1-31 animate.
Over MAX_EDIT_LIGHTS the dimmest go. "light save" writes them to the map's
file, after which that file is what loads.
=================
*/
#define LE_Q1_BRIGHT_PER_LIGHT2     4.0426e-5f

static int LE_Q1CompareBrightness(const void *a, const void *b)
{
    const float ba = ((const editlight_t *)a)->brightness, bb = ((const editlight_t *)b)->brightness;
    return ba < bb ? 1 : ba > bb ? -1 : 0;
}

static void LE_Q1EntityLights(void)
{
    static cvar_t   *light_q1_entities;
    editlight_t     *all = NULL;
    int             num = 0, total = 0;
    const char      *data;

    // 0 since 2026-11-21: a Quake 1 map's lights are dormant map lights now,
    // black markers to "light replace" as Quake II's are (dynamiclights.c) -
    // Matt: "a bunch of map lights came over as light editor lights ... They
    // shouldn't cast any light and they should show up as black spheres". 1
    // is the copy into the editor as below, on a map with no light file.
    if (!light_q1_entities)
        light_q1_entities = Cvar_Get("light_q1_entities", "0", 0);
    if (!light_q1_entities->integer || !cl.bsp || !cl.bsp->q1 || !cl.bsp->entitystring)
        return;

    // every light entity, then the brightest MAX_EDIT_LIGHTS of them
    for (int pass = 0; pass < 2; pass++) {
        data = cl.bsp->entitystring;
        while (1) {
            char        classname[LE_NAME_LEN] = "", targetname[LE_NAME_LEN] = "";
            vec3_t      origin = { 0, 0, 0 }, color = { 1, 1, 1 };
            float       light = 300;
            int         style = 0, spawnflags = 0;
            bool        has_origin = false;
            const char  *tok = COM_Parse(&data);

            if (!data || tok[0] != '{')
                break;
            while (1) {
                char key[LE_NAME_LEN];

                tok = COM_Parse(&data);
                if (!data || !tok[0] || tok[0] == '}')
                    break;
                Q_strlcpy(key, tok, sizeof(key));
                tok = COM_Parse(&data);
                if (!data)
                    break;
                if (!strcmp(key, "classname"))
                    Q_strlcpy(classname, tok, sizeof(classname));
                else if (!strcmp(key, "targetname"))
                    Q_strlcpy(targetname, tok, sizeof(targetname));
                else if (!strcmp(key, "origin"))
                    has_origin = sscanf(tok, "%f %f %f", &origin[0], &origin[1], &origin[2]) == 3;
                else if (!strcmp(key, "light") || !strcmp(key, "_light"))
                    light = atof(tok);
                else if (!strcmp(key, "_color") || !strcmp(key, "color"))
                    sscanf(tok, "%f %f %f", &color[0], &color[1], &color[2]);
                else if (!strcmp(key, "style"))
                    style = atoi(tok);
                else if (!strcmp(key, "spawnflags"))
                    spawnflags = atoi(tok);
            }
            if (!data)
                break;

            // light, light_fluoro, light_torch_small_walltorch, light_globe...
            if (Q_strncasecmp(classname, "light", 5) || (classname[5] && classname[5] != '_') ||
                !has_origin || light <= 0)
                continue;

            if (pass == 0) {
                total++;
                continue;
            }
            if (num >= total)
                break;

            editlight_t *l = &all[num++];
            memset(l, 0, sizeof(*l));
            VectorCopy(origin, l->origin);

            // q1matdev.py's brightness_rgb: the colour at its peak, the peak in
            // the brightness; 0..255 or 0..1 alike
            if (color[0] > 1.5f || color[1] > 1.5f || color[2] > 1.5f)
                VectorScale(color, 1.0f / 255.0f, color);
            float peak = max(color[0], max(color[1], color[2]));
            if (peak <= 0) {
                VectorSet(color, 1, 1, 1);
                peak = 1;
            }
            for (int i = 0; i < 3; i++) {
                float c = color[i] / peak;
                l->rgb[i] = (byte)Q_rint((c < 0 ? 0 : c > 1 ? 1 : c) * 255);
            }
            l->brightness = light * light * LE_Q1_BRIGHT_PER_LIGHT2 * peak;
            l->radius = 4.0f;
            l->vol_scale = LIGHT_VOLUMETRIC_SCALE_UNSET;
            l->ent_index = -1;
            l->trigger_style = -1;
            l->have = LE_HAVE_RGB | LE_HAVE_BRIGHT | LE_HAVE_RADIUS;
            if (style > 0 && style < 32) {
                l->style = style;
                l->have |= LE_HAVE_STYLE;
            }
            if (targetname[0]) {
                Q_strlcpy(l->trigger, targetname, sizeof(l->trigger));
                l->trigger_on = spawnflags & 1;
                l->have |= LE_HAVE_TRIGGER;
            }
        }

        if (pass == 0) {
            if (!total)
                return;
            all = Z_Mallocz(sizeof(editlight_t) * total);
        }
    }

    qsort(all, num, sizeof(*all), LE_Q1CompareBrightness);
    if (num > MAX_EDIT_LIGHTS) {
        Com_DPrintf("%s: %d light entities, keeping the brightest %d\n", cl.mapname, num, MAX_EDIT_LIGHTS);
        num = MAX_EDIT_LIGHTS;
    }

    le_lights = Z_Mallocz(sizeof(editlight_t) * MAX_EDIT_LIGHTS);
    memcpy(le_lights, all, sizeof(editlight_t) * num);
    le_num_lights = num;
    Z_Free(all);

    for (int i = 0; i < le_num_lights; i++)
        LE_BindTrigger(&le_lights[i]);

    Com_Printf("%d lights from %s's own light entities (no light file)\n", le_num_lights, cl.mapname);
}

// the kept-dormant entry for a map light standing at `o`, -1 none
static int LE_KeptDormant(const vec3_t o)
{
    for (int i = 0; i < le_num_kept_dormant; i++)
        if (Distance(le_kept_dormant[i], o) <= 0.5f)  // the lift's are 4 apart
            return i;
    return -1;
}

// a Doom 3 light LE_D3BoundLights makes an editor light at load: one bound to
// something, or a fire jet's lamp (doom3.c FIRE JETS' LAMPS)
static bool LE_D3Automatic(int live)
{
    return CL_D3_LightBound(live) || CL_D3_LightFireLamp(live);
}

/* CARRIED LIGHTS (Matt, 2026-12-06, the sentry on enpro: "this light should be
   a bright flashlight", "update this character so it's flash light works
   approrately"). A light a Doom 3 character carries that the game spawns at
   run time, so no map light stands for it and the renderer never had it - the
   sentry lit its way with a projected light (script/ai_character_sentry.script
   spawn_flashlight: lights/sentrylight, bound to its head's "light" joint, 640
   units long, its frustum 0.5 wide at 1 out), and all that showed here was the
   glow of its lens flare. Made at each Doom 3 map's load as an attached light
   of this editor's - marker, edit and delete as any other's - lit on each copy
   of the model wearing the skin the game gives it while its light is on
   (flashlight_on: sentrybeam; off: sentrynobeam). Written to the map's file
   only once changed; deleted, the file keeps it off ("carriedoff <model>
   <joint>"). light_d3_carried 0 (at map load): none made.
     The sentry's: aim = the sentry's facing when the script binds the light
   (its ik_pose, initial.md5anim) in the joint's frame - the joint's x axis is
   (0.991, 0.012, 0.132) in the model then (Doom 3's joint maths, scratchpad
   sentry/aim.py); cone 48 full (sentrylight.tga is dark 24 degrees out, half as
   bright at 15); its colour the picture's core (164 157 141); brightness 2550
   = 20000 at light_scale 2000, cl_flashlight_intensity's: as bright at its
   core as the player's flashlight. */
typedef struct {
    const char  *model;     // as CL_D3_JointPoses takes it
    const char  *joint;
    const char  *skin;      // lit on the copies wearing it
    float       aim[3];     // in the joint's frame
    byte        rgb[3];
    float       brightness;
    float       cone;       // full degrees
} le_carried_t;

static const le_carried_t le_d3_carried[] = {
    { "models/md5/monsters/sentry/sentry.md5mesh", "light", "skins/models/monsters/sentrybeam",
      { 0.9912f, -0.1317f, 0.0121f }, { 255, 244, 219 }, 2550.0f, 48.0f },
};

// deleted ("carriedoff" in the file): not made at this map's loads
static bool     le_carried_off[q_countof(le_d3_carried)];
static cvar_t   *light_d3_carried;

// the carried light (le_d3_carried) attached to that model's joint, -1 none
static int LE_CarriedFor(const char *model, const char *joint)
{
    for (int c = 0; c < q_countof(le_d3_carried); c++)
        if (!Q_stricmp(model, le_d3_carried[c].model) && !Q_stricmp(joint, le_d3_carried[c].joint))
            return c;
    return -1;
}

// (l) as carried light (c) is made
static void LE_CarriedMake(editlight_t *l, int c)
{
    const le_carried_t *d = &le_d3_carried[c];

    memset(l, 0, sizeof(*l));
    l->ent_index = -1;
    l->vol_scale = LIGHT_VOLUMETRIC_SCALE_UNSET;
    l->radius = LIGHT_DEFAULT_RADIUS;
    l->trigger_style = -1;
    for (int k = 0; k < 3; k++)
        l->rgb[k] = d->rgb[k];
    l->brightness = d->brightness;
    l->cone = d->cone;
    VectorCopy(d->aim, l->local_aim);
    VectorNormalize(l->local_aim);
    VectorCopy(l->local_aim, l->aim);
    l->have = LE_HAVE_RGB | LE_HAVE_BRIGHT | LE_HAVE_CONE | LE_HAVE_AIM;
    Q_strlcpy(l->attach_model, d->model, sizeof(l->attach_model));
    Q_strlcpy(l->attach_joint, d->joint, sizeof(l->attach_joint));
    Q_strlcpy(l->attach_skin, d->skin, sizeof(l->attach_skin));
    l->carried = c + 1;
    l->automatic = true;
}

// a carried light as it was made: nothing about it changed
static bool LE_CarriedUnchanged(const editlight_t *l)
{
    editlight_t made;

    if (l->carried < 1 || l->carried > q_countof(le_d3_carried))
        return false;
    LE_CarriedMake(&made, l->carried - 1);
    return l->have == made.have && !memcmp(l->rgb, made.rgb, sizeof(made.rgb)) &&
           l->brightness == made.brightness && l->cone == made.cone &&
           l->radius == made.radius && !l->trigger[0] &&
           VectorLength(l->local_origin) <= 0.05f &&
           DotProduct(l->local_aim, made.local_aim) >= 0.99999f &&
           !Q_stricmp(l->attach_model, made.attach_model) &&
           !Q_stricmp(l->attach_joint, made.attach_joint) &&
           !Q_stricmp(l->attach_skin, made.attach_skin);
}

// CARRIED LIGHTS: one each at a Doom 3 map's load - but not where the file
// already has a light on that joint (one changed and written) or keeps it off
static void LE_D3CarriedLights(void)
{
    int made = 0;

    if (!light_d3_carried || !light_d3_carried->integer)
        return;
    for (int c = 0; c < q_countof(le_d3_carried) && le_num_lights < MAX_EDIT_LIGHTS; c++) {
        bool taken = le_carried_off[c];
        for (int i = 0; i < le_num_lights && !taken; i++)
            taken = le_lights[i].attach_model[0] &&
                    LE_CarriedFor(le_lights[i].attach_model, le_lights[i].attach_joint) == c;
        if (taken)
            continue;
        LE_CarriedMake(&le_lights[le_num_lights++], c);
        made++;
    }
    if (made)
        Com_DPrintf("%d Doom 3 carried light%s made editor lights (light_d3_carried)\n",
                    made, made == 1 ? "" : "s");
}

// A Quake gun's light's key: its model without the episode the game named it
// by - id1/<episode>/progs/v_shot.mdl is progs/v_shot.mdl, one light for
// that gun in every episode (QUAKE'S FLASHES OF LIGHT). Anything else as it is.
static void LE_Q1MuzzleName(const char *name, char *out, size_t size)
{
    if (!Q_strncasecmp(name, "id1/", 4)) {
        const char *rest = strchr(name + 4, '/');
        if (rest && rest[1]) {
            Q_strlcpy(out, rest + 1, size);
            return;
        }
    }
    Q_strlcpy(out, name, size);
}

// A GUN'S FLASH OF LIGHT: the light for the gun with view model `weapon`, NULL none
static editlight_t *LE_MuzzleFor(const char *weapon)
{
    for (int i = 0; i < le_num_lights; i++)
        if (le_lights[i].muzzle[0] && !Q_stricmp(le_lights[i].muzzle, weapon))
            return &le_lights[i];
    return NULL;
}

// whether that gun's flash light was deleted (kept off for every map)
static bool LE_MuzzleIsOff(const char *weapon)
{
    for (int i = 0; i < le_num_muzzle_off; i++)
        if (!Q_stricmp(le_muzzle_off[i], weapon))
            return true;
    return false;
}

// (l) as a gun's flash light is first made: all as the game has it
static void LE_MuzzleMake(editlight_t *l, const char *weapon)
{
    memset(l, 0, sizeof(*l));
    l->ent_index = -1;
    l->vol_scale = LIGHT_VOLUMETRIC_SCALE_UNSET;
    l->radius = LIGHT_DEFAULT_RADIUS;
    l->trigger_style = -1;
    Q_strlcpy(l->muzzle, weapon, sizeof(l->muzzle));
    VectorSet(l->muzzle_hue, 1.0f, 1.0f, 1.0f);
    VectorSet(l->muzzle_axis[0], 1.0f, 0.0f, 0.0f);
    VectorSet(l->muzzle_axis[1], 0.0f, 1.0f, 0.0f);
    VectorSet(l->muzzle_axis[2], 0.0f, 0.0f, 1.0f);
    l->automatic = true;
}

// a gun's flash light with nothing changed: not written (the game's own)
static bool LE_MuzzleUnchanged(const editlight_t *l)
{
    return !l->have && VectorLength(l->local_origin) <= 0.05f;
}

// the guns' flash lights' file: every Doom 3 map's, or every Quake map's (in
// id1/); the projectiles' lights', every map's of the game (in its own
// directory - Doom 3's named apart, as it shares Quake II's)
static const char *LE_MuzzleFileName(int fam)
{
    if (fam == LE_FAM_PROJ)
        return cl.bsp && cl.bsp->d3 ? "d3_projectiles" : "projectiles";
    return fam == LE_FAM_Q1 ? "q1_muzzle" : "d3_muzzle";
}

// its lines' word: "muzzle" / "muzzleoff", "projectile" / "projectileoff"
static const char *LE_MuzzleWord(int fam)
{
    return fam == LE_FAM_PROJ ? "projectile" : "muzzle";
}

static int LE_MuzzleFamily(const editlight_t *l)
{
    return l->muzzle_proj ? LE_FAM_PROJ : l->muzzle_q1 ? LE_FAM_Q1 : LE_FAM_D3;
}

// (key) kept off - deleted - in file (fam)
static void LE_MuzzleSetOff(const char *key, int fam)
{
    if (le_num_muzzle_off >= LE_MAX_MUZZLE_OFF)
        return;
    for (int i = 0; i < le_num_muzzle_off; i++)
        if (!Q_stricmp(le_muzzle_off[i], key))
            return;
    Q_strlcpy(le_muzzle_off[le_num_muzzle_off], key, sizeof(le_muzzle_off[0]));
    le_muzzle_off_fam[le_num_muzzle_off++] = (byte)fam;
}

/* The guns' flash lights as d3_muzzle.cfg (q1_muzzle.cfg) keeps them, at each
   Doom 3 (Quake) map's load - and the projectiles' lights, projectiles.cfg, at
   every map's:
     muzzle "<view model>"  <forward left up>  [rgb r g b] [bright n] [radius r] ...
     muzzleoff "<view model>"   (deleted: no flash of light)
     projectile "<kind>"  <forward left up> ...   projectileoff "<kind>" */
static void LE_ReadMuzzleLights(int fam)
{
    char    path[MAX_QPATH], off_word[32];
    char    *buffer, *s, *p;
    int     read = 0, kept_off = 0;
    const char *word = LE_MuzzleWord(fam);

    // that file's deleted ones go: it says again which are
    for (int i = 0; i < le_num_muzzle_off; ) {
        if (le_muzzle_off_fam[i] == fam) {
            le_num_muzzle_off--;
            memmove(le_muzzle_off[i], le_muzzle_off[i + 1], sizeof(le_muzzle_off[0]) * (le_num_muzzle_off - i));
            memmove(le_muzzle_off_fam + i, le_muzzle_off_fam + i + 1, le_num_muzzle_off - i);
        } else {
            i++;
        }
    }
    Q_concat(off_word, sizeof(off_word), word, "off");
    if (!le_lights)
        le_lights = Z_Mallocz(sizeof(editlight_t) * MAX_EDIT_LIGHTS);
    Q_concat(path, sizeof(path), LE_GamePrefix(), "maps/lights/", LE_MuzzleFileName(fam), ".cfg");
    FS_LoadFile(path, (void **)&buffer);
    if (!buffer)
        return;

    for (s = buffer; *s; s = p + 1) {
        p = strchr(s, '\n');
        if (p)
            *p = 0;
        const char *t = s + strspn(s, " \t\r");
        if (!(t[0] == '/' && t[1] == '/')) {
            char key[MAX_QPATH];

            Cmd_TokenizeString(s, false);
            const int argc = Cmd_Argc();
            // a Quake gun by its model without the episode (LE_Q1MuzzleName);
            // an older file's lines of one gun from each episode come to one
            // light, the first line's - id1's own, written before the others
            if (fam == LE_FAM_Q1)
                LE_Q1MuzzleName(Cmd_Argv(1), key, sizeof(key));
            else
                Q_strlcpy(key, Cmd_Argv(1), sizeof(key));
            if (argc >= 2 && !strcmp(Cmd_Argv(0), off_word)) {
                LE_MuzzleSetOff(key, fam);
                kept_off++;
            } else if (argc >= 5 && !strcmp(Cmd_Argv(0), word) && !LE_MuzzleFor(key) &&
                       le_num_lights < MAX_EDIT_LIGHTS) {
                editlight_t *l = &le_lights[le_num_lights++];
                LE_MuzzleMake(l, key);
                l->automatic = false;
                l->muzzle_q1 = fam == LE_FAM_Q1;
                l->muzzle_proj = fam == LE_FAM_PROJ;
                for (int k = 0; k < 3; k++)
                    l->local_origin[k] = atof(Cmd_Argv(2 + k));
                for (int i = 5; i < argc; ) {
                    const int used = LE_ApplyKeyedToken(l, argc, i);
                    if (!used) {
                        Com_WPrintf("%s: unknown attribute \"%s\"\n", path, Cmd_Argv(i));
                        break;
                    }
                    i += used;
                }
                l->attach_model[0] = l->attach_joint[0] = l->attach_skin[0] = 0;
                VectorCopy(l->aim, l->local_aim);   // in the flash's frame
                LE_BindTrigger(l);
                read++;
            }
        }
        if (!p)
            break;
    }
    FS_FreeFile(buffer);
    if (read || kept_off)
        Com_Printf("%d %s light%s from %s (%d kept off)\n", read,
                   fam == LE_FAM_PROJ ? "projectile" : "gun flash", read == 1 ? "" : "s", path, kept_off);
}

static void LE_WriteKeyedTail(qhandle_t f, const editlight_t *l, unsigned skip);

// ... and written back: every one changed, and the ones kept off (nothing to
// keep and no file yet: none made)
static void LE_WriteMuzzleFile(int fam)
{
    char        buffer[MAX_OSPATH], dir[MAX_QPATH], path[MAX_QPATH];
    qhandle_t   f;
    int         written = 0, changed = 0, off = 0;
    const bool  q1 = fam == LE_FAM_Q1;
    const char  *word = LE_MuzzleWord(fam);

    for (int i = 0; i < le_num_lights; i++)
        changed += le_lights[i].muzzle[0] && LE_MuzzleFamily(&le_lights[i]) == fam &&
                   !LE_MuzzleUnchanged(&le_lights[i]);
    for (int i = 0; i < le_num_muzzle_off; i++)
        off += le_muzzle_off_fam[i] == fam;
    Q_concat(path, sizeof(path), LE_GamePrefix(), "maps/lights/", LE_MuzzleFileName(fam), ".cfg");
    if (!changed && !off && FS_LoadFile(path, NULL) < 0)
        return;
    Q_concat(dir, sizeof(dir), LE_GamePrefix(), "maps/lights/");
    f = FS_EasyOpenFile(buffer, sizeof(buffer), FS_MODE_WRITE | FS_FLAG_TEXT, dir, LE_MuzzleFileName(fam), ".cfg");
    if (!f)
        return;

    if (fam == LE_FAM_PROJ) {
        FS_FPrintf(f, "// projectiles' lights, for every map of this game - written by \"light edit\"\n");
        FS_FPrintf(f, "// projectile \"<kind>\"  <forward left up from the projectile, forward the way it"
                      " faces>  [rgb r g b] [bright n] [radius r] [vol v] [cone d] [aim f l u] [glow n]\n");
        FS_FPrintf(f, "// (not stated: as the game has it - each one's colour and brightness, its emitter"
                      " size)\n");
        FS_FPrintf(f, "// projectileoff \"<kind>\"   deleted: no light\n");
    } else if (q1) {
        FS_FPrintf(f, "// Quake's guns' flashes of light, for every Quake map - written by \"light edit\"\n");
        FS_FPrintf(f, "// muzzle \"<view model, or the shooter's model>\"  <forward left up from the game's"
                      " place: 16 up, 18 in front>  [rgb r g b] [bright n] [radius r] [vol v] [cone d]"
                      " [aim f l u] [glow n]\n");
        FS_FPrintf(f, "// (the model as progs/..., without the episode: one light for that gun in every"
                      " episode)\n");
        FS_FPrintf(f, "// (not stated: as the game has it - 1 0.85 0.6, 200..231 a shot, radius 10)\n");
        FS_FPrintf(f, "// muzzleoff \"<model>\"   deleted: no flash of light\n");
    } else {
        FS_FPrintf(f, "// Doom 3's guns' flashes of light, for every Doom 3 map - written by \"light edit\"\n");
        FS_FPrintf(f, "// muzzle \"<view model>\"  <forward left up from the flash>  [rgb r g b] [bright n]"
                      " [radius r] [vol v] [cone d] [aim f l u] [glow n]\n");
        FS_FPrintf(f, "// (not stated: as the game has it - its colour, its radius x d3_muzzle_light, radius 10)\n");
        FS_FPrintf(f, "// muzzleoff \"<view model>\"   deleted: no flash of light\n");
    }
    for (int i = 0; i < le_num_lights; i++) {
        editlight_t local;
        const editlight_t *l = &le_lights[i];
        if (!l->muzzle[0] || LE_MuzzleFamily(l) != fam || LE_MuzzleUnchanged(l))
            continue;
        local = *l;
        VectorCopy(l->local_aim, local.aim);
        FS_FPrintf(f, "%s \"%s\"  %.2f %.2f %.2f", word, l->muzzle,
                   l->local_origin[0], l->local_origin[1], l->local_origin[2]);
        LE_WriteKeyedTail(f, &local, 0);
        FS_FPrintf(f, "\n");
        written++;
    }
    for (int i = 0; i < le_num_muzzle_off; i++)
        if (le_muzzle_off_fam[i] == fam)
            FS_FPrintf(f, "%soff \"%s\"\n", word, le_muzzle_off[i]);

    if (FS_CloseFile(f))
        Com_EPrintf("Error writing %s\n", buffer);
    else if (written || off)
        Com_Printf("Wrote %d %s light%s to %s\n", written, fam == LE_FAM_PROJ ? "projectile" : "gun flash",
                   written == 1 ? "" : "s", buffer);
}

// the guns' flashes of a Doom 3 or Quake map, and every map's projectiles
static void LE_WriteMuzzleLights(void)
{
    if (!cl.bsp)
        return;
    if (cl.bsp->d3 || cl.bsp->q1)
        LE_WriteMuzzleFile(cl.bsp->d3 ? LE_FAM_D3 : LE_FAM_Q1);
    LE_WriteMuzzleFile(LE_FAM_PROJ);
}

// one made at load (LE_D3BoundLights), nothing changed - where it stands as
// the map stood too: a riding one's place now is the game's
static bool LE_AutomaticUnchanged(const editlight_t *l)
{
    if (l->carried)
        return l->automatic && LE_CarriedUnchanged(l);
    const float *at = l->ride ? l->local_origin : l->origin;
    return l->automatic && !l->have && !l->trigger[0] &&
           Distance(at, l->ent_origin) <= 0.05f;
}

// BOUND DOOM 3 LIGHTS ARE LIVE LIGHTS (above): one each, as the map loads -
// and a fire jet's lamp (doom3.c FIRE JETS' LAMPS), which rides nothing
static void LE_D3BoundLights(void)
{
    int made = 0, lamps = 0, on_lamps = 0, count = CL_NumDynamicLights();
    const bool bound_ok = light_d3_bound && light_d3_bound->integer;
    const bool on_lamp_ok = light_d3_lamps && light_d3_lamps->integer;

    if (!cl.bsp || !cl.bsp->d3)
        return;
    if (!le_lights)
        le_lights = Z_Mallocz(sizeof(editlight_t) * MAX_EDIT_LIGHTS);

    // and the lights its characters carry (CARRIED LIGHTS)
    LE_D3CarriedLights();
    // and the guns' flashes as changed (A GUN'S FLASH OF LIGHT); the rest are
    // made as each gun is first seen
    LE_ReadMuzzleLights(LE_FAM_D3);

    for (int j = 0; j < count && le_num_lights < MAX_EDIT_LIGHTS; j++) {
        cdynamiclight_t *c = CL_GetDynamicLight(j);
        bool            taken = false;

        if (!c->d3light || c->replaced)
            continue;
        const bool bound = CL_D3_LightBound(c->d3light);
        const bool lamp = !bound && CL_D3_LightFireLamp(c->d3light);
        if (!(bound && bound_ok) && !lamp)
            continue;
        // a swinging fixture's or a desk lamp's: its glow is the light
        if (bound && !on_lamp_ok && CL_D3_LightOnLamp(c->d3light)) {
            on_lamps++;
            continue;
        }
        if (LE_KeptDormant(c->spawn_origin) >= 0)
            continue;
        // one per place: a light already stands in for one there
        for (int i = 0; i < le_num_lights && !taken; i++) {
            const editlight_t *o = &le_lights[i];
            taken = o->ent_index >= 0 && Distance(o->ent_origin, c->spawn_origin) <= 1.0f;
        }
        if (taken)
            continue;

        editlight_t *l = &le_lights[le_num_lights];
        memset(l, 0, sizeof(*l));
        l->ent_index = j;
        l->vol_scale = LIGHT_VOLUMETRIC_SCALE_UNSET;
        l->radius = LIGHT_DEFAULT_RADIUS;
        l->trigger_style = -1;
        VectorCopy(c->spawn_origin, l->ent_origin);
        VectorCopy(c->spawn_origin, l->origin);
        VectorCopy(c->spawn_origin, l->local_origin);
        l->ride = bound ? c->d3light : 0;
        l->automatic = true;
        c->replaced = true;
        le_num_lights++;
        made++;
        lamps += lamp;
    }
    if (made)
        Com_Printf("%d Doom 3 light%s made editor lights: %d bound (light_d3_bound), "
                   "%d fire jets' lamps (d3_fire_lamp)\n",
                   made, made == 1 ? "" : "s", made - lamps, lamps);
    if (on_lamps)
        Com_Printf("%d Doom 3 light%s on swinging fixtures and desk lamps left to their glow "
                   "(light_d3_lamps 0)\n", on_lamps, on_lamps == 1 ? "" : "s");
}

/*
=================
LE_LoadLights

Called once per map load. A missing file is the normal case and is silent.

Two line shapes, and the older one has to keep working exactly as it did:

  x y z  r g b  brightness  [radius]  [volscale]  [<key> <value>...]
  maplight  entx enty entz  x y z  [<key> <value>...]
=================
*/
void LE_LoadLights(void)
{
    char    path[MAX_QPATH];
    char    *buffer, *s, *p;
    int     line = 0, ret, replacements = 0;

    LE_FreeLights();

    // before the file, so its trigger names can be resolved as they are read -
    // and regardless of whether there is a file, since probe_trigger needs it
    LE_LoadEnts();

    if (!cl.mapname[0])
        return;

    // a Quake III map's from baseq3/, where LE_WriteLights puts them, and a
    // Quake 1 map's from id1/ (maps/lights/q1/e1m1.cfg there)
    Q_concat(path, sizeof(path), LE_GamePrefix(), "maps/lights/", cl.mapname, ".cfg");

    ret = FS_LoadFile(path, (void **)&buffer);
    if (!buffer) {
        if (ret != Q_ERR(ENOENT))
            Com_EPrintf("Couldn't load %s: %s\n", path, Q_ErrorString(ret));
        else
            LE_Q1EntityLights();
        LE_D3BoundLights();
        // a Quake map: its guns' flashes as changed (QUAKE'S FLASHES OF LIGHT);
        // every map: its game's projectiles' (A PROJECTILE'S LIGHT)
        if (cl.bsp && cl.bsp->q1)
            LE_ReadMuzzleLights(LE_FAM_Q1);
        LE_ReadMuzzleLights(LE_FAM_PROJ);
        return;
    }

    le_lights = Z_Mallocz(sizeof(editlight_t) * MAX_EDIT_LIGHTS);

    s = buffer;
    while (*s) {
        editlight_t *l;
        const char  *t;
        int         argc, i;

        p = strchr(s, '\n');
        if (p)
            *p = 0;

        line++;

        // Cmd_TokenizeString has no idea what a comment is - it would hand
        // back the words of the header this file is written with as a light -
        // so the // lines have to be dropped here.
        t = s + strspn(s, " \t\r");
        if (t[0] == '/' && t[1] == '/') {
            if (!p)
                break;
            s = p + 1;
            continue;
        }

        Cmd_TokenizeString(s, false);
        argc = Cmd_Argc();

        if (!argc)
            goto next;

        // a bound Doom 3 light kept dormant (LE_D3BoundLights)
        if (!strcmp(Cmd_Argv(0), "mapdormant")) {
            if (argc >= 4 && le_num_kept_dormant < LE_MAX_KEPT_DORMANT) {
                for (i = 0; i < 3; i++)
                    le_kept_dormant[le_num_kept_dormant][i] = atof(Cmd_Argv(1 + i));
                le_num_kept_dormant++;
            }
            goto next;
        }
        // a carried light deleted (CARRIED LIGHTS)
        if (!strcmp(Cmd_Argv(0), "carriedoff")) {
            const int c = argc >= 3 ? LE_CarriedFor(Cmd_Argv(1), Cmd_Argv(2)) : -1;
            if (c >= 0)
                le_carried_off[c] = true;
            goto next;
        }

        if (le_num_lights == MAX_EDIT_LIGHTS) {
            Com_WPrintf("Too many lights in %s, stopping at %d\n",
                        path, MAX_EDIT_LIGHTS);
            break;
        }

        l = &le_lights[le_num_lights];
        memset(l, 0, sizeof(*l));
        l->ent_index = -1;
        l->vol_scale = LIGHT_VOLUMETRIC_SCALE_UNSET;
        l->radius = LIGHT_DEFAULT_RADIUS;
        l->trigger_style = -1;

        if (!strcmp(Cmd_Argv(0), "maplight")) {
            // maplight  entx enty entz  x y z  [key value...]
            if (argc < 7) {
                Com_WPrintf("Line %d is an incomplete maplight in %s\n", line, path);
                goto next;
            }

            for (i = 0; i < 3; i++)
                l->ent_origin[i] = atof(Cmd_Argv(1 + i));
            for (i = 0; i < 3; i++)
                l->origin[i] = atof(Cmd_Argv(4 + i));

            // -2 marks "this is a replacement whose entity is not resolved
            // yet". The link cannot be resolved inside this loop because
            // Cmd_TokenizeString is still holding the line.
            l->ent_index = -2;
            i = 7;
        } else {
            // x y z  r g b  brightness  [radius]  [volscale]  [key value...]
            if (argc < 7) {
                Com_WPrintf("Line %d is incomplete in %s\n", line, path);
                goto next;
            }

            for (i = 0; i < 3; i++)
                l->origin[i] = atof(Cmd_Argv(i));
            for (i = 0; i < 3; i++)
                l->rgb[i] = LE_ParseByte(Cmd_Argv(3 + i));

            l->brightness = LE_ParseBrightness(Cmd_Argv(6));
            l->have |= LE_HAVE_RGB | LE_HAVE_BRIGHT;

            i = 7;

            // the two legacy positional columns, each present only if the next
            // token is not one of the keyed attribute names
            if (i < argc && !LE_ApplyKeyedToken(l, argc, i)) {
                l->radius = LE_ParseRadius(Cmd_Argv(i));
                l->have |= LE_HAVE_RADIUS;
                i++;

                if (i < argc && !LE_ApplyKeyedToken(l, argc, i)) {
                    // "-" here is a light with no volumetric opinion that has
                    // keyed attributes after it, so the column is a placeholder
                    if (!LE_IsDefaultWord(Cmd_Argv(i))) {
                        l->vol_scale = LE_ParseVolScale(Cmd_Argv(i));
                        l->have |= LE_HAVE_VOL;
                    }
                    i++;
                }
            }
        }

        // whatever is left is keyed attributes
        while (i < argc) {
            int used = LE_ApplyKeyedToken(l, argc, i);

            if (!used) {
                Com_WPrintf("Line %d of %s: unknown attribute \"%s\"\n",
                            line, path, Cmd_Argv(i));
                break;
            }
            i += used;
        }

        LE_BindTrigger(l);
        if ((l->have & LE_HAVE_TRIGGER) && l->trigger_style < 0)
            Com_WPrintf("Line %d of %s: no switchable light is named \"%s\"; "
                        "that light ignores its trigger.\n", line, path, l->trigger);

        // an attached light's columns are in its joint's frame; the world's
        // come each frame (LE_UpdateAttached)
        if (l->attach_model[0]) {
            VectorCopy(l->origin, l->local_origin);
            VectorCopy(l->aim, l->local_aim);
            l->attach_live = false;
        }

        le_num_lights++;

next:
        if (!p)
            break;

        s = p + 1;
    }

    FS_FreeFile(buffer);

    // The entity links are resolved now rather than in the loop above, because
    // that loop is still holding a tokenized line. CL_LoadDynamicLights runs
    // before this - main.c depends on that order - so the entities exist.
    for (int i = 0; i < le_num_lights; i++) {
        editlight_t *l = &le_lights[i];
        int     count, best = -1;
        float   best_dist = LE_LINK_EPSILON;

        if (l->ent_index != -2)
            continue;               // a plain placed light

        count = CL_NumDynamicLights();
        for (int j = 0; j < count; j++) {
            const cdynamiclight_t *c = CL_GetDynamicLight(j);
            vec3_t  delta;
            float   dist;

            VectorSubtract(c->spawn_origin, l->ent_origin, delta);
            dist = VectorLength(delta);

            if (dist <= best_dist) {
                best_dist = dist;
                best = j;
            }
        }

        if (best < 0) {
            // the map's lights moved or went away under a file written against
            // an older compile. Say so - the light still works, it has just
            // stopped inheriting and stopped suppressing anything.
            Com_WPrintf("No dynamic_light at %.0f %.0f %.0f in %s; "
                        "that light keeps its own values.\n",
                        l->ent_origin[0], l->ent_origin[1], l->ent_origin[2], path);
        }

        l->ent_index = best;

        // standing in for a Doom 3 light that rides something: the file's
        // place and aim are as the map stood
        if (best >= 0) {
            const cdynamiclight_t *c = CL_GetDynamicLight(best);
            if (c->d3light && CL_D3_LightBound(c->d3light)) {
                l->ride = c->d3light;
                VectorCopy(l->origin, l->local_origin);
                VectorCopy(l->aim, l->local_aim);
            }
        }
    }

    // and now suppress every entity that has a stand-in
    replacements = 0;
    for (int i = 0; i < le_num_lights; i++) {
        cdynamiclight_t *c = LE_Entity(&le_lights[i]);

        if (c) {
            c->replaced = true;
            replacements++;
        }
    }

    Com_Printf("Loaded %d light%s from %s (%d replacing map lights)\n",
               le_num_lights, le_num_lights == 1 ? "" : "s", path, replacements);
    LE_D3BoundLights();
    if (cl.bsp && cl.bsp->q1)
        LE_ReadMuzzleLights(LE_FAM_Q1);
    LE_ReadMuzzleLights(LE_FAM_PROJ);
}

void LE_FreeLights(void)
{
    int count = CL_NumDynamicLights();

    Z_Free(le_lights);
    le_lights = NULL;
    le_num_lights = 0;
    le_moved = -1;
    le_num_kept_dormant = 0;
    memset(le_carried_off, 0, sizeof(le_carried_off));
    le_num_muzzle_off = 0;
    le_frame_picked = -1;
    memset(le_q1_flashes, 0, sizeof(le_q1_flashes));

    LE_FreeEnts();

    // The entities outlive this - they belong to dynamiclights.c and are only
    // reallocated on a map load - so "light reload" would otherwise keep every
    // suppression from the previous read of the file. Clearing them here is what
    // makes a reload actually mean re-read.
    for (int i = 0; i < count; i++)
        CL_GetDynamicLight(i)->replaced = false;
}

// The keyed tail shared by both line shapes: only the attributes this light
// actually states, so a light that has never been given a cone does not get a
// cone column, and raising a default still moves it.
static void LE_WriteKeyedTail(qhandle_t f, const editlight_t *l, unsigned skip)
{
    unsigned have = l->have & ~skip;

    if (have & LE_HAVE_RGB)
        FS_FPrintf(f, "  rgb %d %d %d", l->rgb[0], l->rgb[1], l->rgb[2]);
    if (have & LE_HAVE_BRIGHT)
        FS_FPrintf(f, "  bright %g", l->brightness);
    if (have & LE_HAVE_RADIUS)
        FS_FPrintf(f, "  radius %.1f", l->radius);
    if (have & LE_HAVE_VOL)
        FS_FPrintf(f, "  vol %.3f", l->vol_scale);
    if (have & LE_HAVE_CONE)
        FS_FPrintf(f, "  cone %.0f", l->cone);
    if (have & LE_HAVE_STYLE)
        FS_FPrintf(f, "  style %d", l->style);
    if (have & LE_HAVE_AIM)
        FS_FPrintf(f, "  aim %.4f %.4f %.4f", l->aim[0], l->aim[1], l->aim[2]);
    if (have & LE_HAVE_TRIGGER)
        FS_FPrintf(f, "  %s \"%s\"",
                   l->trigger_on ? "trigger_on" : "trigger_off", l->trigger);
    if (have & LE_HAVE_GLOW)
        FS_FPrintf(f, "  glow %g", l->glow);
    if (have & LE_HAVE_BEAM)
        FS_FPrintf(f, "  beam %d", l->beam ? 1 : 0);
}

/*
=================
LE_WriteLights

Rewrites the whole file, including when the list has just become empty -
otherwise deleting the last light would leave it behind on disk.

A plain light keeps the original column layout so a file that predates the
newer attributes round-trips unchanged; anything newer is appended as keyed
attributes.
=================
*/
static void LE_WriteLights(void)
{
    char        buffer[MAX_OSPATH];
    qhandle_t   f;
    int         placed = 0, replacing = 0;

    // a Quake III map's lights live with its data, in baseq3/ (files.c), where
    // LE_LoadLights finds them again through the baseq3 search path; a Quake 1
    // map's in <basedir>/id1/
    char        dir[MAX_QPATH];

    Q_concat(dir, sizeof(dir), LE_GamePrefix(), "maps/lights/");
    f = FS_EasyOpenFile(buffer, sizeof(buffer), FS_MODE_WRITE | FS_FLAG_TEXT,
                        dir, cl.mapname, ".cfg");
    if (!f)
        return;

    FS_FPrintf(f, "// placed lights for %s - written by \"light place\"\n", cl.mapname);
    FS_FPrintf(f, "// x y z   r g b   brightness   radius   [volumetric scale]"
                  "   [cone d] [style n] [aim x y z] [trigger_on|trigger_off name]"
                  " [glow n] [beam 1|0] [attach model joint]\n");
    FS_FPrintf(f, "// (attach: x y z and aim in the joint's frame - \"light attach\";"
                  " skin name: lit only on the copies wearing it)\n");

    for (int i = 0; i < le_num_lights; i++) {
        editlight_t attached;
        const editlight_t *l = &le_lights[i];
        unsigned tail;

        if (l->ent_index >= 0) {
            if (!LE_AutomaticUnchanged(l))
                replacing++;
            continue;
        }
        // a gun's flash: in d3_muzzle.cfg, for every map (LE_WriteMuzzleLights)
        if (l->muzzle[0])
            continue;
        // a carried light as it was made: made again at the next load
        if (LE_AutomaticUnchanged(l))
            continue;
        placed++;

        // an attached light is written in its joint's frame
        if (l->attach_model[0]) {
            attached = *l;
            VectorCopy(l->local_origin, attached.origin);
            VectorCopy(l->local_aim, attached.aim);
            l = &attached;
        }

        FS_FPrintf(f, "%.1f %.1f %.1f   %d %d %d   %g   %.1f",
                   l->origin[0], l->origin[1], l->origin[2],
                   l->rgb[0], l->rgb[1], l->rgb[2],
                   l->brightness, l->radius);

        tail = LE_HAVE_RGB | LE_HAVE_BRIGHT | LE_HAVE_RADIUS;

        // the volumetric column stays positional, as it always was - but if
        // anything keyed follows it, it needs a placeholder so the reader does
        // not take that key for a number
        if (l->have & LE_HAVE_VOL) {
            FS_FPrintf(f, "   %.3f", l->vol_scale);
            tail |= LE_HAVE_VOL;
        } else if ((l->have & ~tail) || l->attach_model[0]) {
            FS_FPrintf(f, "   -");
        }

        LE_WriteKeyedTail(f, l, tail);
        if (l->attach_model[0])
            FS_FPrintf(f, "  attach \"%s\" \"%s\"", l->attach_model, l->attach_joint);
        if (l->attach_model[0] && l->attach_skin[0])
            FS_FPrintf(f, "  skin \"%s\"", l->attach_skin);
        FS_FPrintf(f, "\n");
    }

    if (replacing) {
        FS_FPrintf(f, "\n// lights that STAND IN for the map's own dynamic_light\n");
        FS_FPrintf(f, "// entities, which stop emitting. The first origin is the\n");
        FS_FPrintf(f, "// ENTITY's, and is the link; the second is this light's own.\n");
        FS_FPrintf(f, "// (a Doom 3 light that rides something: both as the map started,\n");
        FS_FPrintf(f, "// and this light rides with it)\n");
        FS_FPrintf(f, "// Attributes not listed are inherited from the entity.\n");
        FS_FPrintf(f, "// maplight <entity x y z>  <x y z>  [rgb r g b] [bright n]"
                      " [radius r] [vol v] [cone d] [style n] [aim x y z]"
                      " [trigger_on|trigger_off name] [glow n] [beam 1|0]\n");

        for (int i = 0; i < le_num_lights; i++) {
            editlight_t riding;
            const editlight_t *l = &le_lights[i];

            if (l->ent_index < 0 || LE_AutomaticUnchanged(l))
                continue;
            // one riding its Doom 3 light: as the map stood
            if (l->ride) {
                riding = *l;
                VectorCopy(l->local_origin, riding.origin);
                VectorCopy(l->local_aim, riding.aim);
                l = &riding;
            }

            FS_FPrintf(f, "maplight %.1f %.1f %.1f   %.1f %.1f %.1f",
                       l->ent_origin[0], l->ent_origin[1], l->ent_origin[2],
                       l->origin[0], l->origin[1], l->origin[2]);

            LE_WriteKeyedTail(f, l, 0);
            FS_FPrintf(f, "\n");
        }
    }

    if (le_num_kept_dormant) {
        FS_FPrintf(f, "\n// Doom 3 lights made at load (bound, fire jets' lamps) kept dormant (deleted):"
                      " mapdormant <entity x y z>\n");
        for (int i = 0; i < le_num_kept_dormant; i++)
            FS_FPrintf(f, "mapdormant %.1f %.1f %.1f\n", le_kept_dormant[i][0],
                       le_kept_dormant[i][1], le_kept_dormant[i][2]);
    }

    for (int c = 0; c < q_countof(le_d3_carried); c++)
        if (le_carried_off[c])
            FS_FPrintf(f, "\n// a Doom 3 character's light, deleted: not made at load\n"
                          "carriedoff \"%s\" \"%s\"\n", le_d3_carried[c].model, le_d3_carried[c].joint);

    if (FS_CloseFile(f))
        Com_EPrintf("Error writing %s\n", buffer);
    else
        Com_Printf("Wrote %d placed and %d replacement light%s to %s\n",
                   placed, replacing,
                   (placed + replacing) == 1 ? "" : "s", buffer);

    // and the guns' flashes, which every Doom 3 map shares
    LE_WriteMuzzleLights();
}

/*
=================================================================

  picking

  The crosshair is the view axis, so a light is "under the crosshair"
  when its marker sphere intersects the view ray. Nearest along the
  ray wins, which is what the eye expects when two overlap.

  NOTE the view sits about 22 units above the player origin, so a
  scripted pick has to aim at the marker, not at the player's own
  height. That is not obvious and has cost time.

=================================================================
*/

// The crosshair's ray: from the camera the picture is drawn from. Photo mode's
// free camera writes itself into cl.refdef inside the renderer, after
// cl.v_forward was set from the player's view - and the per-frame pick that
// highlights a marker runs before the renderer, while cl.refdef is still the
// player's. So once the free camera had moved, edit and pick aimed from the
// player down the player's view, not where the screen pointed (Matt, 11-18).
// view.c records the camera each frame was drawn from, and whether the
// renderer moved it (cl.render_view_moved); unmoved, nothing changes.
// Doom 3 is the same story: CL_D3_RenderView writes the game's camera into
// cl.refdef after CL_AddEntities, so the per-frame pick here saw Quake II's
// player view, and cl.v_forward was never the Doom 3 one at all - every pick
// said "No light under the crosshair" (Matt, 2026-11-28, the dropship's
// headlights in mars_city1). There, aim from the camera last drawn.
static void LE_ViewRay(vec3_t org, vec3_t forward)
{
    if (cl.render_view_moved || CL_D3_Active()) {
        VectorCopy(cl.render_vieworg, org);
        AngleVectors(cl.render_viewangles, forward, NULL, NULL);
    } else {
        VectorCopy(cl.refdef.vieworg, org);
        VectorCopy(cl.v_forward, forward);
    }
}

// Whether the view ray through the crosshair hits a marker sphere of `radius`
// at `origin`, and if so how far along the ray it is.
static bool LE_RayHitsMarker(const vec3_t origin, float radius, float *along_out)
{
    vec3_t  delta, perp, org, forward;
    float   along, pick;

    LE_ViewRay(org, forward);
    VectorSubtract(origin, org, delta);

    along = DotProduct(delta, forward);
    if (along <= 0.0f)
        return false;               // behind the camera

    // A small light is an unhittable target from across a room, so the pick
    // radius has a floor. This is the only place the marker size and the pick
    // size are allowed to disagree.
    pick = max(radius, light_pick_size->value);

    VectorMA(delta, -along, forward, perp);
    if (VectorLength(perp) > pick)
        return false;

    *along_out = along;
    return true;
}

// The marker size of a light, which is its emitter size.
static float LE_MarkerRadius(const editlight_t *l)
{
    leresolved_t r;

    LE_Resolve(l, &r);
    return r.radius;
}

// The marker size of a map light entity: full while dormant, small once
// something stands in for it.
static float LE_EntityMarkerRadius(const cdynamiclight_t *c)
{
    return c->replaced ? LE_DORMANT_MARKER_RADIUS * LE_REPLACED_MARKER_SCALE
                       : LE_DORMANT_MARKER_RADIUS;
}

// Whether the map's own lights are drawn and pickable: debug mode, unless
// light_dormant_markers 0 has hidden them so the placed lights on top of them
// can be picked.
static bool LE_MapMarkersShown(void)
{
    return le_debug && light_dormant_markers->integer;
}

/*
=================
LE_Pick

What the crosshair is on: either one of this file's lights or one of the map's
dynamic_light entities. The commands act on whichever it is, so they have to be
picked from one ordered list rather than two.

Exactly one of the two fields is set on a hit; both are NULL on a miss.
=================
*/
typedef struct {
    editlight_t     *light;
    cdynamiclight_t *ent;
} lepick_t;

static lepick_t LE_Pick(void)
{
    lepick_t    best = { NULL, NULL };
    float       best_along = 0.0f;
    float       along;

    for (int i = 0; i < le_num_lights; i++) {
        editlight_t *l = &le_lights[i];

        if (l->attach_model[0] && !l->attach_live)
            continue;           // its model is not in the scene
        if (l->muzzle[0] && !LE_MuzzlePickable(l))
            continue;           // its gun is not up, or has not fired of late
        if (!LE_RayHitsMarker(l->origin, LE_MarkerRadius(l), &along))
            continue;

        if ((!best.light && !best.ent) || along < best_along) {
            best.light = l;
            best.ent = NULL;
            best_along = along;
        }
    }

    // Map light entities are only pickable in debug mode. Off, there is nothing
    // on screen to aim at, and silently acting on an invisible one would be a
    // trap - so debug_on is what arms the map-light half of the tool, and
    // light_dormant_markers 0 disarms it again.
    if (LE_MapMarkersShown()) {
        int count = CL_NumDynamicLights();

        for (int i = 0; i < count; i++) {
            cdynamiclight_t *c = CL_GetDynamicLight(i);

            if (!LE_RayHitsMarker(c->origin, LE_EntityMarkerRadius(c), &along))
                continue;

            if ((!best.light && !best.ent) || along < best_along) {
                best.light = NULL;
                best.ent = c;
                best_along = along;
            }
        }
    }

    return best;
}

/*
=================================================================

  printing

=================================================================
*/

// The live lightstyle string for an index, or NULL if the map never set one.
static const char *LE_StyleString(int style)
{
    const char *s;

    if (style < 0 || style >= MAX_LIGHTSTYLES)
        return NULL;

    s = cl.configstrings[CS_LIGHTS + style];

    return (s && *s) ? s : NULL;
}

// "60" / "point" / "60 (entity)" - the value plus where it came from.
#define LE_SRC(l, bit)  (((l)->have & (bit)) ? "" : \
                         ((l)->ent_index >= 0 ? " (entity)" : (l)->muzzle[0] ? " (the game's)" : " (default)"))

static void LE_PrintLight(const editlight_t *l)
{
    leresolved_t    r;
    const char      *style_str;
    char            vol[32], shape[80];

    LE_Resolve(l, &r);

    if (r.vol_scale >= 0.0f)
        Q_snprintf(vol, sizeof(vol), "%.3f%s", r.vol_scale, LE_SRC(l, LE_HAVE_VOL));
    else
        Q_strlcpy(vol, "default", sizeof(vol));

    if (r.is_spot)
        Q_snprintf(shape, sizeof(shape), "cone %.0f%s%s", r.cone,
                   LE_SRC(l, LE_HAVE_CONE),
                   ((l->have & LE_HAVE_BEAM) && l->beam) ? "   beam 1 (a flashlight's)" : "");
    else
        Q_snprintf(shape, sizeof(shape), "point%s", LE_SRC(l, LE_HAVE_CONE));

    Com_Printf("light %d%s: at %.0f %.0f %.0f\n",
               (int)(l - le_lights),
               l->ent_index >= 0 ? " (replaces a map light)" : "",
               l->origin[0], l->origin[1], l->origin[2]);
    if (l->ride)
        Com_Printf("    rides with Doom 3's %s%s\n", CL_D3_LightName(l->ride) ? CL_D3_LightName(l->ride) : "light",
                   LE_AutomaticUnchanged(l) ? " (made at load: written once changed)" : "");

    Com_Printf("    rgb %d %d %d%s   brightness %g%s   radius %.1f%s\n",
               (int)(r.color[0] * 255.0f + 0.5f),
               (int)(r.color[1] * 255.0f + 0.5f),
               (int)(r.color[2] * 255.0f + 0.5f), LE_SRC(l, LE_HAVE_RGB),
               r.intensity / max(LE_LightScale(), 1.0f) * 255.0f,
               LE_SRC(l, LE_HAVE_BRIGHT),
               // radius is never inherited - a dynamic_light's own radius is
               // its REACH, already folded into its intensity, not an emitter
               // size - so this one is always "(default)" when unstated
               r.radius, (l->have & LE_HAVE_RADIUS) ? "" : " (default)");

    style_str = LE_StyleString(r.style);
    Com_Printf("    %s   style %d%s%s%s   vol %s\n",
               shape, r.style, LE_SRC(l, LE_HAVE_STYLE),
               style_str ? " = " : "", style_str ? style_str : "",
               vol);

    if (r.is_spot)
        Com_Printf("    aim %.3f %.3f %.3f%s\n",
                   r.aim[0], r.aim[1], r.aim[2], LE_SRC(l, LE_HAVE_AIM));

    if ((l->have & LE_HAVE_GLOW) && l->glow > 0.0f)
        Com_Printf("    glow %g   (a visible core of the emitter radius)\n", l->glow);

    if (l->have & LE_HAVE_TRIGGER) {
        if (l->trigger_style >= 0)
            Com_Printf("    trigger_%s \"%s\"   follows style %d%s   %s right now\n",
                       l->trigger_on ? "on" : "off", l->trigger, l->trigger_style,
                       l->trigger_invert ? " inverted" : "",
                       LE_TriggerValue(l) > 0.0f ? "LIT" : "DARK");
        else
            Com_Printf("    trigger_%s \"%s\"   NO switchable light has that name, "
                       "so this is ignored\n",
                       l->trigger_on ? "on" : "off", l->trigger);
    }

    if (l->ent_index >= 0) {
        Com_Printf("    entity at %.0f %.0f %.0f%s\n",
                   l->ent_origin[0], l->ent_origin[1], l->ent_origin[2],
                   r.switched_on ? "" : "   (switched OFF by the game right now)");
    }

    if (l->attach_model[0])
        Com_Printf("    attached to %s's joint %s, at %.1f %.1f %.1f in its frame%s\n",
                   l->attach_model, l->attach_joint,
                   l->local_origin[0], l->local_origin[1], l->local_origin[2],
                   l->attach_live ? "" : "   (not in the scene right now)");
    if (l->attach_model[0] && l->attach_skin[0])
        Com_Printf("    lit only on the copies wearing %s%s\n", l->attach_skin,
                   l->attach_live ? "" : " (none does now)");
    if (l->carried)
        Com_Printf("    a Doom 3 character's light, made at load%s\n",
                   LE_AutomaticUnchanged(l) ? ": written once changed" : "");
    if (l->muzzle[0] && l->muzzle_proj) {
        Com_Printf("    the light of every %s projectile, at %.1f forward %.1f left %.1f up from it "
                   "(forward = the way it faces)%s\n", l->muzzle,
                   l->local_origin[0], l->local_origin[1], l->local_origin[2],
                   LE_MuzzleLive(l) ? "" : "   (none in view right now)");
        Com_Printf("    every map of this game (%smaps/lights/%s.cfg)%s\n", LE_GamePrefix(),
                   LE_MuzzleFileName(LE_FAM_PROJ), LE_MuzzleUnchanged(l) ? ", once changed" : "");
        Com_Printf("    not stated: each one's own colour and brightness as the game gives it\n");
    } else if (l->muzzle[0] && l->muzzle_q1) {
        Com_Printf("    the flash of %s, at %.1f forward %.1f left %.1f up from the game's place "
                   "(16 up, 18 in front of the shooter)%s\n",
                   COM_SkipPath(l->muzzle), l->local_origin[0], l->local_origin[1], l->local_origin[2],
                   LE_MuzzleLive(l) ? "" : "   (not in view right now)");
        Com_Printf("    lit only while it flashes (a tenth of a second a shot); every Quake map "
                   "(id1/maps/lights/q1_muzzle.cfg)%s\n", LE_MuzzleUnchanged(l) ? ", once changed" : "");
    } else if (l->muzzle[0]) {
        Com_Printf("    the flash of %s, at %.1f forward %.1f left %.1f up from the game's flash%s\n",
                   COM_SkipPath(l->muzzle), l->local_origin[0], l->local_origin[1], l->local_origin[2],
                   LE_MuzzleLive(l) ? "" : "   (gun not up right now)");
        Com_Printf("    lit only while it flashes, as bright as the flash is then; every Doom 3 map "
                   "(maps/lights/d3_muzzle.cfg)%s\n", LE_MuzzleUnchanged(l) ? ", once changed" : "");
        if (!l->muzzle_game_radius && !(l->have & LE_HAVE_BRIGHT))
            Com_Printf("    (colour and brightness are the game's: fire once to see them here)\n");
    }

    // The path tracer drops a light whose centre is in no cluster - inside a
    // wall, or outside the map's sealed hull - before it reaches any light list
    // (vkpt/main.c add_dlights), so it lights nothing while its marker still
    // draws. Say so, rather than leave a light that looks placed and is dark.
    if (cl.bsp && cl.bsp->nodes && BSP_PointLeaf(cl.bsp->nodes, l->origin)->cluster < 0)
        Com_WPrintf("    in no cluster (inside solid, or outside the map): the renderer "
                    "drops it - it lights NOTHING\n");
}

/*
=================
LE_PrintEntity

Everything one of the map's dynamic_light entities says, which is the point of
hovering a black sphere: it is the sheet you tune a replacement against.
=================
*/
static void LE_PrintEntity(const cdynamiclight_t *c)
{
    const char *style_str = LE_StyleString(c->style);

    Com_Printf("map light at %.0f %.0f %.0f: %s\n",
               c->origin[0], c->origin[1], c->origin[2],
               c->replaced ? "REPLACED - a light stands in for it"
                           : "DORMANT - \"light replace\" to light it");

    if (c->q1_brightness > 0.0f)
        Com_Printf("    rgb %d %d %d   brightness %g (from Quake's light %.0f)\n",
                   (int)(c->color[0] * 255.0f + 0.5f),
                   (int)(c->color[1] * 255.0f + 0.5f),
                   (int)(c->color[2] * 255.0f + 0.5f),
                   LE_EntityBrightness(c), c->q1_light);
    else
        Com_Printf("    rgb %d %d %d   brightness %g (converted from intensity %.0f)\n",
                   (int)(c->color[0] * 255.0f + 0.5f),
                   (int)(c->color[1] * 255.0f + 0.5f),
                   (int)(c->color[2] * 255.0f + 0.5f),
                   LE_EntityBrightness(c), c->intensity);

    if (c->is_spot)
        Com_Printf("    spot, cone %.0f%s   aim %.3f %.3f %.3f\n",
                   c->cone_angle,
                   c->cone_angle > 0.0f ? "" : " (engine default)",
                   c->direction[0], c->direction[1], c->direction[2]);
    else
        Com_Printf("    point light\n");

    Com_Printf("    style %d%s%s\n", c->style,
               style_str ? " = " : "", style_str ? style_str : "");

    if (c->switch_index >= 0)
        Com_Printf("    switchable by the game (bit %d, currently %s)\n",
                   c->switch_index, CL_DynamicLightSwitchedOn(c) ? "ON" : "OFF");
    else if (cl.bsp && cl.bsp->q1 && c->style >= 32)
        Com_Printf("    switchable by the game through its style\n");
    else
        Com_Printf("    always on\n");

    if (c->vol_scale >= 0.0f)
        Com_Printf("    volumetric scale %.3f\n", c->vol_scale);
    else
        Com_Printf("    volumetric scale: not set, uses the default\n");
}

/*
=================================================================

  probe_trigger

  What a button or trigger fires, read out of the entity lump and
  followed down the chain. The chain matters more than the first
  link: mgu4m1's light switch fires rect_light_01, which puts the
  white lights out, and a trigger_relay on that same name fires
  rect_light_02 - the red ones - five seconds later. The button's own
  target is only half the story.

=================================================================
*/

#define LE_PROBE_MAX_DEPTH      8
#define LE_PROBE_MAX_SEEN       64
#define LE_PROBE_RANGE          8192.0f

static const char   *le_probe_seen[LE_PROBE_MAX_SEEN];
static int          le_probe_num_seen;

// Classes whose "target" is somewhere to go rather than something to fire: a
// monster's is the path_corner it walks to, a train's is its first stop.
static bool LE_TargetIsPath(const leent_t *e)
{
    return !strncmp(e->classname, "path_", 5) ||
           !strncmp(e->classname, "monster_", 8) ||
           !strncmp(e->classname, "misc_", 5) ||
           !strcmp(e->classname, "func_train") ||
           !strcmp(e->classname, "target_actor");
}

static void LE_Indent(int depth)
{
    for (int i = 0; i < depth; i++)
        Com_Printf("  ");
}

// The line that matters: this name switches lights, here is how to follow it.
static void LE_ProbeSwitch(const char *name, int depth)
{
    leswitch_t  sw;
    bool        lit;

    if (!LE_FindSwitch(name, &sw))
        return;

    lit = CL_LightStyleValue(sw.style) > 0.0f;

    LE_Indent(depth);
    Com_Printf("* SWITCHES %d light%s on style %d - they start %s, %s now%s\n",
               sw.count, sw.count == 1 ? "" : "s", sw.style,
               sw.starts_on ? "ON" : "OFF", lit ? "ON" : "OFF",
               sw.mixed ? " (not all agree)" : "");
    LE_Indent(depth);
    Com_Printf("    light edit trigger_on %s    - dark until this fires\n", name);
    LE_Indent(depth);
    Com_Printf("    light edit trigger_off %s   - lit until this fires\n", name);
}

static void LE_ProbeName(const char *name, float at, int depth)
{
    char    also[256];
    struct {
        const char  *classname;
        int         count;
    } groups[24];
    int     num_groups = 0, found = 0;

    LE_Indent(depth);
    if (at > 0.0f)
        Com_Printf("fires \"%s\"   at +%gs\n", name, at);
    else
        Com_Printf("fires \"%s\"\n", name);

    // relays can loop, and a func_timer chain always does
    for (int i = 0; i < le_probe_num_seen; i++) {
        if (!strcmp(le_probe_seen[i], name)) {
            LE_Indent(depth + 1);
            Com_Printf("(already shown above)\n");
            return;
        }
    }
    if (le_probe_num_seen < LE_PROBE_MAX_SEEN)
        le_probe_seen[le_probe_num_seen++] = name;

    LE_ProbeSwitch(name, depth + 1);

    for (int i = 0; i < le_num_ents; i++) {
        const leent_t *e = &le_ents[i];
        bool chains;

        if (strcmp(e->targetname, name))
            continue;
        found++;

        // the switch line above already said everything about these
        if (LE_IsSwitchLight(e))
            continue;

        chains = (e->target[0] || e->killtarget[0]) && !LE_TargetIsPath(e);

        if (chains && depth < LE_PROBE_MAX_DEPTH) {
            LE_Indent(depth + 1);
            Com_Printf("%s", e->classname);
            if (e->model >= 0)
                Com_Printf(" *%d", e->model);
            else
                Com_Printf(" at %.0f %.0f %.0f", e->origin[0], e->origin[1], e->origin[2]);
            if (e->delay > 0.0f)
                Com_Printf("   delay %g", e->delay);
            Com_Printf("\n");

            if (e->target[0])
                LE_ProbeName(e->target, at + e->delay, depth + 2);
            if (e->killtarget[0]) {
                LE_Indent(depth + 2);
                Com_Printf("removes \"%s\"   at +%gs\n", e->killtarget, at + e->delay);
            }
            continue;
        }

        // everything else is summarised by class - seven target_speakers are
        // one line, not seven
        {
            int g;

            for (g = 0; g < num_groups; g++)
                if (!strcmp(groups[g].classname, e->classname))
                    break;
            if (g == num_groups && num_groups < q_countof(groups)) {
                groups[g].classname = e->classname;
                groups[g].count = 0;
                num_groups++;
            }
            if (g < num_groups)
                groups[g].count++;
        }
    }

    if (!found) {
        LE_Indent(depth + 1);
        Com_Printf("(nothing in the map has that name)\n");
        return;
    }

    if (num_groups) {
        also[0] = 0;
        for (int g = 0; g < num_groups; g++) {
            char one[LE_NAME_LEN + 16];

            Q_snprintf(one, sizeof(one), "%s%d %s", g ? ", " : "",
                       groups[g].count, groups[g].classname);
            Q_strlcat(also, one, sizeof(also));
        }
        LE_Indent(depth + 1);
        Com_Printf("also: %s\n", also);
    }
}

/*
=================
LE_PickBrushEnt

The brush entity under the crosshair: a button, a door, a trigger volume. Traced
against each inline model at wherever the game has it now, so a door that has
opened is picked where it is drawn.

Trigger volumes are invisible and often sit in front of the thing they belong
to - a trigger_multiple filling a doorway - so a visible entity along the ray
wins over a nearer trigger. A trigger is picked only when there is nothing
else, and one the eye is standing inside is reported separately.
=================
*/
static bool LE_IsTriggerVolume(const leent_t *e)
{
    return !strncmp(e->classname, "trigger_", 8) ||
           !strcmp(e->classname, "func_areaportal");
}

static const leent_t *LE_PickBrushEnt(const leent_t **inside_out)
{
    const leent_t   *best_solid = NULL, *best_trigger = NULL, *inside = NULL;
    float           solid_frac = 1.0f, trigger_frac = 1.0f;
    vec3_t          start, end;
    trace_t         tr;
    float           world_frac;

    vec3_t          forward;

    LE_ViewRay(start, forward);
    VectorMA(start, LE_PROBE_RANGE, forward, end);

    CM_BoxTrace(&tr, start, end, vec3_origin, vec3_origin, cl.bsp->nodes, MASK_SOLID);
    // a button is flush with the wall it is set in, so allow a couple of units
    world_frac = tr.fraction + 2.0f / LE_PROBE_RANGE;

    for (int i = 0; i < le_num_ents; i++) {
        const leent_t   *e = &le_ents[i];
        const mmodel_t  *cmodel;
        const vec_t     *origin = vec3_origin, *angles = vec3_origin;

        if (e->model <= 0 || e->model >= cl.bsp->nummodels)
            continue;

        cmodel = &cl.bsp->models[e->model];

        // where the game has it now, if it is sending it. A trigger never is,
        // and never moves, so the compiled position is right for those.
        for (int j = 0; j < cl.numSolidEntities; j++) {
            const centity_t *cent = cl.solidEntities[j];

            if (cent->current.solid == PACKED_BSP &&
                cl.model_clip[cent->current.modelindex] == cmodel) {
                origin = cent->current.origin;
                angles = cent->current.angles;
                break;
            }
        }

        CM_TransformedBoxTrace(&tr, start, end, vec3_origin, vec3_origin,
                               cmodel->headnode, MASK_ALL, origin, angles);

        if (tr.startsolid) {
            if (LE_IsTriggerVolume(e) && !inside)
                inside = e;
            continue;
        }
        if (tr.fraction >= 1.0f || tr.fraction > world_frac)
            continue;

        if (LE_IsTriggerVolume(e)) {
            if (tr.fraction < trigger_frac) {
                trigger_frac = tr.fraction;
                best_trigger = e;
            }
        } else if (tr.fraction < solid_frac) {
            solid_frac = tr.fraction;
            best_solid = e;
        }
    }

    if (inside_out)
        *inside_out = inside;

    return best_solid ? best_solid : best_trigger;
}

static void LE_ProbeEnt(const leent_t *e)
{
    int sources = 0;

    le_probe_num_seen = 0;

    Com_Printf("%s", e->classname);
    if (e->model >= 0)
        Com_Printf(" (model *%d)", e->model);
    if (e->targetname[0])
        Com_Printf("   named \"%s\"", e->targetname);
    Com_Printf("\n");

    if (e->message[0])
        Com_Printf("  message \"%s\"\n", e->message);
    if (e->wait < 0.0f)
        Com_Printf("  wait -1 - fires once\n");
    else if (e->wait > 0.0f)
        Com_Printf("  wait %g\n", e->wait);

    if (e->target[0]) {
        if (LE_TargetIsPath(e))
            Com_Printf("  target \"%s\" is a path to follow, not something it fires\n",
                       e->target);
        else
            LE_ProbeName(e->target, e->delay, 1);
    }
    if (e->killtarget[0])
        Com_Printf("  removes \"%s\"\n", e->killtarget);
    if (e->pathtarget[0])
        Com_Printf("  pathtarget \"%s\" - tells the train where to go\n", e->pathtarget);
    if (!e->target[0] && !e->killtarget[0])
        Com_Printf("  fires nothing itself\n");

    // and the other direction: a door or a light is more often the END of a
    // chain, and what the mapper wants to know is what sets it off
    if (e->targetname[0]) {
        LE_ProbeSwitch(e->targetname, 1);

        for (int i = 0; i < le_num_ents; i++) {
            const leent_t *s = &le_ents[i];

            if (strcmp(s->target, e->targetname))
                continue;

            if (!sources++)
                Com_Printf("  is fired by:\n");
            if (sources > 8) {
                Com_Printf("    ...\n");
                break;
            }

            Com_Printf("    %s", s->classname);
            if (s->model >= 0)
                Com_Printf(" *%d", s->model);
            else
                Com_Printf(" at %.0f %.0f %.0f", s->origin[0], s->origin[1], s->origin[2]);
            if (s->targetname[0])
                Com_Printf("   named \"%s\"", s->targetname);
            if (s->delay > 0.0f)
                Com_Printf("   delay %g", s->delay);
            Com_Printf("\n");
        }
    }
}

/*
=================
LE_Probe

probe_trigger with no argument probes what is under the crosshair; with one,
the chain starting from that name, which is how to look at a trigger_relay or
anything else with no brush to aim at.
=================
*/
static void LE_Probe(const char *name)
{
    const leent_t *e, *inside = NULL;

    if (!le_ents) {
        Com_Printf("This map has no entities to probe.\n");
        return;
    }

    if (name && *name) {
        int named = 0;

        le_probe_num_seen = 0;
        for (int i = 0; i < le_num_ents; i++)
            if (!strcmp(le_ents[i].targetname, name))
                named++;

        Com_Printf("%d entit%s named \"%s\"\n", named, named == 1 ? "y" : "ies", name);
        LE_ProbeName(name, 0.0f, 0);
        return;
    }

    e = LE_PickBrushEnt(&inside);

    if (!e && !inside) {
        Com_Printf("No button, door or trigger under the crosshair. "
                   "\"probe_trigger <targetname>\" probes by name.\n");
        return;
    }

    if (e)
        LE_ProbeEnt(e);

    if (inside && inside != e) {
        Com_Printf("\nYou are standing inside a %s (model *%d)%s%s%s\n",
                   inside->classname, inside->model,
                   inside->target[0] ? " that fires \"" : "",
                   inside->target, inside->target[0] ? "\"" : "");
    }
}

static void LE_ProbeTrigger_f(void)
{
    if (!LE_Active())
        return;

    LE_Probe(Cmd_Argv(1));
}

// Why a name cannot drive a light: either nothing has it, or what has it is not
// a light the game can switch.
static void LE_ExplainNoSwitch(const char *name)
{
    int         named = 0;
    const char  *first = NULL;

    for (int i = 0; i < le_num_ents; i++) {
        if (strcmp(le_ents[i].targetname, name))
            continue;
        if (!named++)
            first = le_ents[i].classname;
    }

    if (!named) {
        Com_Printf("Nothing in %s is named \"%s\". probe_trigger on the switch "
                   "shows the names it fires.\n", cl.mapname, name);
        return;
    }

    Com_Printf("\"%s\" names %d entit%s (%s%s) but no light the game switches, and "
               "only a switched light's state reaches the client. probe_trigger "
               "%s shows what it fires - one of those names may be a switch.\n",
               name, named, named == 1 ? "y" : "ies", first,
               named > 1 ? ", ..." : "", name);
}

/*
=================================================================

  the subcommands

=================================================================
*/

// Where a new light goes (place, replace, edit origin): on the crosshair's line,
// just in front of whatever the crosshair is on - the far wall, the ceiling
// fixture, a func_wall lamp - backed off TOWARD THE CAMERA along that same line,
// so it lands under the crosshair, by enough that the emitter sphere clears the
// surface (a sphere light buried in a wall lights nothing).
//
// Matt (11-18): it used to stop light_place_dist (64) in front of the eye, and
// back off a nearer surface along the surface's normal - short of what he was
// pointing at, or off the crosshair at a glancing angle. light_place_dist is now
// only for when the crosshair is on sky or nothing at all.
#define LE_PLACE_RANGE  8192.0f

static void LE_PlacementPoint(vec3_t out, float radius)
{
    vec3_t  start, forward, end;
    trace_t trace;
    float   hit, cosine, back;

    LE_ViewRay(start, forward);
    VectorMA(start, LE_PLACE_RANGE, forward, end);
    // brush entities too: a lamp fixture is often a func_wall
    trace = CL_TracePoint(start, end, MASK_SOLID, false);

    // the camera already inside something (noclip): no surface to stand off
    // from, so the eye itself
    if (trace.startsolid || trace.allsolid) {
        VectorCopy(start, out);
        return;
    }

    if (trace.fraction >= 1.0f || (trace.surface && (trace.surface->flags & SURF_SKY))) {
        VectorMA(start, light_place_dist->value, forward, out);
        return;
    }

    // far enough back along the line that the sphere's radius (and a unit)
    // clears the plane: (radius + 1) / cos. At a glancing angle that grows
    // without end, so at most four times; and never behind the camera.
    hit = trace.fraction * LE_PLACE_RANGE;
    cosine = fabsf(DotProduct(forward, trace.plane.normal));
    back = (radius + 1.0f) / max(cosine, 0.25f);
    back = min(back, hit);
    VectorMA(start, hit - back, forward, out);
}

/*
=================
LE_ParseCreateArgs

The shared argument list of "place" and "replace": up to four 0..255 bytes, then
a radius and a volumetric scale. Every one is optional here - what is not typed
is simply not stated, and gets inherited or defaulted. "place" is the one caller
that insists on the first four.
=================
*/
static void LE_ParseCreateArgs(editlight_t *l, int first)
{
    int argc = Cmd_Argc();

    if (argc >= first + 3) {
        for (int i = 0; i < 3; i++)
            l->rgb[i] = LE_ParseByte(Cmd_Argv(first + i));
        l->have |= LE_HAVE_RGB;
    }

    if (argc >= first + 4) {
        l->brightness = LE_ParseBrightness(Cmd_Argv(first + 3));
        l->have |= LE_HAVE_BRIGHT;
    }

    if (argc >= first + 5 && !LE_IsDefaultWord(Cmd_Argv(first + 4))) {
        l->radius = LE_ParseRadius(Cmd_Argv(first + 4));
        l->have |= LE_HAVE_RADIUS;
    }

    if (argc >= first + 6 && !LE_IsDefaultWord(Cmd_Argv(first + 5))) {
        l->vol_scale = LE_ParseVolScale(Cmd_Argv(first + 5));
        l->have |= LE_HAVE_VOL;
    }
}

static editlight_t *LE_NewLight(void)
{
    editlight_t *l;

    if (le_num_lights == MAX_EDIT_LIGHTS) {
        Com_Printf("Already at the %d light limit.\n", MAX_EDIT_LIGHTS);
        return NULL;
    }

    l = &le_lights[le_num_lights];
    memset(l, 0, sizeof(*l));
    l->ent_index = -1;
    l->radius = LIGHT_DEFAULT_RADIUS;
    l->vol_scale = LIGHT_VOLUMETRIC_SCALE_UNSET;
    l->trigger_style = -1;

    return l;
}

static void LE_Place_f(void)
{
    editlight_t *l = LE_NewLight();

    if (!l)
        return;

    if (Cmd_Argc() < 6) {
        Com_Printf("Usage: %s place <r> <g> <b> <brightness> [radius] [volscale]\n",
                   Cmd_Argv(0));
        return;
    }

    LE_ParseCreateArgs(l, 2);
    LE_PlacementPoint(l->origin, LE_MarkerRadius(l));

    le_moved = le_num_lights;   // the one x / y / z nudge next
    le_num_lights++;

    LE_PrintLight(l);
    LE_WriteLights();
}

/*
=================
LE_Replace_f

Build a light that stands in for the map light under the crosshair. It goes in
front of what the crosshair is on (LE_PlacementPoint), not at the entity, so its
placement is the mapper's; and
every attribute not typed is left unstated, which is what makes it inherit.
=================
*/
static void LE_Replace_f(void)
{
    lepick_t    pick = LE_Pick();
    editlight_t *l;
    int         index;

    if (!pick.ent) {
        if (pick.light)
            Com_Printf("That is one of your own lights, not one of the map's - "
                       "use \"light edit\".\n");
        else if (!le_debug)
            Com_Printf("Map lights are only pickable in debug mode - "
                       "\"light debug_on\" first.\n");
        else if (!LE_MapMarkersShown())
            Com_Printf("Map light markers are hidden - "
                       "\"light_dormant_markers 1\" first.\n");
        else
            Com_Printf("No map light under the crosshair.\n");
        return;
    }

    if (pick.ent->replaced) {
        Com_Printf("Something already stands in for that map light. "
                   "Delete that light first, or edit it.\n");
        return;
    }

    // the index is the link, and it has to be found before the array grows
    index = -1;
    for (int i = 0; i < CL_NumDynamicLights(); i++) {
        if (CL_GetDynamicLight(i) == pick.ent) {
            index = i;
            break;
        }
    }
    if (index < 0)
        return;

    l = LE_NewLight();
    if (!l)
        return;

    LE_ParseCreateArgs(l, 2);

    l->ent_index = index;
    VectorCopy(pick.ent->spawn_origin, l->ent_origin);
    LE_PlacementPoint(l->origin, LE_MarkerRadius(l));
    // standing in for a Doom 3 light that rides something: it rides too
    if (pick.ent->d3light && CL_D3_LightBound(pick.ent->d3light)) {
        l->ride = pick.ent->d3light;
        LE_StoreAttached(l);
    }
    // one made at load that was kept dormant: not any more
    if (pick.ent->d3light && LE_D3Automatic(pick.ent->d3light)) {
        const int kept = LE_KeptDormant(pick.ent->spawn_origin);
        if (kept >= 0) {
            memmove(le_kept_dormant[kept], le_kept_dormant[kept + 1],
                    sizeof(vec3_t) * (le_num_kept_dormant - kept - 1));
            le_num_kept_dormant--;
        }
    }

    le_moved = le_num_lights;   // the one x / y / z nudge next
    le_num_lights++;
    pick.ent->replaced = true;

    LE_PrintLight(l);
    LE_WriteLights();
}

/*
=================================================================

  the attribute table

  One row per name that "light edit" accepts, aliases included, so
  every property can be changed one at a time without retyping the
  others. The three colour channels are individually settable but
  share LE_HAVE_RGB, because a colour is one attribute as far as
  inheritance goes.

  A row with no `bit` is not inheritable and has no "default":
  origin is the light's own, never the entity's.

=================================================================
*/
typedef enum {
    LEA_RGB,        // three bytes
    LEA_CHANNEL,    // one byte into rgb[chan]
    LEA_BRIGHT,
    LEA_RADIUS,
    LEA_VOL,
    LEA_CONE,
    LEA_STYLE,
    LEA_AIM,        // no value: the camera's direction
    LEA_ORIGIN,     // no value: re-place in front of what the crosshair is on
    LEA_COORD,      // one float into origin[chan]
    LEA_TRIGGER,    // a targetname; chan 1 = trigger_on, 0 = trigger_off
    LEA_GLOW,       // visible core multiplier, or "off"
    LEA_BEAM,       // 1: a spot shines as a flashlight's beam, 0 a plain spot
} leattrkind_t;

typedef struct {
    const char      *name;
    leattrkind_t    kind;
    unsigned        bit;        // 0 = not inheritable, no "default"
    int             chan;
} leattrdef_t;

static const leattrdef_t le_attrs[] = {
    { "rgb",        LEA_RGB,     LE_HAVE_RGB,    0 },
    { "color",      LEA_RGB,     LE_HAVE_RGB,    0 },
    { "colour",     LEA_RGB,     LE_HAVE_RGB,    0 },
    { "red",        LEA_CHANNEL, LE_HAVE_RGB,    0 },
    { "green",      LEA_CHANNEL, LE_HAVE_RGB,    1 },
    { "blue",       LEA_CHANNEL, LE_HAVE_RGB,    2 },
    { "bright",     LEA_BRIGHT,  LE_HAVE_BRIGHT, 0 },
    { "brightness", LEA_BRIGHT,  LE_HAVE_BRIGHT, 0 },
    { "radius",     LEA_RADIUS,  LE_HAVE_RADIUS, 0 },
    { "size",       LEA_RADIUS,  LE_HAVE_RADIUS, 0 },
    { "vol",        LEA_VOL,     LE_HAVE_VOL,    0 },
    { "volume",     LEA_VOL,     LE_HAVE_VOL,    0 },
    { "volscale",   LEA_VOL,     LE_HAVE_VOL,    0 },
    { "cone",       LEA_CONE,    LE_HAVE_CONE,   0 },
    { "angle",      LEA_CONE,    LE_HAVE_CONE,   0 },
    { "style",      LEA_STYLE,   LE_HAVE_STYLE,  0 },
    { "lightstyle", LEA_STYLE,   LE_HAVE_STYLE,  0 },
    { "aim",        LEA_AIM,     LE_HAVE_AIM,    0 },
    { "direction",  LEA_AIM,     LE_HAVE_AIM,    0 },
    { "origin",     LEA_ORIGIN,  0,              0 },
    { "move",       LEA_ORIGIN,  0,              0 },
    { "x",          LEA_COORD,   0,              0 },
    { "y",          LEA_COORD,   0,              1 },
    { "z",          LEA_COORD,   0,              2 },
    { "trigger_on", LEA_TRIGGER, LE_HAVE_TRIGGER, 1 },
    { "trigger_off", LEA_TRIGGER, LE_HAVE_TRIGGER, 0 },
    { "glow",       LEA_GLOW,    LE_HAVE_GLOW,   0 },
    { "beam",       LEA_BEAM,    LE_HAVE_BEAM,   0 },
    { "flashlight", LEA_BEAM,    LE_HAVE_BEAM,   0 },
};

/*
=================
LE_Edit_f

Either "light edit <attribute> <value>" or the older all-at-once
"light edit <r> <g> <b> <brightness> [radius] [volscale]". They are told apart by
whether the first argument is an attribute name, which can never be confused
with a number.

Every inheritable attribute takes "default" to unstate it, which sends it back to
the entity for a replacement light or to the plain default for a placed one.
=================
*/
static void LE_Edit_f(void)
{
    lepick_t    pick = LE_Pick();
    const char  *attr = Cmd_Argv(2);
    editlight_t *l;

    if (pick.ent) {
        Com_Printf("That is a map light entity - \"light replace\" builds a "
                   "light for it, then this can edit that.\n");
        return;
    }

    l = pick.light;

    // x / y / z with the crosshair on no light: the light last placed or moved
    // (le_moved), which a nudge may just have carried off the crosshair
    if (!l && le_moved >= 0 && le_moved < le_num_lights &&
        (!Q_stricmp(attr, "x") || !Q_stricmp(attr, "y") || !Q_stricmp(attr, "z"))) {
        l = &le_lights[le_moved];
        Com_Printf("Nothing under the crosshair - moving light %d, the last one "
                   "placed or moved.\n", le_moved);
    }

    if (!l) {
        Com_Printf("No light under the crosshair.\n");
        return;
    }

    if (!*attr) {
        Com_Printf("Usage: %s edit <attribute> <value|default>\n", Cmd_Argv(0));
        Com_Printf("   or: %s edit <r> <g> <b> <brightness> [radius] [volscale]\n",
                   Cmd_Argv(0));
        Com_Printf("Attributes: rgb r g b | red | green | blue | brightness |\n"
                   "            radius | vol | cone <deg|off> | style | aim |\n"
                   "            origin | x | y | z <+-units, or =coordinate> |\n"
                   "            trigger_on <name> | trigger_off <name> |\n"
                   "            glow <n|off> | beam <1|0>   (names: probe_trigger)\n");
        LE_PrintLight(l);
        return;
    }

    for (int i = 0; i < q_countof(le_attrs); i++) {
        const leattrdef_t *a = &le_attrs[i];
        // "aim" and "origin" are the two whose value is the camera rather than
        // something typed, so a bare "light edit aim" is a complete command.
        // Everything else needs a value, and only an EXPLICIT "default"
        // unstates - an ABSENT argument must not be read as one, which is a bug
        // this had until it was caught in play.
        bool has_value = Cmd_Argc() > 3;
        bool wants_default = has_value && LE_IsDefaultWord(Cmd_Argv(3));

        if (Q_stricmp(attr, a->name))
            continue;

        if (wants_default) {
            if (!a->bit) {
                Com_Printf("\"%s\" has no default to go back to.\n", attr);
                return;
            }
            if (a->kind == LEA_CHANNEL)
                Com_Printf("Unsetting the whole colour, not just %s - "
                           "the three channels are one attribute.\n", attr);
            l->have &= ~a->bit;
        } else if (a->kind == LEA_AIM) {
            // There is no sane way to type a direction. Standing where the
            // light should shine and saying "that way" is the whole idea of
            // editing inside the level.
            vec3_t  view_org;

            LE_ViewRay(view_org, l->aim);
            if (VectorNormalize(l->aim) <= 0.0f) {
                Com_Printf("No view direction to aim along.\n");
                return;
            }
            l->have |= LE_HAVE_AIM;
        } else if (a->kind == LEA_ORIGIN) {
            LE_PlacementPoint(l->origin, LE_MarkerRadius(l));
            le_moved = (int)(l - le_lights);
        } else if (!has_value) {
            Com_Printf("Usage: %s edit %s <value%s>\n", Cmd_Argv(0), attr,
                       a->bit ? "|default" : "");
            LE_PrintLight(l);
            return;
        } else {
            switch (a->kind) {
            case LEA_RGB:
                if (Cmd_Argc() < 6) {
                    Com_Printf("Usage: %s edit %s <r> <g> <b>\n", Cmd_Argv(0), attr);
                    return;
                }
                for (int c = 0; c < 3; c++)
                    l->rgb[c] = LE_ParseByte(Cmd_Argv(3 + c));
                break;

            case LEA_CHANNEL:
                // Setting ONE channel of a colour that is currently inherited
                // has to start from the inherited colour, or the other two
                // channels would come out of an uninitialised record.
                if (!(l->have & LE_HAVE_RGB)) {
                    leresolved_t r;

                    LE_Resolve(l, &r);
                    for (int c = 0; c < 3; c++) {
                        // NOTE this tree's clamp() ASSIGNS to its first
                        // argument, so it cannot be used on an expression
                        float v = r.color[c] * 255.0f + 0.5f;

                        clamp(v, 0.0f, 255.0f);
                        l->rgb[c] = (byte)v;
                    }
                }
                l->rgb[a->chan] = LE_ParseByte(Cmd_Argv(3));
                break;

            case LEA_BRIGHT:
                l->brightness = LE_ParseBrightness(Cmd_Argv(3));
                break;

            case LEA_RADIUS:
                l->radius = LE_ParseRadius(Cmd_Argv(3));
                break;

            case LEA_VOL:
                l->vol_scale = LE_ParseVolScale(Cmd_Argv(3));
                break;

            case LEA_CONE:
                // a stated cone of 0 is "point light", which is a different
                // thing from having no opinion about the cone at all
                if (!Q_stricmp(Cmd_Argv(3), "off"))
                    l->cone = 0.0f;
                else
                    l->cone = max(0.0f, (float)atof(Cmd_Argv(3)));
                break;

            case LEA_STYLE:
                l->style = atoi(Cmd_Argv(3));
                clamp(l->style, 0, MAX_LIGHTSTYLES - 1);
                break;

            case LEA_GLOW:
                l->glow = LE_ParseGlow(Cmd_Argv(3));
                break;

            case LEA_BEAM:
                l->beam = Q_stricmp(Cmd_Argv(3), "off") && atoi(Cmd_Argv(3)) != 0;
                if (l->beam && !(l->cone > 0.0f && (l->have & LE_HAVE_CONE))) {
                    leresolved_t r;

                    LE_Resolve(l, &r);
                    if (!r.is_spot)
                        Com_Printf("A beam needs a cone: \"%s edit cone 60\" makes this "
                                   "light a spot.\n", Cmd_Argv(0));
                }
                break;

            case LEA_COORD: {
                // A NUDGE: "x 16" moves it 16 units along world X, "x -16"
                // back. That is what the header always said this did, but it
                // SET the coordinate, so "x 10" sent the light to x = 10 -
                // usually far off in the level, and off the crosshair (Matt,
                // 2026-11-16). "=" still sets it outright: "x =1024", or
                // "x = 1024".
                const char *v = Cmd_Argv(3);

                if (*v == '=') {
                    v = v[1] ? v + 1 : Cmd_Argv(4);
                    if (!*v) {
                        Com_Printf("Usage: %s edit %s =<coordinate>\n", Cmd_Argv(0), attr);
                        return;
                    }
                    l->origin[a->chan] = atof(v);
                } else {
                    l->origin[a->chan] += atof(v);
                }
                le_moved = (int)(l - le_lights);

                // which way the world axes run from here - nobody knows +x
                {
                    vec3_t  view_org, f;
                    int ax;

                    LE_ViewRay(view_org, f);
                    ax = fabsf(f[0]) >= fabsf(f[1]) ? 0 : 1;

                    Com_Printf("You are facing %c%c (up is +z).\n",
                               f[ax] >= 0.0f ? '+' : '-', "xy"[ax]);
                }
                break;
            }

            case LEA_TRIGGER: {
                leswitch_t sw;

                // refuse a name that switches no light rather than store a
                // trigger that silently does nothing
                if (!LE_FindSwitch(Cmd_Argv(3), &sw)) {
                    LE_ExplainNoSwitch(Cmd_Argv(3));
                    return;
                }
                if (sw.mixed)
                    Com_WPrintf("The lights named \"%s\" disagree on style or "
                                "start state; following the first one.\n",
                                Cmd_Argv(3));

                Q_strlcpy(l->trigger, Cmd_Argv(3), sizeof(l->trigger));
                l->trigger_on = a->chan;
                break;
            }

            default:
                break;
            }

            l->have |= a->bit;
        }

        LE_BindTrigger(l);
        LE_StoreAttached(l);
        LE_PrintLight(l);
        LE_WriteLights();
        return;
    }

    // not an attribute name, so the older positional form
    if (Cmd_Argc() < 6) {
        Com_Printf("Unknown attribute \"%s\". Try one of:\n", attr);
        for (int i = 0; i < q_countof(le_attrs); i++)
            Com_Printf("%s%s", i ? " " : "  ", le_attrs[i].name);
        Com_Printf("\n");
        return;
    }

    LE_ParseCreateArgs(l, 2);

    LE_PrintLight(l);
    LE_WriteLights();
}

static void LE_Print_f(void)
{
    lepick_t    pick = LE_Pick();
    int         count = CL_NumDynamicLights();
    bool        all;

    // the one being aimed at if there is one, since that is what edit and
    // delete would act on; the whole list otherwise
    if (pick.light) {
        LE_PrintLight(pick.light);
        return;
    }
    if (pick.ent) {
        LE_PrintEntity(pick.ent);
        return;
    }

    if (!le_num_lights && !count) {
        Com_Printf("No lights and no map lights in %s.\n", cl.mapname);
        return;
    }

    if (le_num_lights) {
        Com_Printf("%d light%s in %s:\n",
                   le_num_lights, le_num_lights == 1 ? "" : "s", cl.mapname);

        for (int i = 0; i < le_num_lights; i++)
            LE_PrintLight(&le_lights[i]);
    }

    if (count) {
        // Above this many, only the replaced ones are listed: a map like mine1
        // has 69 and a wall of DORMANT lines buries the useful half.
        all = count <= LE_PRINT_ALL_LIMIT;

        Com_Printf("%d map light%s%s:\n", count, count == 1 ? "" : "s",
                   all ? "" : " (replaced only, too many to list)");

        for (int i = 0; i < count; i++) {
            const cdynamiclight_t *c = CL_GetDynamicLight(i);

            if (all || c->replaced)
                LE_PrintEntity(c);
        }
    }
}

/*
=================
LE_Styles_f

The lightstyles this map actually has, read out of the live configstrings rather
than from a hardcoded list, so anything the game or the map added shows up too.

'a' is black and 'z' is double brightness, so the string is the animation at
10hz - "aaaaaaaazzzzzzzz" is a slow strobe, 0.8s off and 0.8s on.
=================
*/
static void LE_Styles_f(void)
{
    int shown = 0;

    Com_Printf("Lightstyles ('a' is off, 'm' is normal, 'z' is double; 10hz):\n");

    for (int i = 0; i < MAX_LIGHTSTYLES; i++) {
        const char *s = LE_StyleString(i);

        if (!s)
            continue;

        Com_Printf("  %3d  %s\n", i, s);
        shown++;
    }

    if (!shown)
        Com_Printf("  none - the map has not set any\n");
    else
        Com_Printf("%d style%s. \"light edit style <n>\" to use one.\n",
                   shown, shown == 1 ? "" : "s");
}

/*
=================
LE_Vol_f

Shorthand for "light edit vol": the value most likely to be swept back and forth
while looking at the room.
=================
*/
static void LE_Vol_f(void)
{
    lepick_t pick = LE_Pick();

    if (!pick.light) {
        Com_Printf("No light of yours under the crosshair.\n");
        return;
    }

    if (Cmd_Argc() < 3) {
        Com_Printf("Usage: %s vol <scale|default>\n", Cmd_Argv(0));
        LE_PrintLight(pick.light);
        return;
    }

    if (LE_IsDefaultWord(Cmd_Argv(2))) {
        pick.light->have &= ~LE_HAVE_VOL;
    } else {
        pick.light->vol_scale = LE_ParseVolScale(Cmd_Argv(2));
        pick.light->have |= LE_HAVE_VOL;
    }

    LE_PrintLight(pick.light);
    LE_WriteLights();
}

static void LE_Delete_f(void)
{
    lepick_t        pick = LE_Pick();
    cdynamiclight_t *ent;
    int             index;

    if (pick.ent) {
        // A map light entity is in the BSP and cannot be deleted. If something
        // stands in for it, deleting THAT is the way back to dormant.
        Com_Printf(pick.ent->replaced
                   ? "That is a map light entity. Delete the light that stands "
                     "in for it instead.\n"
                   : "That is a dormant map light entity - there is nothing to "
                     "delete.\n");
        return;
    }

    if (!pick.light) {
        Com_Printf("No light under the crosshair.\n");
        return;
    }

    // hand the entity back before the array shifts under us
    ent = LE_Entity(pick.light);
    if (ent && ent->d3light && LE_D3Automatic(ent->d3light) &&
        LE_KeptDormant(ent->spawn_origin) < 0 && le_num_kept_dormant < LE_MAX_KEPT_DORMANT) {
        // else the next load makes it again (LE_D3BoundLights)
        VectorCopy(ent->spawn_origin, le_kept_dormant[le_num_kept_dormant]);
        le_num_kept_dormant++;
    }
    if (ent) {
        ent->replaced = false;
        Com_Printf("Map light at %.0f %.0f %.0f is dormant again.\n",
                   ent->origin[0], ent->origin[1], ent->origin[2]);
    }
    // a gun's flash (A GUN'S FLASH OF LIGHT): else made again as the gun is next
    // seen - kept off for every map
    if (pick.light->muzzle[0] && !LE_MuzzleIsOff(pick.light->muzzle) &&
        le_num_muzzle_off < LE_MAX_MUZZLE_OFF) {
        const int fam = LE_MuzzleFamily(pick.light);
        LE_MuzzleSetOff(pick.light->muzzle, fam);
        if (fam == LE_FAM_PROJ)
            Com_Printf("%s projectiles give no light now, on every map of this game (\"projectileoff\" in "
                       "%s%s.cfg; delete that line to have it back).\n", pick.light->muzzle,
                       LE_GamePrefix(), LE_MuzzleFileName(fam));
        else
            Com_Printf("%s's flash gives no light now, on every %s map (\"muzzleoff\" in "
                       "%s.cfg; delete that line to have it back).\n", COM_SkipPath(pick.light->muzzle),
                       fam == LE_FAM_Q1 ? "Quake" : "Doom 3", LE_MuzzleFileName(fam));
    }
    // a character's light (CARRIED LIGHTS): else the next load makes it again
    if (pick.light->attach_model[0]) {
        const int c = LE_CarriedFor(pick.light->attach_model, pick.light->attach_joint);
        if (c >= 0) {
            le_carried_off[c] = true;
            Com_Printf("The light on %s's joint %s stays off on this map "
                       "(\"carriedoff\" in its file).\n",
                       COM_SkipPath(le_d3_carried[c].model), le_d3_carried[c].joint);
        }
    }

    index = (int)(pick.light - le_lights);
    Com_Printf("Deleted light %d.\n", index);

    memmove(pick.light, pick.light + 1,
            sizeof(editlight_t) * (le_num_lights - index - 1));
    le_num_lights--;

    // the lights after it moved down one
    if (le_moved == index)
        le_moved = -1;
    else if (le_moved > index)
        le_moved--;

    LE_WriteLights();
}

/*
=================
LE_Attach_f

light attach <joint>   the light under the crosshair (or the one last placed or
                       moved) onto joint <joint> of the nearest model of Doom 3's
                       game that has one, staying where it is: from then on it
                       rides that joint, on every copy of the model
light attach           the joints of the nearest such model
light attach off       it stays where it is now, attached to nothing
=================
*/
static void LE_Attach_f(void)
{
    lepick_t    pick = LE_Pick();
    editlight_t *l = pick.light;
    const char  *joint = Cmd_Argv(2);
    char        model[MAX_QPATH * 2];

    if (!l && !pick.ent && le_moved >= 0 && le_moved < le_num_lights)
        l = &le_lights[le_moved];

    if (!*joint) {
        vec3_t  at;

        if (l)
            VectorCopy(l->origin, at);
        else
            LE_PlacementPoint(at, 0.0f);
        if (!CL_D3_NearestJoint(at, NULL, model, sizeof(model)))
            Com_Printf("No model with joints in the scene (Doom 3's game only).\n");
        Com_Printf("Usage: %s attach <joint|off>\n", Cmd_Argv(0));
        return;
    }

    if (!l) {
        Com_Printf("No light under the crosshair.\n");
        return;
    }
    if (l->ent_index >= 0) {
        Com_Printf("A light standing in for a map light stays put; "
                   "\"light place\" one to attach.\n");
        return;
    }
    if (l->muzzle[0]) {
        Com_Printf("%s already; \"light edit x / y / z\" moves it from there.\n",
                   l->muzzle_proj ? "A projectile's light rides its projectile"
                                  : "A gun's flash light rides its gun's flash");
        return;
    }

    if (!Q_stricmp(joint, "off")) {
        l->attach_model[0] = 0;
        l->attach_joint[0] = 0;
        l->attach_skin[0] = 0;
        l->attach_live = false;
    } else {
        if (!CL_D3_NearestJoint(l->origin, joint, model, sizeof(model))) {
            Com_Printf("No model in the scene has a joint \"%s\" - \"%s attach\" "
                       "lists the nearest one's.\n", joint, Cmd_Argv(0));
            return;
        }
        // a skin is that model's: another model's copies all light
        if (Q_stricmp(model, l->attach_model))
            l->attach_skin[0] = 0;
        Q_strlcpy(l->attach_model, model, sizeof(l->attach_model));
        Q_strlcpy(l->attach_joint, joint, sizeof(l->attach_joint));
        LE_StoreAttached(l);
    }

    le_moved = (int)(l - le_lights);
    LE_PrintLight(l);
    LE_WriteLights();
}

static void LE_Light_f(void)
{
    const char *cmd = Cmd_Argv(1);

    if (!*cmd) {
        Com_Printf("Usage: %s <place|replace|edit|vol|print|styles|delete|"
                   "attach|debug_on|debug_off|reload|probe>\n", Cmd_Argv(0));
        return;
    }

    // debug_on/off are the only ones that mean anything without a map
    if (!strcmp(cmd, "debug_on")) {
        le_debug = true;
        Com_Printf("Light debug markers on.\n");
        return;
    }

    if (!strcmp(cmd, "debug_off")) {
        le_debug = false;
        Com_Printf("Light debug markers off.\n");
        return;
    }

    if (!LE_Active())
        return;

    if (!strcmp(cmd, "place"))
        LE_Place_f();
    else if (!strcmp(cmd, "replace"))
        LE_Replace_f();
    else if (!strcmp(cmd, "edit"))
        LE_Edit_f();
    else if (!strcmp(cmd, "vol"))
        LE_Vol_f();
    else if (!strcmp(cmd, "print"))
        LE_Print_f();
    else if (!strcmp(cmd, "styles"))
        LE_Styles_f();
    else if (!strcmp(cmd, "delete"))
        LE_Delete_f();
    else if (!strcmp(cmd, "attach"))
        LE_Attach_f();
    else if (!strcmp(cmd, "reload"))
        LE_LoadLights();
    else if (!strcmp(cmd, "probe"))
        LE_Probe(Cmd_Argv(2));
    else
        Com_Printf("Unknown subcommand \"%s\".\n", cmd);
}

// Every name that switches lights, once each - what trigger_on and trigger_off
// accept, so the console can complete them.
static void LE_AddSwitchMatches(genctx_t *ctx)
{
    for (int i = 0; i < le_num_ents; i++) {
        const leent_t *e = &le_ents[i];
        int j;

        if (!LE_IsSwitchLight(e))
            continue;

        for (j = 0; j < i; j++)
            if (LE_IsSwitchLight(&le_ents[j]) &&
                !strcmp(le_ents[j].targetname, e->targetname))
                break;

        if (j == i)
            Prompt_AddMatch(ctx, e->targetname);
    }
}

static void LE_Light_c(genctx_t *ctx, int argnum)
{
    static const char *const subcommands[] = {
        "place", "replace", "edit", "vol", "print", "styles", "delete",
        "attach", "debug_on", "debug_off", "reload", "probe", NULL
    };

    if (argnum == 1) {
        for (int i = 0; subcommands[i]; i++)
            Prompt_AddMatch(ctx, subcommands[i]);
        return;
    }

    // the attribute names come straight off the table, so a new one is
    // completable the moment it is added there
    if (argnum == 2 && !Q_stricmp(Cmd_Argv(1), "edit")) {
        for (int i = 0; i < q_countof(le_attrs); i++)
            Prompt_AddMatch(ctx, le_attrs[i].name);
        return;
    }

    if (argnum == 2 && !Q_stricmp(Cmd_Argv(1), "probe")) {
        LE_AddSwitchMatches(ctx);
        return;
    }

    // "default" is a valid value for every inheritable attribute
    if (argnum == 3 && !Q_stricmp(Cmd_Argv(1), "edit")) {
        if (!Q_stricmp(Cmd_Argv(2), "trigger_on") ||
            !Q_stricmp(Cmd_Argv(2), "trigger_off"))
            LE_AddSwitchMatches(ctx);

        for (int i = 0; i < q_countof(le_attrs); i++)
            if (le_attrs[i].bit && !Q_stricmp(Cmd_Argv(2), le_attrs[i].name)) {
                Prompt_AddMatch(ctx, "default");
                break;
            }
    }
}

static void LE_ProbeTrigger_c(genctx_t *ctx, int argnum)
{
    if (argnum == 1)
        LE_AddSwitchMatches(ctx);
}

static const cmdreg_t c_lightedit[] = {
    { "light", LE_Light_f, LE_Light_c },
    { "probe_trigger", LE_ProbeTrigger_f, LE_ProbeTrigger_c },
    { NULL }
};

/*
=================
LE_AddLightsToScene

Called every frame from CL_AddEntities, after the view axis is set up.
=================
*/

// Debug markers for the map's own dynamic_lights. Dormant is BLACK and replaced
// is a smaller black, so a glance at a room says which have been dealt with.
//
// Black works because these particles composite with PREMULTIPLIED alpha
// (pt_logic_particle multiplies rgb by a, then alpha_blend_premultiplied): rgb 0
// with alpha 1 is an opaque black disc, correctly occluded, not an invisible
// additive one. Which also means brightness cannot mark the selected one, since
// anything times zero is still zero - a picked marker grows instead. Lifting it
// to grey was tried and is wrong: under an auto-exposing tone mapper, in the
// dark rooms this tool is for, any nonzero grey blows out to a white disc.
static void LE_AddEntityMarkers(const cdynamiclight_t *picked)
{
    int count = CL_NumDynamicLights();

    for (int i = 0; i < count; i++) {
        const cdynamiclight_t *c = CL_GetDynamicLight(i);
        particle_t  p;

        memset(&p, 0, sizeof(p));
        VectorCopy(c->origin, p.origin);
        p.color = -1;               // use rgba rather than a palette index
        p.rgba.u8[3] = 255;         // rgb stays 0: an opaque black disc
        // Above 1 on purpose. The particle shader's radial falloff only reaches
        // full opacity at the exact centre, so alpha 1 draws a soft translucent
        // blob - which is why these were nearly invisible. pt_logic_particle
        // clamps after applying the falloff, so this reads as a solid disc with
        // a soft rim. See the note there.
        p.alpha = max(0.0f, light_marker_opacity->value);
        p.radius = LE_EntityMarkerRadius(c);
        p.brightness = light_debug_brightness->value;

        if (c == picked)
            p.radius *= 1.4f;

        V_AddParticle(&p);
    }
}

void LE_AddLightsToScene(void)
{
    lepick_t    pick = { NULL, NULL };

    // a frame: a gun's flash light stamped before this one is a frame old
    // (LE_MuzzleLive); 0 is never
    if (++le_frame == 0)
        le_frame = 1;

    // the attached lights where their models are now, before anything reads
    // origin or aim
    LE_UpdateAttached();
    // ... and Quake's guns' flash lights where their shooters are
    LE_Q1MuzzleTrack();

    // The map's own lights get markers even with nothing placed, so this cannot
    // bail on an empty list.
    if (le_debug) {
        pick = LE_Pick();
        if (LE_MapMarkersShown())
            LE_AddEntityMarkers(pick.ent);
    }
    // ... and the guns' flashes draw theirs later this frame (LE_D3Muzzle)
    le_frame_picked = pick.light ? (int)(pick.light - le_lights) : -1;

    // Quake's flashes giving light now, with their markers (QUAKE'S FLASHES OF LIGHT)
    LE_Q1MuzzleDraw();

    for (int i = 0; i < le_num_lights; i++) {
        editlight_t     *l = &le_lights[i];
        leresolved_t    r;
        float           intensity;
        vec3_t          origins[LE_MAX_ATTACHED_COPIES], aims[LE_MAX_ATTACHED_COPIES];
        int             copies = 1;

        if (l->attach_model[0] && !l->attach_live)
            continue;           // its model is not in the scene: no light, no marker
        if (l->muzzle[0])
            continue;           // a gun's flash: doom3.c adds it, where the gun is (LE_D3Muzzle)

        LE_Resolve(l, &r);

        // where it shines from: its place, or each copy of its model's
        if (l->attach_model[0])
            copies = LE_AttachedCopies(l, origins, aims);
        else
            VectorCopy(l->origin, origins[0]);
        for (int k = 0; k < copies; k++)
            if (!l->attach_model[0] || VectorLength(aims[k]) < 0.001f)
                VectorCopy(r.aim, aims[k]);

        // The markers are ordinary particles, which the vkpt back end draws as
        // world-space camera-facing quads of exactly particle_t.radius - the
        // same thing cl_show_lights does for the map's lights. The lights
        // themselves are analytic and only exist in the path tracer.
        if (le_debug) {
            particle_t p;

            memset(&p, 0, sizeof(p));
            VectorCopy(l->origin, p.origin);
            p.color = -1;
            p.rgba.u8[0] = (byte)(r.color[0] * 255.0f);
            p.rgba.u8[1] = (byte)(r.color[1] * 255.0f);
            p.rgba.u8[2] = (byte)(r.color[2] * 255.0f);
            p.rgba.u8[3] = 255;
            p.alpha = 1.0f;
            p.radius = r.radius;    // world units, so the marker is the emitter

            // whichever one edit and delete would act on reads brighter, so
            // there is never a question of which light is selected
            p.brightness = light_debug_brightness->value *
                           (l == pick.light ? 4.0f : 1.0f);

            // a light its trigger has dark right now reads dim, so a room can
            // be judged in both states without losing track of what is where
            if (LE_TriggerValue(l) <= 0.0f)
                p.brightness *= 0.25f;

            V_AddParticle(&p);
        }

        if (!light_enable->integer)
            continue;

        if (!CL_PathTraced())
            continue;

        // A replacement light inherits its entity's switchability, so a light
        // the game turns off goes dark with it.
        if (!r.switched_on)
            continue;

        // a fire jet's lamp: dark while its jet is Doom 3's particles, whose
        // own glow lights the room then (doom3.c FIRE JETS' LAMPS)
        if (r.d3light && !CL_D3_FireLampLit(r.d3light))
            continue;

        intensity = r.intensity;

        // and its lightstyle, so a flickering map light goes on flickering
        // after it has been retuned - and a hand-placed light can be given one
        if (r.style)
            intensity *= CL_LightStyleValue(r.style);

        // and the switch it has been tied to with trigger_on / trigger_off
        intensity *= LE_TriggerValue(l);

        /* and a Doom 3 light's, as the game has it now (LIVE LIGHTS): its
           flicker, the script switching and fading it, a colour it is given -
           the hue against the replacement's own colour */
        if (r.d3light) {
            vec3_t rgb;
            CL_D3_LiveLight(r.d3light, rgb);
            const float peak = max(rgb[0], max(rgb[1], rgb[2]));
            intensity *= peak;
            if (peak > 0.0f)
                for (int k = 0; k < 3; k++)
                    r.color[k] *= rgb[k] / peak;
        }

        if (intensity <= 0.0f)
            continue;

        // The visible core (LE_HAVE_GLOW): a glowing ball the size of the
        // emitter, which camera rays and the rays through glass do see. Its
        // brightness follows the light's - brightness 255 and glow 1 is as
        // bright as a debug marker - and so its lightstyle and its trigger.
        for (int k = 0; k < copies; k++) {
            if ((l->have & LE_HAVE_GLOW) && l->glow > 0.0f) {
                particle_t p;

                memset(&p, 0, sizeof(p));
                VectorCopy(origins[k], p.origin);
                p.color = -1;
                p.rgba.u8[0] = (byte)(r.color[0] * 255.0f);
                p.rgba.u8[1] = (byte)(r.color[1] * 255.0f);
                p.rgba.u8[2] = (byte)(r.color[2] * 255.0f);
                p.rgba.u8[3] = 255;
                p.alpha = 1.0f;
                p.radius = r.radius;
                p.brightness = l->glow * intensity / max(LE_LightScale(), 1.0f);
                V_AddParticle(&p);
            }

            if (r.is_spot) {
                // a targeted dynamic_light with no cone of its own is still a
                // spot, just with the engine's default angle
                float full = r.cone > 0.0f ? r.cone
                                           : Cvar_VariableValue("cl_dynamic_light_cone");
                float half = max(1.0f, full * 0.5f);

                // V_AddSpotLight takes half angles from the axis; the inner one
                // gives the cone a soft edge instead of a hard circle. A
                // flashlight's beam (LE_HAVE_BEAM): its picture across the cone
                if ((l->have & LE_HAVE_BEAM) && l->beam)
                    V_AddBeamLight(origins[k], aims[k], intensity,
                                   r.color[0], r.color[1], r.color[2],
                                   half, CL_D3_BeamProfile(half));
                else
                    V_AddSpotLight(origins[k], aims[k], intensity,
                                   r.color[0], r.color[1], r.color[2],
                                   half, half * 0.75f);
            } else {
                V_AddSphereLight(origins[k], intensity,
                                 r.color[0], r.color[1], r.color[2], r.radius);
            }

            // has to follow the add - it retunes the light just pushed. A light
            // still on LIGHT_VOLUMETRIC_SCALE_UNSET goes back to the class
            // default, which is exactly what passing the sentinel straight
            // through does.
            V_SetLightVolumetricScale(r.vol_scale);

            /* One that moves - riding a Doom 3 light (the commoutside lift's
               lamp) or on a model's joint - says who it is (dlight_t.id): known
               by where it is, it was a new light to ReSTIR every frame it
               moved, its samples dropped, and all but went out while the lift
               ran (as the player's flashlight did walking, view.c
               V_AddFlashlightAt). Its place in the list and its copy. */
            if (l->ride || l->attach_model[0])
                V_SetLightId(0x1E000000u | ((uint32_t)i << 4) | (uint32_t)(k & 15));

            // a placed light stays put, so the fog keeps it on the long history;
            // one riding a model only while that model stands still - and while
            // it moves, the fog shades it on its own (dlight_t.fog_exact,
            // pt_fog_dyn_exact: MOVING LIGHTS SHADED EXACTLY)
            if ((!l->attach_model[0] && !l->ride) || LE_AttachedAtRest(l, k, origins[k]))
                V_MarkLightFixture();
            else
                V_SetLightFogExact();
        }
    }
}

/*
=================
LE_D3Muzzle

A GUN'S FLASH OF LIGHT, each frame Doom 3's gun is up (doom3.c CL_D3_RenderView,
after LE_AddLightsToScene): the gun's view model, where Doom 3 has its flash and
the frame its offset is in (rows: forward, left, up), the flash's colour now (0
between shots) and its radius. Makes the gun's light the first time, puts it
there, draws its marker and lights it while it flashes. false: not taken
(light_d3_muzzle 0, or no room) - the caller lights it the old way. A deleted
one is taken, and gives no light.
=================
*/
bool LE_D3Muzzle(const char *weapon, const vec3_t anchor, const vec3_t axis[3], const vec3_t shade,
                 float game_radius)
{
    if (!light_d3_muzzle || !light_d3_muzzle->integer || !weapon || !weapon[0] || !cl.bsp || !cl.bsp->d3)
        return false;
    if (!le_lights)
        le_lights = Z_Mallocz(sizeof(editlight_t) * MAX_EDIT_LIGHTS);

    editlight_t *l = LE_MuzzleFor(weapon);
    if (!l) {
        if (LE_MuzzleIsOff(weapon))
            return true;
        if (le_num_lights >= MAX_EDIT_LIGHTS)
            return false;
        l = &le_lights[le_num_lights++];
        LE_MuzzleMake(l, weapon);
    }

    const float peak = max(shade[0], max(shade[1], shade[2]));
    VectorCopy(anchor, l->muzzle_anchor);
    for (int k = 0; k < 3; k++)
        VectorCopy(axis[k], l->muzzle_axis[k]);
    VectorCopy(shade, l->muzzle_shade);
    if (peak > 1.0f / 255.0f) {
        VectorScale(shade, 1.0f / peak, l->muzzle_hue);
        l->muzzle_game_radius = game_radius;
        l->muzzle_lit = cls.realtime ? cls.realtime : 1;
    }
    l->muzzle_frame = le_frame;
    LE_FromJoint(anchor, axis, l->local_origin, l->origin);
    if (l->have & LE_HAVE_AIM)
        LE_DirFromJoint(axis, l->local_aim, l->aim);

    leresolved_t r;
    LE_Resolve(l, &r);

    // its marker only while its flash gives light (ONLY WHILE IT FIRES)
    if (le_debug && peak > 1.0f / 255.0f) {
        particle_t p;

        memset(&p, 0, sizeof(p));
        VectorCopy(l->origin, p.origin);
        p.color = -1;
        p.rgba.u8[0] = (byte)(r.color[0] * 255.0f);
        p.rgba.u8[1] = (byte)(r.color[1] * 255.0f);
        p.rgba.u8[2] = (byte)(r.color[2] * 255.0f);
        p.rgba.u8[3] = 255;
        p.alpha = 1.0f;
        p.radius = r.radius;
        p.brightness = light_debug_brightness->value *
                       ((int)(l - le_lights) == le_frame_picked ? 4.0f : 1.0f);
        V_AddParticle(&p);
    }

    if (peak <= 1.0f / 255.0f || !light_enable->integer || !CL_PathTraced())
        return true;

    // as bright as the flash is now: its peak is what r.intensity is
    float intensity = r.intensity * peak;
    if (r.style)
        intensity *= CL_LightStyleValue(r.style);
    intensity *= LE_TriggerValue(l);
    if (intensity <= 0.0f)
        return true;

    if ((l->have & LE_HAVE_GLOW) && l->glow > 0.0f) {
        particle_t p;

        memset(&p, 0, sizeof(p));
        VectorCopy(l->origin, p.origin);
        p.color = -1;
        p.rgba.u8[0] = (byte)(r.color[0] * 255.0f);
        p.rgba.u8[1] = (byte)(r.color[1] * 255.0f);
        p.rgba.u8[2] = (byte)(r.color[2] * 255.0f);
        p.rgba.u8[3] = 255;
        p.alpha = 1.0f;
        p.radius = r.radius;
        p.brightness = l->glow * intensity / max(LE_LightScale(), 1.0f);
        V_AddParticle(&p);
    }

    if (r.is_spot) {
        const float full = r.cone > 0.0f ? r.cone : Cvar_VariableValue("cl_dynamic_light_cone");
        const float half = max(1.0f, full * 0.5f);
        V_AddSpotLight(l->origin, r.aim, intensity, r.color[0], r.color[1], r.color[2], half, half * 0.75f);
    } else {
        V_AddSphereLight(l->origin, intensity, r.color[0], r.color[1], r.color[2], r.radius);
    }
    V_SetLightVolumetricScale(r.vol_scale);
    V_SetLightCarried();    // no shadow of the player's own gun or body, as before
    return true;
}

/*
==============================================================================

QUAKE'S FLASHES OF LIGHT (above, light_q1_muzzle)

==============================================================================
*/

// The gun a Quake flash's light is kept by: yours by the view model you hold,
// anyone else's by their own model - "player" for one drawn as a player (the
// bot match's), outside Quake's VM, where 255 is a model like any other.
static bool LE_Q1MuzzleKey(int entnum, char *out, size_t size)
{
    const char  *name;
    int         index;

    if (entnum < 1 || entnum >= MAX_EDICTS)
        return false;
    if (entnum == cl.frame.clientNum + 1) {
        index = cl.frame.ps.gunindex;
    } else {
        index = cl_entities[entnum].current.modelindex;
        if (index == MODELINDEX_PLAYER && !cl.q1vm[0]) {
            Q_strlcpy(out, "player", size);
            return true;
        }
    }
    if (index <= 0 || index >= MAX_MODELS)
        return false;
    name = cl.configstrings[CS_MODEL(index)];
    if (!name[0])
        return false;
    LE_Q1MuzzleName(name, out, size);   // the same gun in every episode
    return true;
}

// Where tent.c put a Quake flash's light - 16 up and 18 along the shooter's
// facing - and the shooter's frame (forward, left, up), as it is drawn now:
// yours where you are predicted, anyone else's lerped. false: not in view.
static bool LE_Q1ShooterFrame(int entnum, vec3_t anchor, vec3_t axis[3])
{
    vec3_t  origin, angles, right;

    if (entnum < 1 || entnum >= MAX_EDICTS)
        return false;
    if (entnum == cl.frame.clientNum + 1) {
        VectorCopy(cl.playerEntityOrigin, origin);
        VectorCopy(cl.playerEntityAngles, angles);
    } else {
        const centity_t *cent = &cl_entities[entnum];

        if (cent->serverframe != cl.frame.number)
            return false;
        LerpVector(cent->prev.origin, cent->current.origin, cl.lerpfrac, origin);
        LerpAngles(cent->prev.angles, cent->current.angles, cl.lerpfrac, angles);
    }
    AngleVectors(angles, axis[0], right, axis[2]);
    VectorNegate(right, axis[1]);
    VectorCopy(origin, anchor);
    anchor[2] += 16;
    VectorMA(anchor, 18, axis[0], anchor);
    return true;
}

// Each frame, before the pick: each Quake gun's light where its shooter is -
// yours while you hold that gun, anyone else's while they are in view within
// LE_MUZZLE_PICK_MS of its last flash - so its marker, the pick and "light
// edit" find it there, and an edit goes back into the shooter's frame
// (LE_StoreAttached).
static void LE_Q1MuzzleTrack(void)
{
    char        gun[MAX_QPATH];
    const int   self = cl.frame.clientNum + 1;
    editlight_t *mine = NULL;

    if (!le_lights || !cl.bsp || !cl.bsp->q1)
        return;
    if (LE_Q1MuzzleKey(self, gun, sizeof(gun)) && (mine = LE_MuzzleFor(gun)) && mine->muzzle_q1)
        mine->muzzle_entity = self;
    else
        mine = NULL;

    for (int i = 0; i < le_num_lights; i++) {
        editlight_t *l = &le_lights[i];
        vec3_t      anchor, axis[3];

        if (!l->muzzle[0] || !l->muzzle_q1 || !l->muzzle_entity)
            continue;
        if (l->muzzle_entity == self ? l != mine
                                     : !l->muzzle_lit || cls.realtime - l->muzzle_lit > LE_MUZZLE_PICK_MS)
            continue;
        if (!LE_Q1ShooterFrame(l->muzzle_entity, anchor, axis))
            continue;
        VectorCopy(anchor, l->muzzle_anchor);
        for (int k = 0; k < 3; k++)
            VectorCopy(axis[k], l->muzzle_axis[k]);
        LE_FromJoint(anchor, axis, l->local_origin, l->origin);
        if (l->have & LE_HAVE_AIM)
            LE_DirFromJoint(axis, l->local_aim, l->aim);
        l->muzzle_frame = le_frame;
    }
}

// Each frame: every Quake flash still going, lit where its shooter is now, as
// its gun's light says, with its marker
static void LE_Q1MuzzleDraw(void)
{
    if (!le_lights || !cl.bsp || !cl.bsp->q1)
        return;

    for (int i = 0; i < LE_MAX_Q1_FLASHES; i++) {
        leq1flash_t     *f = &le_q1_flashes[i];
        editlight_t     *l;
        leresolved_t    r;
        vec3_t          anchor, axis[3], origin, aim;
        float           intensity;

        if (!f->gun[0])
            continue;
        // out - or cl.time went back (a demo restarted), so it never will be
        if (cl.time > f->die || cl.time < f->die - 1000) {
            f->gun[0] = 0;
            continue;
        }
        l = LE_MuzzleFor(f->gun);
        if (!l)
            continue;       // deleted since: no light
        if (!LE_Q1ShooterFrame(f->entnum, anchor, axis))
            continue;
        LE_FromJoint(anchor, axis, l->local_origin, origin);
        LE_Resolve(l, &r);
        if (l->have & LE_HAVE_AIM)
            LE_DirFromJoint(axis, l->local_aim, aim);
        else
            VectorCopy(axis[0], aim);   // a cone with no aim: along the shot
        l->muzzle_lit = cls.realtime ? cls.realtime : 1;

        if (le_debug) {
            particle_t p;

            memset(&p, 0, sizeof(p));
            VectorCopy(origin, p.origin);
            p.color = -1;
            p.rgba.u8[0] = (byte)(r.color[0] * 255.0f);
            p.rgba.u8[1] = (byte)(r.color[1] * 255.0f);
            p.rgba.u8[2] = (byte)(r.color[2] * 255.0f);
            p.rgba.u8[3] = 255;
            p.alpha = 1.0f;
            p.radius = r.radius;
            p.brightness = light_debug_brightness->value *
                           ((int)(l - le_lights) == le_frame_picked ? 4.0f : 1.0f);
            V_AddParticle(&p);
        }

        if (!light_enable->integer || !CL_PathTraced())
            continue;
        // the shot's own brightness, as tent.c made it, unless one is stated
        intensity = (l->have & LE_HAVE_BRIGHT) ? r.intensity : f->game_radius;
        if (r.style)
            intensity *= CL_LightStyleValue(r.style);
        intensity *= LE_TriggerValue(l);
        if (intensity <= 0.0f)
            continue;

        if ((l->have & LE_HAVE_GLOW) && l->glow > 0.0f) {
            particle_t p;

            memset(&p, 0, sizeof(p));
            VectorCopy(origin, p.origin);
            p.color = -1;
            p.rgba.u8[0] = (byte)(r.color[0] * 255.0f);
            p.rgba.u8[1] = (byte)(r.color[1] * 255.0f);
            p.rgba.u8[2] = (byte)(r.color[2] * 255.0f);
            p.rgba.u8[3] = 255;
            p.alpha = 1.0f;
            p.radius = r.radius;
            p.brightness = l->glow * intensity / max(LE_LightScale(), 1.0f);
            V_AddParticle(&p);
        }

        if (r.is_spot) {
            const float full = r.cone > 0.0f ? r.cone : Cvar_VariableValue("cl_dynamic_light_cone");
            const float half = max(1.0f, full * 0.5f);
            V_AddSpotLight(origin, aim, intensity, r.color[0], r.color[1], r.color[2], half, half * 0.75f);
        } else {
            V_AddSphereLight(origin, intensity, r.color[0], r.color[1], r.color[2], r.radius);
        }
        V_SetLightVolumetricScale(r.vol_scale);
    }
}

/*
=================
LE_Q1MuzzleFlash

tent.c's TE_Q1_MUZZLEFLASH on (entnum): the shot's brightness (game_radius),
colour and when it goes out (cl.time). Makes its gun's light the first time
and lights it each frame until then (LE_Q1MuzzleDraw). false: not taken
(light_q1_muzzle 0, light_enable 0, a renderer that is not path traced, not a
Quake map, no room) - tent.c lights it the old way. A deleted one is taken,
and gives no light.
=================
*/
bool LE_Q1MuzzleFlash(int entnum, float game_radius, const vec3_t color, int die)
{
    char        gun[MAX_QPATH];
    editlight_t *l;
    leq1flash_t *f = NULL;
    float       peak;

    if (!light_q1_muzzle || !light_q1_muzzle->integer || !light_enable->integer ||
        !CL_PathTraced() || !cl.bsp || !cl.bsp->q1)
        return false;
    if (!LE_Q1MuzzleKey(entnum, gun, sizeof(gun)))
        return false;
    if (!le_lights)
        le_lights = Z_Mallocz(sizeof(editlight_t) * MAX_EDIT_LIGHTS);

    l = LE_MuzzleFor(gun);
    if (!l) {
        if (LE_MuzzleIsOff(gun))
            return true;
        if (le_num_lights >= MAX_EDIT_LIGHTS)
            return false;
        l = &le_lights[le_num_lights++];
        LE_MuzzleMake(l, gun);
        l->muzzle_q1 = true;
    } else if (!l->muzzle_q1) {
        return false;
    }

    peak = max(color[0], max(color[1], color[2]));
    if (peak > 0.0f)
        VectorScale(color, 1.0f / peak, l->muzzle_hue);
    l->muzzle_game_radius = game_radius;
    l->muzzle_entity = entnum;
    l->muzzle_lit = cls.realtime ? cls.realtime : 1;

    // this shooter's flash again (one a shooter, as the old light was), else
    // a free one, else the one nearest its end
    for (int i = 0; i < LE_MAX_Q1_FLASHES; i++) {
        leq1flash_t *g = &le_q1_flashes[i];

        if (g->gun[0] && g->entnum == entnum) {
            f = g;
            break;
        }
        if (!f || (f->gun[0] && (!g->gun[0] || g->die < f->die)))
            f = g;
    }
    Q_strlcpy(f->gun, gun, sizeof(f->gun));
    f->entnum = entnum;
    f->die = die;
    f->game_radius = game_radius;
    return true;
}

// a bolt is all the light there is (tent.c A BOLT IS ITS OWN LIGHT): the
// flash (entnum) just made goes out
void LE_Q1MuzzleOut(int entnum)
{
    for (int i = 0; i < LE_MAX_Q1_FLASHES; i++)
        if (le_q1_flashes[i].gun[0] && le_q1_flashes[i].entnum == entnum)
            le_q1_flashes[i].gun[0] = 0;
}

/*
=================
LE_ProjectileLight

A PROJECTILE'S LIGHT (above, light_projectiles), each frame, for each one in
flight: its kind, where it is, the way it faces (NULL: the world's axes), and
its light as the game would add it - V_AddLight's intensity and colour, and the
emitter size (0: V_AddLight's 10). Makes the kind's light the first time, lights
this one as that light says, with its marker. false: not taken - the caller
adds its light the old way. A deleted kind is taken, and gives no light.
=================
*/
bool LE_ProjectileLight(const char *kind, const vec3_t origin, const vec3_t angles, float game_radius,
                        float game_size, const vec3_t color)
{
    if (!light_projectiles || !light_projectiles->integer || !light_enable->integer || !CL_PathTraced() ||
        !kind || !kind[0] || !cl.bsp)
        return false;
    if (!le_lights)
        le_lights = Z_Mallocz(sizeof(editlight_t) * MAX_EDIT_LIGHTS);

    editlight_t *l = LE_MuzzleFor(kind);
    if (!l) {
        if (LE_MuzzleIsOff(kind))
            return true;
        if (le_num_lights >= MAX_EDIT_LIGHTS)
            return false;
        l = &le_lights[le_num_lights++];
        LE_MuzzleMake(l, kind);
        l->muzzle_proj = true;
    } else if (!l->muzzle_proj) {
        return false;       // a gun's flash of that name: not this
    }

    // its frame: forward the way it faces, left, up
    vec3_t axis[3], right, pos, aim, hue;
    if (angles) {
        AngleVectors(angles, axis[0], right, axis[2]);
        VectorNegate(right, axis[1]);
    } else {
        VectorSet(axis[0], 1.0f, 0.0f, 0.0f);
        VectorSet(axis[1], 0.0f, 1.0f, 0.0f);
        VectorSet(axis[2], 0.0f, 0.0f, 1.0f);
    }
    LE_FromJoint(origin, axis, l->local_origin, pos);

    // the game's light as a hue at full and a brightness: V_AddLight's colour
    // times its intensity, the same light
    const float peak = max(color[0], max(color[1], color[2]));
    const float own = peak > 1.0f / 255.0f ? game_radius * peak : 0.0f;
    if (peak > 1.0f / 255.0f)
        VectorScale(color, 1.0f / peak, hue);
    else
        VectorSet(hue, 1.0f, 1.0f, 1.0f);
    VectorCopy(hue, l->muzzle_hue);
    l->muzzle_game_radius = own;
    l->muzzle_game_size = game_size;
    l->muzzle_lit = cls.realtime ? cls.realtime : 1;

    // the one it stands at - for the pick and "light edit x / y / z" - is the
    // one nearest the crosshair's ray, in front of the camera
    {
        vec3_t vorg, vfwd, d, perp;
        LE_ViewRay(vorg, vfwd);
        VectorSubtract(pos, vorg, d);
        const float along = DotProduct(d, vfwd);
        VectorMA(d, -along, vfwd, perp);
        const float off = along > 0.0f ? VectorLength(perp) : 1.0e6f + VectorLength(d);
        if (l->muzzle_frame != le_frame || off < l->muzzle_pick) {
            l->muzzle_pick = off;
            VectorCopy(origin, l->muzzle_anchor);
            for (int k = 0; k < 3; k++)
                VectorCopy(axis[k], l->muzzle_axis[k]);
            VectorCopy(pos, l->origin);
            if (l->have & LE_HAVE_AIM)
                LE_DirFromJoint(axis, l->local_aim, l->aim);
        }
        l->muzzle_frame = le_frame;
    }

    leresolved_t r;
    LE_Resolve(l, &r);
    // this one's own colour, unless one is stated
    if (!(l->have & LE_HAVE_RGB))
        VectorCopy(hue, r.color);

    if (le_debug) {
        particle_t p;

        memset(&p, 0, sizeof(p));
        VectorCopy(pos, p.origin);
        p.color = -1;
        p.rgba.u8[0] = (byte)(r.color[0] * 255.0f);
        p.rgba.u8[1] = (byte)(r.color[1] * 255.0f);
        p.rgba.u8[2] = (byte)(r.color[2] * 255.0f);
        p.rgba.u8[3] = 255;
        p.alpha = 1.0f;
        p.radius = r.radius;
        p.brightness = light_debug_brightness->value *
                       ((int)(l - le_lights) == le_frame_picked ? 4.0f : 1.0f);
        V_AddParticle(&p);
    }

    // this one's own brightness, as the game gives it, unless one is stated
    float intensity = (l->have & LE_HAVE_BRIGHT) ? r.intensity : own;
    if (r.style)
        intensity *= CL_LightStyleValue(r.style);
    intensity *= LE_TriggerValue(l);
    if (intensity <= 0.0f)
        return true;

    if ((l->have & LE_HAVE_GLOW) && l->glow > 0.0f) {
        particle_t p;

        memset(&p, 0, sizeof(p));
        VectorCopy(pos, p.origin);
        p.color = -1;
        p.rgba.u8[0] = (byte)(r.color[0] * 255.0f);
        p.rgba.u8[1] = (byte)(r.color[1] * 255.0f);
        p.rgba.u8[2] = (byte)(r.color[2] * 255.0f);
        p.rgba.u8[3] = 255;
        p.alpha = 1.0f;
        p.radius = r.radius;
        p.brightness = l->glow * intensity / max(LE_LightScale(), 1.0f);
        V_AddParticle(&p);
    }

    if (r.is_spot) {
        const float full = r.cone > 0.0f ? r.cone : Cvar_VariableValue("cl_dynamic_light_cone");
        const float half = max(1.0f, full * 0.5f);
        if (l->have & LE_HAVE_AIM)
            LE_DirFromJoint(axis, l->local_aim, aim);
        else
            VectorCopy(axis[0], aim);   // a cone with no aim: the way it flies
        V_AddSpotLight(pos, aim, intensity, r.color[0], r.color[1], r.color[2], half, half * 0.75f);
    } else {
        V_AddSphereLight(pos, intensity, r.color[0], r.color[1], r.color[2], r.radius);
    }
    V_SetLightVolumetricScale(r.vol_scale);
    return true;
}

void LE_Init(void)
{
    // Hand-placed lights are a separate system from the map's own dynamic_light
    // set on purpose, so cl_dynamic_lights does not take them with it. This is
    // their own switch.
    light_enable = Cvar_Get("light_enable", "1", CVAR_ARCHIVE);

    // Maps "brightness 255" onto engine light units. The map's own lights come
    // out around 128..2048, so full brightness here is comparable to a bright
    // one of those.
    light_scale = Cvar_Get("light_scale", "2000", CVAR_ARCHIVE);

    // How far in front of the eye a new light goes when the crosshair is on sky
    // or nothing at all - otherwise it goes just in front of what the crosshair
    // is on (LE_PlacementPoint).
    light_place_dist = Cvar_Get("light_place_dist", "64", CVAR_ARCHIVE);

    // Floor on the crosshair pick radius, so a small light is still a
    // hittable target from across a room.
    light_pick_size = Cvar_Get("light_pick_size", "8", CVAR_ARCHIVE);

    // Brightness of the debug markers. They are emissive particles, so this
    // is the knob for stopping them washing out the room being judged.
    light_debug_brightness = Cvar_Get("light_debug_brightness", "1", CVAR_ARCHIVE);

    // How solid the map lights' black markers read. This is an alpha, but it
    // is deliberately allowed ABOVE 1: pt_logic_particle applies a radial
    // falloff and then clamps, so 1 is a soft translucent blob and 4 is a
    // solid disc with a soft rim. Matt could barely see them at 1.
    light_marker_opacity = Cvar_Get("light_marker_opacity", "4", CVAR_ARCHIVE);

    // 0 hides the map lights' markers (dormant and replaced) and makes them
    // unpickable, so a placed light sitting on top of one can be selected.
    // Live; "toggle light_dormant_markers" flips it.
    light_dormant_markers = Cvar_Get("light_dormant_markers", "1", CVAR_ARCHIVE);
    // a Doom 3 map's bound lights made live editor lights as it loads
    // (LE_D3BoundLights); 0 dormant, to replace by hand
    light_d3_bound = Cvar_Get("light_d3_bound", "1", 0);
    // ... but not a swinging fixture's or a desk lamp's (LAMPS LIGHT THEMSELVES)
    light_d3_lamps = Cvar_Get("light_d3_lamps", "0", 0);
    // the lights Doom 3's characters carry - the sentry's flashlight - made
    // editor lights at a Doom 3 map's load (CARRIED LIGHTS); 0 none
    light_d3_carried = Cvar_Get("light_d3_carried", "1", 0);
    // Doom 3's guns' flashes of light as editor lights (A GUN'S FLASH OF LIGHT);
    // 0 the old hidden light. Live.
    light_d3_muzzle = Cvar_Get("light_d3_muzzle", "1", 0);
    // Quake's guns' flashes as editor lights (QUAKE'S FLASHES OF LIGHT); 0 = tent.c's own light
    light_q1_muzzle = Cvar_Get("light_q1_muzzle", "1", 0);
    // projectiles' lights as editor lights (A PROJECTILE'S LIGHT); 0: the old ones
    light_projectiles = Cvar_Get("light_projectiles", "1", 0);

    // Which froxel fog history a light attached to a moving model rides
    // (LE_AttachedAtRest): 1 the long one while its model stands still, the
    // short one while it moves; 2 always the long one (fog trails behind it
    // as it moves); 0 always the short one, the old rule. Live.
    light_attached_fog = Cvar_Get("light_attached_fog", "1", 0);

    Cmd_Register(c_lightedit);
}
