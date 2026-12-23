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

#include "physical_sky.h"
#include "q3stages.h"	// a Quake III sky's q3map_sun
#include "precomputed_sky.h"
#include "system/system.h"
#include "../../client/client.h"
#include <time.h>
#include <stddef.h>     // offsetof
#include <assert.h>     // static_assert: MSVC has it without, glibc needs the header

static VkImage          img_envmap = 0;
static VkImageView      imv_envmap = 0;
static VkDeviceMemory   mem_envmap = 0;

static VkPipeline       pipeline_physical_sky;
static VkPipeline       pipeline_physical_sky_space;
static VkPipelineLayout pipeline_layout_physical_sky;
static VkPipeline       pipeline_resolve;
static VkPipelineLayout pipeline_layout_resolve;

static int width  = 1024, 
           height = 1024;

static int skyNeedsUpdate = VK_TRUE;

cvar_t *sun_color[3];
cvar_t *sun_elevation;
cvar_t *sun_azimuth;
cvar_t *sun_angle;
cvar_t *sun_brightness;
cvar_t *sun_bounce;
cvar_t *sun_animate;
cvar_t *sun_gamepad;

cvar_t *sun_preset;
cvar_t *sun_latitude;

cvar_t *physical_sky;
cvar_t *physical_sky_draw_clouds;
cvar_t *physical_sky_space;
cvar_t *physical_sky_brightness;

// How much light the MAP'S OWN skybox casts on the world, as a multiple of the
// look it has always had. The procedural sky keeps its own EV control in
// physical_sky_brightness; an authored cube map has no sun position or
// atmosphere for an EV stop to mean anything against, which is why the two are
// separate. See vkpt_physical_sky_update_ubo.
//
// Only C reads it, so it deliberately gets no UBO slot of its own - it is
// folded into pt_env_scale, which the shaders already read.
static cvar_t *pt_sky_light_scale;

// Read-only, published for the menu: 1 while the procedural sky is what gets
// rendered, 0 while the map's own skybox is. See publish_sky_state.
static cvar_t *sky_procedural_active;

// Read-only, published for the menu: 1 while the sky rendered is Mars' - picked
// in the menu, or a map's (a Doom 3 Mars map, use_procedural_sky mars) - so the
// dust row shows wherever it does something. See publish_sky_state.
static cvar_t *sky_mars_active;

// Read-only, published for the menu: 1 while sun_animate is something the player
// can actually reach. It is reachable on the Custom preset, as it always was, and
// everywhere in rerelease sky mode, where the preset control is hidden and the
// sun runs on the Custom path regardless. See publish_sky_state.
static cvar_t *sun_animate_available;

// The menu's single "sky type" control. The renderer's real inputs are
// physical_sky - which procedural preset backs a map with no skybox of its own
// - and sky_use_map_skybox, whether a map that ships one gets to use it. Those
// two are not a menu's worth of choices on their own: "rerelease" is really a
// statement about the second, and the other three are about the first. So the
// menu drives this, and this drives those.
static cvar_t *sky_type;

#define SKY_TYPE_RERELEASE  0   // "overdrive" in the menu since 12-18 (each map's own sky)
#define SKY_TYPE_ENVMAP     1
#define SKY_TYPE_EARTH      2
#define SKY_TYPE_STROGGOS   3
#define SKY_TYPE_MARS       4

// index into skyPresets, i.e. a physical_sky value - not a SKY_TYPE_
#define SKY_EARTH_PRESET    1
#define SKY_STROGGOS_PRESET 2
#define SKY_MARS_PRESET     3

// HOW DUSTY THE MARTIAN SKY IS: which of the seven Mars table sets the Mars
// preset loads (tools/skygen bakes one per dust level - the sky's whole look
// is in them, nothing about the dust can change at run time):
//
//   0  clear    dust optical depth 0.3
//   1  typical  0.6 - what the rovers see most days (the default)
//   2  dusty    1.5
//   3  storm    4
//   4  dark     a black dust storm: its dust soaks light up instead of passing
//               it on, so the sky is far darker and what light is left comes
//               from the sun's side (skygen -soot; Matt, 2026-12-21: "a lot
//               darker but you can still [see] what direction the sun is
//               coming from"). Not a real Martian day.
//   5  sunset   thin dust that soaks up light, red more than blue: a dim brown
//               sky with the sun's disc in a blue glow, bluer as it sinks
//               (Matt's picture of a Martian sunset, 2026-12-21)
//   6  shaded   a dust storm about as bright as 3 toward the sun, but falling
//               off to a fifth of it on the far side (Matt: the storm "kind of
//               looked right when facing the sun", "a little bit more light
//               fall off when looking in the opposite direction")
//
// Archived: a preference. The tables are loaded on the next frame - see
// sky_tables_for in vkpt_evaluate_sun_light.
static cvar_t *sky_mars_dust;

// [rerelease] THIS MAP'S WEATHER, set from its own maps/<name>.cfg alongside
// its hour (sky_map_sun_elevation / _azimuth):
//
//     mapcvar sky_map_mars_dust 3        (or clear / typical / dusty / storm / dark / sunset / shaded)
//
// Empty (the default) is no opinion: the player's sky_mars_dust stands. Like
// the hour it is a STARTING POINT, put into sky_mars_dust once when the map
// loads - the "mars dust" row still moves it, and a change there is the
// player's own (Cmd_ClearMapCvarOverride) - and like the hour it only bites in
// "rerelease" sky mode. It goes in through Cmd_SetMapCvar, so the player's own
// level comes back on the next map and is what their config keeps. See
// apply_map_sun. NOT archived - it describes a map.
static cvar_t *sky_map_mars_dust;

// sky_map_mars_dust as a sky_mars_dust level, -1 for none or not understood
static int map_mars_dust_level(void)
{
	static const char *const names[7] = { "clear", "typical", "dusty", "storm", "dark", "sunset", "shaded" };
	const char *s = sky_map_mars_dust ? sky_map_mars_dust->string : "";

	if (!s[0])
		return -1;
	for (int i = 0; i < 7; i++)
		if (!Q_stricmp(s, names[i]) || (s[0] == '0' + i && !s[1]))
			return i;

	Com_WPrintf("sky_map_mars_dust \"%s\" not understood; "
		"expected 0-6 or clear, typical, dusty, storm, dark, sunset, shaded\n", s);
	return -1;
}

// Whether a Mars dust level's tables are installed (baseq2/env, loose): a
// load that fails has already let the old tables go, which leaves the sky
// pass sampling nothing. Asked once per level and remembered.
static bool mars_tables_installed(int tables)
{
	static signed char known[7];    // 0 not asked, 1 there, -1 missing
	static const char *const stem[7] = { "mars_clear", "mars_typical", "mars_dusty", "mars_storm", "mars_dark", "mars_sunset", "mars_shade" };
	const int i = tables - SKY_MARS_CLEAR;

	if (!known[i]) {
		bool all = true;
		for (int t = 0; t < 3; t++) {
			static const char *const table[3] = { "transmittance", "inscatter", "irradiance" };
			char path[MAX_QPATH];
			Q_snprintf(path, sizeof(path), "env/%s_%s.dds", table[t], stem[i]);
			all &= FS_FileExists(path) != 0;
		}
		known[i] = all ? 1 : -1;
		if (!all)
			Com_WPrintf("Mars sky: the %s tables (env/*_%s.dds) are not installed\n", stem[i] + 5, stem[i]);
	}
	return known[i] > 0;
}

// The SkyPreset whose tables a preset draws with: the preset's own, except
// Mars, whose dust level picks one of seven. A level whose tables are missing
// draws with the typical one, and with Stroggos' sky if those are missing too
// (its own atmosphere then, at Mars' sun - wrong, but a sky).
static int sky_tables_for(const PhysicalSkyDesc_t *desc)
{
	if (desc->preset != SKY_MARS_TYPICAL || !sky_mars_dust)
		return desc->preset;

	const int tables = SKY_MARS_CLEAR + max(0, min(6, sky_mars_dust->integer));
	if (mars_tables_installed(tables))
		return tables;
	if (mars_tables_installed(SKY_MARS_TYPICAL))
		return SKY_MARS_TYPICAL;
	return SKY_STROGGOS;
}

// WHY A CVAR AND NOT THE "sky" COMMAND. Pointing a map cfg's "sky" command at a
// basename that does not exist cannot hold: the target_sky a map's drop pod
// fires on landing re-issues CS_SKY*, CL_SetSky runs again, and the real skybox
// comes straight back. A cvar the renderer consults every frame does hold.
//
// mgu1m1 is the case this was built for. Its worldspawn names no sky at all, so
// CS_SKY falls back to the stock unit1_ cube map and the map looks as though it
// had authored one - and unit1_ is a blue Earth sky over a map whose own
// _sunlight_color and heightfog are orange.
//
// A map that asks gets its own skybox declined and the named preset regardless
// of what physical_sky says. Nothing else changes - the sun still follows
// whatever preset the player selected, see apply_map_sun.
//
// [rerelease] Which procedural sky THIS MAP wants, set from its own
// maps/<name>.cfg:
//
//     mapcvar use_procedural_sky stroggos
//     mapcvar use_procedural_sky earth
//     mapcvar use_procedural_sky space
//
// Empty (the default) means the map has no opinion and the ordinary rules apply.
//
// This replaces a global sky_procedural_maps list of map names. A list was the
// wrong shape for the job: it lived in one central cvar that every map had to be
// added to, it could only ever say "procedural" rather than WHICH sky, and being
// CVAR_ARCHIVE it accumulated in the player's config. Per-map data belongs in the
// per-map cfg, and `mapcvar` already restores it when the map is left - see
// Cmd_RestoreMapCvars in R_BeginRegistration_RTX.
//
// NOT archived, deliberately: it describes a map, not a preference, and an
// archived copy would leak one map's sky into the next session.
static cvar_t *use_procedural_sky;

// What use_procedural_sky asks for.
#define MAP_SKY_NONE      (-1)

// [Doom 3] A DOOM 3 MAP ON MARS GETS THE MARS SKY. Doom 3's own skies are
// painted cube maps, and the ones over Mars look flat; d3_mars_sky 1 puts the
// physical Mars sky (tools/skygen: CO2, Martian dust, the small sun and its
// blue glow) in their place, as though the map's cfg had said
// "use_procedural_sky mars". 0 is Doom 3's painted sky, for an A/B.
//
// Which skies are Mars is the sky MATERIAL's to say (R_SetSky_RTX hands it to
// vkpt_physical_sky_set_d3_sky): Mars City's commoutside (mars_city1/2,
// mc_underground, comm1, commoutside, recycling1, erebus6) and the desert
// one (alphalabs2, delta1, delta5, enpro, monorail, recycling2, site3).
// Hell's skies (hellsky*: hell1, hellhole, deltax, erebus1, hell) keep their
// own, and so does Phobos: Resurrection of Evil's phobos1-3 borrow
// commoutside, but Phobos has no air to light up.
//
// Like use_procedural_sky it holds in "rerelease" sky mode, where the map
// owns its sky; any other sky type is the player's pick and wins. Archived: a
// preference.
static cvar_t *d3_mars_sky;
static bool map_d3_mars_sky;    // the loaded map's sky is a Doom 3 Mars one

void physical_sky_cvar_changed(cvar_t *self);

void vkpt_physical_sky_set_d3_sky(const char *material)
{
	static const char *const mars[] = {
		"textures/skies/commoutside", "textures/skies/desert", "textures/skies/mars",
	};
	/* The name comes with its game directory in front (client precache.c
	   CL_D3Sky: "doom3/textures/skies/commoutside", or "d3xp/..."), so that
	   comes off first. 12-17: it did not, nothing matched, and in rerelease sky
	   mode every Doom 3 map kept its painted sky (Matt: "I switched to the
	   rerelease sky and got doom3 mars sky"). */
	if (material) {
		const char *slash = strchr(material, '/');
		if (slash && !Q_strncasecmp(slash + 1, "textures/", 9))
			material = slash + 1;
	}
	bool on = false;
	for (int i = 0; material && i < (int)q_countof(mars); i++)
		if (!Q_strncasecmp(material, mars[i], strlen(mars[i])))
			on = true;
	if (!Q_strncasecmp(cl.mapname, "d3xp/phobos", 11))
		on = false;
	if (on != map_d3_mars_sky) {
		map_d3_mars_sky = on;
		physical_sky_cvar_changed(NULL);
	}
}

// Returns a physical_sky preset index, or MAP_SKY_NONE when the map has no
// opinion. `out_space` additionally reports the space sky, which is a separate
// axis from the preset - it is composited over the Stroggos atmosphere.
static int map_procedural_sky(bool *out_space)
{
	if (out_space)
		*out_space = false;

	if (!use_procedural_sky || !use_procedural_sky->string[0]) {
		// no cfg opinion: a Doom 3 Mars map's own (d3_mars_sky)
		if (map_d3_mars_sky && d3_mars_sky && d3_mars_sky->integer)
			return SKY_MARS_PRESET;
		return MAP_SKY_NONE;
	}

	const char *s = use_procedural_sky->string;

	if (!Q_stricmp(s, "0") || !Q_stricmp(s, "none") || !Q_stricmp(s, "off"))
		return MAP_SKY_NONE;

	if (!Q_stricmp(s, "earth"))
		return SKY_EARTH_PRESET;

	if (!Q_stricmp(s, "stroggos"))
		return SKY_STROGGOS_PRESET;

	if (!Q_stricmp(s, "mars"))
		return SKY_MARS_PRESET;

	if (!Q_stricmp(s, "space")) {
		if (out_space)
			*out_space = true;
		return SKY_STROGGOS_PRESET;
	}

	// Warn once per distinct value rather than every frame - this is read from
	// the render path.
	static char complained[64];
	if (strcmp(complained, s)) {
		Q_strlcpy(complained, s, sizeof(complained));
		Com_WPrintf("use_procedural_sky \"%s\" not understood; "
			"expected earth, stroggos, mars, space or none\n", s);
	}

	return MAP_SKY_NONE;
}

// Whether the loaded map has asked for the space sky. Kept separate from the
// physical_sky_space cvar rather than writing into it: sky_type_changed already
// sets one cvar from another and that behind-the-back write once produced a
// fake bug report, so a map's request is READ where it matters instead.
bool vkpt_physical_sky_space_enabled(void)
{
	bool space = false;
	map_procedural_sky(&space);

	return space || (physical_sky_space && physical_sky_space->integer > 0);
}

// The sun a listed map STARTS with. Copied into sun_elevation / sun_azimuth
// ONCE, on map load, and only while the sun preset is Custom - see apply_map_sun.
//
// Once only, because the player has to be able to move the sun afterwards and
// have it stay moved; a per-frame override would fight the menu. Custom only,
// because any other preset means the player asked for a time of day, and a map
// is not entitled to overrule that.
//
// These are per-map, set from maps/<name>.cfg - which is exec'd at BSP load,
// well before the first frame apply_map_sun can run on - and reset back to the
// defaults below by maps/default.cfg. So a second override is two steps: add the
// map's cfg carries "mapcvar use_procedural_sky <sky>" alongside these two
// lines. A map that names a sky but no sun just gets the defaults.
//
// The defaults are mgu1m1's, set by eye with the sky held still. They are NOT
// the map's own _sun_mangle "30 -70 0" - that is what its lightmap compiler was
// aimed with, and it is not where this sun looks right.
static cvar_t *sky_map_sun_elevation;
static cvar_t *sky_map_sun_azimuth;

// [rerelease] "THIS MAP RUNS A LIVE TIME OF DAY", set from its own
// maps/<name>.cfg:
//
//     mapcvar sky_map_sun_animate 1
//
// The value is the animation rate, exactly as sun_animate's is: 1 is one full
// day/night cycle every 86 minutes, 2 is twice that, and so on.
//
// WHY THIS EXISTS RATHER THAN "mapcvar sun_animate 1". sun_animate is the
// player's own speed and wins outright when they have set one; this is the
// speed a map asks for when they have not. (sun_animate used to be read on the
// Custom preset only; since 11-17 a time of day animates too, from its own hour
// - see sun_preset_day_start. A map that wants a speed even over the player's
// own sets "mapcvar sun_animate", as q3dm17 does.)
//
// Like sky_map_sun_elevation / _azimuth it only bites in "rerelease" sky mode:
// an explicit sky_type pick is the player asking for one particular sky, and a
// map is not entitled to overrule that. See map_sun_animate_active.
//
// NOT archived - it describes a map, not a preference.
static cvar_t *sky_map_sun_animate;

// [rerelease] HOW FAST THE DAY PASSES ON THIS MAP, against the speed in force
// (the player's sun_animate, or the map's above):
//
//     mapcvar sky_map_sun_animate_scale 0.25
//
// 1 is no change, and it never starts a sun that is standing still. For a map
// that begins near sunset: at 1x the sun drops 4 degrees a minute, and a map
// meant to get darker as it is played would be black before its second room.
// Overdrive sky mode only, as the rest.
static cvar_t *sky_map_sun_animate_scale;

// HOW FAR THE SUN MAY MOVE, IN DEGREES, before the sky is re-rendered. 0
// re-renders it every frame. See the long note in vkpt_evaluate_sun_light.
//
// In degrees rather than seconds because what has to stay below the threshold is
// the SIZE OF THE JUMP, and a fixed time interval does not bound that - the same
// 4 seconds is a quarter of a degree at sun_animate 1 and six degrees at 25. The
// sun's own disc is 1 degree across, so the default is a twentieth of that:
// invisible at any rate, and it costs proportionally more only when the player
// has asked the cycle to run faster.
//
// The environment menu offers three points on this, as "sky updates":
//
//   throttled  0.28  The old cadence. At sun_animate 1 the sun moves 0.069
//                    deg/s, so this is a re-render every ~4 s - what the
//                    original fixed throttle worked out to. Free, and you can
//                    see it step, because the sun's colour and the sky-lit
//                    ambient step with the picture.
//   smooth     0.05  The default. ~1.4 re-renders a second at sun_animate 1.
//                    A twentieth of the sun's disc, which at 1024 px per cube
//                    face is sub-pixel, so nothing steps visibly. NOT free -
//                    it is several times the throttled rate - but small.
//   real time  0     Every frame. A different order of thing entirely: Matt
//                    measures about 20 fps on a 5070 Ti, and remembers about
//                    the same on a 2080. Worth noting that those two barely
//                    differing is NOT what a pure cloud-march cost would look
//                    like across six years of hardware - either the two were
//                    measured from different baselines (an fps delta is not a
//                    time, and 200->180 is 0.6 ms while 60->40 is 8 ms), or
//                    some of the cost is the fixed work around the dispatch:
//                    the terrain shadowmap render pass, the buffer fill, the
//                    barriers, and the single-workgroup resolve that drains
//                    the GPU. The discriminator is the UPDATE_ENVIRONMENT line
//                    in the profiler with physical_sky_draw_clouds toggled - if
//                    the march is the cost, clouds off collapses it.
//
// Being in degrees is what keeps those three honest as sun_animate is raised:
// each one re-renders more often at a faster cycle rather than letting the jump
// grow, which is what a fixed interval would do - 0.28 deg at 1x is 6 deg at 25x.
static cvar_t *sun_animate_step;
/* THE STEP IS WIDER WHILE THE SUN IS HIGH (sun_animate_step_day, 11-27). The step
   exists so the sun's colour and the sky's light do not visibly jump, and how far
   they move per degree depends on the hour: about 3% of brightness per 0.05
   degrees in twilight, about 0.3% at midday (the SEAMS AT SUNRISE note below). But
   a re-render costs the same at any hour - the cloud march over 6.3M texels - and
   at the default step it ran 1.4 times a second all day: a steady 0.46 ms of every
   frame on the Quake II sun maps (UPDATE_ENVIRONMENT, attract demos 11-26). So
   from 10 degrees of elevation up the step grows, to this many times
   sun_animate_step at 25 degrees and above: 3 = a midday update still moves the
   light by under 1%, a third of what a twilight one does, and costs a third as
   often. Below 10 degrees, and at night, nothing changes. 1 = the same step all
   day, as before. The sun's DIRECTION - the shadows - never waited for this. */
static cvar_t *sun_animate_step_day;

/* A TIME OF DAY ON A LEVEL CHANGE: START OVER, OR CARRY ON (Matt, 2026-11-24:
   "one option to run continuously where the sun will progress through level
   changes and another setting for the sun to start at the set time of day on
   level load every time"). Only for a time of day (night .. dusk, sun_preset
   3-8) animating under sun_animate, on the Earth and Stroggos skies:

     0  the default, as 11-17 built it: every level starts the day again at
        the time of day picked
     1  the day runs on through level changes, from where the last level left
        it; it starts at the time of day picked on the first level, and again
        whenever the time of day is changed or the animation is turned on

   Custom carries its sun on from one map to the next already (apply_map_sun),
   and rerelease sky mode leaves the hour to the map, so neither reads this.
   See sun_day. */
static cvar_t *sun_animate_carry;

/* WHERE A TIME OF DAY'S CYCLE HAS GOT TO. Kept as the animation's own
   parameter - `e` 0..360 and the azimuth before the setting half's 180 degree
   turn - rather than as the folded elevation / azimuth pair the sun is drawn
   from, because the pair does not say which way the sun is going: an evening
   sun at 15 degrees and a morning one at 15 are the same pair, and a cycle
   picked up from the pair would send a setting sun back up. */
static struct {
	bool	running;		// a time of day animated on the last frame...
	int		preset;			// ... this one
	float	base_e;			// where the clock running now started from
	float	base_azimuth;
	float	e;				// and where it had got to on the last frame
	float	azimuth;
	float	time;			// that frame's time
} sun_day;

// The sun angle the CURRENTLY RENDERED sky was built around, which the one above
// is measured against. Not the same as last_sun_* - that is where the sun IS,
// this is where the picture thinks it is.
static float rendered_sun_elevation = 0.f;
static float rendered_sun_azimuth = 0.f;
static bool  have_rendered_sun_angles = false;

/* THE SUN'S DRIFT RE-RENDERS THE SKY A SLICE A FRAME (Matt 11-15: demo2's
   "frame setup" spikes, every second or half a second through the whole demo).
   waste2 runs a live time of day (maps/waste2.cfg, sky_map_sun_animate 1), so the
   angle rule above re-rendered the whole cube every 0.72 s - one frame of 4.4 ms
   UPDATE_ENVIRONMENT at 4K on D3D12, the frame setup row 1.1 -> 5.6 ms.

   A drift step is tiny (sun_animate_step, a twentieth of the sun's disc), so the
   cube need not change all at once: it is re-rendered in sky_update_slices parts,
   one a frame, each a run of 1024-texel rows (sky_first_row in the UBO,
   physical_sky.comp) - in a dither order since 11-24, see below. The terrain shadow map and the sun colour's sums are
   cleared with the first part; the sums are resolved into the sun and sky colours
   the lighting reads only after the last, so the lighting keeps the last whole
   sky's colours until the new one is complete.

   SEAMS AT SUNRISE (Matt 11-24: "flickering and the corners on the skybox" as the
   sun starts to come up). Twilight is where the sky changes fastest - about 3%
   in brightness per update, a step of the sun of 0.05 degrees - and the slices
   had been rows, faces one after another. So the faces took the new sky at
   different frames: an edge between a new face and an old one showed (his
   screenshot: a vertical cube edge, 1.5 sRGB levels across), and the faces
   popped in turn, back to back, since at sun_animate 2 a new step is due before
   the last update is through. In daytime the same step is ~0.3% and nothing
   showed. Two fixes:
     - each part is drawn with the sun the first part drew with (sky_slice_sun),
       not the sun of its own frame, so a finished update is one sky, not 24
       slightly different ones;
     - the parts are not rows but a 4x4 ordered dither over the whole cube
       (sky_envmap_texel in shader/sky.h), so an update under way is an even mix
       of old and new texels - a fade, not an edge.
   The whole sky at once keeps the row order and its cost.

   Everything else - a map's first sky, a menu change, a preset, new pipelines,
   a jump of a degree or more - still renders the whole sky in one frame, at
   once, and cancels a sliced update under way: those are changes you can see.
   sky_update_slices 1 is the old behaviour, every update whole. */
#define SKY_ROWS            SKY_ENVMAP_ROWS // the six faces' rows (shader/sky.h)
#define SKY_ROW_GROUP       16              // physical_sky.comp's group height
#define SKY_SLICE_MAX_JUMP  1.f             // degrees: a sun that moved further is re-rendered whole
static cvar_t *sky_update_slices;
static bool  skyDriftStep = false;          // the angle rule's request, which may be sliced
static int   sky_slice_next = -1;           // the next part of a sliced update under way, -1 = none
static int   sky_slice_count = 0;           // ... of this many
static float sky_slice_viewproj[16];        // the terrain shadow map's, as its first part drew it
static vkpt_sky_work_t sky_work;            // this frame's, planned in vkpt_physical_sky_update_ubo

// The UBO's sun as physical_sky(_space).comp reads it, the two values that move
// with the sun: held for every part of a sliced update at what the first part
// drew with (see SEAMS AT SUNRISE above). The path tracer's sun_direction, the
// one shadows follow, is not held.
typedef struct {
	vec3_t direction_envmap;
	vec3_t ground_radiance;     // physical_sky_ground_radiance (N.L of the sun)
} sky_sun_t;
static sky_sun_t sky_work_sun;              // this frame's, when it begins an update
static sky_sun_t sky_slice_sun;             // the update under way's, as its first part drew it

// Angular distance between two (elevation, azimuth) pairs, in degrees. The
// spherical law of cosines, so it stays correct through the azimuth flip the
// elevation wrap performs - there the pair changes by 180 degrees while the sun
// itself has not moved at all.
static float sun_angle_between(float e1, float a1, float e2, float a2)
{
	const float d2r = (float)(M_PI / 180.0);

	float c = sinf(e1 * d2r) * sinf(e2 * d2r)
		+ cosf(e1 * d2r) * cosf(e2 * d2r) * cosf((a1 - a2) * d2r);

	return acosf(max(-1.f, min(1.f, c))) / d2r;
}

// THE SUN CARRIES BETWEEN MAPS. Where it was pointing on the last frame of the
// map just left, and whether a frame has ever produced one. Every branch of the
// sun switch fills these in, preset or animated, so what is carried is simply
// where the sun WAS - which is what "pick the cycle up from here" has to mean
// when the previous map set its own hour.
//
// Only SUN_PRESET_CURRENT_TIME / _FAST_TIME do not, because those build a
// direction vector from a date and a latitude and never form an angle pair;
// have_last_sun_angles stays false through a session spent entirely in one of
// those and apply_map_sun falls back to the cvars.
static float last_sun_elevation = 0.f;
static float last_sun_azimuth = 0.f;
static bool  have_last_sun_angles = false;

// Raised by apply_map_sun on a map change: the animation clock has to be rebased
// because cl.time went back to zero with the map load, and the cycle now starts
// from whatever sun_elevation / sun_azimuth were just set to.
static bool sun_cycle_restart = false;

// THE SUN GOES WHERE IT IS PUT (Matt, 2026-12-17, Doom 3 mars_city1, sun
// animation 1x: "I can't make it night by changing the sky elevation", then
// "I changed to custom and change the time of day went back to custom now it's
// black"). Under sun_animate the Custom sun is sun_elevation / sun_azimuth PLUS
// everything the clock has added since it last started - and moving either cvar
// did not restart that clock, so the slider only moved the START: 20 minutes
// into a map at 1x (4.2 deg a minute) -20 on the slider was the sun 63 deg up.
// Picking another time of day and back restarted the clock, which is why the
// same slider then went straight to night. Raised by sun_angle_cvar_changed (a
// menu slider, the console, the gamepad's sun stick, a map's stated hour);
// vkpt_evaluate_sun_light restarts the Custom cycle from the new angle.
static bool sun_angle_moved = false;

// Whether the sky currently in use is the one the map gets to speak for. In
// "rerelease" mode the map owns the sun outright; any other sky_type is the
// player having asked for one particular sky, and a map does not overrule that.
static bool sky_mode_is_rerelease(void)
{
	return sky_type && sky_type->integer == SKY_TYPE_RERELEASE;
}

// Only meaningful in "rerelease" sky mode. An explicit sky_type pick already
// declines every map's skybox and already says which atmosphere to render, so
// overriding it here would make the menu lie.
static bool sky_map_forces_procedural(void)
{
	return sky_mode_is_rerelease() && map_procedural_sky(NULL) != MAP_SKY_NONE;
}

// Whether the loaded map STATES AN HOUR of its own - that is, whether its own
// maps/<name>.cfg ran "mapcvar sky_map_sun_elevation" or "_azimuth".
//
// Asked of the mapcvar latch rather than of the cvar's VALUE, because both are
// archived: a map that says nothing would otherwise be indistinguishable from
// one that happened to name the angle left behind in the player's config. Seven
// maps state an hour - base1, base2, base3, bunk1, ware1, mgu1m1, mgu2m1 - and
// every other map carries the sun on from wherever the last one left it.
static bool map_states_sun_hour(void)
{
	return Cmd_GetMapCvarSaved("sky_map_sun_elevation") != NULL
		|| Cmd_GetMapCvarSaved("sky_map_sun_azimuth") != NULL;
}

// Whether the loaded map has asked to run its own time of day. Same "rerelease
// sky mode only" rule as sky_map_forces_procedural, and for the same reason.
static bool map_sun_animate_active(void)
{
	return sky_map_sun_animate && sky_map_sun_animate->value > 0.f
		&& sky_mode_is_rerelease();
}

// The animation rate actually in force. sun_animate is the player's own knob
// and wins outright when they have touched it; sky_map_sun_animate is what a
// map asks for when they have not. Every read of sun_animate's VALUE goes
// through this - sun_animate itself is still what the menu and the console
// write.
static float effective_sun_animate(void)
{
	const float scale = sky_map_sun_animate_scale && sky_mode_is_rerelease()
		? max(0.f, sky_map_sun_animate_scale->value) : 1.f;

	if (sun_animate && sun_animate->value > 0.f)
		return sun_animate->value * scale;

	if (map_sun_animate_active())
		return sky_map_sun_animate->value * scale;

	return 0.f;
}

/* OVERDRIVE'S QUAKE II SKY IS STROGGOS (Matt, 2026-12-19: "the overdrive
   environment setting should be showing the stroggos physical sky for the demo
   maps. There was rule we had where Quake2 levels got the stroggos physical
   sky"). In overdrive a Quake II map that does not get its own skybox - an
   original game's map, or ANY demo (a demo's serverdata names no game
   directory, so even the remaster's are MAP_SKYBOX_OTHER, declined at
   sky_use_map_skybox 1) - and whose cfg names no sky fell to physical_sky,
   which overdrive leaves as it was: Matt's held 3, Mars, from Doom 3, so
   rdemo1/2 (rbase1, rsewer2) and xdemo1-3 (xhangar2, refinery, xcompnd1) were
   under the Martian sky. demo1/2 and newdemo1/2 (base2, waste2, base1) were
   Stroggos only by their cfgs' use_procedural_sky. The old rule (sky_type
   "rerelease" rewritten to Stroggos outside the remaster, removed 12-18) was
   the original game's alone, and it was the CVAR it rewrote, which the two
   games now share. This is the map's: a Quake II map in overdrive is under
   Stroggos' sky unless it shows its own; physical_sky is untouched, and a
   Doom 3, Quake or Quake III map keeps every rule it had. Set from the BSP at
   map load (vkpt_begin_registration). */
static bool map_quake2;

void vkpt_physical_sky_set_map_quake2(bool quake2)
{
	if (map_quake2 != quake2)
	{
		map_quake2 = quake2;
		physical_sky_cvar_changed(NULL);
	}
}

// The preset that actually gets rendered, which is not always the one
// physical_sky names. Every read of physical_sky->integer goes through this.
static int effective_physical_sky(void)
{
	if (sky_map_forces_procedural())
		return map_procedural_sky(NULL);

	// OVERDRIVE'S QUAKE II SKY IS STROGGOS
	if (sky_mode_is_rerelease() && map_quake2)
		return SKY_STROGGOS_PRESET;

	return physical_sky->integer;
}

cvar_t *sky_scattering;
cvar_t *sky_transmittance;
cvar_t *sky_phase_g;
cvar_t *sky_amb_phase_g;

cvar_t *sky_use_map_skybox;

// Scope of the skybox declared by the currently loaded map, as classified by
// R_SetSky_RTX: 0 = the map has no usable skybox, 1 = rerelease map, 2 = any
// other game directory. Compared against sky_use_map_skybox on every query so
// that toggling the cvar takes effect without reloading the map.
static int map_skybox_scope = 0;

static uint32_t physical_sky_planet_albedo_map = 0;
static uint32_t physical_sky_planet_normal_map = 0;

static time_t latched_local_time;

static int current_preset = 0;
static int current_tables = SKY_NONE;  // the SkyPreset loaded for it (sky_tables_for)

// The mean of physical_sky.comp's sun disc (its brightness over transmittance /
// sun_solid_angle) across a cap round the sun's middle reaching cos_cap. Over a
// cap the cosine is spread evenly, so this is a mean over cos theta.
static float sun_disc_mean(float cos_half, float cos_cap)
{
	enum { N = 64 };
	double sum = 0.0;
	for (int i = 0; i < N; i++) {
		const double c = 1.0 - (1.0 - cos_cap) * (i + 0.5) / N;
		const double x = (c - cos_half) * 1000.0 + 0.875;
		sum += pow(x < 0.0 ? 0.0 : x > 1.0 ? 1.0 : x, 10.0);
	}
	return (float)(sum / N);
}


void vkpt_physical_sky_latch_local_time()
{
	time(&latched_local_time);
}

typedef enum
{
	SUN_PRESET_NONE       = 0,
	SUN_PRESET_CURRENT_TIME = 1,
	SUN_PRESET_FAST_TIME  = 2,
	SUN_PRESET_NIGHT      = 3,
	SUN_PRESET_DAWN       = 4,
	SUN_PRESET_MORNING    = 5,
	SUN_PRESET_NOON       = 6,
	SUN_PRESET_EVENING    = 7,
	SUN_PRESET_DUSK       = 8,
	SUN_PRESET_COUNT
} sun_preset_t;

static int active_sun_preset(void)
{
	/* [rerelease] THE MAP OWNS THE SUN IN RERELEASE SKY MODE, so there is no
	   preset here to honour.
	
	   The time-of-day, elevation and azimuth controls are not even shown in that
	   mode (see baseq2/q2rtx.menu) - a rerelease map states its own hour, or
	   carries the previous map's, and the player's way of overruling that is to
	   pick a different sky type, not to fight it a map at a time.
	
	   Reporting Custom is what makes any of that reachable: Custom is the only
	   branch of the switch in vkpt_evaluate_sun_light that reads sun_elevation /
	   sun_azimuth at all, and therefore the only one a map's stated hour, the
	   carried position, or sun_animate can get at. Every other preset hardcodes
	   an angle pair and ignores the cvars completely - which is exactly why
	   base1's "mapcvar sky_map_sun_elevation 15" did nothing while sun_preset
	   sat on Dawn.
	
	   Outside rerelease mode nothing changes: the player keeps the whole set of
	   Q2RTX sun controls and sun_animate works on Custom only, as it always has. */
	if (sky_mode_is_rerelease())
		return SUN_PRESET_NONE;

	bool multiplayer = cl.maxclients > 1;

	if (multiplayer)
	{
		int preset = sun_preset->integer;
		if (preset == SUN_PRESET_CURRENT_TIME)
			return SUN_PRESET_FAST_TIME;
		return preset;
	}

	return sun_preset->integer;
}

/* A TIME OF DAY IS WHERE THE DAY STARTS (Matt, 2026-11-17: "the animation should
   progress the time of day", "it goes all the way around"). Under sun_animate, a
   time of day used to pin the sun at its hour and ignore the animation - it only
   ever ran on Custom. Now the hour is where the cycle starts, on every map load,
   and the sun runs on from there through the whole day and night.

   Given as the animation's own parameter (vkpt_evaluate_sun_light): `e` climbs
   0..360 a degree per hour of game time - 0..90 rising, 90..180 setting on the
   far side (azimuth turned 180), 180..270 sinking below, 270..360 coming back
   up. So an hour is named by which way the sun is GOING: evening's 15 degrees is
   the setting side, 165, or the sun would climb back to noon. Each pair is the
   preset's own fixed angles at its first frame. Current time and 12x current time
   follow the clock and have no hour to start from. */
static bool sun_preset_day_start(int preset, float *e, float *azimuth)
{
	switch (preset)
	{
	case SUN_PRESET_NIGHT:   *e = 270.f; *azimuth = 180.f; return true;    // -90, azimuth 0
	case SUN_PRESET_DAWN:    *e = 357.f; *azimuth = 0.f;   return true;    // -3 rising, 0
	case SUN_PRESET_MORNING: *e = 25.f;  *azimuth = 345.f; return true;    // 25 rising, -15
	case SUN_PRESET_NOON:    *e = 90.f;  *azimuth = 285.f; return true;    // 90, -75
	case SUN_PRESET_EVENING: *e = 165.f; *azimuth = 10.f;  return true;    // 15 setting, 190
	case SUN_PRESET_DUSK:    *e = 186.f; *azimuth = 25.f;  return true;    // -6 sinking, 205
	default:                 return false;
	}
}

/* Where a time of day's cycle runs from: *e / *azimuth come in as the time of
   day's own hour (sun_preset_day_start) and go out as the point the clock in
   vkpt_evaluate_sun_light counts from start_time. The flags say what moved
   start_time this frame - a level load, a new speed, a new time of day.

   The hour is where it starts on the first frame, on a new time of day, when
   the animation has just been turned on, and on every level load under
   sun_animate_carry 0. Everything else picks the cycle up from where it was:
   a level load under sun_animate_carry 1, and a new speed (which used to send
   the sun back to the hour).

   A "level load" whose time did NOT go back is not a new level: it is the same
   one registered again - vid_restart, a renderer switch - and the day carries on
   through that in either mode. A real level change puts cl.time back near zero.
   (One that does not - joining a server whose clock is further on than the last
   one's - carries on too. Multiplayer only, and harmless.)

   Returns true when the clock starts again from here, which the caller makes
   so by moving start_time to this frame. Every case that does is one that
   moved start_time already; returning it keeps the two from coming apart. */
static bool sun_day_clock_start(int preset, float time, bool new_level, bool new_rate,
	bool new_preset, float *e, float *azimuth)
{
	const bool same_day = sun_day.running && sun_day.preset == preset && !new_preset;
	bool carry_on;

	if (!same_day)
		carry_on = false;
	else if (new_level)
		carry_on = sun_animate_carry->integer != 0 || time >= sun_day.time;
	else if (new_rate)
		carry_on = true;
	else
	{
		// the clock is running as it was
		*e = sun_day.base_e;
		*azimuth = sun_day.base_azimuth;
		return false;
	}

	if (carry_on)
	{
		*e = sun_day.e;
		*azimuth = sun_day.azimuth;
	}

	sun_day.running = true;
	sun_day.preset = preset;
	sun_day.base_e = *e;
	sun_day.base_azimuth = *azimuth;
	return true;
}

static void change_image_layouts(VkImage image, const VkImageSubresourceRange* subresource_range);
void physical_sky_cvar_changed(cvar_t *self);

static void
destroyEnvTexture(void)
{
    if (imv_envmap != VK_NULL_HANDLE) {
        vkDestroyImageView(qvk.device, imv_envmap, NULL);
        imv_envmap = NULL;
    }
    if (img_envmap != VK_NULL_HANDLE) {
        vkDestroyImage(qvk.device, img_envmap, NULL);
        img_envmap = NULL;
    }
	if (mem_envmap != VK_NULL_HANDLE) {
		vkFreeMemory(qvk.device, mem_envmap, NULL);
		mem_envmap = VK_NULL_HANDLE;
	}
}

static VkResult
initializeEnvTexture(int width, int height)
{
    vkpt_device_wait_idle();
    destroyEnvTexture();

    const int num_images = 6;

    // cube image

    VkImageCreateInfo img_info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .extent = {
            .width = width,
            .height = height,
            .depth = 1,
        },
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R16G16B16A16_SFLOAT,
        .mipLevels = 1,
        .arrayLayers = num_images,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_STORAGE_BIT
                               | VK_IMAGE_USAGE_TRANSFER_DST_BIT
                               | VK_IMAGE_USAGE_TRANSFER_SRC_BIT   // cpu_bench reads it back
                               | VK_IMAGE_USAGE_SAMPLED_BIT,
        .flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = qvk.queue_idx_graphics,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };

    _VK(vkCreateImage(qvk.device, &img_info, NULL, &img_envmap));
    ATTACH_LABEL_VARIABLE(img_envmap, IMAGE);

    VkMemoryRequirements mem_req;
    vkGetImageMemoryRequirements(qvk.device, img_envmap, &mem_req);
    //assert(mem_req.size >= (img_size * num_images));

	_VK(allocate_gpu_memory(mem_req, &mem_envmap));

    _VK(vkBindImageMemory(qvk.device, img_envmap, mem_envmap, 0));

    const VkImageSubresourceRange subresource_range = {
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = num_images,
    };

    change_image_layouts(img_envmap, &subresource_range);

    // image view

    VkImageViewCreateInfo img_view_info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .viewType = VK_IMAGE_VIEW_TYPE_CUBE,
        .format = VK_FORMAT_R16G16B16A16_SFLOAT,
        .image = img_envmap,
        .subresourceRange = subresource_range,
        .components = {
            VK_COMPONENT_SWIZZLE_R,
            VK_COMPONENT_SWIZZLE_G,
            VK_COMPONENT_SWIZZLE_B,
            VK_COMPONENT_SWIZZLE_A,
        },
    };
    _VK(vkCreateImageView(qvk.device, &img_view_info, NULL, &imv_envmap));
    ATTACH_LABEL_VARIABLE(imv_envmap, IMAGE_VIEW);

    // cube descriptor layout
    {
        VkDescriptorImageInfo desc_img_info = {
            .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
            .imageView = imv_envmap,
            .sampler = qvk.tex_sampler,
        };

        VkWriteDescriptorSet s = {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = qvk.desc_set_textures_even,
            .dstBinding = BINDING_OFFSET_PHYSICAL_SKY,
            .dstArrayElement = 0,
            .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .descriptorCount = 1,
            .pImageInfo = &desc_img_info,
        };

        vkUpdateDescriptorSets(qvk.device, 1, &s, 0, NULL);

        s.dstSet = qvk.desc_set_textures_odd;
        vkUpdateDescriptorSets(qvk.device, 1, &s, 0, NULL);
    }

    // image descriptor
    {
        VkDescriptorImageInfo desc_img_info = {
            .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
            .imageView = imv_envmap,
        };

        VkWriteDescriptorSet s = {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = qvk.desc_set_textures_even,
            .dstBinding = BINDING_OFFSET_PHYSICAL_SKY_IMG,
            .dstArrayElement = 0,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
            .descriptorCount = 1,
            .pImageInfo = &desc_img_info,
        };

        vkUpdateDescriptorSets(qvk.device, 1, &s, 0, NULL);

        s.dstSet = qvk.desc_set_textures_odd;
        vkUpdateDescriptorSets(qvk.device, 1, &s, 0, NULL);
    }
    return VK_SUCCESS;
}

VkResult
vkpt_physical_sky_initialize()
{
	current_preset = 0;
	current_tables = SKY_NONE;

	SkyInitializeDataGPU();

	InitializeShadowmapResources();

	{
		VkDescriptorSetLayout desc_set_layouts[] = {
			qvk.desc_set_layout_ubo,
			qvk.desc_set_layout_textures,
			qvk.desc_set_layout_vertex_buffer,
			*SkyGetDescriptorLayout()
		};

		VkPushConstantRange push_constant_range = {
			.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
			.offset = 0,
			.size = sizeof(float) * 16,
		};

		CREATE_PIPELINE_LAYOUT(qvk.device, &pipeline_layout_physical_sky,
			.setLayoutCount = LENGTH(desc_set_layouts),
			.pSetLayouts = desc_set_layouts,
			.pushConstantRangeCount = 1,
			.pPushConstantRanges = &push_constant_range,
		);

		ATTACH_LABEL_VARIABLE(pipeline_layout_physical_sky, PIPELINE_LAYOUT);
	}

	{
		VkDescriptorSetLayout desc_set_layouts[] = {
			qvk.desc_set_layout_ubo,
			qvk.desc_set_layout_vertex_buffer
		};

		CREATE_PIPELINE_LAYOUT(qvk.device, &pipeline_layout_resolve,
			.setLayoutCount = LENGTH(desc_set_layouts),
			.pSetLayouts = desc_set_layouts,
			);
		ATTACH_LABEL_VARIABLE(pipeline_layout_resolve, PIPELINE_LAYOUT);
	}

	// (the sun's gamepad is the client's now - unix/video.c - so the D3D12
	// renderer, which never runs this, has it too; see process_gamepad_input)

    return initializeEnvTexture(width, height);
}

VkResult
vkpt_physical_sky_destroy()
{
	current_preset = 0;
	current_tables = SKY_NONE;

	ReleaseShadowmapResources();
	SkyReleaseDataGPU();
	
	vkDestroyPipelineLayout(qvk.device, pipeline_layout_physical_sky, NULL);
	pipeline_layout_physical_sky = VK_NULL_HANDLE;
	vkDestroyPipelineLayout(qvk.device, pipeline_layout_resolve, NULL);
	pipeline_layout_resolve = VK_NULL_HANDLE;
	destroyEnvTexture();

	return VK_SUCCESS;
}

VkResult 
vkpt_physical_sky_beginRegistration() 
{
    physical_sky_planet_albedo_map = 0;
    physical_sky_planet_normal_map = 0;
    return VK_SUCCESS;
}

VkResult 
vkpt_physical_sky_endRegistration()
{
    if (vkpt_physical_sky_space_enabled())
    {
        image_t const * albedo_map = IMG_Find("env/planet_albedo.tga", IT_SKIN, IF_SRGB);
        if (albedo_map != R_NOTEXTURE) {
            physical_sky_planet_albedo_map = albedo_map - r_images;
        }

        image_t const * normal_map = IMG_Find("env/planet_normal.tga", IT_SKIN, IF_SRGB);
        if (normal_map != R_NOTEXTURE) {
            physical_sky_planet_normal_map = normal_map - r_images;
        }
    }
    return VK_SUCCESS;
}

VkResult
vkpt_physical_sky_create_pipelines()
{
	{
		VkComputePipelineCreateInfo pipeline_info = {
			.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
			.stage = SHADER_STAGE(QVK_MOD_PHYSICAL_SKY_COMP, VK_SHADER_STAGE_COMPUTE_BIT),
			.layout = pipeline_layout_physical_sky
		};

		_VK(vkCreateComputePipelines(qvk.device, 0, 1, &pipeline_info, 0, &pipeline_physical_sky));
	}

    {
        VkComputePipelineCreateInfo pipeline_info = {
            .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage = SHADER_STAGE(QVK_MOD_PHYSICAL_SKY_SPACE_COMP, VK_SHADER_STAGE_COMPUTE_BIT),
            .layout = pipeline_layout_physical_sky
        };

        _VK(vkCreateComputePipelines(qvk.device, 0, 1, &pipeline_info, 0, &pipeline_physical_sky_space));
    }

	{
		VkComputePipelineCreateInfo pipeline_info = {
			.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
			.stage = SHADER_STAGE(QVK_MOD_SKY_BUFFER_RESOLVE_COMP, VK_SHADER_STAGE_COMPUTE_BIT),
			.layout = pipeline_layout_resolve
		};

		_VK(vkCreateComputePipelines(qvk.device, 0, 1, &pipeline_info, 0, &pipeline_resolve));
	}

	skyNeedsUpdate = VK_TRUE;
	
	return VK_SUCCESS;
}

VkResult
vkpt_physical_sky_destroy_pipelines()
{
	vkDestroyPipeline(qvk.device, pipeline_physical_sky, NULL);
	pipeline_physical_sky = VK_NULL_HANDLE;

    vkDestroyPipeline(qvk.device, pipeline_physical_sky_space, NULL);
    pipeline_physical_sky_space = VK_NULL_HANDLE;

	vkDestroyPipeline(qvk.device, pipeline_resolve, NULL);
	pipeline_resolve = VK_NULL_HANDLE;

	return VK_SUCCESS;
}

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
				.srcAccessMask    = VK_ACCESS_SHADER_WRITE_BIT, \
				.dstAccessMask    = VK_ACCESS_SHADER_READ_BIT, \
				.oldLayout        = VK_IMAGE_LAYOUT_GENERAL, \
				.newLayout        = VK_IMAGE_LAYOUT_GENERAL, \
		); \
	} while(0)


static void
reset_sun_color_buffer(VkCommandBuffer cmd_buf)
{
	BUFFER_BARRIER(cmd_buf,
		.buffer = qvk.buf_sun_color.buffer,
		.offset = 0,
		.size = VK_WHOLE_SIZE,
		.srcAccessMask = VK_ACCESS_UNIFORM_READ_BIT,
		.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT
	);

	// the sums only: the resolved colours after them stay readable while a
	// sliced update is under way (sky_update_slices)
	vkCmdFillBuffer(cmd_buf, qvk.buf_sun_color.buffer,
		0, SKY_SUN_COLOR_SUMS_SIZE, 0);

	BUFFER_BARRIER(cmd_buf,
		.buffer = qvk.buf_sun_color.buffer,
		.offset = 0,
		.size = VK_WHOLE_SIZE,
		.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT
	);
}

bool vkpt_physical_sky_needs_update()
{
	return skyNeedsUpdate;
}

extern float terrain_shadowmap_viewproj[16];

static_assert(offsetof(SunColorBuffer, sun_color) == SKY_SUN_COLOR_SUMS_SIZE,
	"SKY_SUN_COLOR_SUMS_SIZE is SunColorBuffer's sums, ahead of the resolved colours");

// the rows of slice `slice` of `slices`, in whole 16-row groups
static void sky_slice_rows(int slice, int slices, int *first_row, int *row_count)
{
	const int groups = SKY_ROWS / SKY_ROW_GROUP;
	const int g0 = slice * groups / slices, g1 = (slice + 1) * groups / slices;
	*first_row = g0 * SKY_ROW_GROUP;
	*row_count = (g1 - g0) * SKY_ROW_GROUP;
}

/* This frame's sky work (sky_update_slices above): a whole update when one was
   asked for, else the next slice of a drift update under way, else the first
   slice of a new one. Made again each frame until the renderer says it is done,
   so a frame that is not drawn changes nothing. */
static void plan_sky_work(bool render_world)
{
	vkpt_sky_work_t *w = &sky_work;
	memset(w, 0, sizeof(*w));
	if (!render_world)
		return;

	int slices = 1, slice = 0;
	if (skyNeedsUpdate)
		;	// whole, now
	else if (sky_slice_next >= 0)
	{
		slices = sky_slice_count;
		slice = sky_slice_next;
	}
	else if (skyDriftStep)
		slices = max(1, min(96, sky_update_slices->integer));
	else
		return;

	w->render = true;
	w->slice = slice;
	w->slices = slices;
	w->begin = slice == 0;
	w->resolve = slice == slices - 1;
	sky_slice_rows(slice, slices, &w->first_row, &w->row_count);
	memcpy(w->viewproj, w->begin ? terrain_shadowmap_viewproj : sky_slice_viewproj, sizeof(w->viewproj));
}

const vkpt_sky_work_t *vkpt_physical_sky_work(void)
{
	return &sky_work;
}

void vkpt_physical_sky_work_done(void)
{
	const vkpt_sky_work_t *w = &sky_work;
	if (!w->render)
		return;
	if (w->begin)
	{
		// a whole update answers every request; a drift update's first slice
		// answers the drift step, and any step after it starts the next update
		skyNeedsUpdate = VK_FALSE;
		skyDriftStep = false;
		sky_slice_count = w->slices;
		memcpy(sky_slice_viewproj, w->viewproj, sizeof(sky_slice_viewproj));
		sky_slice_sun = sky_work_sun;
	}
	sky_slice_next = w->resolve ? -1 : w->slice + 1;
	memset(&sky_work, 0, sizeof(sky_work));
}

/* The D3D12 renderer's side of the flag: true when its sky pipelines are
   (re)made, as vkpt_physical_sky_create_pipelines; false once it has rendered
   the sky, as vkpt_physical_sky_record_cmd_buffer. */
void vkpt_physical_sky_set_needs_update(bool needs_update)
{
	skyNeedsUpdate = needs_update ? VK_TRUE : VK_FALSE;
}

/* The D3D12 renderer's vkpt_physical_sky_initialize: its scatter tables are
   new, so the next update_ubo loads the preset (load_sky_preset) again. */
void vkpt_physical_sky_reset(void)
{
	current_preset = 0;
	current_tables = SKY_NONE;
	skyNeedsUpdate = VK_TRUE;
}

uint16_t *
vkpt_physical_sky_read_envmap(int *out_width, int *out_height)
{
	// the D3D12 renderer's own cube
	if (vkpt_prep_backend && vkpt_prep_backend->read_sky_envmap)
		return vkpt_prep_backend->read_sky_envmap(out_width, out_height);

	if (!img_envmap)
		return NULL;

	const VkDeviceSize size = (VkDeviceSize)width * height * 6 * 4 * sizeof(uint16_t);
	BufferResource_t buf;
	if (buffer_create(&buf, size, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != VK_SUCCESS)
		return NULL;

	// whatever queue last wrote the sky, it has finished
	vkpt_device_wait_idle();

	VkCommandBuffer cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_graphics);

	const VkImageSubresourceRange subresource_range = {
		.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
		.baseMipLevel = 0,
		.levelCount = 1,
		.baseArrayLayer = 0,
		.layerCount = 6,
	};

	IMAGE_BARRIER(cmd_buf,
		.image = img_envmap,
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_GENERAL,
		.newLayout = VK_IMAGE_LAYOUT_GENERAL,
	);

	VkBufferImageCopy region = {
		.bufferOffset = 0,
		.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 6 },
		.imageExtent = { width, height, 1 },
	};
	vkCmdCopyImageToBuffer(cmd_buf, img_envmap, VK_IMAGE_LAYOUT_GENERAL, buf.buffer, 1, &region);

	IMAGE_BARRIER(cmd_buf,
		.image = img_envmap,
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
		.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_GENERAL,
		.newLayout = VK_IMAGE_LAYOUT_GENERAL,
	);

	BUFFER_BARRIER(cmd_buf,
		.buffer = buf.buffer,
		.offset = 0,
		.size = VK_WHOLE_SIZE,
		.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_HOST_READ_BIT
	);

	vkpt_submit_command_buffer_simple(cmd_buf, qvk.queue_graphics, false);
	vkpt_wait_idle(qvk.queue_graphics, &qvk.cmd_buffers_graphics);

	uint16_t *texels = NULL;
	void *mapped = buffer_map(&buf);
	if (mapped) {
		texels = Z_Malloc(size);
		memcpy(texels, mapped, size);
		buffer_unmap(&buf);
	}
	buffer_destroy(&buf);

	*out_width = width;
	*out_height = height;
	return texels;
}


VkResult
vkpt_physical_sky_record_cmd_buffer(VkCommandBuffer cmd_buf)
{
	// this frame's share of the sky (plan_sky_work): the whole of it, a slice of
	// a sun drift's update, or nothing
	const vkpt_sky_work_t *work = vkpt_physical_sky_work();
	if (!work->render)
		return VK_SUCCESS;

	if (work->begin)
	{
		RecordCommandBufferShadowmap(cmd_buf);
		reset_sun_color_buffer(cmd_buf);
	}
	else
	{
		// a later slice adds to the sums the first one began, after the frames
		// between have read the colours
		BUFFER_BARRIER(cmd_buf,
			.buffer = qvk.buf_sun_color.buffer,
			.offset = 0,
			.size = VK_WHOLE_SIZE,
			.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_UNIFORM_READ_BIT,
			.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT
		);
	}


    {
        VkDescriptorSet desc_sets[] = {
            qvk.desc_set_ubo,
            qvk_get_current_desc_set_textures(),
            qvk.desc_set_vertex_buffer,
            SkyGetDescriptorSet()
        };

        if (vkpt_physical_sky_space_enabled()) {
            vkCmdBindPipeline(cmd_buf, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_physical_sky_space);
        } else {
            vkCmdBindPipeline(cmd_buf, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_physical_sky);
        }

		// the shadow map's view as the update's first part drew it
		vkCmdPushConstants(cmd_buf, pipeline_layout_physical_sky, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(float) * 16, work->viewproj);

		vkCmdBindDescriptorSets(cmd_buf, VK_PIPELINE_BIND_POINT_COMPUTE,
			pipeline_layout_physical_sky, 0, LENGTH(desc_sets), desc_sets, 0, 0);
		// the rows from global_ubo.sky_first_row: the faces' in order, or a
		// slice's in the dither order (sky_envmap_texel)
		const int group_size = 16;
		vkCmdDispatch(cmd_buf, width / group_size, work->row_count / group_size, 1);
	}

	BARRIER_COMPUTE(cmd_buf, img_envmap);

	if (!work->resolve)
	{
		// the next slice's sums, a frame on
		BUFFER_BARRIER(cmd_buf,
			.buffer = qvk.buf_sun_color.buffer,
			.offset = 0,
			.size = VK_WHOLE_SIZE,
			.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
			.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_UNIFORM_READ_BIT
		);
		vkpt_physical_sky_work_done();
		return VK_SUCCESS;
	}

	BUFFER_BARRIER(cmd_buf,
		.buffer = qvk.buf_sun_color.buffer,
		.offset = 0,
		.size = VK_WHOLE_SIZE,
		.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT
	);

	{
		VkDescriptorSet desc_sets[] = {
			qvk.desc_set_ubo,
			qvk.desc_set_vertex_buffer,
		};

		vkCmdBindPipeline(cmd_buf, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_resolve);
		vkCmdBindDescriptorSets(cmd_buf, VK_PIPELINE_BIND_POINT_COMPUTE,
			pipeline_layout_resolve, 0, LENGTH(desc_sets), desc_sets, 0, 0);
		
		vkCmdDispatch(cmd_buf, 1, 1, 1);
	}

	BUFFER_BARRIER(cmd_buf,
		.buffer = qvk.buf_sun_color.buffer,
		.offset = 0,
		.size = VK_WHOLE_SIZE,
		.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_UNIFORM_READ_BIT
	);

	vkpt_physical_sky_work_done();

    return VK_SUCCESS;
}

static void change_image_layouts(VkImage image, const VkImageSubresourceRange* subresource_range)
{
	VkCommandBuffer cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_graphics);

	IMAGE_BARRIER(cmd_buf,
		.image = img_envmap,
		.subresourceRange = *subresource_range,
		.srcAccessMask = 0,
		.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
		.newLayout = VK_IMAGE_LAYOUT_GENERAL,
	);

	vkpt_submit_command_buffer_simple(cmd_buf, qvk.queue_graphics, true);
	vkpt_wait_idle(qvk.queue_graphics, &qvk.cmd_buffers_graphics);
}

static void
process_gamepad_input(void)
{
	static uint32_t prev_milliseconds = 0;
	uint32_t curr_milliseconds = Sys_Milliseconds();
	if (!prev_milliseconds)
	{
		prev_milliseconds = curr_milliseconds;
		return;
	}

	uint32_t frame_time = curr_milliseconds - prev_milliseconds;
	prev_milliseconds = curr_milliseconds;

	if (frame_time > 1000)
		return;

	// The pad is the client's (unix/video.c): the one last used, plugged in
	// whenever, under either renderer. While the sun steers with a stick, that
	// stick is the sun's alone - claimed every frame, the game neither walks
	// nor turns with it (client/input.c, GAMEPAD).
	if (VID_GamepadConnected() && sun_gamepad->integer && !((active_sun_preset() > SUN_PRESET_NONE) && (active_sun_preset() < SUN_PRESET_COUNT)) && !(effective_sun_animate() > 0.f))
	{
		IN_GamepadClaimStick(sun_gamepad->integer == 1 ? 0 : 1);

		float dx = VID_GamepadAxis(sun_gamepad->integer == 1 ? PAD_AXIS_LEFTX : PAD_AXIS_RIGHTX);
		float dy = VID_GamepadAxis(sun_gamepad->integer == 1 ? PAD_AXIS_LEFTY : PAD_AXIS_RIGHTY);

		const float deadzone = 8000.f;
		const float limit = 32768.f - deadzone;
		dx = powf(max(fabsf(dx) - deadzone, 0.f) / limit, 2.f) * (dx < 0 ? -1.f : 1.f);
		dy = powf(max(fabsf(dy) - deadzone, 0.f) / limit, 2.f) * (dy < 0 ? -1.f : 1.f);

		dx *= (float)frame_time * 0.05f;
		dy *= (float)frame_time * 0.05f;

		if (dx != 0.f)
		{
			float azimuth = sun_azimuth->value;
			azimuth -= dx;
			while (azimuth > 360.f) azimuth -= 360.f;
			while (azimuth < 0.f) azimuth += 360.f;
			sun_azimuth->value = azimuth;
			sun_azimuth->changed(sun_azimuth);
		}

		if (dy != 0.f)
		{
			float elevation = sun_elevation->value;
			elevation -= dy;
			if (elevation > 90.f) elevation = 90.f;
			if (elevation < -90.f) elevation = -90.f;
			sun_elevation->value = elevation;
			sun_elevation->changed(sun_elevation);
		}
	}
}

void vkpt_next_sun_preset()
{
	int preset;

	if (sun_preset->integer < SUN_PRESET_NIGHT || sun_preset->integer > SUN_PRESET_DUSK)
		preset = SUN_PRESET_MORNING;
	else
	{
		preset = sun_preset->integer + 1;
		if (preset > SUN_PRESET_DUSK)
			preset = SUN_PRESET_NIGHT;
	}

	Cvar_SetByVar(sun_preset, va("%d", preset), FROM_CONSOLE);
}

void vkpt_physical_sky_set_map_skybox(int scope)
{
	if (map_skybox_scope != scope)
	{
		map_skybox_scope = scope;
		physical_sky_cvar_changed(NULL);
	}
}

// True when the environment cube map set by R_SetSky should be shown as-is,
// instead of the procedural sky. Either the active physical_sky preset asks for
// it, or the map ships its own skybox and sky_use_map_skybox allows using it.
// The space sky is excluded because physical_sky_space.comp already composites
// the environment map with the procedurally rendered planet.
bool vkpt_physical_sky_uses_skybox(void)
{
	// A map that named a sky declines its own skybox, and
	// effective_physical_sky has already replaced the preset with Stroggos, so
	// neither test below can put the cube map back.
	if (map_skybox_scope > 0 && sky_use_map_skybox->integer >= map_skybox_scope
		&& !vkpt_physical_sky_space_enabled() && !sky_map_forces_procedural())
		return true;

	return (GetSkyPreset(effective_physical_sky())->flags & PHYSICAL_SKY_FLAG_USE_SKYBOX) != 0;
}

/*
=================
sky_type_changed

Expands the menu's one choice into the two cvars the renderer actually reads.

boss2 needs no special case here, which is the whole reason this works: it
ships maps/boss2.cfg setting physical_sky_space, and vkpt_physical_sky_uses_skybox
already declines a map's own skybox whenever the space sky is what gets
composited - physical_sky_space.comp draws the environment map into the space
sky itself, so the two would fight. So "rerelease" gets the map skybox
everywhere it exists, and boss2 keeps the Q2RTX space sky.
=================
*/
static void sky_type_changed(cvar_t *self)
{
	/* "OVERDRIVE" IN EVERY GAME (Matt, 2026-12-18: "we still need the rerelease
	   setting for the environment. Maybe we can just call it Overdrive"). It was
	   "rerelease" and the rerelease game's alone: anywhere else this rewrote it to
	   Stroggos. Since the original game plays on the rerelease's config
	   (files.c fs_config_home), that rewrite would have saved Stroggos over the
	   rerelease's pick, and it was never needed: an original Quake II map's
	   skybox is MAP_SKYBOX_OTHER, which sky_use_map_skybox 1 declines, so the
	   map gets the procedural sky - Stroggos unless another sky type was picked
	   this session - while a Doom 3, Quake or Quake III map keeps its own, as
	   in the rerelease. */
	switch (self->integer) {
	case SKY_TYPE_RERELEASE:
		// every map that ships a skybox uses it; physical_sky is left alone
		// and still backs the maps that do not. The space sky does not depend
		// on it - see the Stroggos override in vkpt_evaluate_sun_light.
		Cvar_SetInteger(sky_use_map_skybox, 1, FROM_CODE);
		break;

	case SKY_TYPE_ENVMAP:
	case SKY_TYPE_EARTH:
	case SKY_TYPE_STROGGOS:
	case SKY_TYPE_MARS:
		// an explicit pick wins everywhere, so a map's own skybox must not
		// override it
		Cvar_SetInteger(sky_use_map_skybox, 0, FROM_CODE);
		Cvar_SetInteger(physical_sky, self->integer - SKY_TYPE_ENVMAP, FROM_CODE);
		break;

	default:
		Com_WPrintf("sky_type %d is out of range, expected 0..4\n", self->integer);
		return;
	}

	// The two writes above are FROM_CODE, and a FROM_CODE set never runs the
	// target's changed callback (see change_string_value), so neither one asks
	// for the sky to be re-rendered. physical_sky CHANGING used to cover for
	// that - a new preset re-renders on the next frame - but when it already
	// held the value being picked nothing changed at all. Rerelease mode on
	// q2dm1 leaves it on earth; pick earth and the sky stayed whatever the
	// previous map last rendered (base1's Stroggos red) until another sky was
	// picked and then earth again.
	physical_sky_cvar_changed(self);
}

/*
=================
apply_map_sun

Seeds sun_elevation / sun_azimuth when a map is loaded: from the map's stated
hour (sky_map_sun_*) in rerelease sky mode, otherwise from wherever the sun was
on the previous map. It sets a STARTING POINT, not an override - move the sun
afterwards and it stays where you put it.

TWO THINGS THIS USED TO GET WRONG, both of which left base1 on the previous
map's sun instead of its own 15 / 285:

  - It decided once, on the first frame a new map NAME was visible, and asked
    the mapcvar latch then. But "Execing maps/base1.cfg" only queues the file;
    it runs when the command buffer next runs, and anything holding the buffer
    (a "wait" in a menu or new-game command chain) lets the first frame through
    before it. The latch was still empty, the carry won, and it never asked
    again. Now the stated hour is applied the first frame its latch EXISTS, at
    any point during the map, once.

  - Keyed on the map name, so reloading the same map - a restart, a save on
    base1 - was not a new map and the hour was never reapplied. Now it is
    driven by vkpt_physical_sky_begin_map, called from R_BeginRegistration_RTX
    on every load.
=================
*/
static bool map_sun_pending = false;    // a map was loaded, not yet handled
static bool map_hour_applied = false;   // this map's stated hour is in place
static bool map_dust_applied = false;   // this map's stated dust level is in place

void vkpt_physical_sky_begin_map(void)
{
	map_sun_pending = true;
	// (the hour's latch is apply_map_sun's: THE SAME LEVEL AGAIN)
	map_dust_applied = false;
}

/* THE SAME LEVEL AGAIN (Matt, 2026-12-22, delta1 at 1x: "I have played through
   almost the whole level and the sun hasn't moved"). The renderer registers a
   map again in the middle of it - a "mat create_instance", a "mat reload", a
   vid_restart - and each one put the sun back at the map's hour: 20 times in an
   hour of that session, with one SpawnServer. A registration of the same map
   whose time did not go back is the same level, and its sun goes on from where
   it is, as a time of day's does (sun_day_clock_start). A real load, the same
   map's too, starts cl.time over. */
static void apply_map_sun(float time)
{
	static char  level[MAX_QPATH];
	static float level_time = 0.f;
	static int   level_dust = -1;       // sky_mars_dust as it was on the last frame
	static int   dust_resume = -1;      // ... to go back to, the same level again
	const bool same_level = level[0] && !strcmp(level, cl.mapname) && time >= level_time;
	level_time = time;

	if (map_sun_pending && same_level)
	{
		map_sun_pending = false;
		dust_resume = level_dust;       // a pick made on this level stands
		skyNeedsUpdate = VK_TRUE;
	}
	else if (map_sun_pending)
	{
		map_sun_pending = false;
		map_hour_applied = false;
		dust_resume = -1;
		Q_strlcpy(level, cl.mapname, sizeof(level));

		// Whatever this map turns out to be, the animation clock restarts here:
		// cl.time went back to zero with the map load.
		sun_cycle_restart = true;

		// THE SUN CARRIES ON FROM WHERE IT WAS. A map that states no hour inherits
		// the previous map's sun and, if it is animating, runs on from there - so
		// the cycle survives the walk from one map to the next. A map that DOES
		// state an hour overwrites this below, as soon as its cfg has run.
		//
		// last_sun_* is only ever recorded off the Custom branch (see
		// vkpt_evaluate_sun_light), so this cannot write a fixed preset's hardcoded
		// angle over a Custom angle the player set themselves.
		if (have_last_sun_angles && active_sun_preset() == SUN_PRESET_NONE)
		{
			Cvar_SetValue(sun_elevation, last_sun_elevation, FROM_CODE);
			Cvar_SetValue(sun_azimuth, last_sun_azimuth, FROM_CODE);
		}
	}

	// A MAP THAT STATES AN HOUR PUTS THE SUN THERE, on every load, and any cycle
	// that was running starts again from that hour.
	//
	// Only in rerelease sky mode: outside it the player has the full set of sun
	// controls and the map does not get a say. That is the intended way to
	// overrule a map - change the sky type, rather than fight it map by map.
	if (!map_hour_applied && sky_mode_is_rerelease() && map_states_sun_hour())
	{
		map_hour_applied = true;
		sun_cycle_restart = true;
		Cvar_SetValue(sun_elevation, sky_map_sun_elevation->value, FROM_CODE);
		Cvar_SetValue(sun_azimuth, sky_map_sun_azimuth->value, FROM_CODE);
	}

	// AND ITS WEATHER: a map that states a dust level (sky_map_mars_dust) puts
	// sky_mars_dust there, by the same rules - once its cfg has run, once per
	// load, rerelease sky mode only. Through the mapcvar latch, so the player's
	// own level is back on the next map.
	if (!map_dust_applied && sky_mode_is_rerelease()
		&& Cmd_GetMapCvarSaved("sky_map_mars_dust") != NULL)
	{
		map_dust_applied = true;
		const int dust = dust_resume >= 0 ? dust_resume : map_mars_dust_level();
		if (dust >= 0 && dust != sky_mars_dust->integer)
			Cmd_SetMapCvar("sky_mars_dust", va("%d", dust));
	}
	level_dust = sky_mars_dust->integer;
}

// Publishes the answer above so the menu can grey out the controls that do not
// apply to the sky currently in use. It depends on map_skybox_scope, which is a
// property of the loaded map, so no combination of cvar values tells the UI
// this on its own. Written only on a change - this is called every frame.
static void publish_sky_state(void)
{
	int procedural = vkpt_physical_sky_uses_skybox() ? 0 : 1;

	if (sky_procedural_active->integer != procedural)
		Cvar_SetInteger(sky_procedural_active, procedural, FROM_CODE);

	int mars = procedural && !vkpt_physical_sky_space_enabled()
		&& GetSkyPreset(effective_physical_sky())->preset == SKY_MARS_TYPICAL;
	if (sky_mars_active->integer != mars)
		Cvar_SetInteger(sky_mars_active, mars, FROM_CODE);

	// The menu has no OR between conditions - they are ANDed - so "Custom or
	// rerelease" has to arrive as one value rather than as two tests.
	float unused_e, unused_azimuth;
	int animate_ok = (sky_mode_is_rerelease() || sun_preset->integer == 0
		|| sun_preset_day_start(sun_preset->integer, &unused_e, &unused_azimuth)) ? 1 : 0;

	if (sun_animate_available->integer != animate_ok)
		Cvar_SetInteger(sun_animate_available, animate_ok, FROM_CODE);
}

/* vkpt_prep_backend's sky hook for Vulkan: the scatter tables of a new preset,
   once the GPU is done with the old ones. */
void
vkpt_physical_sky_load_preset(int preset)
{
	vkpt_queue_wait_idle(qvk.queue_graphics);
	SkyLoadScatterParameters((SkyPreset)preset);
}

/*
=================
THE QUAKE 1 SUN

A Quake 1 rerelease map lit with ericw-tools states its sun in worldspawn:
"_sunlight" (its strength in light units; 0, the default, is no sun),
"_sun_mangle" ("yaw pitch roll", the way the light TRAVELS, pitch -90 straight
down, the default; "_sunlight_mangle" is the same key) and "_sunlight_color"
(0..255 or 0..1). 44 of dopa's, mg1's and mg3's maps do. id1's, hipnotic's
and ctf's say "_sunlight" "1.0 1.0 1.0", which ericw reads as 1: no sun.

Their skyboxes were painted to match. The brightest spot of mg3's start1 sky
is at azimuth 254, elevation 72 as Quake draws it, and start's mangle
"75 -80 0" puts the sun at 255 / 80; sunset1 144 / 28 against boss's 135 / 25;
map6 342 / 29 against 341 / 28; lush5_2 154 / 47 against map5's 154 / 43.
(R_SetSky_RTX turns a Quake 1 skybox to Quake's orientation for this.)

So, as a Quake III sky's q3map_sun does, it lights the map from here, under
the map's own sky - skybox or Quake's scrolling clouds - in rerelease sky
mode only: any other sky type is the player's pick, sun included. The world
and the envmap share a frame on a Quake 1 map (no sky turns).
=================
*/
static struct {
	bool	valid;
	float	intensity;		// _sunlight
	vec3_t	color;			// _sunlight_color, unit length (as q3map_sun's)
	float	degrees;		// where the sun is: azimuth from +x
	float	elevation;		// and above the horizon
} q1_sun;

static cvar_t *cvar_pt_q1_sun;
static cvar_t *cvar_pt_q1_sun_scale;

static void q1_sun_cvars(void)
{
	if (cvar_pt_q1_sun)
		return;

	// 1 = a Quake 1 map's own sun lights it (rerelease sky mode); 0 = no sun,
	// the sky's own light only. Live.
	cvar_pt_q1_sun = Cvar_Get("pt_q1_sun", "1", CVAR_ARCHIVE);
	/* The sun's light on surfaces per unit of _sunlight. Quake 1's run 60..1000,
	   most 160..400; 0.02 puts 300 about where pt_q3_sun_scale 0.05 puts
	   q3map_sun's usual 100 (6 against 5; the physical sky's noon sun is about
	   10). Not tuned by eye yet. Live; per map: "mapcvar pt_q1_sun_scale" in
	   id1/maps/q1/<map>.cfg. */
	cvar_pt_q1_sun_scale = Cvar_Get("pt_q1_sun_scale", "0.02", CVAR_ARCHIVE);
}

void vkpt_q1_sun_load(const char *data)
{
	char	key[64], value[MAX_QPATH];
	float	intensity = 0.f, yaw = 0.f, pitch = -90.f;   // ericw's default: straight down
	vec3_t	color = { 1.f, 1.f, 1.f };

	q1_sun_cvars();
	memset(&q1_sun, 0, sizeof(q1_sun));

	// worldspawn, the first entity
	if (!data || strcmp(COM_Parse(&data), "{"))
		return;

	while (data) {
		const char *tok = COM_Parse(&data);
		if (!data || !strcmp(tok, "}"))
			break;
		Q_strlcpy(key, tok, sizeof(key));
		// a key written with a trailing space ("_skyfog ") is the same key
		for (size_t n = strlen(key); n > 0 && key[n - 1] == ' '; n--)
			key[n - 1] = 0;
		Q_strlcpy(value, COM_Parse(&data), sizeof(value));

		if (!Q_stricmp(key, "_sunlight")) {
			intensity = (float)atof(value);
		} else if (!Q_stricmp(key, "_sun_mangle") || !Q_stricmp(key, "_sunlight_mangle")) {
			float y, p;
			if (sscanf(value, "%f %f", &y, &p) == 2) {
				yaw = y;
				pitch = p;
			}
		} else if (!Q_stricmp(key, "_sunlight_color")) {
			vec3_t c;
			if (sscanf(value, "%f %f %f", &c[0], &c[1], &c[2]) == 3)
				VectorCopy(c, color);
		}
	}

	if (intensity <= 1.f)
		return;

	for (int i = 0; i < 3; i++)
		color[i] = max(0.f, color[i]);
	if (VectorNormalize(color) <= 0.f)
		VectorSet(color, 1.f, 1.f, 1.f), VectorNormalize(color);

	q1_sun.valid = true;
	q1_sun.intensity = intensity;
	VectorCopy(color, q1_sun.color);
	// the sun is where the light comes FROM: opposite the way it travels
	q1_sun.degrees = fmodf(yaw + 180.f, 360.f);
	q1_sun.elevation = -pitch;

	Com_DPrintf("Quake 1 sun: %g at azimuth %.0f elevation %.0f, colour %.2f %.2f %.2f\n",
		intensity, q1_sun.degrees, q1_sun.elevation, color[0], color[1], color[2]);
}

// the Quake 1 map's sun now, as vkpt_q3_sky_sun hands back a Quake III one
static bool q1_map_sun(vec3_t color, float *degrees, float *elevation)
{
	q1_sun_cvars();

	if (!q1_sun.valid || !cvar_pt_q1_sun->integer || !sky_mode_is_rerelease())
		return false;

	VectorScale(q1_sun.color, q1_sun.intensity * max(0.f, cvar_pt_q1_sun_scale->value), color);
	*degrees = q1_sun.degrees;
	*elevation = q1_sun.elevation;
	return true;
}

// light->direction from light->direction_envmap
static void sun_direction_to_world(sun_light_t *light, const vec3_t sky_matrix[3])
{
	const float *d = light->direction_envmap;

	for (int i = 0; i < 3; i++)
		light->direction[i] = d[0] * sky_matrix[i][0] + d[1] * sky_matrix[i][1] + d[2] * sky_matrix[i][2];
}

void
vkpt_evaluate_sun_light(sun_light_t* light, const vec3_t sky_matrix[3], float time)
{
	// Before anything reads sun_elevation / sun_azimuth, so a map that seeds them
	// is already seeded on its first rendered frame.
	apply_map_sun(time);

	static uint16_t skyIndex = -1;
	if (effective_physical_sky() != skyIndex)
	{   // update cvars with presets if the user changed the sky
		UpdatePhysicalSkyCVars();
		skyIndex = effective_physical_sky();
	}

	PhysicalSkyDesc_t const * skyDesc = GetSkyPreset(skyIndex);

	if (vkpt_physical_sky_uses_skybox())
	{
		// physical sky is disabled - no direct sun light in this mode
		memset(light, 0, sizeof(*light));

		/* ...unless the map's own sky brings one. A Quake III sky shader can
		   name its sun (q3map_sun): q3map lit the map with it, and the map was
		   built to be seen in that light. Its angles are Quake III's world
		   angles - 0 degrees from +x, 90 from +y, elevation above the horizon -
		   which is this envmap's frame too; no Quake III sky turns. Its light
		   comes straight from here, as there is no sky pass to sum it from
		   (map_sun_active, SUN_COLOR_RESOLVED in vertex_buffer.h). */
		vec3_t q3_light;
		float q3_degrees, q3_elevation;
		// (a Quake 1 map's sun - _sun_mangle - the same way; see THE QUAKE 1 SUN)
		if (vkpt_q3_sky_sun(q3_light, &q3_degrees, &q3_elevation)
			|| q1_map_sun(q3_light, &q3_degrees, &q3_elevation))
		{
			const float az = DEG2RAD(q3_degrees), el = DEG2RAD(q3_elevation);

			light->direction_envmap[0] = cosf(az) * cosf(el);
			light->direction_envmap[1] = sinf(az) * cosf(el);
			light->direction_envmap[2] = sinf(el);
			light->angular_size_rad = max(1.f, min(10.f, sun_angle->value)) * M_PI / 180.f;
			light->use_physical_sky = false;
			VectorCopy(q3_light, light->color);
			light->visible = light->direction_envmap[2] > 0.f && VectorLength(q3_light) > 0.f;
			sun_direction_to_world(light, sky_matrix);
		}
		return;
	}

	const int tables = sky_tables_for(skyDesc);
	if (skyIndex != current_preset || tables != current_tables)
	{
		vkpt_prep_backend->load_sky_preset(tables);
		current_preset = skyIndex;
		current_tables = tables;
	}

	process_gamepad_input();

	double azimuth, elevation;

	static float start_time = 0.0f, sun_animate_changed = 0.0f;
	// the Custom sun's way so far at the speeds before this one, in the units of
	// `elapsed` below: a new speed goes on from where the sun is. The map's own
	// scale (sky_map_sun_animate_scale) is off and on again each time its cfg
	// runs, which is a new speed twice (THE SAME LEVEL AGAIN).
	static float elapsed_before = 0.0f;

	// The rate in force, which is sun_animate unless the map asked for one of its
	// own - see effective_sun_animate.
	const float sun_animate_rate = effective_sun_animate();

	/* THE CLOCK IS REBASED ON EACH MAP, NOT ACCUMULATED ACROSS THEM.
	
	   cl.time restarts at zero on every map load, and `elapsed` below is
	   measured from start_time, so something has to absorb that. What used to
	   absorb it was a running static_time offset with two latches on it
	   (bLevelChangeTwice, bStaticTimeKicked) that tried to keep `time` itself
	   monotonic forever - and it still lost the sun on a map change, because the
	   ANGLE is measured from sun_elevation / sun_azimuth, which the new map put
	   back to its own starting values.
	
	   Carrying the angle instead makes all of that unnecessary: apply_map_sun
	   writes the sun's last position into those two cvars as the new map loads,
	   so restarting the clock from zero continues the cycle rather than
	   interrupting it. The map change is then the only place that has to know
	   anything, and `time` can be read exactly as the client reports it.

	   A time of day keeps its own position instead, in sun_day, which these
	   three flags tell where to pick up from - see sun_day_clock_start. */
	bool clock_new_level = false, clock_new_rate = false, clock_new_preset = false;

	if (sun_cycle_restart || time < start_time)
	{
		sun_cycle_restart = false;
		start_time = time;
		elapsed_before = 0.f;
		clock_new_level = true;
	}

	if (sun_animate_rate != sun_animate_changed)
	{
		// (turned off or on: from the angle set, as ever)
		if (sun_animate_rate > 0.f && sun_animate_changed > 0.f)
			elapsed_before += (time - start_time) * 250.f * sun_animate_changed;
		else
			elapsed_before = 0.f;
		start_time = time;
		sun_animate_changed = sun_animate_rate;
		clock_new_rate = true;
	}

	const int preset = active_sun_preset();

	// a new time of day picked mid-map starts the cycle again at its hour,
	// rather than at that hour plus however long the old one had been running
	static int clock_preset = -1;
	if (preset != clock_preset)
	{
		start_time = time;
		elapsed_before = 0.f;
		clock_preset = preset;
		clock_new_preset = true;
	}

	// the Custom sun was moved by hand: it starts again from there
	// (sun_angle_moved). A time of day keeps its own clock (sun_day).
	if (sun_angle_moved)
	{
		sun_angle_moved = false;
		if (preset == SUN_PRESET_NONE)
		{
			start_time = time;
			elapsed_before = 0.f;
		}
	}

	if ((preset == SUN_PRESET_CURRENT_TIME) || (preset == SUN_PRESET_FAST_TIME))
	{
		bool fast_time = (preset == SUN_PRESET_FAST_TIME);

		struct tm* local_time;

		if (fast_time)
			local_time = gmtime(&latched_local_time);
		else
			local_time = localtime(&latched_local_time);

		float time_of_day = local_time->tm_hour + local_time->tm_min / 60.f;
		if (fast_time)
			time_of_day *= 12.f;
		else if (local_time->tm_isdst)
			time_of_day -= 1.f;

		CalculateDirectionToSun(local_time->tm_yday, time_of_day, sun_latitude->value, light->direction_envmap);
	}
	else
	{
		// a time of day under sun_animate: where the cycle below starts - its
		// hour, or where the day had got to (sun_animate_carry)
		float day_e = 0.f, day_azimuth = 0.f;
		const bool day_from_preset = sun_animate_rate > 0.f
			&& sun_preset_day_start(preset, &day_e, &day_azimuth);

		if (!day_from_preset)
			sun_day.running = false;
		else if (sun_day_clock_start(preset, time, clock_new_level, clock_new_rate,
			clock_new_preset, &day_e, &day_azimuth))
			start_time = time;

		switch (day_from_preset ? SUN_PRESET_NONE : preset)
		{
		case SUN_PRESET_NIGHT:
			elevation = -90.f;
			azimuth = 0.f;
			break;

		case SUN_PRESET_DAWN:
			elevation = -3.f;
			azimuth = 0.f;
			break;

		case SUN_PRESET_MORNING:
			elevation = 25.f;
			azimuth = -15.f;
			break;

		case SUN_PRESET_NOON:
			// straight overhead; azimuth means nothing at 90 degrees
			elevation = 90.f;
			azimuth = -75.f;
			break;

		case SUN_PRESET_EVENING:
			elevation = 15.f;
			azimuth = 190.f;
			break;

		case SUN_PRESET_DUSK:
			elevation = -6.f;
			azimuth = 205.f;
			break;

		default:
			if (sun_animate_rate > 0.0f)
			{
				/* THE SUN ANGLE IS RECOMPUTED EVERY FRAME. THE SKY IS NOT.
				
				   These are two different costs and they used to be welded
				   together. The angle is a handful of float ops and feeds the
				   UBO's sun_direction every frame regardless of this block, so
				   the sun's DIRECTION - shadows, god rays, fog scattering - is
				   continuous for nothing. Re-rendering the sky is a 1024x1024x6
				   dispatch of physical_sky.comp: 6.3M threads, and every one
				   above the horizon runs a 128-step cloud march at two 3D
				   texture fetches a step, with another 8-step march inside every
				   dense step. That is what could not be afforded per frame, and
				   it is pure TEX/ALU - nothing a denoiser change touches.
				
				   WHAT STILL WAITS FOR THE RE-RENDER is more than the picture,
				   which is worth being exact about:
				     - the sky image, including the drawn sun disc;
				     - the sun's RADIANCE, which the path tracer reads from
				       sun_color_ubo (path_tracer_rgen.h) - that buffer is filled
				       by this dispatch, so the light's colour steps with it, and
				       at sunrise and sunset that colour is moving fast;
				     - sky-lit ambient, since a ray that misses samples the
				       envmap.
				   Only the direction is free. So the threshold below has to be
				   small enough that the LIGHTING does not step, not merely small
				   enough to hide a shifted sun disc.
				
				   The original throttle worked out to a fixed 4 SECONDS at any
				   rate - elapsed advanced at 250 * rate per second against a gate
				   of 1000 * rate - and it held the ANGLE still as well, so the
				   whole map's shadows snapped 0.28 degrees at a time.
				
				   sun_animate_step 0 re-renders every frame. Whether that is
				   affordable is a measurement, not a guess: it is the
				   UPDATE_ENVIRONMENT line in the profiler, and
				   physical_sky_draw_clouds 0 is the cheap half of the same
				   question. */
				const float elapsed = (time - start_time) * 250.f * sun_animate_rate
					+ (day_from_preset ? 0.f : elapsed_before);
				const float base_azimuth = day_from_preset ? day_azimuth : sun_azimuth->value;
				const float base_e = day_from_preset ? day_e : sun_elevation->value;

				azimuth = fmod(base_azimuth + elapsed / (24.f * 60.f * 60.f), 360.0f);

				double e = fmod(base_e + elapsed / (60.f * 60.f), 360.0f);

				// where the day has got to, before the fold below turns it into
				// a direction - the next level carries on from this
				if (day_from_preset)
				{
					sun_day.e = (float)e;
					sun_day.azimuth = (float)azimuth;
					sun_day.time = time;
				}

				if (e > 270.f)
					elevation = -(360.f - e);
				else if (e > 180.0f)
				{
					elevation = -(e - 180.0f);
					azimuth = fmod(azimuth + 180.f, 360.f);
				}
				else if (e > 90.0f)
				{
					elevation = 180.0f - e;
					azimuth = fmod(azimuth + 180.f, 360.f);
				}
				else
					elevation = e;
				elevation = max(-90, min(90, elevation));

				// Only ever RAISES the flag - something else may have set it
				// this frame (a cvar change, a preset change) and lowering it
				// here would swallow that update until the sun next moved far
				// enough.
				//
				// A map change needs no special case: the new map's hour is a
				// long way from the rendered one, so the first frame on it
				// re-renders by the ordinary rule.
				const float moved = have_rendered_sun_angles
					? sun_angle_between((float)elevation, (float)azimuth,
						rendered_sun_elevation, rendered_sun_azimuth)
					: 360.f;
				float step = max(0.f, sun_animate_step->value);
				// wider while the sun is high (sun_animate_step_day)
				step *= 1.f + (max(1.f, sun_animate_step_day->value) - 1.f)
					* max(0.f, min(1.f, ((float)elevation - 10.f) / 15.f));
				if (moved >= step)
				{
					rendered_sun_elevation = (float)elevation;
					rendered_sun_azimuth = (float)azimuth;
					have_rendered_sun_angles = true;
					// a drift step may be spread over frames (sky_update_slices);
					// a jump - a map's first frame, a new hour - is rendered whole
					if (moved < SKY_SLICE_MAX_JUMP)
						skyDriftStep = true;
					else
						skyNeedsUpdate = VK_TRUE;
				}
			}
			else
			{
				azimuth = sun_azimuth->value;
				elevation = sun_elevation->value;
			}
			break;
		}

		// Where the sun ended up, for the next map to pick up from - but only off
		// the Custom branch, which is the one fed by sun_elevation / sun_azimuth.
		// A fixed preset's hardcoded angle is not the player's sun and must not be
		// carried into their cvars; in rerelease mode every frame comes through
		// here anyway, since active_sun_preset always reports Custom there.
		if (preset == SUN_PRESET_NONE)
		{
			last_sun_elevation = (float)elevation;
			last_sun_azimuth = (float)azimuth;
			have_last_sun_angles = true;
		}

		float elevation_rad = elevation * M_PI / 180.0f; //max(-20.f, min(90.f, elevation)) * M_PI / 180.f;
		float azimuth_rad = azimuth * M_PI / 180.f;
		light->direction_envmap[0] = cosf(azimuth_rad) * cosf(elevation_rad);
		light->direction_envmap[1] = sinf(azimuth_rad) * cosf(elevation_rad);
		light->direction_envmap[2] = sinf(elevation_rad);
	}

	light->angular_size_rad = max(1.f, min(10.f, sun_angle->value)) * M_PI / 180.f;

	light->use_physical_sky = true;

	// color before occlusion
	vec3_t sunColor = { sun_color[0]->value, sun_color[1]->value, sun_color[2]->value };

	// The space sky is always lit by Stroggos' star. physical_sky picks which
	// procedural ATMOSPHERE gets rendered, and the space sky renders none - it
	// composites the environment map with a planet instead - so the preset's
	// sun would otherwise leak in and light the map with, say, Earth's near
	// white sun. boss2 is the map this shows up on, and it is authored around
	// the yellow Stroggos one.
	if (physical_sky_space->integer)
	{
		const PhysicalSkyDesc_t *space = GetSkyPreset(SKY_STROGGOS_PRESET);

		VectorCopy(space->sunColor, sunColor);
		light->angular_size_rad = max(1.f, min(10.f, space->sunAngularDiameter)) * M_PI / 180.f;
	}

	VectorScale(sunColor, sun_brightness->value, light->color);

	// potentially visible - can be overridden if readback data says it's occluded
	if (physical_sky_space->integer)
		light->visible = true;
	else
		light->visible = (light->direction_envmap[2] >= -sinf(light->angular_size_rad * 0.5f));

	sun_direction_to_world(light, sky_matrix);
}

VkResult
vkpt_physical_sky_update_ubo(QVKUniformBuffer_t * ubo, const sun_light_t* light, bool render_world)
{
    PhysicalSkyDesc_t const * skyDesc = GetSkyPreset(effective_physical_sky());

	publish_sky_state();

	if(physical_sky_space->integer)
		ubo->pt_env_scale = 0.3f;
	else if(vkpt_physical_sky_uses_skybox())
	{
		// The map ships its own skybox, so the procedural sky - and the EV
		// stops of physical_sky_brightness with it - is not being rendered at
		// all. Drive this from the video menu's own control instead.
		//
		// The base is what an authored skybox has always been given here:
		// physical_sky_brightness defaults to 0, so this branch used to
		// evaluate to exp2f(-2). Keeping that as the 1.0 point means the
		// default look does not move.
		ubo->pt_env_scale = 0.25f * max(0.f, pt_sky_light_scale->value);
	}
	else
	{
		const float min_brightness = -10.f;
		const float max_brightness = 2.f;

		float brightness = max(min_brightness, min(max_brightness, physical_sky_brightness->value));
		ubo->pt_env_scale = exp2f(brightness - 2.f);
	}

    // sun

    ubo->sun_bounce_scale = sun_bounce->value;
	ubo->sun_tan_half_angle = tanf(light->angular_size_rad * 0.5f);
	ubo->sun_cos_half_angle = cosf(light->angular_size_rad * 0.5f);

	/* SUN SIZE BELOW A DEGREE. The sun's size is floored at 1 degree
	   everywhere (angular_size_rad), and for its light that floor has to stay:
	   the sky pass draws the disc as a soft glow some 5 degrees across whatever
	   its size, at radiance transmittance / sun_solid_angle, and both the
	   resolved sun colour (the glow's sum) and the path tracer (the sky texture
	   at a point on the disc, times sun_solid_angle) take the sun's light from
	   it - tuned on Earth's 1 degree. The glow's shape does not shrink with the
	   sun, so at 0.35 degrees its sum would be 5 times the light while the path
	   tracer's (radiance x solid angle) stayed where it is.
	   Mars' sun is 0.35 degrees across, though, and what that changes on the
	   ground is how sharp the shadows are. So on Mars the cone the shadow and
	   highlight rays are aimed into (sun_tan_half_angle, all its readers sample
	   a disk with it) is the real one, and its light stays Earth-calibrated:
	   the middle of the drawn disc is brighter than its edge, so a cone that
	   only sees the middle would take about a fifth more light than the whole
	   disc gives, and sun_cone_gain takes it back off (get_sunlight, ReSTIR). */
	ubo->sun_cone_gain = 0.f;
	if (light->use_physical_sky && skyDesc->preset == SKY_MARS_TYPICAL && !physical_sky_space->integer)
	{
		const float cone = max(0.1f, min(10.f, sun_angle->value)) * (float)M_PI / 360.f;
		if (cone < light->angular_size_rad * 0.5f)
		{
			ubo->sun_tan_half_angle = tanf(cone);
			ubo->sun_cone_gain = sun_disc_mean(ubo->sun_cos_half_angle, ubo->sun_cos_half_angle)
				/ sun_disc_mean(ubo->sun_cos_half_angle, cosf(cone)) - 1.f;
		}
	}
	ubo->sun_solid_angle = 2 * M_PI * (float)(1.0 - cos(light->angular_size_rad * 0.5)); // use double for precision
	//ubo->sun_solid_angle = max(ubo->sun_solid_angle, 1e-3f);

	VectorCopy(light->color, ubo->sun_color);
	VectorCopy(light->direction_envmap, ubo->sun_direction_envmap);
	VectorCopy(light->direction, ubo->sun_direction);

    if (light->direction[2] >= 0.99f)
    {
        VectorSet(ubo->sun_tangent, 1.f, 0.f, 0.f);
        VectorSet(ubo->sun_bitangent, 0.f, 1.f, 0.f);
    }
    else
    {
        vec3_t up;
        VectorSet(up, 0.f, 0.f, 1.f);
        CrossProduct(light->direction, up, ubo->sun_tangent);
        VectorNormalize(ubo->sun_tangent);
        CrossProduct(light->direction, ubo->sun_tangent, ubo->sun_bitangent);
        VectorNormalize(ubo->sun_bitangent);
    }
	// clouds

	ubo->sky_transmittance = sky_transmittance->value;
	ubo->sky_phase_g = sky_phase_g->value;
	ubo->sky_amb_phase_g = sky_amb_phase_g->value;
	ubo->sky_scattering = sky_scattering->value;

    // atmosphere

	if (!render_world)
		ubo->environment_type = ENVIRONMENT_NONE;
	else if (light->use_physical_sky)
		ubo->environment_type = ENVIRONMENT_DYNAMIC;
	else
		ubo->environment_type = ENVIRONMENT_STATIC;

    if (light->use_physical_sky)
    {
        uint32_t flags = skyDesc->flags;
        // adjust flags from cvars here

        if (physical_sky_draw_clouds->value > 0.0f)
            flags = flags | PHYSICAL_SKY_FLAG_DRAW_CLOUDS;
        else
            flags = flags & (~PHYSICAL_SKY_FLAG_DRAW_CLOUDS);

        ubo->physical_sky_flags = flags;

        // compute approximation of reflected radiance from ground
        vec3_t ground_radiance;
        VectorCopy(skyDesc->groundAlbedo, ground_radiance);
        VectorScale(ground_radiance, max(0.f, light->direction_envmap[2]), ground_radiance); // N.L
        VectorVectorScale(ground_radiance, light->color, ground_radiance);

		VectorCopy(ground_radiance, ubo->physical_sky_ground_radiance);
    }
	else
	{
		// no procedural sky to render: no update, whole or sliced, is owed
		skyNeedsUpdate = VK_FALSE;
		skyDriftStep = false;
		sky_slice_next = -1;
	}

    // planet

    ubo->planet_albedo_map = physical_sky_planet_albedo_map;
    ubo->planet_normal_map = physical_sky_planet_normal_map;

	ubo->sun_visible = light->visible;

	// the map's own sun (q3map_sun) under its skybox - see vkpt_evaluate_sun_light
	ubo->map_sun_active = (!light->use_physical_sky && VectorLength(light->color) > 0.f) ? 1 : 0;

	// the sun's shadow map, for the god rays: the physical sky's sun, or the map's
	if (render_world && (!vkpt_physical_sky_uses_skybox() || ubo->map_sun_active))
	{

		vec3_t forward;
		VectorScale(light->direction_envmap, -1.0f, forward);
		UpdateTerrainShadowMapView(forward);
		
	}

	// after the shadow map's view, which a first part takes with it
	plan_sky_work(render_world && light->use_physical_sky);

	// the sun a sliced update is drawn with: its first part's, all through
	if (sky_work.render && sky_work.begin)
	{
		VectorCopy(ubo->sun_direction_envmap, sky_work_sun.direction_envmap);
		VectorCopy(ubo->physical_sky_ground_radiance, sky_work_sun.ground_radiance);
	}
	else if (sky_work.render)
	{
		VectorCopy(sky_slice_sun.direction_envmap, ubo->sun_direction_envmap);
		VectorCopy(sky_slice_sun.ground_radiance, ubo->physical_sky_ground_radiance);
	}

	// the whole sky in the faces' row order; a slice in the dithered order, the
	// rows from SKY_ENVMAP_ROWS (sky_envmap_texel)
	ubo->sky_first_row = !sky_work.render ? 0
		: sky_work.slices > 1 ? SKY_ENVMAP_ROWS + sky_work.first_row
		: sky_work.first_row;

    return VK_SUCCESS;
}

//
// Sun & Sky presets
//

void physical_sky_cvar_changed(cvar_t *self)
{   // cvar callback to trigger a re-render of skybox
    skyNeedsUpdate = VK_TRUE;
    vkpt_reset_accumulation();
}

// sun_elevation / sun_azimuth: re-render, and restart the Custom sun's cycle
// from the new angle (sun_angle_moved)
static void sun_angle_cvar_changed(cvar_t *self)
{
    physical_sky_cvar_changed(self);
    sun_angle_moved = true;
}

// "sun_status": where the sun is and how fast it goes, for "the sun is not moving"
static void sun_status_f(void)
{
	if (!have_last_sun_angles)
	{
		Com_Printf("sun_status: no Custom or map sun drawn yet.\n");
		return;
	}
	Com_Printf("sun: %.2f deg above the horizon, azimuth %.2f; started from sun_elevation %g, sun_azimuth %g\n"
		"     speed %gx (sun_animate %g, the map's scale %g) = %.2f deg a minute; level time %.1f min%s\n",
		last_sun_elevation, last_sun_azimuth, sun_elevation->value, sun_azimuth->value,
		effective_sun_animate(), sun_animate->value, sky_map_sun_animate_scale->value,
		effective_sun_animate() * 250.f / 60.f, cl.time / 60000.f,
		Cvar_VariableInteger("sv_paused") ? " (paused: it stands still)" : "");
}

void InitialiseSkyCVars()
{
    Cmd_AddCommand("sun_status", sun_status_f);

    static char _rgb[3] = {'r', 'g', 'b'};

    // sun
    for (int i = 0; i < 3; ++i)
    {
        char buff[32]; 
        snprintf(buff, 32, "sun_color_%c", _rgb[i]);
        sun_color[i] = Cvar_Get(buff, "1.0", 0);
        sun_color[i]->changed = physical_sky_cvar_changed;
    }

    sun_elevation = Cvar_Get("sun_elevation", "45", 0);
    sun_elevation->changed = sun_angle_cvar_changed;

    sun_azimuth = Cvar_Get("sun_azimuth", "345", 0); 
    sun_azimuth->changed = sun_angle_cvar_changed;

    sun_angle = Cvar_Get("sun_angle", "1.0", 0); 
    sun_angle->changed = physical_sky_cvar_changed;
	
    sun_brightness = Cvar_Get("sun_brightness", "10", 0); 
    sun_brightness->changed = physical_sky_cvar_changed;

	sky_scattering = Cvar_Get("sky_scattering", "5.0", 0);
	sky_scattering->changed = physical_sky_cvar_changed;

	sky_transmittance = Cvar_Get("sky_transmittance", "10.0", 0);
	sky_transmittance->changed = physical_sky_cvar_changed;

	sky_phase_g = Cvar_Get("sky_phase_g", "0.9", 0);
	sky_phase_g->changed = physical_sky_cvar_changed;

	sky_amb_phase_g = Cvar_Get("sky_amb_phase_g", "0.3", 0);
	sky_amb_phase_g->changed = physical_sky_cvar_changed;

    sun_bounce = Cvar_Get("sun_bounce", "1.0", 0); 
    sun_bounce->changed = physical_sky_cvar_changed;

    // Archived because the environment menu drives it: a speed the player picked
    // from a slider is a preference and has to survive the session.
    sun_animate = Cvar_Get("sun_animate", "0", CVAR_ARCHIVE);
    sun_animate->changed = physical_sky_cvar_changed;

	sun_preset = Cvar_Get("sun_preset", va("%d", SUN_PRESET_MORNING), CVAR_ARCHIVE);
	sun_preset->changed = physical_sky_cvar_changed;

	sun_latitude = Cvar_Get("sun_latitude", "32.9", CVAR_ARCHIVE); // latitude of former HQ of id Software in Richardson, TX
	sun_latitude->changed = physical_sky_cvar_changed;

	sun_gamepad = Cvar_Get("sun_gamepad", "0", 0);

    // sky

    physical_sky = Cvar_Get("physical_sky", "2", 0);
    physical_sky->changed = physical_sky_cvar_changed;

    physical_sky_draw_clouds = Cvar_Get("physical_sky_draw_clouds", "1", 0);
    physical_sky_draw_clouds->changed = physical_sky_cvar_changed;

    physical_sky_space = Cvar_Get("physical_sky_space", "0", 0);
	physical_sky_space->changed = physical_sky_cvar_changed;

	physical_sky_brightness = Cvar_Get("physical_sky_brightness", "0", 0);
	physical_sky_brightness->changed = physical_sky_cvar_changed;

	// applied per frame in vkpt_physical_sky_update_ubo, so it needs no
	// physical_sky_cvar_changed - nothing has to be re-rendered for it
	pt_sky_light_scale = Cvar_Get("pt_sky_light_scale", "1", CVAR_ARCHIVE);

	// engine state, not a setting - CVAR_ROM keeps a config from writing it
	sky_procedural_active = Cvar_Get("sky_procedural_active", "1", CVAR_ROM);
	sky_mars_active = Cvar_Get("sky_mars_active", "0", CVAR_ROM);
	sun_animate_available = Cvar_Get("sun_animate_available", "0", CVAR_ROM);

	// 0 = always use the procedural sky, 1 = show the map's own skybox on
	// rerelease maps, 2 = show it in every game directory
	sky_use_map_skybox = Cvar_Get("sky_use_map_skybox", "1", CVAR_ARCHIVE);
	sky_use_map_skybox->changed = physical_sky_cvar_changed;

	// Registered after the two it drives, then applied once, so the three are
	// consistent no matter what order the config happened to set them in.
	sky_type = Cvar_Get("sky_type", "0", CVAR_ARCHIVE);
	sky_type->changed = sky_type_changed;
	sky_type_changed(sky_type);

	// which Mars tables (see sky_tables_for); the sky is re-rendered on a change
	sky_mars_dust = Cvar_Get("sky_mars_dust", "1", CVAR_ARCHIVE);
	sky_mars_dust->changed = physical_sky_cvar_changed;

	// a Doom 3 Mars map's sky: the physical one (1) or Doom 3's painted cube (0)
	d3_mars_sky = Cvar_Get("d3_mars_sky", "1", CVAR_ARCHIVE);
	d3_mars_sky->changed = physical_sky_cvar_changed;

	// Maps that get the procedural sky even in "rerelease" sky mode, and the sun
	// they start with. use_procedural_sky needs physical_sky_cvar_changed
	// because it decides which atmosphere is rendered; the two angles do not,
	// since they only ever write sun_elevation / sun_azimuth, which carry their
	// own callbacks.
	use_procedural_sky = Cvar_Get("use_procedural_sky", "", 0);
	use_procedural_sky->changed = physical_sky_cvar_changed;

	sky_map_sun_elevation = Cvar_Get("sky_map_sun_elevation", "55", CVAR_ARCHIVE);
	sky_map_sun_azimuth = Cvar_Get("sky_map_sun_azimuth", "180", CVAR_ARCHIVE);

	// Needs no physical_sky_cvar_changed: turning it on changes the sun ANGLE,
	// which vkpt_evaluate_sun_light recomputes every frame anyway, and it raises
	// skyNeedsUpdate itself on the first frame it runs, by the angle rule.
	sky_map_sun_animate = Cvar_Get("sky_map_sun_animate", "0", 0);
	sky_map_sun_animate_scale = Cvar_Get("sky_map_sun_animate_scale", "1", 0);

	// a map's Mars dust level (clear .. storm), seeded once per load like the
	// hour; it only ever writes sky_mars_dust, which carries the callback
	sky_map_mars_dust = Cvar_Get("sky_map_mars_dust", "", 0);

	sun_animate_step = Cvar_Get("sun_animate_step", "0.05", CVAR_ARCHIVE);
	sun_animate_step_day = Cvar_Get("sun_animate_step_day", "3", 0);

	// 0 = a time of day starts over at its hour on every level, 1 = the day runs
	// on through level changes. Read at the next level load; needs no callback.
	sun_animate_carry = Cvar_Get("sun_animate_carry", "0", CVAR_ARCHIVE);

	// a sun drift's re-render spread over this many frames (see sky_slice_next);
	// 1 = the whole sky in one frame, as before 11-15
	sky_update_slices = Cvar_Get("sky_update_slices", "24", 0);
}

void UpdatePhysicalSkyCVars()
{
	PhysicalSkyDesc_t const * sky = GetSkyPreset(effective_physical_sky());

	// sun
	for (int i = 0; i < 3; ++i)
		Cvar_SetValue(sun_color[i], sky->sunColor[i], FROM_CODE);

	Cvar_SetValue(sun_angle, sky->sunAngularDiameter, FROM_CODE);

	skyNeedsUpdate = VK_TRUE;
}


//
// Sky presets
//

static PhysicalSkyDesc_t skyPresets[4] = {
    { 
		.flags = PHYSICAL_SKY_FLAG_USE_SKYBOX,
		.preset = SKY_NONE,
    },
    { 
		.sunColor = {1.45f, 1.29f, 1.27f},  // earth : G2 sun, red scatter, 30% ground albedo
		.sunAngularDiameter = 1.f,
		.groundAlbedo = {0.3f, 0.15f, 0.14f},
		.flags = PHYSICAL_SKY_FLAG_DRAW_MOUNTAINS,
		.preset = SKY_EARTH,
	},
    { 
		.sunColor = {0.315f, 0.137f, 0.033f},  // red sun
		.sunAngularDiameter = 5.f,
		.groundAlbedo = {0.133, 0.101, 0.047},
		.flags = PHYSICAL_SKY_FLAG_DRAW_MOUNTAINS,
		.preset = SKY_STROGGOS,
	},
	{
		// mars: Earth's sun at 1.524 AU - 43% of the light, so 0.4306 x Earth's
		// colour (which is its StarIrradiance x SUN_SPECTRAL_RADIANCE_TO_LUMINANCE,
		// the scale its tables are made to). 0.35 degrees across: see SUN SIZE
		// BELOW A DEGREE. Red basaltic dust underfoot. The dust level is
		// sky_mars_dust's, see sky_tables_for.
		.sunColor = {0.6236f, 0.5574f, 0.5473f},
		.sunAngularDiameter = 0.35f,
		.groundAlbedo = {0.30f, 0.14f, 0.07f},
		.flags = PHYSICAL_SKY_FLAG_DRAW_MOUNTAINS,
		.preset = SKY_MARS_TYPICAL,
	},
};

PhysicalSkyDesc_t const * GetSkyPreset(uint16_t index)
{
    if (index >= 0 && index < q_countof(skyPresets))
        return &skyPresets[index];

    return &skyPresets[0];
}

static void rotationQuat(vec3_t const axis, float radians, vec4_t result)
{
    // Note: assumes axis is normalized
    float sinHalfTheta = sinf(0.5f * radians);
    float cosHalfTheta = cosf(0.5f * radians);
    result[0] = cosHalfTheta;
    result[1] = axis[0] * sinHalfTheta;
    result[2] = axis[1] * sinHalfTheta;
    result[3] = axis[2] * sinHalfTheta;
}

static float dotQuat(vec4_t const q0, vec4_t const q1)
{
    return q0[0]*q1[0] + q0[1]*q1[1] +  q0[2]*q1[2] +  q0[3]*q1[3];
}

static void normalizeQuat(vec4_t q)
{
    float l = sqrtf(dotQuat(q, q));
    for (int i = 0; i < 4; ++i)
        q[i] /= l;
}

static void conjugateQuat(vec4_t q)
{
    q[0] =  q[0];
    q[1] = -q[1];
    q[2] = -q[2];
    q[3] = -q[3];
}

static void inverseQuat(vec4_t q)
{
    float l2 = dotQuat(q, q);
    conjugateQuat(q);
    for (int i = 0; i < 4; ++i)
        q[i] /= l2;
}

static void quatMult(vec4_t const a, vec4_t const b, vec4_t result)
{
    result[0] = a[0] * b[0] - a[1] * b[1] - a[2] * b[2] - a[3] * b[3];
    result[1] = a[0] * b[1] + a[1] * b[0] + a[2] * b[3] - a[3] * b[2];
    result[2] = a[0] * b[2] + a[2] * b[0] + a[3] * b[1] - a[1] * b[3];
    result[3] = a[0] * b[3] + a[3] * b[0] + a[1] * b[2] - a[2] * b[1];
}

void CalculateDirectionToSun(float DayOfYear, float TimeOfDay, float LatitudeDegrees, vec3_t result)
{
    const float AxialTilt = 23.439f;
    const float DaysInYear = 365.25f;
    const float SpringEquinoxDay = 79.0f; // Mar 20

    float altitudeAtNoon = 90 - LatitudeDegrees + AxialTilt * sinf((DayOfYear - SpringEquinoxDay) / DaysInYear * 2.0f * M_PI);
    altitudeAtNoon = altitudeAtNoon * M_PI / 180.f;

    float altitudeOfEarthAxis = 180 - LatitudeDegrees;
    altitudeOfEarthAxis = altitudeOfEarthAxis * M_PI / 180.f;

    // X -> North
    // Y -> Zenith
    // Z -> East

    vec3_t noonVector = { cosf(altitudeAtNoon), sinf(altitudeAtNoon), 0.0f };
    vec3_t earthAxis = { cosf(altitudeOfEarthAxis), sinf(altitudeOfEarthAxis), 0.0f };

    float angleFromNoon = (TimeOfDay - 12.0f) / 24.0f * 2.f * M_PI;
 
    vec4_t dayRotation;
    rotationQuat(earthAxis, -angleFromNoon, dayRotation);
  
    vec4_t dayRotationInv = { dayRotation[0], dayRotation[1], dayRotation[2], dayRotation[3] };
    inverseQuat(dayRotationInv);


    // = normalize(dayRotationInv * makequat(0.f, noonVector) * dayRotation);
    vec4_t sunDirection = { 0.0f, 0.0f, 0.0f, 0.0f };
    vec4_t noonQuat = { 0.0f, noonVector[0], noonVector[1], noonVector[2] };
    quatMult(dayRotationInv, noonQuat, sunDirection);
    quatMult(sunDirection, dayRotation, sunDirection);
    normalizeQuat(sunDirection);

    result[0] = sunDirection[1];
    result[1] = sunDirection[3];
    result[2] = sunDirection[2];
}
