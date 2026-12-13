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
// cl_tent.c -- client side temporary entities

#include "client.h"
#include "refresh/models.h"

qhandle_t   cl_sfx_ric1;
qhandle_t   cl_sfx_ric2;
qhandle_t   cl_sfx_ric3;
qhandle_t   cl_sfx_lashit;
qhandle_t   cl_sfx_flare;
qhandle_t   cl_sfx_spark5;
qhandle_t   cl_sfx_spark6;
qhandle_t   cl_sfx_spark7;
qhandle_t   cl_sfx_railg;
qhandle_t   cl_sfx_rockexp;
qhandle_t   cl_sfx_grenexp;
qhandle_t   cl_sfx_watrexp;
qhandle_t   cl_sfx_footsteps[4];

qhandle_t   cl_sfx_lightning;
qhandle_t   cl_sfx_disrexp;

// the rerelease compass breadcrumb - a flat chevron plate that lies on the floor
qhandle_t   cl_mod_poi_marker;

qhandle_t   cl_mod_explode;
// The disruptor's shell around a tracked victim. rogue drew that as a
// cloud of black particles; this is the same sphere the monster-spawn
// effect uses, scaled to the victim and rendered through the spawngro
// material. See CL_AddPacketEntities' EF_TRACKERTRAIL branch.
qhandle_t   cl_mod_tracker_shell;
qhandle_t   cl_mod_smoke;
qhandle_t   cl_mod_flash;
qhandle_t   cl_mod_muzzleflash;
qhandle_t   cl_mod_parasite_segment;
qhandle_t   cl_mod_grapple_cable;
qhandle_t   cl_mod_explo4;
qhandle_t   cl_mod_bfg_explo;
qhandle_t   cl_mod_powerscreen;
qhandle_t   cl_mod_laser;
qhandle_t   cl_mod_newlaser;
qhandle_t   cl_mod_dmspot;
qhandle_t   cl_mod_explosions[4];

qhandle_t   cl_mod_lightning;
qhandle_t   cl_mod_heatbeam;
qhandle_t   cl_mod_explo4_big;

// Quake 1's beams (TE_Q1: cl.q1vm, or cl.q1_weapons): bolt, bolt2, bolt3 and beam.mdl
static qhandle_t    cl_q1_bolt[4];

/* A BOLT IS ITS OWN LIGHT. Quake's lightning gun (player_light1) and the
   shambler's lightning set EF_MUZZLEFLASH on every shot as well as drawing the
   bolt, and TE_Q1_MUZZLEFLASH hung a 200-unit sphere light at the shooter for
   it - a bright ball at the gun under the bolt's own glow (Matt, 2026-11-23:
   "remove this muzzleflash point/sphere light when firing the lightning gun.
   All light should come from the lightning bolt"). So an entity drawing a bolt
   gets no muzzle-flash light: TE_Q1_MUZZLEFLASH skips it while the bolt lives
   (CL_Q1EntityHasBolt), and a bolt that comes in after the flash's message in
   the same frame puts out the light that flash just made - the one in this
   table, if it is still that light. */
static cdlight_t    *cl_q1_flash_dl[MAX_EDICTS];
static float        cl_q1_flash_die[MAX_EDICTS];
static void CL_Q1RegisterTEntSounds(void);
static void CL_Q1RegisterTEntModels(void);

extern cvar_t* cvar_pt_particle_emissive;

// [Q2RTX] Draw YOUR OWN plasma beam from the world muzzle instead of deriving
// it from the view. DEFAULT 0 - this was tried and it REGRESSES FIRST PERSON in
// two separate ways, both of which Matt spotted immediately:
//
//  1. THE BEAM MISSES THE CROSSHAIR. The other-player branch computes `dist`
//     from the UNCORRECTED start and only then slides `org` down and forward.
//     The beam is drawn from the moved origin along the old direction, so it
//     runs parallel to the real shot and passes about 7 units under the impact.
//
//  2. THE SPARKLE PARTICLES COLLAPSE ONTO THE BEAM. (FIXED - left here because
//     it explains the shape of the code.) CL_Heatbeam used to build its rings
//     in the VIEW basis (cl.v_right / cl.v_up) at a radius of only 1.5 units,
//     so they read as circles only while the beam ran along cl.v_forward;
//     pointed anywhere else they tilted and flattened against it. The rings are
//     built around the BEAM now, so the direction is free.
//
// (1) is still a property of the VIEW path being view-aligned by construction,
// so no amount of tuning the world-muzzle path fixes it - see the beam section
// of [[q2rtx-compass-and-beam-view]].
//
// 1 forces the world-muzzle chain to be used for the first-person view too.
// Kept for experimenting; the two-chain path below means you should not need
// it - your own beam now gets BOTH, each restricted to where it belongs.
static cvar_t   *cl_beam_thirdperson;

// [Q2RTX] Rebuild your own first-person beam on the CURRENT view ray instead of
// aiming it at the server's stale impact point. DEFAULT 1 - without it the beam
// lags behind a fast turn or a strafe by a full round trip while the sparkle
// rings, which are built from cl.v_forward, stay on the crosshair, so the two
// visibly come apart. See the long comment in CL_AddPlayerBeams.
//
// 0 restores the old behaviour.
static cvar_t   *cl_beam_track_view;

// [Q2RTX] Move the start of the first-person beam onto the weapon model, as
// "forward left up" in the GUN's own basis - the same convention and units as
// cl_muzzleflash_offset. DEFAULT EMPTY, i.e. OFF.
//
// The theory was sound and the result was worse, so read this before switching
// it on. The beam does start 7 units in front of your EYE in the VIEW basis,
// which carries none of what the gun carries - the gunangles sway (the game
// code feeds it your angular velocity, so it leans hardest on a fast flick),
// the weapon kick, CL_AdjustGunPosition's pullback - so the model really does
// move independently of it. Hanging the beam off CL_GetViewWeaponTransform
// fixes that by construction.
//
// What it also does is destroy the thing that made the beam read as coming out
// of the barrel in the first place. From 7 units the first 32-unit segment is
// enormous on screen and the gun is drawn on top of it, so the beam APPEARS to
// emerge whereever the gun's silhouette ends - it is attached by occlusion, not
// by position. Start it out at the barrel instead and that segment shrinks to a
// thin line with a visible near end, which then floats in mid-air beside the
// gun. This is the same failure the old cl_beam_offset note describes, and 30
// units forward reproduced it exactly.
//
// So if you do tune this, tune it SMALL - far enough to ride the gun, close
// enough that the near segment still covers it. Empty, or a gun that is not
// being drawn (hand 2, no player model), uses the view-basis start.
static cvar_t   *cl_beam_muzzle_offset;

// [Q2RTX] How much of the beam's DIRECTION comes from the gun's own axis
// instead of from the crosshair. 0 = crosshair, 1 = welded to the barrel.
//
// Anchoring the start on the gun stopped the beam's ROOT sliding off the model,
// but the shaft still swung away from it on a fast spin, and in the opposite
// direction: the beam LEADS the weapon. That is not lag, it is the gun's own
// lag. SV_CalcGunOffset feeds gunangles 0.1 of your frame-to-frame angle delta
// with the sign reversed, so the model deliberately trails a turn - and it
// arrives from the server on top of that, so it trails by a round trip as well.
// A beam drawn from the barrel to where you are looking RIGHT NOW is therefore
// at an angle to the barrel for exactly as long as you keep spinning.
//
// So the beam has to trail with it. Leaning the direction onto the gun's axis
// costs aim only while the sway is large, which is while you are spinning and
// cannot see where it lands anyway; standing still gunangles is ~0 and the two
// axes are the same vector, so this changes nothing at rest.
//
// This is only safe now that CL_Heatbeam builds its rings around the beam
// instead of around the view - before that, pointing the beam off v_forward
// tore the sparkles off it. See the comment there.
static cvar_t   *cl_beam_follow_gun;

// How much bigger than its own 4x6 units a compass breadcrumb is drawn. The
// model is authored small; this is what makes it a mark you can read from the
// far side of a room, and a cvar because that is a matter of taste.
static cvar_t   *cl_poi_marker_scale;

// [Q2RTX] How far to drop the WORLD beam below the server's muzzle, in units.
//
// The server fires from eye level - P_ProjectSource with offset
// {7, 2, viewheight - 3}, so about 19 units above the player origin - but the
// third-person model carries its gun down at chest height. Without this the
// beam leaves the model's head.
//
// This replaces the old hardcoded correction, which built its basis from
// `angles[YAW] + 180` and therefore moved the start FORWARD 7 instead of back -
// on top of the server start already being 7 forward, which is why the beam
// floated a foot or so in front of everyone's chest.
static cvar_t   *cl_beam_muzzle_drop;

// Size of the sparkle rings on your own beam's MIRROR twin, against the
// first-person set's. The mirror shows the world chain, which is frame 2 of
// models/proj/beam/tris.md2 (the same file in rogue/pak0 and the rerelease):
// about 1.5 units in radius, against frame 1's 0.58 down the barrel.
// CL_Heatbeam lays its rings at 1.5 units - 2.6x the first-person beam, but ON
// the surface of the thicker one, so the opaque beam hid every ring in a
// mirror (Matt, 11-08: "now it's gone"). 2.6 keeps the first-person ring:beam
// ratio; it scales the dots with the ring so it reads the same.
// Third person (and the photo mode camera, which switches to it) draws the
// same frame-2 world chain, so its rings take this scale too.
static cvar_t   *cl_beam_mirror_ring_scale;

// 1 = the plasma beam is NVIDIA Flow's gas - its rings, and the beam itself
// in place of its model - whenever Flow can draw it (CL_FlowHeatbeam).
static cvar_t   *cl_flow_heatbeam;

// Where your own first-person beam's GAS starts, "forward left up" in the
// gun's basis as cl_beam_muzzle_offset: the mouth of the barrel, the middle of
// the front face of models/weapons/v_beamer (md5 and md2 alike, through the
// firing frames: forward 14.5-15.0, right 2.3-8.0, down 4.9-10.7), a little
// back inside it so the recoil never brings it out. Empty: the model's start.
//
// The model's start, 7 units out and above the gun's top, reads as coming out
// of the barrel because the gun is drawn over the model there (the
// MATERIAL_FLAG_PLAYER_BEAM rule in primary_rays.rgen). Nothing does that for
// gas: from there the core came out over the top of the gun, magnified cells
// a few units from the eye - "fire on top of the gun" (Matt, 11-09) - and kept
// away from the view it floated mid-screen instead ("the beam needs to come
// closer to the gun and start a little bit lower", 11-10). From the barrel the
// gun itself hides the first nine units or so, and the gas comes out from
// behind its front edge some 24 units from the eye, with the classic beam's
// end. The model is left where it was ("lined up perfect").
static cvar_t   *cl_flow_heatbeam_muzzle;

// What the Flow plasma beam does where it hits: 0, a hot spot; 1, fire - a
// little fire where it hits a wall, and what it hits that can be hurt burning
// all over, and the gibs it throws (CL_FlowBeamFire, CL_FlowBurnEntity).
// cl_flow_burn_after: seconds what it hit burns on once the beam is off it.
// cl_flow_gib_burn: seconds a gib burns. cl_flow_heatbeam_fire_size: half the
// size of the box the wall's fire is in. cl_flow_heatbeam_fire_core: how much
// of each of its flames is the white-hot heart, 0 to 1.
static cvar_t   *cl_flow_heatbeam_fire;
static cvar_t   *cl_flow_burn_after;
static cvar_t   *cl_flow_gib_burn;
static cvar_t   *cl_flow_heatbeam_fire_size;
static cvar_t   *cl_flow_heatbeam_fire_core;

// Gibs from explosions and the railgun (CL_FlowGibEvent), one setting on the
// Flow page: a rocket's or grenade's gibs each catch fire
// cl_flow_gib_fire_chance of the time and burn cl_flow_gib_burn seconds, a
// rail's smoke, no flame, for cl_flow_gib_smoke seconds.
static cvar_t   *cl_flow_gib_effects;
static cvar_t   *cl_flow_gib_fire_chance;
static cvar_t   *cl_flow_gib_smoke;

// A burning gib that lands in water or slime goes out at once and smokes off
// the surface for cl_flow_gib_smoke seconds (CL_FlowBurnEntity); 0, it burns on.
static cvar_t   *cl_flow_gib_douse;

// How far the flare's burn is heard, against ATTN_NORM's 2080 units. It keeps
// Quake II's straight line to silence whatever s_falloff says: it goes on for
// 15 seconds, and heard all over the level that would wear thin.
static cvar_t   *s_flare_range;

// NVIDIA Flow fire that burns out into smoke, simulated and path traced by
// the RTX renderer (refresh/vkpt/flow.c), and the BFG's plasma: its ball's
// trail, its lasers and its blast. 1 adds it to the classic explosion; 2 lets
// it replace the classic fireball - the model or sprite. The classic light
// stays unless Flow's own fire lights the scene (pt_flow_lighting). The
// classic one stays whenever Flow cannot draw: another renderer, or no
// nvflow.dll.
static cvar_t   *cl_flow_explosions;
// An explosion under water: 0 = the classic fireball and light, as the game
// had them; 1 = Flow's fire, smaller, when Flow draws explosions, else the
// classic fireball; 2 = the classic fireball, Flow or not. 1 and 2 turn the
// light yellow-white. Flow never draws foam there (CL_FlowEffect).
static cvar_t   *cl_explosion_water;
static cvar_t   *cl_explosion_water_flame;  // Flow's flame, against the explosion's size
static cvar_t   *cl_explosion_water_light;  // the light's strength under water
static cvar_t   *cl_flow_bfg_zaps;
static cvar_t   *cl_flow_bfg_particles;
// a Quake cluster grenade bomblet's Flow fire, against a rocket's (TE_Q1_CLUSTER)
static cvar_t   *cl_q1_cluster_scale;


/*
=================
CL_RegisterTEntSounds
=================
*/
void CL_RegisterTEntSounds(void)
{
    int     i;
    char    name[MAX_QPATH];

    // mk1-00332 and mk1-00333 are the impacts; mk1-00334 is the pooling sound.
    // Splitting them is the whole of Matt's sound-design note: the wet slap of
    // blood arriving and the softer sound of it joining a puddle are different
    // events, and one of the two was not audible at all.
    for (i = 0; i < NUM_BLOOD_SFX; i++) {
        Q_snprintf(name, sizeof(name), "blood/mk1-0033%d.wav", 2 + i);
        cl_sfx_blood_splat[i] = S_RegisterSound(name);
    }

    cl_sfx_blood_pool = S_RegisterSound("blood/mk1-00334.wav");

    cl_sfx_ric1 = S_RegisterSound("world/ric1.wav");
    cl_sfx_ric2 = S_RegisterSound("world/ric2.wav");
    cl_sfx_ric3 = S_RegisterSound("world/ric3.wav");
    cl_sfx_lashit = S_RegisterSound("weapons/lashit.wav");
    cl_sfx_flare = S_RegisterSound("weapons/flare.wav");
    cl_sfx_spark5 = S_RegisterSound("world/spark5.wav");
    cl_sfx_spark6 = S_RegisterSound("world/spark6.wav");
    cl_sfx_spark7 = S_RegisterSound("world/spark7.wav");
    cl_sfx_railg = S_RegisterSound("weapons/railgf1a.wav");
    cl_sfx_rockexp = S_RegisterSound("weapons/rocklx1a.wav");
    cl_sfx_grenexp = S_RegisterSound("weapons/grenlx1a.wav");
    cl_sfx_watrexp = S_RegisterSound("weapons/xpld_wat.wav");

    S_RegisterSound("player/land1.wav");
    S_RegisterSound("player/fall2.wav");
    S_RegisterSound("player/fall1.wav");

    for (i = 0; i < 4; i++) {
        Q_snprintf(name, sizeof(name), "player/step%i.wav", i + 1);
        cl_sfx_footsteps[i] = S_RegisterSound(name);
    }

    cl_sfx_lightning = S_RegisterSound("weapons/tesla.wav");
    cl_sfx_disrexp = S_RegisterSound("weapons/disrupthit.wav");

    // Sounds played BY NAME mid-game, registered here so they load with the map.
    // Unregistered, each is read from disk on the frame it first plays: the hit
    // marker (cl_rerelease_hud) made the first monster shot after a map load hitch
    // (11-06), and every weapon's and monster's first shot did the same in a
    // smaller way. The last group are the sounds the game indexes on first use
    // rather than precaching (mgu5m2 sits at the game's 256-sound limit); the
    // configstring that brings them then finds them loaded. Client slots are
    // MAX_SFX (512), separate from the game's 256; a missing file fails silently.
    static const char *const played_by_name[] = {
        // the HUD (screen.c, tent.c)
        "weapons/marker.wav", "misc/help_marker.wav",
        // the player's muzzle flashes (effects.c, CL_MuzzleFlash)
        "weapons/blastf1a.wav", "weapons/hyprbf1a.wav", "weapons/shotgf1b.wav", "weapons/shotgr1b.wav",
        "weapons/sshotf1b.wav", "weapons/rocklf1a.wav", "weapons/rocklr1b.wav", "weapons/grenlf1a.wav",
        "weapons/grenlr1b.wav", "weapons/bfg__f1y.wav", "weapons/plasshot.wav", "weapons/rippfire.wav",
        "weapons/nail1.wav", "weapons/proxlr1a.wav", "weapons/shotg2.wav", "weapons/disint2.wav",
        "weapons/flaregun.wav",
        // entity events (entities.c, tent.c)
        "items/respawn1.wav", "misc/tele1.wav", "misc/bigtele.wav",
        // monsters' muzzle flashes (effects.c, CL_MuzzleFlash2)
        "infantry/infatck1.wav", "soldier/solatck1.wav", "soldier/solatck2.wav", "soldier/solatck3.wav",
        "gunner/gunatck2.wav", "gunner/gunatck3.wav", "guncmdr/gcdratck2.wav", "guncmdr/gcdratck3.wav",
        "flyer/flyatck3.wav", "medic/medatck1.wav", "hover/hovatck1.wav", "floater/fltatck1.wav",
        "tank/tnkatck1.wav", "tank/tnkatck3.wav", "tank/rocket.wav", "chick/chkatck2.wav",
        "makron/blaster.wav", "boss3/xfire.wav",
        // the game's first-use gi.soundindex calls (src/baseq2)
        "misc/fhit3.wav", "misc/mon_power2.wav", "tank/pain.wav", "gladiator/death.wav",
        "weapons/hyprbl1a.wav", "berserk/idle.wav",
    };
    for (i = 0; i < (int)q_countof(played_by_name); i++)
        S_RegisterSound(played_by_name[i]);

    // a Quake 1 level run by its progs: Quake's own impact sounds
    CL_Q1RegisterTEntSounds();

    // Quake III's gibs and guns: CL_Q3W_RegisterMedia, in the models' pass
    // before this one, took their handles; S_EndRegistration would free them
    CL_Q3W_RegisterSounds();
}

/*
=================
CL_RegisterTEntModels
=================
*/
void CL_RegisterTEntModels(void)
{
    cl_mod_explode = R_RegisterModel("models/objects/explode/tris.md2");
    cl_mod_tracker_shell = R_RegisterModel("models/items/spawngro/tris.md2");
    cl_mod_smoke = R_RegisterModel("models/objects/smoke/tris.md2");
    cl_mod_flash = R_RegisterModel("models/objects/flash/tris.md2");
    // The rerelease muzzle flash is a 12-point STARBURST fan, not the ball that
    // models/objects/flash is. The geometry is identical across every weapon's
    // flash/ model (19 verts, 48 tris) - only the skin differs - so one of them
    // serves as the generic flash for monsters and other players.
    // The GENERIC flash, for monsters, other players, and the two weapons whose
    // own flash/ folder is missing from the pak. Every weapon that has one gets
    // its own graphic instead - see cl_weapon_muzzles[] in entities.c.
    cl_mod_muzzleflash = R_RegisterModel("models/weapons/v_machn/flash/tris.md2");
    CL_RegisterViewMuzzleFlashes();
    cl_mod_parasite_segment = R_RegisterModel("models/monsters/parasite/segment/tris.md2");
    cl_mod_grapple_cable = R_RegisterModel("models/ctf/segment/tris.md2");
    cl_mod_explo4 = R_RegisterModel("models/objects/r_explode/tris.md2");
	cl_mod_explosions[0] = R_RegisterModel("sprites/rocket_0.sp2");
	cl_mod_explosions[1] = R_RegisterModel("sprites/rocket_1.sp2");
	cl_mod_explosions[2] = R_RegisterModel("sprites/rocket_5.sp2");
	cl_mod_explosions[3] = R_RegisterModel("sprites/rocket_6.sp2");
    cl_mod_bfg_explo = R_RegisterModel("sprites/s_bfg2.sp2");
    cl_mod_powerscreen = R_RegisterModel("models/items/armor/effect/tris.md2");
    cl_mod_laser = R_RegisterModel("models/objects/laser/tris.md2");
    cl_mod_dmspot = R_RegisterModel("models/objects/dmspot/tris.md2");	
    cl_mod_lightning = R_RegisterModel("models/proj/lightning/tris.md2");
    cl_mod_heatbeam = R_RegisterModel("models/proj/beam/tris.md2");
    cl_mod_explo4_big = R_RegisterModel("models/objects/r_explode2/tris.md2");

    // No .md2 of this one ships anywhere - the rerelease only ever had the
    // skeletal version - but R_RegisterModel decides whether to look for an
    // md5/ beside it from the name it is GIVEN, so asking for the .md2 is what
    // finds models/objects/pointer/md5/tris.md5mesh.
    cl_mod_poi_marker = R_RegisterModel(POI_MARKER_MODEL);

	for (int i = 0; i < sizeof(cl_mod_explosions) / sizeof(*cl_mod_explosions); i++)
	{
		model_t* model = MOD_ForHandle(cl_mod_explosions[i]);

        if (model) {
    		model->sprite_vertical = true;
        }
    }

    // the bot match's Quake III guns, and the brass Quake II's throw too
    CL_Q3W_RegisterMedia();

    // a Quake 1 level run by its progs: its beams and its palette
    CL_Q1RegisterTEntModels();
}

/*
==============================================================

EXPLOSION MANAGEMENT

==============================================================
*/

explosion_t  cl_explosions[MAX_EXPLOSIONS];

static void CL_ClearExplosions(void)
{
    memset(cl_explosions, 0, sizeof(cl_explosions));
}

static explosion_t *CL_AllocExplosion(void)
{
    explosion_t *e, *oldest;
    int     i;
    int     time;

    for (i = 0, e = cl_explosions; i < MAX_EXPLOSIONS; i++, e++) {
        if (e->type == ex_free) {
            memset(e, 0, sizeof(*e));
            return e;
        }
    }
// find the oldest explosion
    time = cl.time;
    oldest = cl_explosions;

    for (i = 0, e = cl_explosions; i < MAX_EXPLOSIONS; i++, e++) {
        if (e->start < time) {
            time = e->start;
            oldest = e;
        }
    }
    memset(oldest, 0, sizeof(*oldest));
    return oldest;
}

/*
=================
CL_ExplosionUnderwater

Whether an explosion at `origin` is in water or slime and cl_explosion_water
is on. Lava is not water: an explosion there stays fire.
=================
*/
static bool CL_ExplosionUnderwater(const vec3_t origin)
{
    return cl_explosion_water->integer && (CL_PointContents(origin) & (CONTENTS_WATER | CONTENTS_SLIME));
}

static explosion_t *CL_PlainExplosion(bool big)
{
    explosion_t *ex;

    ex = CL_AllocExplosion();
    VectorCopy(te.pos1, ex->ent.origin);
    ex->type = ex_poly;
    ex->ent.flags = RF_FULLBRIGHT;
    ex->start = cl.servertime - CL_FRAMETIME;
    ex->light = 350;
    VectorSet(ex->lightcolor, 1.0f, 0.5f, 0.5f);
    ex->ent.angles[1] = Q_rand() % 360;

	int model_idx = Q_rand() % (sizeof(cl_mod_explosions) / sizeof(*cl_mod_explosions));
	model_t* sprite_model = MOD_ForHandle(cl_mod_explosions[model_idx]);

	if (cl_explosion_sprites->integer && !big && sprite_model)
	{
		ex->ent.model = cl_mod_explosions[model_idx];
		ex->frames = sprite_model->numframes;
		ex->frametime = cl_explosion_frametime->integer;
	}
	else
	{
		// r_explode2 is Rogue's and the remaster does not ship it, so on a
		// stock install the handle is 0 and a big explosion drew nothing at
		// all. The regular one is the same effect at the smaller size.
		ex->ent.model = (big && cl_mod_explo4_big) ? cl_mod_explo4_big : cl_mod_explo4;
    ex->baseframe = 15 * (Q_rand() & 1);
    ex->frames = 15;
	}

    // The classic renderers' light under water; the path tracer's is
    // CL_AddExplosionLight's.
    ex->underwater = CL_ExplosionUnderwater(te.pos1);
    if (ex->underwater) {
        VectorSet(ex->lightcolor, 1.0f, 0.8f, 0.45f);
        ex->light *= max(cl_explosion_water_light->value, 0.f);
    }

    return ex;
}

/*
=================
CL_FlowEffect

Hands an explosion at `origin` to NVIDIA Flow, see cl_flow_explosions.
`scale` 1 is a rocket's. In water or slime Flow draws only cl_explosion_water
1's smaller fireball, and otherwise nothing, so the classic fireball stays.
It used to turn the fire into rising foam (R_FLOW_BUBBLES): with only that, an
explosion all but vanished into the water, and Matt wanted no bubbles at all.
In lava it stays fire.
=================
*/
static int CL_FlowEffect(const vec3_t origin, float scale, r_flow_style_t style)
{
    if (!cl_flow_explosions->integer || !R_FlowEmit)
        return 0;

    r_flow_emit_t emit = {
        .kind = R_FLOW_BURST,
        .style = style,
        .scale = scale,
    };
    VectorCopy(origin, emit.origin);
    VectorCopy(origin, emit.end);

    if (style == R_FLOW_FIRE && (CL_PointContents(origin) & (CONTENTS_WATER | CONTENTS_SLIME))) {
        const float flame_scale = cl_explosion_water_flame->value;
        if (cl_explosion_water->integer != 1 || flame_scale <= 0)
            return 0;
        emit.scale = scale * flame_scale;
    }

    return R_FlowEmit(&emit);
}

/*
=================
CL_FlowBeam

The BFG's laser as a line of plasma, see CL_FlowEffect.
=================
*/
static void CL_FlowBeam(const vec3_t start, const vec3_t end)
{
    if (!cl_flow_explosions->integer || !R_FlowEmit)
        return;

    r_flow_emit_t emit = {
        .kind = R_FLOW_BEAM,
        .style = R_FLOW_PLASMA,
        .scale = 1,
    };
    VectorCopy(start, emit.origin);
    VectorCopy(end, emit.end);
    R_FlowEmit(&emit);
}

// The last few BFG blasts given to Flow, so that CL_FlowBfgBall can tell
// the ball's entity, which goes on showing the blast's sprite, what became
// of its blast.
#define CL_FLOW_BLASTS  4

static struct {
    vec3_t  origin;
    int     time;
    int     flow;
} cl_flow_blasts[CL_FLOW_BLASTS];
static int cl_flow_next_blast;

/*
=================
CL_FlowReach

How far the BFG's blast may throw its gas from `start` along `dir`: to the
first wall, door or window, up to `distance`. It goes past monsters and
players.
=================
*/
static float CL_FlowReach(const vec3_t start, const vec3_t dir, float distance)
{
    vec3_t end;
    VectorMA(start, distance, dir, end);
    const trace_t tr = CL_TracePoint(start, end, MASK_SOLID, false);
    return tr.startsolid ? 0.0f : tr.fraction * distance;
}

// `scale` 1 for Quake II's BFG, 0.5 for the bot match's Quake III one
static int CL_FlowBfgBlast(const vec3_t origin, float scale)
{
    if (!cl_flow_explosions->integer || !R_FlowEmit)
        return 0;

    r_flow_emit_t emit = {
        .kind = R_FLOW_BLAST,
        .style = R_FLOW_PLASMA,
        .scale = scale,
        .reach = CL_FlowReach,
    };
    VectorCopy(origin, emit.origin);
    VectorCopy(origin, emit.end);

    const int flow = R_FlowEmit(&emit);
    if (!flow)
        return 0;

    VectorCopy(origin, cl_flow_blasts[cl_flow_next_blast].origin);
    cl_flow_blasts[cl_flow_next_blast].time = cl.time;
    cl_flow_blasts[cl_flow_next_blast].flow = flow;
    cl_flow_next_blast = (cl_flow_next_blast + 1) % CL_FLOW_BLASTS;
    return flow;
}

/*
=================
CL_FlowBfgSparks

CL_BFGExplosionParticles for a blast Flow draws: cl_flow_bfg_particles of
its sparks, at half the speed and half the life, so that they stay in the
cloud instead of filling the room round it.
=================
*/
static void CL_FlowBfgSparks(const vec3_t org)
{
    const int count = 256 * Cvar_ClampValue(cl_flow_bfg_particles, 0, 1);

    for (int i = 0; i < count; i++) {
        cparticle_t *p = CL_AllocParticle();
        if (!p)
            return;

        p->time = cl.time;

        p->color = 0xd0 + (Q_rand() & 7);
        p->brightness = cvar_pt_particle_emissive->value;

        for (int j = 0; j < 3; j++) {
            p->org[j] = org[j] + ((int)(Q_rand() % 32) - 16);
            p->vel[j] = (int)(Q_rand() % 192) - 96;
        }

        p->accel[0] = p->accel[1] = 0;
        p->accel[2] = -PARTICLE_GRAVITY;
        p->alpha = 1.0f;

        p->alphavel = -1.6f / (0.5f + frand() * 0.3f);
    }
}

/*
=================
CL_FlowBfgZap

Whether Flow gets the BFG's zap of one more target this frame. Its blast
zaps every monster it can see at once; past cl_flow_bfg_zaps of them the
rest keep only their classic sprite.
=================
*/
static bool CL_FlowBfgZap(void)
{
    static int zap_time = -1;
    static int zaps;

    if (cl.servertime != zap_time) {
        zap_time = cl.servertime;
        zaps = 0;
    }
    return zaps++ < cl_flow_bfg_zaps->integer;
}

int CL_FlowBfgBall(int number, const vec3_t origin, bool flying, float scale)
{
    if (!cl_flow_explosions->integer || !R_FlowEmit)
        return 0;

    const int hide = (cl_flow_explosions->integer == 2) ? CL_FLOW_HIDE : 0;

    if (flying) {
        r_flow_emit_t emit = {
            .kind = R_FLOW_TRAIL,
            .style = R_FLOW_PLASMA,
            .scale = scale,
            .key = number,
        };
        VectorCopy(origin, emit.origin);
        VectorCopy(origin, emit.end);
        const int flow = R_FlowEmit(&emit);
        // the trail's light (pt_flow_bfg_trail_light) is the glow behind the
        // ball, on top of the ball's own, so the ball keeps its classic one
        return flow ? ((flow & ~R_FLOW_LIT) | hide) : 0;
    }

    // The blast's sprite runs about half a second.
    for (int i = 0; i < CL_FLOW_BLASTS; i++) {
        if (cl_flow_blasts[i].flow && cl.time - cl_flow_blasts[i].time < 1000 &&
            cl.time >= cl_flow_blasts[i].time &&
            Distance(cl_flow_blasts[i].origin, origin) < 64)
            return cl_flow_blasts[i].flow | hide;
    }

    return 0;
}

/*
=================
CL_FlowExplosion

CL_FlowEffect for the explosion `ex` at te.pos1; with cl_flow_explosions 2,
the classic sprite then goes. Its light goes when Flow's fire lights the
scene itself. Call it after cl_disable_explosions has had its say: an
explosion it turned into a bare light gets no fire either.
=================
*/
static void CL_FlowExplosion(explosion_t *ex, float scale, r_flow_style_t style)
{
    if (ex->type != ex_poly)
        return;

    ex->flow = CL_FlowEffect(te.pos1, scale, style);
    if (ex->flow && cl_flow_explosions->integer == 2)
        ex->flow |= CL_FLOW_HIDE;
}

/*
=================
CL_SmokeAndFlash
=================
*/
void CL_SmokeAndFlash(const vec3_t origin)
{
    explosion_t *ex;

    ex = CL_AllocExplosion();
    VectorCopy(origin, ex->ent.origin);
    ex->type = ex_misc;
    ex->frames = 4;
    ex->ent.flags = RF_TRANSLUCENT | RF_NOSHADOW;
    ex->start = cl.servertime - CL_FRAMETIME;
    ex->ent.model = cl_mod_smoke;

    ex = CL_AllocExplosion();
    VectorCopy(origin, ex->ent.origin);
    ex->type = ex_flash;
    ex->ent.flags = RF_FULLBRIGHT;
    ex->frames = 2;
    ex->start = cl.servertime - CL_FRAMETIME;
    ex->ent.model = cl_mod_flash;
}

/*
=================
CL_ImpactSmokeAndFlash

The same puff, but for a bullet striking a surface rather than leaving a muzzle.

The plain version drops the smoke exactly on the impact point with no
orientation and no motion, so it reads as a decal painted on the wall rather
than as something the wall threw off.  This one starts it just proud of the
surface and drifts it back along the impact normal, which is the directionality
the rerelease's impacts have.  `dir` is already unit length - MSG_ReadDir
decodes it out of the byte direction table.
=================
*/
void CL_ImpactSmokeAndFlash(const vec3_t origin, const vec3_t dir)
{
    explosion_t *ex;
    vec3_t      org;

    // Lift it clear of the wall so the sprite is not half buried in it.
    VectorMA(origin, 4.0f, dir, org);

    ex = CL_AllocExplosion();
    VectorCopy(org, ex->ent.origin);
    VectorCopy(org, ex->spawn_origin);
    // The puff only lives about 300 ms, so at the 18 units/sec this started
    // out at it travelled barely five units over its whole life - well under
    // its own size, which is why it looked identical to the undirected puff it
    // replaced. 60 units/sec moves it about one model width off the surface,
    // which is what actually reads as the wall throwing it off.
    VectorScale(dir, 60.0f, ex->vel);
    ex->type = ex_misc;
    ex->frames = 4;
    ex->ent.flags = RF_TRANSLUCENT | RF_NOSHADOW;
    ex->start = cl.servertime - CL_FRAMETIME;
    ex->ent.model = cl_mod_smoke;

    // the flash is the strike itself, so it stays where it happened
    ex = CL_AllocExplosion();
    VectorCopy(org, ex->ent.origin);
    ex->type = ex_flash;
    ex->ent.flags = RF_FULLBRIGHT;
    ex->frames = 2;
    ex->start = cl.servertime - CL_FRAMETIME;
    ex->ent.model = cl_mod_flash;
}

/*
=================
CL_SetupMuzzleFlashEntity

Everything about how a muzzle flash LOOKS, in one place, so the two ways one
reaches the screen cannot drift apart: the world flash spawned as an explosion
(monsters, other players, and your own gun's reflection copy), and the
first-person flash, which is rebuilt from the live gun transform every frame by
CL_AddViewWeaponFlash instead of being spawned and left behind.

`roll` is the spin about the barrel axis. It is passed in rather than rolled
here because the view flash has to keep the SAME roll for its whole life - the
model is a starburst fan facing +X, so a fresh random roll every frame would
make it strobe instead of sit still.
=================
*/
void CL_SetupMuzzleFlashEntity(entity_t *ent, const vec3_t origin,
                               const vec3_t angles, float roll,
                               int view_fx, qhandle_t model)
{
    vec3_t  forward, muzzle;
    bool    first_person = (view_fx == RF_FIRST_PERSON_FX);
    cvar_t  *scale_cvar  = first_person ? cl_muzzleflash_view_size
                                        : cl_muzzleflash_scale;
    cvar_t  *bright_cvar = first_person ? cl_muzzleflash_view_brightness
                                        : cl_muzzleflash_brightness;

    memset(ent, 0, sizeof(*ent));

    // Lift the flash off the muzzle POINT. The model's middle vertex sits at its
    // own origin, so centring it exactly on the muzzle buries that middle inside
    // the barrel and the gun occludes it - which is the dark diamond that shows
    // in the centre of the star. A couple of units along the barrel clears it.
    AngleVectors(angles, forward, NULL, NULL);
    VectorMA(origin, 3.0f, forward, muzzle);
    VectorCopy(muzzle, ent->origin);
    VectorCopy(muzzle, ent->oldorigin);

    VectorCopy(angles, ent->angles);
    ent->angles[ROLL] = roll;

    ent->model = model;
    ent->flags = RF_FULLBRIGHT | RF_NOSHADOW | RF_TRANSLUCENT | view_fx;
    ent->alpha = Cvar_ClampValue(bright_cvar, 0.001f, 1.0f);
    ent->scale = Cvar_ClampValue(scale_cvar, 0.1f, 20.0f);

    // the flash models are a single frame; there is nothing to interpolate
    ent->frame = 0;
    ent->oldframe = 0;
    ent->backlerp = 0.0f;
}

/*
=================
CL_MuzzleFlashModel

Rerelease muzzle flashes: a short-lived starburst model at the muzzle, instead of
(well, as well as) the bare dynamic light the classic game shows.

`origin` is the muzzle, `angles` the firer's orientation - the flash model is
authored facing +X about its own origin, so it just takes the shooter's angles.
ex_mflash was already declared in the explosion enum and allocated by nothing;
it holds for its frames and frees without the alpha fade the other types apply,
which is exactly the behaviour a muzzle flash wants.

`first_person` picks WHICH PAIR OF CVARS to use, and it has to exist. A flash
on a monster across the room and the flash on the gun in your hands are the
same model on the same code path, but they are not the same picture:

  - Size. This is a world-space model, so a shared scale means the view flash
    is drawn at 1/50th the distance of the monster one. Matt's tuned value of
    10 for monsters put a 22-unit disc on the end of his own barrel.
  - Brightness. The effects shader multiplies emission by
    `prev_adapted_luminance * 500`, so entity alpha near 1.0 is far past white.
    On a monster that clips to a hot spark a few pixels across and reads fine.
    Filling half the screen it clips to a FLAT ORANGE BLOB - measured at 68% of
    its pixels pinned at R=255 - and clipping is what destroys the texture's
    alpha taper. The taper is the whole look, so up close the flash has to sit
    UNDER the clipping point, which means an alpha around 0.06, not 1.0.

One knob cannot satisfy both, and trying to make it was the bug: see
cl_muzzleflash_view_size / cl_muzzleflash_view_brightness in main.c.

Gated on cl_muzzleflash_models so it can be turned off.
=================
*/
void CL_MuzzleFlashModel(const vec3_t origin, const vec3_t angles, int view_fx)
{
    CL_MuzzleFlashModel2(origin, angles, view_fx, 0);
}

void CL_MuzzleFlashModel2(const vec3_t origin, const vec3_t angles,
                          int view_fx, qhandle_t model)
{
    explosion_t *ex;

    // the software renderer draws none: the original lit the walls with the
    // flash's light and nothing more
    if (!cl_muzzleflash_models->integer || cls.ref_type == REF_TYPE_SW)
        return;

    // `model` is this weapon's own flash graphic; 0 means the caller has none
    // and wants the generic star (monsters, and the two weapons whose flash/
    // folder is missing from the pak).
    if (!model)
        model = cl_mod_muzzleflash;

    if (!model)
        return;

    ex = CL_AllocExplosion();

    CL_SetupMuzzleFlashEntity(&ex->ent, origin, angles, frand() * 360.0f,
                              view_fx, model);
    ex->type = ex_mflash;
    /* HOW LONG THE FLASH LASTS, and why it needs saying.

       The explosion clock runs on BASE_FRAMETIME, i.e. one `frame` is 100 ms,
       and the flash was `frames = 2` with `start` already backdated by one
       frame - so it lived almost exactly 100 ms. The machinegun fires every
       100 ms. The flash was therefore being replaced at the very moment it
       expired and read as PERMANENTLY ON rather than as a flicker, which is
       the opposite of what the rerelease looks like.

       So the lifetime is set explicitly in milliseconds via ex->frametime
       (the same field cl_explosion_frametime uses) and `start` is now the
       real current time rather than a backdated one. With frames = 2 the
       explosion is freed once `cl.time - start >= frametime`, so the lifetime
       IS cl_muzzleflash_time, and anything under the 100 ms fire interval
       gives a visible gap between shots. */
    ex->frames = 2;
    ex->frametime = Cvar_ClampValue(cl_muzzleflash_time, 10, 200);
    ex->start = cl.time;
    ex->baseframe = 0;
    ex->light = 0;      // the callers already add their own dlight
}

#define LENGTH(a) ((sizeof (a)) / (sizeof(*(a))))

typedef struct light_curve_s {
	vec3_t color;
	float radius;
	float offset;
} light_curve_t;

static light_curve_t ex_poly_light[] = {
    { { 0.4f,       0.2f,       0.02f     }, 12.5f, 20.00f },
    { { 0.351563f,  0.175781f,  0.017578f }, 15.0f, 23.27f },
    { { 0.30625f,   0.153125f,  0.015312f }, 20.0f, 24.95f },
    { { 0.264062f,  0.132031f,  0.013203f }, 22.5f, 25.01f },
    { { 0.225f,     0.1125f,    0.01125f  }, 25.0f, 27.53f },
    { { 0.189063f,  0.094531f,  0.009453f }, 27.5f, 28.55f },
    { { 0.15625f,   0.078125f,  0.007813f }, 30.0f, 30.80f },
    { { 0.126563f,  0.063281f,  0.006328f }, 27.5f, 40.43f },
    { { 0.1f,       0.05f,      0.005f    }, 25.0f, 49.02f },
    { { 0.076563f,  0.038281f,  0.003828f }, 22.5f, 58.15f },
    { { 0.05625f,   0.028125f,  0.002812f }, 20.0f, 61.03f },
    { { 0.039063f,  0.019531f,  0.001953f }, 17.5f, 63.59f },
    { { 0.025f,     0.0125f,    0.00125f  }, 15.0f, 66.47f },
    { { 0.014063f,  0.007031f,  0.000703f }, 12.5f, 71.34f },
    { { 0.f,        0.f,        0.f       }, 10.0f, 72.00f }
};

static light_curve_t ex_hyper_blaster_light[] = {
	{ { 0.04f,      0.02f,      0.0f      },  5.f, 15.00f },
	{ { 0.2f,       0.15f,      0.01f     }, 15.f, 15.00f },
	{ { 0.04f,      0.02f,      0.0f      },  5.f, 15.00f },
};


static light_curve_t ex_blaster_light[] = {
	{ { 0.9f,      0.7f,      0.9f      },  5.f, 15.00f },
	{ { 0.8f,       0.65f,      0.8f		   }, 15.f, 15.00f },
	{ { 0.04f,      0.03f,      0.04f      },  5.f, 15.00f },
};

// Stock Quake II RTX blaster impact light, used when cl_blaster_color is 0.
static light_curve_t ex_blaster_light_original[] = {
	{ { 0.04f,      0.02f,      0.0f      },  5.f, 15.00f },
	{ { 0.2f,       0.15f,      0.01f     }, 15.f, 15.00f },
	{ { 0.04f,      0.02f,      0.0f      },  5.f, 15.00f },
};

static light_curve_t ex_flare_light[] = {
	{ { 1.2f,       0.75f,      0.15f     }, 10.f,  5.00f },
	{ { 1.6f,       1.0f,       0.2f      }, 10.f, 10.00f },
	{ { 1.2f,       0.75f,      0.15f     }, 10.f,  5.00f },
};

// [Q2RTX] The ETF rifle's flechette impact. It shares the ex_blaster explosion
// type, so without this it borrowed the blaster's warm white light and lit the
// wall yellow - which, next to the pale blue shards and the blue skin2 impact
// puff, looked like a different weapon had fired. Same shape and brightness as
// ex_blaster_light, just carrying the darts' colour.
static light_curve_t ex_flechette_light[] = {
	{ { 0.35f,      0.62f,      1.00f     },  5.f, 15.00f },
	{ { 0.30f,      0.55f,      0.90f     }, 15.f, 15.00f },
	{ { 0.02f,      0.03f,      0.04f     },  5.f, 15.00f },
};

static void CL_AddExplosionLight(explosion_t *ex, float phase)
{
	int curve_size;
	light_curve_t* curve;

	switch (ex->type)
	{
	case ex_hyperblaster:
		curve = ex_hyper_blaster_light;
		curve_size = LENGTH(ex_hyper_blaster_light);
		break;
	case ex_poly:
		curve = ex_poly_light;
		curve_size = LENGTH(ex_poly_light);
		break;
	case ex_blaster:
		// TE_FLECHETTE and TE_FLARE both ride ex_blaster; tent_type is what
		// tells them apart once the explosion is allocated.
		if (ex->ent.tent_type == TE_FLECHETTE) {
			curve = ex_flechette_light;
			curve_size = LENGTH(ex_flechette_light);
		} else if (cl_blaster_color->integer) {
			curve = ex_blaster_light;
			curve_size = LENGTH(ex_blaster_light);
		} else {
			curve = ex_blaster_light_original;
			curve_size = LENGTH(ex_blaster_light_original);
		}
		break;
	default:
		return;
	}

	float timeAlpha = ((float)(curve_size - 1)) * phase;
	int baseSample = (int)floorf(timeAlpha);
	baseSample = max(0, min(curve_size - 2, baseSample));

	float w1 = timeAlpha - (float)(baseSample);
	float w0 = 1.f - w1;

	light_curve_t* s0 = curve + baseSample;
	light_curve_t* s1 = curve + baseSample + 1;
	
	float offset = w0 * s0->offset + w1 * s1->offset;
	float radius = w0 * s0->radius + w1 * s1->radius;

	vec3_t origin;
	vec3_t up;
	AngleVectors(ex->ent.angles, NULL, NULL, up);
	VectorMA(ex->ent.origin, offset, up, origin);

	vec3_t color;
	VectorClear(color);
	VectorMA(color, w0, s0->color, color);
	VectorMA(color, w1, s1->color, color);

	// Under water yellow-white and stronger: the curve is orange, nearly all
	// red, and water takes red first - about 2.4 times the light gets through
	// 150 units of it.
	if (ex->underwater) {
		color[1] = color[0] * 0.8f;
		color[2] = color[0] * 0.45f;
		VectorScale(color, 1.6f * max(cl_explosion_water_light->value, 0.f), color);
	}

	V_AddSphereLight(origin, 500.f, color[0], color[1], color[2], radius);
}

static void CL_AddExplosions(void)
{
    entity_t    *ent;
    int         i;
    explosion_t *ex;
    float       frac;
    int         f;

    for (i = 0, ex = cl_explosions; i < MAX_EXPLOSIONS; i++, ex++) {
        if (ex->type == ex_free)
            continue;
		float inv_frametime = ex->frametime ? 1.f / (float)ex->frametime : BASE_1_FRAMETIME;
        frac = (cl.time - ex->start) * inv_frametime;
        f = floor(frac);

        ent = &ex->ent;

        // impact smoke drifts off the surface it came from
        if (ex->vel[0] || ex->vel[1] || ex->vel[2])
            VectorMA(ex->spawn_origin, (cl.time - ex->start) * 0.001f,
                     ex->vel, ent->origin);

        switch (ex->type) {
        case ex_mflash:
            if (f >= ex->frames - 1)
                ex->type = ex_free;
            break;
		case ex_misc:
		case ex_hyperblaster:
		case ex_blaster:
		case ex_flare:
        case ex_light:
            if (f >= ex->frames - 1) {
                ex->type = ex_free;
                break;
            }
            ent->alpha = 1.0f - frac / (ex->frames - 1);
            break;
        case ex_flash:
            if (f >= 1) {
                ex->type = ex_free;
                break;
            }
            ent->alpha = 1.0f;
            break;
        case ex_poly:
            if (f >= ex->frames - 1) {
                ex->type = ex_free;
                break;
            }

            ent->alpha = ((float)ex->frames - (float)f) / (float)ex->frames;
			ent->alpha = max(0.f, min(1.f, ent->alpha));
			ent->alpha = ent->alpha * ent->alpha * (3.f - 2.f * ent->alpha); // smoothstep

            if (f < 10) {
                ent->skinnum = (f >> 1);
                if (ent->skinnum < 0)
                    ent->skinnum = 0;
            } else {
                ent->flags |= RF_TRANSLUCENT;
                if (f < 13)
                    ent->skinnum = 5;
                else
                    ent->skinnum = 6;
            }
            break;
        case ex_poly2:
            if (f >= ex->frames - 1) {
                ex->type = ex_free;
                break;
            }

            ent->alpha = (5.0f - (float)f) / 5.0f;
            ent->skinnum = 0;
            ent->flags |= RF_TRANSLUCENT;
            break;
        default:
            break;
        }

        if (ex->type == ex_free)
            continue;

		if (CL_PathTraced())
		{
			// Flow's fire lights the scene itself (pt_flow_lighting)
			if (!(ex->flow & R_FLOW_LIT))
				CL_AddExplosionLight(ex, frac / (ex->frames - 1));
		}
		else
		{
        if (ex->light)
            V_AddLight(ent->origin, ex->light * ent->alpha,
                       ex->lightcolor[0], ex->lightcolor[1], ex->lightcolor[2]);
		}

        if (ex->type == ex_mflash) {
            VectorCopy(ent->origin, ent->oldorigin);

            // The flash models are a single frame. The generic advance below
            // would ask for frame baseframe+f+1 and oldframe baseframe+f, and
            // any attempt to keep the former in range drives the latter
            // NEGATIVE - which reads garbage vertices and speckles the screen
            // with coloured blocks. There is nothing to interpolate here.
            ent->frame = 0;
            ent->oldframe = 0;
            ent->backlerp = 0.0f;

            V_AddEntity(ent);
        } else if (ex->type != ex_light && !(ex->flow & CL_FLOW_HIDE)) {
            VectorCopy(ent->origin, ent->oldorigin);

            if (f < 0)
                f = 0;
            ent->frame = ex->baseframe + f + 1;
            ent->oldframe = ex->baseframe + f;
            ent->backlerp = 1.0f - (frac - f);

            V_AddEntity(ent);
        }
    }
}

/*
==============================================================

LASER MANAGEMENT

==============================================================
*/

#define MAX_LASERS  32

typedef struct {
    vec3_t      start;
    vec3_t      end;
    int         color;
    color_t     rgba;
    int         width;
    int         lifetime, starttime;
} laser_t;

static laser_t  cl_lasers[MAX_LASERS];

static void CL_ClearLasers(void)
{
    memset(cl_lasers, 0, sizeof(cl_lasers));
}

static laser_t *CL_AllocLaser(void)
{
    laser_t *l;
    int i;

    for (i = 0, l = cl_lasers; i < MAX_LASERS; i++, l++) {
        if (cl.time - l->starttime >= l->lifetime) {
            memset(l, 0, sizeof(*l));
            l->starttime = cl.time;
            return l;
        }
    }

    return NULL;
}

static void CL_AddLasers(void)
{
    laser_t     *l;
    entity_t    ent;
    int         i;
    int         time;

    memset(&ent, 0, sizeof(ent));

    for (i = 0, l = cl_lasers; i < MAX_LASERS; i++, l++) {
        time = l->lifetime - (cl.time - l->starttime);
        if (time < 0) {
            continue;
        }

        if (l->color == -1) {
            ent.rgba = l->rgba;
            ent.alpha = (float)time / (float)l->lifetime;
        } else {
            ent.alpha = 0.30f;
        }

        ent.skinnum = l->color;
        ent.flags = RF_TRANSLUCENT | RF_BEAM;
        VectorCopy(l->start, ent.origin);
        VectorCopy(l->end, ent.oldorigin);
        ent.frame = l->width;

        V_AddEntity(&ent);
    }
}

static void CL_ParseLaser(int colors)
{
    laser_t *l;

    l = CL_AllocLaser();
    if (!l)
        return;

    VectorCopy(te.pos1, l->start);
    VectorCopy(te.pos2, l->end);
    l->lifetime = 100;
    l->color = (colors >> ((Q_rand() % 4) * 8)) & 0xff;
    l->width = 4;
}

/*
==============================================================

BEAM MANAGEMENT

==============================================================
*/

#define MAX_BEAMS   32

typedef struct {
    int         entity;
    int         dest_entity;
    qhandle_t   model;
    int         endtime;
    vec3_t      offset;
    vec3_t      start, end;
    // [Q2RTX] Length of the server's trace, muzzle to impact. `end` is a world
    // point from the server frame that spawned this beam, and it goes stale the
    // moment you turn or strafe; the RANGE does not, so it is what the
    // first-person beam gets rebuilt from every frame. See CL_AddPlayerBeams.
    float       range;
} beam_t;

static beam_t   cl_beams[MAX_BEAMS];
static beam_t   cl_playerbeams[MAX_BEAMS];

static void CL_ClearBeams(void)
{
    memset(cl_beams, 0, sizeof(cl_beams));
    memset(cl_playerbeams, 0, sizeof(cl_playerbeams));
}

static void CL_ParseBeam(qhandle_t model)
{
    beam_t  *b;
    int     i;

// override any beam with the same source AND destination entities
    for (i = 0, b = cl_beams; i < MAX_BEAMS; i++, b++)
        if (b->entity == te.entity1 && b->dest_entity == te.entity2)
            goto override;

// find a free beam
    for (i = 0, b = cl_beams; i < MAX_BEAMS; i++, b++) {
        if (!b->model || b->endtime < cl.time) {
override:
            b->entity = te.entity1;
            b->dest_entity = te.entity2;
            b->model = model;
            b->endtime = cl.time + 200;
            VectorCopy(te.pos1, b->start);
            VectorCopy(te.pos2, b->end);
            VectorCopy(te.offset, b->offset);
            return;
        }
    }
}

// Is (entnum) drawing a Quake bolt (TE_Q1_LIGHTNING1/2/3, TE_Q1_BEAM) now?
// See cl_q1_flash_dl.
static bool CL_Q1EntityHasBolt(int entnum)
{
    const beam_t *b = cl_beams;

    for (int i = 0; i < MAX_BEAMS; i++, b++) {
        if (!b->model || b->endtime < cl.time || b->entity != entnum)
            continue;
        for (int k = 0; k < q_countof(cl_q1_bolt); k++)
            if (cl_q1_bolt[k] && b->model == cl_q1_bolt[k])
                return true;
    }
    return false;
}

static void CL_ParsePlayerBeam(qhandle_t model)
{
    beam_t  *b;
    int     i;

// override any beam with the same entity
    for (i = 0, b = cl_playerbeams; i < MAX_BEAMS; i++, b++) {
        if (b->entity == te.entity1) {
            b->entity = te.entity1;
            b->model = model;
            b->endtime = cl.time + 200;
            VectorCopy(te.pos1, b->start);
            VectorCopy(te.pos2, b->end);
            VectorCopy(te.offset, b->offset);
            // [Q2RTX] Capture the trace length NOW - b->start is overwritten
            // with the view gun position on the first draw of your own beam.
            b->range = Distance(te.pos2, te.pos1);
            return;
        }
    }

// find a free beam
    for (i = 0, b = cl_playerbeams; i < MAX_BEAMS; i++, b++) {
        if (!b->model || b->endtime < cl.time) {
            b->entity = te.entity1;
            b->model = model;
            b->endtime = cl.time + 100;     // PMM - this needs to be 100 to prevent multiple heatbeams
            VectorCopy(te.pos1, b->start);
            VectorCopy(te.pos2, b->end);
            VectorCopy(te.offset, b->offset);
            b->range = Distance(te.pos2, te.pos1);
            return;
        }
    }

}

/*
=================
CL_AddBeams
=================
*/
static void CL_AddBeams(void)
{
    int         i, j;
    beam_t      *b;
    vec3_t      dist, org;
    float       d;
    entity_t    ent;
    vec3_t      angles;
    float       len, steps;
    float       model_length;

// update beams
    for (i = 0, b = cl_beams; i < MAX_BEAMS; i++, b++) {
        if (!b->model || b->endtime < cl.time)
            continue;

        const bool q1_bolt = b->model == cl_q1_bolt[0] || b->model == cl_q1_bolt[1] ||
                             b->model == cl_q1_bolt[2] || b->model == cl_q1_bolt[3];

        // a Quake player's bolt leaves the muzzle of the gun he is drawn with
        // (entities.c CL_Q1BoltStart), not the middle of him
        if (!q1_bolt || !CL_Q1BoltStart(b->entity, org)) {
            // if coming from the player, update the start position
            if (b->entity == cl.frame.clientNum + 1)
                VectorAdd(cl.playerEntityOrigin, b->offset, org);
            else
                VectorAdd(b->start, b->offset, org);
        }

        // calculate pitch and yaw
        VectorSubtract(b->end, org, dist);
        vectoangles2(dist, angles);

        // add new entities for the beams
        d = VectorNormalize(dist);
        if (b->model == cl_mod_lightning) {
            model_length = 35.0f;
            d -= 20.0f; // correction so it doesn't end in middle of tesla
        } else {
            model_length = 30.0f;
        }
        steps = ceilf(d / model_length);
        len = steps > 1 ? (d - model_length) / (steps - 1) : 0;

        memset(&ent, 0, sizeof(ent));
        ent.model = b->model;

        // PMM - special case for lightning model .. if the real length is shorter than the model,
        // flip it around & draw it from the end to the start.  This prevents the model from going
        // through the tesla mine (instead it goes through the target)
        if ((b->model == cl_mod_lightning) && (d <= model_length)) {
            VectorCopy(b->end, ent.origin);
            ent.flags = RF_FULLBRIGHT;
            ent.angles[0] = angles[0];
            ent.angles[1] = angles[1];
            ent.angles[2] = CL_FrameRand(i << 10) % 360;
            V_AddEntity(&ent);
            continue;
        }

        // per-segment salt: stable while paused, see CL_FrameRand
        int seg = 0;
        while (d > 0) {
            VectorCopy(org, ent.origin);
            if (b->model == cl_mod_lightning) {
                ent.flags = RF_FULLBRIGHT;
                ent.angles[0] = -angles[0];
                ent.angles[1] = angles[1] + 180.0f;
                ent.angles[2] = CL_FrameRand((i << 10) + seg++) % 360;
            } else {
                ent.angles[0] = angles[0];
                ent.angles[1] = angles[1];
                ent.angles[2] = CL_FrameRand((i << 10) + seg++) % 360;
                // Quake 1's bolts are all light, as its palette's fullbrights drew them
                if (q1_bolt)
                    ent.flags = RF_FULLBRIGHT;
            }

            V_AddEntity(&ent);

            for (j = 0; j < 3; j++)
                org[j] += dist[j] * len;
            d -= model_length;
        }
    }
}


/*
=================
CL_EmitBeamChain

Lay one chain of beam segments from `org` along `dist` (which it normalises).
`extra_flags` is how the two chains of your own beam are kept apart - see
CL_AddPlayerBeams.
=================
*/
static void CL_EmitBeamChain(qhandle_t model, const vec3_t org_in,
                             const vec3_t dist_in, const vec3_t angles,
                             int framenum, int extra_flags)
{
    entity_t    ent;
    vec3_t      org, dist;
    float       d, len, steps, model_length;
    int         j;

    VectorCopy(org_in, org);
    VectorCopy(dist_in, dist);

    d = VectorNormalize(dist);
    model_length = 32.0f;
    steps = ceilf(d / model_length);
    if (steps < 2)
        steps = 2;
    len = (d - model_length) / (steps - 1);

    memset(&ent, 0, sizeof(ent));
    ent.model = model;
    ent.frame = framenum;
    ent.flags = RF_FULLBRIGHT | extra_flags;
    ent.angles[0] = -angles[0];
    ent.angles[1] = angles[1] + 180.0f;
    ent.angles[2] = cl.time % 360;

    while (d > 0) {
        VectorCopy(org, ent.origin);

        V_AddEntity(&ent);

        for (j = 0; j < 3; j++)
            org[j] += dist[j] * len;
        d -= model_length;
    }
}

/*
=================
CL_EmitBeamPiece

The part of a beam chain from `a` to `b` units along org + dist, the rest of
it being Flow's gas (CL_FlowHeatbeam). A piece shorter than one 32-unit
segment is drawn as one: back from `b` when that is the end of the beam - it
must not poke out past what the beam hits - and on from `a` otherwise, either
way into the gas.
=================
*/
static void CL_EmitBeamPiece(qhandle_t model, const vec3_t org, const vec3_t dist,
                             const vec3_t angles, int framenum, int extra_flags,
                             float a, float b)
{
    vec3_t      dir, piece_org, piece_dist;
    float       length = VectorLength(dist);

    a = max(a, 0.0f);
    b = min(b, length);
    if (length < 1.0f || b - a < 1.0f)
        return;

    if (b - a < 32.0f) {
        if (b >= length - 0.5f)
            a = max(b - 32.0f, 0.0f);
        else
            b = min(a + 32.0f, length);
    }

    VectorScale(dist, 1.0f / length, dir);
    VectorMA(org, a, dir, piece_org);
    VectorScale(dir, b - a, piece_dist);
    CL_EmitBeamChain(model, piece_org, piece_dist, angles, framenum, extra_flags);
}

/*
=================
FIRE FROM THE PLASMA BEAM

With cl_flow_heatbeam_fire 1 the Flow plasma beam sets alight what it hits
(Matt, 11-12), in place of its hot spot: "where the plasma beam is hitting I
want it to make it look like it's bursting into flames"; what it hits that
can take damage "bursting into flames like the palm tree"; and the gibs it
blows off "little fires on them that go out into smoke". All of it
NVIDIA Flow fire (R_FLOW_BURN, flow_burn_spheres in vkpt/flow.c) - what is
left once nothing feeds it rises and cools into smoke on its own.

  - A wall: a little fire where the beam hits, in a box
    cl_flow_heatbeam_fire_size each way, its centre 0.6 of that off the wall
    along the wall's normal (back along the beam with no wall found), keyed
    by the beam (FLOW_BURN_IMPACT + its slot), with hearts
    cl_flow_heatbeam_fire_core of each flame. Swept along a wall, it fills
    the way it went; what it leaves goes out.
  - Something with a box that can be hurt - a monster, a player, a corpse,
    a barrel: the server's trace stopped on its box, so it is found again by
    a trace through the beam's end that takes boxes (CL_FlowBurnTarget). It
    burns over the top half of its box (Matt, 11-12: "only roughly the top
    half of the model, not the entire model"), from where it is drawn, while
    the beam is on it, then dies down over cl_flow_burn_after seconds.
  - A gib that turns up within 32 units of the box of something burning that
    the beam was on in the last half second (CL_FlowBurnNewGib, when the gib
    first appears): it burns, full for the first 40% of cl_flow_gib_burn,
    then dies down. A monster's head turned into a gib is the same entity
    and burns on as it was. Nothing on the server knows: any server's gibs.
    A corpse has no box here (the server sends the dead as not solid), so it
    is not a target. Its body does not burn - the hot spot where the beam
    stops on it, as without fire (Matt, 11-12: "I just want the gibs to
    catch on fire") - and its gibs are the ones that turn up within
    FLOW_GIB_REACH of where a beam was hitting in the last half second.

Not from the mirror's copy of your own beam, which would be a second fire;
not within 32 units of the view. Burning things are kept by entity number,
MAX_FLOW_BURNS of them, the oldest giving way.
=================
*/
#define MAX_FLOW_BURNS      64
#define FLOW_BURN_IMPACT    0x10000     // the beams' own fires' keys, past any entity number
#define FLOW_BURN_SLACK     100         // ms a target counts as still hit after the beam was last on it

typedef struct {
    int     number;     // the entity on fire, 0 = none
    int     model;      // a gib: its model index, so its number taken by
                        // something new does not burn on; 0 for a target
    int     hit;        // cl.time the beam was last on it; 0 for a gib
    int     start;      // cl.time it caught
    int     out;        // cl.time it has gone out by
    bool    smoke;      // smoking, no flame: a gib the railgun blew off
    vec3_t  mins, maxs; // its box where it was the last time the beam was on it
} cl_flow_burn_t;

static cl_flow_burn_t   cl_flow_burns[MAX_FLOW_BURNS];

/* Where each beam has been hitting (CL_FlowBeamFire), for CL_FlowBurnNewGib: a
   corpse has no box on the client - the server sends a dead monster as not
   solid (SV_LinkEdict, SVF_DEADMONSTER) - so the trace that finds a target
   never finds one, and a corpse the beam gibbed threw gibs that did not burn,
   where a live monster's did (Matt, 11-12). Kept by beam, the oldest giving
   way. */
#define MAX_FLOW_BEAM_ENDS  16
#define FLOW_GIB_REACH      48          // units from where a beam hit that its gibs turn up

typedef struct {
    int     key;        // the beam's slot + 1, 0 = none
    int     time;       // cl.time it was last there
    vec3_t  end;
} cl_flow_beam_end_t;

static cl_flow_beam_end_t   cl_flow_beam_ends[MAX_FLOW_BEAM_ENDS];

/*
=================
GIBS FROM EXPLOSIONS AND THE RAILGUN

cl_flow_gib_effects 1 (Matt, 11-12): when a rocket or grenade gibs something,
"randomly sometimes have the meat chunks catch on fire (not every gib every
time)" - each gib cl_flow_gib_fire_chance of the time, burning as the plasma
beam's gibs do (cl_flow_gib_burn) - and when the railgun does, "have the meat
gibs smoke a little bit": a wisp off each, no flame, for cl_flow_gib_smoke
seconds (R_FLOW_BURN with smoke_only, flow_burn_spheres in vkpt/flow.c).

Nothing from the server says what gibbed what, so it goes by place and time:
a gib that turns up within FLOW_GIB_WINDOW ms of an explosion - a rocket's,
a grenade's, TE_EXPLOSION1/2 and kin (a barrel), the phalanx's; not under
water - within FLOW_GIB_BLAST_REACH of it, or of a rail within
FLOW_GIB_RAIL_REACH of its line. A frame's entities come before its temp
entities in the packet, so it is matched both ways round: the gib looks back
for the explosion (CL_FlowGibSeen), the explosion for the gib
(CL_FlowGibEvent). A monster's head is the monster's own entity turned into a
gib (ThrowHead), seen when its model changes with EF_GIB on. Any other gib
that turns up there then - a shotgun's - counts too. Worked out, not seen.
=================
*/
#define MAX_FLOW_GIB_EVENTS     16
#define MAX_FLOW_NEW_GIBS       64
#define FLOW_GIB_WINDOW         250     // ms
#define FLOW_GIB_BLAST_REACH    224     // units: a grenade's 160 of splash and a body's size
#define FLOW_GIB_RAIL_REACH     64      // units: a body's size and a frame's flight

typedef struct {
    bool    used;
    bool    rail;
    int     time;       // cl.time
    vec3_t  a, b;       // an explosion at `a`; a rail from `a` to `b`
} cl_flow_gib_event_t;

typedef struct {
    int     number;     // 0 = none
    int     model;
    int     time;       // cl.time it turned up
    vec3_t  origin;
} cl_flow_new_gib_t;

static cl_flow_gib_event_t  cl_flow_gib_events[MAX_FLOW_GIB_EVENTS];
static cl_flow_new_gib_t    cl_flow_new_gibs[MAX_FLOW_NEW_GIBS];
static unsigned             cl_flow_gib_event_next, cl_flow_new_gib_next;

static void CL_ClearFlowBurns(void)
{
    memset(cl_flow_burns, 0, sizeof(cl_flow_burns));
    memset(cl_flow_beam_ends, 0, sizeof(cl_flow_beam_ends));
    memset(cl_flow_gib_events, 0, sizeof(cl_flow_gib_events));
    memset(cl_flow_new_gibs, 0, sizeof(cl_flow_new_gibs));
}

static void CL_FlowBeamEnd(int key, const vec3_t end)
{
    cl_flow_beam_end_t  *e, *slot = NULL;
    int                 i;

    for (i = 0, e = cl_flow_beam_ends; i < MAX_FLOW_BEAM_ENDS; i++, e++) {
        if (e->key == key + 1) {
            slot = e;
            break;
        }
        if (!slot || e->time < slot->time)
            slot = e;
    }
    slot->key = key + 1;
    slot->time = cl.time;
    VectorCopy(end, slot->end);
}

// Entity `number`'s burning, or with `add` a new one for it - a free slot, or
// failing that the one going out soonest. NULL when it is not burning.
static cl_flow_burn_t *CL_FlowBurnFind(int number, bool add)
{
    cl_flow_burn_t  *b, *free_slot = NULL, *soonest = NULL;
    int             i;

    for (i = 0, b = cl_flow_burns; i < MAX_FLOW_BURNS; i++, b++) {
        const bool burning = b->number && cl.time < b->out;

        if (burning && b->number == number)
            return b;
        if (!burning) {
            if (!free_slot)
                free_slot = b;
        } else if (!soonest || b->out < soonest->out) {
            soonest = b;
        }
    }
    if (!add)
        return NULL;

    b = free_slot ? free_slot : soonest;
    memset(b, 0, sizeof(*b));
    b->number = number;
    b->start = cl.time;
    return b;
}

// How hot it burns, 0 to 1 (R_FLOW_BURN's scale).
static float CL_FlowBurnHeat(const cl_flow_burn_t *b)
{
    if (b->hit) {
        const int since = cl.time - b->hit - FLOW_BURN_SLACK;
        const int fade = b->out - b->hit - FLOW_BURN_SLACK;

        if (since <= 0)
            return 1.0f;
        return fade > 0 ? 1.0f - (float)since / fade : 0.0f;
    } else {
        const int length = b->out - b->start;
        const float f = length > 0 ? (float)(cl.time - b->start) / length : 1.0f;

        return f < 0.4f ? 1.0f : 1.0f - (f - 0.4f) / 0.6f;
    }
}

// The beam is on `cent` this frame.
static void CL_FlowBurnTarget(const centity_t *cent)
{
    cl_flow_burn_t  *b = CL_FlowBurnFind(cent->current.number, true);

    b->hit = cl.time;
    b->model = 0;
    b->smoke = false;
    b->out = cl.time + FLOW_BURN_SLACK + (int)(1000 * max(cl_flow_burn_after->value, 0.0f));
    VectorAdd(cent->current.origin, cent->mins, b->mins);
    VectorAdd(cent->current.origin, cent->maxs, b->maxs);
}

// Gib `number` (model `model`) set alight, or with `smoke` smoking. Not if it
// burns already, or smokes and only smoke is asked for; fire takes over from
// smoke.
static void CL_FlowGibLight(int number, int model, bool smoke)
{
    cl_flow_burn_t  *b = CL_FlowBurnFind(number, false);

    if (b && (smoke || !b->smoke))
        return;

    b = CL_FlowBurnFind(number, true);
    b->hit = 0;
    b->model = model;
    b->smoke = smoke;
    b->start = cl.time;
    b->out = cl.time + (int)(1000 * max(smoke ? cl_flow_gib_smoke->value : cl_flow_gib_burn->value, 0.0f));
}

static bool CL_FlowGibRecent(int time)
{
    return (unsigned)(cl.time - time) <= FLOW_GIB_WINDOW;
}

// Whether a gib at `origin` came from `ev`, by place.
static bool CL_FlowGibNear(const cl_flow_gib_event_t *ev, const vec3_t origin)
{
    vec3_t  ab, ao, nearest;
    float   len2, t;

    if (!ev->rail)
        return Distance(origin, ev->a) <= FLOW_GIB_BLAST_REACH;

    VectorSubtract(ev->b, ev->a, ab);
    VectorSubtract(origin, ev->a, ao);
    len2 = DotProduct(ab, ab);
    t = len2 > 0 ? DotProduct(ao, ab) / len2 : 0;
    t = min(max(t, 0.0f), 1.0f);
    VectorMA(ev->a, t, ab, nearest);
    return Distance(origin, nearest) <= FLOW_GIB_RAIL_REACH;
}

// What `ev` does to a gib it threw: a rail's smokes; an explosion's catches
// fire cl_flow_gib_fire_chance of the time.
static void CL_FlowGibHit(int number, int model, const cl_flow_gib_event_t *ev)
{
    if (ev->rail)
        CL_FlowGibLight(number, model, true);
    else if (frand() < Cvar_ClampValue(cl_flow_gib_fire_chance, 0, 1))
        CL_FlowGibLight(number, model, false);
}

// A gib has turned up: kept for the explosions and rails still to be parsed
// this frame, and matched against those already seen.
static void CL_FlowGibSeen(int number, int model, const vec3_t origin)
{
    cl_flow_new_gib_t   *g = &cl_flow_new_gibs[cl_flow_new_gib_next++ % MAX_FLOW_NEW_GIBS];
    int                 i;

    g->number = number;
    g->model = model;
    g->time = cl.time;
    VectorCopy(origin, g->origin);

    for (i = 0; i < MAX_FLOW_GIB_EVENTS; i++) {
        const cl_flow_gib_event_t *ev = &cl_flow_gib_events[i];
        if (ev->used && CL_FlowGibRecent(ev->time) && CL_FlowGibNear(ev, origin))
            CL_FlowGibHit(number, model, ev);
    }
}

// An explosion at `a`, or with `rail` a rail from `a` to `b` (CL_ParseTEnt):
// kept for the gibs still to turn up, and matched against those that have.
static void CL_FlowGibEvent(bool rail, const vec3_t a, const vec3_t b)
{
    cl_flow_gib_event_t *ev;
    int                 i;

    if (!cl_flow_gib_effects->integer || !R_FlowEmit)
        return;

    ev = &cl_flow_gib_events[cl_flow_gib_event_next++ % MAX_FLOW_GIB_EVENTS];
    ev->used = true;
    ev->rail = rail;
    ev->time = cl.time;
    VectorCopy(a, ev->a);
    VectorCopy(b, ev->b);

    for (i = 0; i < MAX_FLOW_NEW_GIBS; i++) {
        const cl_flow_new_gib_t *g = &cl_flow_new_gibs[i];
        if (g->number && CL_FlowGibRecent(g->time) && CL_FlowGibNear(ev, g->origin))
            CL_FlowGibHit(g->number, g->model, ev);
    }
}

/*
=================
CL_FlowBurnNewGib

A gib that has just turned up at `origin` (parse_entity_update) - or with
`turned`, a monster that has just turned into one, its head: for
cl_flow_gib_effects, matched against the explosions and rails about it
(CL_FlowGibSeen). And alight, if it came off something the beam has had on
fire in the last half second - or turned up within FLOW_GIB_REACH of where a
beam was hitting then, which is how a corpse's gibs are found
(cl_flow_beam_ends). Not a head: it burns on as the monster was.
=================
*/
void CL_FlowBurnNewGib(const entity_state_t *state, const vec3_t origin, bool turned)
{
    cl_flow_burn_t  *b, *gib;
    int             i, j;
    bool            near = false;

    if (!R_FlowEmit)
        return;

    if (cl_flow_gib_effects->integer)
        CL_FlowGibSeen(state->number, state->modelindex, origin);

    if (turned || !cl_flow_heatbeam_fire->integer)
        return;

    for (i = 0, b = cl_flow_burns; i < MAX_FLOW_BURNS && !near; i++, b++) {
        if (!b->number || !b->hit || cl.time - b->hit > 500)
            continue;
        for (j = 0; j < 3; j++) {
            if (origin[j] < b->mins[j] - 32 || origin[j] > b->maxs[j] + 32)
                break;
        }
        near = j == 3;
    }
    for (i = 0; i < MAX_FLOW_BEAM_ENDS && !near; i++) {
        const cl_flow_beam_end_t *e = &cl_flow_beam_ends[i];
        near = e->key && cl.time - e->time <= 500 && Distance(origin, e->end) <= FLOW_GIB_REACH;
    }
    if (!near)
        return;

    gib = CL_FlowBurnFind(state->number, true);
    gib->hit = 0;
    gib->model = state->modelindex;
    gib->smoke = false;
    gib->start = cl.time;
    gib->out = cl.time + (int)(1000 * max(cl_flow_gib_burn->value, 0.0f));
}

// The top of the water or slime over `origin`, which is in it, into `surface`:
// up 16 units at a time, then halved down to half a unit. False with 512
// units of it over `origin`, or a roof on it (an underwater tunnel).
static bool CL_FlowWaterSurface(const vec3_t origin, vec3_t surface)
{
    const int   wet = CONTENTS_WATER | CONTENTS_SLIME;
    float       in = 0, out;
    vec3_t      p;
    int         i;

    VectorCopy(origin, p);
    for (i = 1; i <= 32; i++) {
        p[2] = origin[2] + 16 * i;
        if (!(CL_PointContents(p) & wet))
            break;
        in = 16 * i;
    }
    if (i > 32 || (CL_PointContents(p) & MASK_SOLID))
        return false;
    out = 16 * i;
    for (i = 0; i < 5; i++) {
        const float mid = 0.5f * (in + out);
        p[2] = origin[2] + mid;
        if (CL_PointContents(p) & wet)
            in = mid;
        else
            out = mid;
    }
    VectorCopy(origin, surface);
    surface[2] += out;
    return true;
}

/*
=================
CL_FlowBurnEntity

Entity `cent`, drawn at `origin` this frame (CL_AddPacketEntities): its fire,
or its smoke, if it is burning. Over the top half of its box, or one 4 units
each way for what has none - a gib, which is not solid.

A gib in water or slime, with cl_flow_gib_douse - or a monster's head, which
burns on as its monster did - goes out at once, into smoke for
cl_flow_gib_smoke seconds, as a rail's gib smokes (Matt, 11-25: "when gibs
are on fire if they land in water or slime can that immediately put out the
fire and change it to just smoke"). Not in lava. Its smoke - a rail's gib's
too - comes off the surface over it, in a box 4 units each way just above it,
not up through the water; none when that is more than 512 units up or under a
roof. Not what the beam is on, which it sets alight again each frame. The
flame it had already put out in Flow burns off on its own, a third of a
second. Worked out, not seen.
=================
*/
void CL_FlowBurnEntity(const centity_t *cent, const vec3_t origin)
{
    cl_flow_burn_t  *b;
    vec3_t          at;
    float           heat;
    int             j;
    bool            wet;

    if ((!cl_flow_heatbeam_fire->integer && !cl_flow_gib_effects->integer) || !R_FlowEmit)
        return;

    b = CL_FlowBurnFind(cent->current.number, false);
    if (!b || (b->model && b->model != cent->current.modelindex))
        return;

    VectorCopy(origin, at);
    wet = cl_flow_gib_douse->integer && (b->model || (cent->current.effects & EF_GIB))
        && !(b->hit && cl.time - b->hit <= FLOW_BURN_SLACK)
        && (CL_PointContents(origin) & (CONTENTS_WATER | CONTENTS_SLIME));
    if (wet) {
        if (!b->smoke) {
            b->hit = 0;
            b->model = cent->current.modelindex;
            b->smoke = true;
            b->start = cl.time;
            b->out = cl.time + (int)(1000 * max(cl_flow_gib_smoke->value, 0.0f));
        }
        if (!CL_FlowWaterSurface(origin, at))
            return;
        at[2] += 4;
    }

    heat = CL_FlowBurnHeat(b);
    if (heat <= 0)
        return;

    r_flow_emit_t emit = {
        .kind = R_FLOW_BURN,
        .style = R_FLOW_FIRE,
        .scale = max(heat, 0.01f),
        .key = cent->current.number,
        .smoke_only = b->smoke,
    };
    if (!wet && cent->current.solid && cent->current.solid != PACKED_BSP) {
        VectorAdd(origin, cent->mins, emit.origin);
        VectorAdd(origin, cent->maxs, emit.end);
        emit.origin[2] += 0.5f * (cent->maxs[2] - cent->mins[2]);
    } else {
        for (j = 0; j < 3; j++) {
            emit.origin[j] = at[j] - 4;
            emit.end[j] = at[j] + 4;
        }
    }
    R_FlowEmit(&emit);
}

// What the plasma beam stopped on at `end`, coming along the unit `dir`, short
// of a wall: something with a box that can be hurt, found by a trace that
// takes boxes. NULL for a corpse, which the server sends as not solid.
static centity_t *CL_FlowBeamTarget(const vec3_t end, const vec3_t dir)
{
    vec3_t      a, b;
    trace_t     tr;
    centity_t   *cent;

    VectorMA(end, -16, dir, a);
    VectorMA(end, 16, dir, b);
    tr = CL_TracePoint(a, b, MASK_SHOT, true);
    cent = CL_TraceHitEntity(&tr);
    if (cent && cent->current.solid && cent->current.solid != PACKED_BSP)
        return cent;
    return NULL;
}

// The plasma beam in slot `key` burns what it hits at `end`, coming along
// the unit `dir`: `target` (CL_FlowBeamTarget); or the world, or a brush
// model, facing `normal` (zero when the trace started in it); or, with
// neither, nothing - a corpse, whose body does not burn (Matt, 11-12: "I
// don't think the body needs to catch on fire. I just want the gibs to catch
// on fire"), only the gibs it throws (cl_flow_beam_ends).
static void CL_FlowBeamFire(int key, const vec3_t end, const vec3_t dir, const vec3_t normal,
                            centity_t *target)
{
    vec3_t      centre;
    float       half;
    int         j;

    if (Distance(end, cl.refdef.vieworg) < 32)
        return;

    CL_FlowBeamEnd(key, end);

    if (target) {
        CL_FlowBurnTarget(target);
        return;
    }
    if (!normal)
        return;

    // a wall. Off it along its normal, so a beam coming in low along a floor
    // does not set the fire down a box's length back along itself.
    half = Cvar_ClampValue(cl_flow_heatbeam_fire_size, 1, 64);
    if (normal && DotProduct(normal, normal) > 0.5f)
        VectorMA(end, 0.6f * half, normal, centre);
    else
        VectorMA(end, -half, dir, centre);

    r_flow_emit_t emit = {
        .kind = R_FLOW_BURN,
        .style = R_FLOW_FIRE,
        .scale = 1.0f,
        .key = FLOW_BURN_IMPACT + key,
        .core = Cvar_ClampValue(cl_flow_heatbeam_fire_core, 0, 1),
        .beam_fire = true,
    };
    for (j = 0; j < 3; j++) {
        emit.origin[j] = centre[j] - half;
        emit.end[j] = centre[j] + half;
    }
    R_FlowEmit(&emit);
}

/*
=================
CL_FlowHeatbeamLit

Whether the plasma beam lights the scene itself: Flow draws it
(cl_flow_heatbeam) and the renderer casts its light along the gas and from the
fire it starts (pt_flow_heatbeam_light, with pt_flow_lighting - see
vkpt_flow_beam_lights and flow_burn_light in vkpt/flow.c). Then the beam's
muzzle flashes - yours (MZ_HEATBEAM) and the Widows' - put up no light and no
flash, so that all of its light is the beam's and its fire's (Matt, 11-12).
Read from the settings, not from whether Flow took this beam: the flash is
parsed before the beam is drawn in the frame it comes on. So a beam Flow
turns away for want of room (pt_flow_heatbeam_budget) has no light at all.
=================
*/
bool CL_FlowHeatbeamLit(void)
{
    cvar_t  *var;

    if (!CL_PathTraced() || !cl_flow_heatbeam->integer || !R_FlowEmit)
        return false;

    // the renderer's, registered when it starts
    var = Cvar_FindVar("flow_available");
    if (!var || !var->integer)
        return false;
    var = Cvar_FindVar("pt_flow_lighting");
    if (!var || !var->integer)
        return false;
    // set with the beam's fire (cl_flow_heatbeam_fire_changed)
    var = Cvar_FindVar("pt_flow_heatbeam_light");
    if (!var || var->integer <= 0)
        return false;
    var = Cvar_FindVar("pt_flow_heatbeam_light_power");
    return var && var->value > 0;
}

/*
=================
CL_FlowHeatbeam

The plasma beam by NVIDIA Flow (cl_flow_heatbeam): a core of hot gas in place
of the beam's model, yellow rings of glowing gas running out along it in place
of CL_Heatbeam's particles, and a hot spot burning off smoke where it hits
(flow_heatbeam in vkpt/flow.c) - or with cl_flow_heatbeam_fire, what it hits
set alight (CL_FlowBeamFire). Given every frame the beam is on, by its slot.
Your own in first person is given twice, as its model is drawn twice: down
the view chain for the camera and for glass (`view` R_FLOW_VIEW_FIRST_PERSON),
and along the world chain, from the gun your body holds, for mirrors
(R_FLOW_VIEW_MIRROR) - each on a layer of its own that only those rays see.
The gas was one volume for every view, and the mirror showed the old model
(Matt, 11-09: "the reflected effect is the old non flow effect").

`stretch` is set to where along start - end the core is, in units from
`start`: no more than pt_flow_heatbeam_length of the beam, the part nearest
the view, and none right by the view. The caller draws the model past it,
and nothing short of it. False when Flow does not take it - missing,
switched off, or its gas filling too much of the grid
(pt_flow_heatbeam_budget) - and the model and the rings go instead.
=================
*/
static bool CL_FlowHeatbeam(int key, const vec3_t start, const vec3_t end, float range,
                            float stretch[2], int view)
{
    vec3_t      dir, back, past, normal;
    trace_t     tr;
    centity_t   *target = NULL;
    bool        wall = false, fire, corpse, drawn;

    stretch[0] = stretch[1] = 0;
    if (!cl_flow_heatbeam->integer || !R_FlowEmit)
        return false;

    r_flow_emit_t emit = {
        .kind = R_FLOW_BEAM,
        .style = R_FLOW_HEATBEAM,
        .scale = 1.0f,
        .key = key,
        .stretch = stretch,
        .view = view,
    };
    VectorCopy(start, emit.origin);
    VectorCopy(end, emit.end);

    // What it burns: a wall at its end that is not the sky - or, nothing
    // solid there, a monster or a player, the server's trace having stopped
    // short of the beam's 8192 units.
    VectorSubtract(end, start, dir);
    if (VectorNormalize(dir) > 1.0f) {
        VectorMA(end, -8.0f, dir, back);
        VectorMA(end, 8.0f, dir, past);
        tr = CL_TracePoint(back, past, MASK_SOLID, false);
        if (tr.fraction < 1.0f || tr.startsolid) {
            emit.hit = !(tr.surface && (tr.surface->flags & SURF_SKY));
            wall = emit.hit;
            if (tr.startsolid)
                VectorClear(normal);
            else
                VectorCopy(tr.plane.normal, normal);
        } else {
            emit.hit = range > 0 && range < 8000;
        }
    }

    // Fire where it hits instead of the hot spot (cl_flow_heatbeam_fire) -
    // once a beam, so not from the mirror's copy of your own.
    fire = cl_flow_heatbeam_fire->integer && emit.hit;
    if (fire && !wall)
        target = CL_FlowBeamTarget(end, dir);
    // Stopped short of a wall on nothing found: a corpse. The hot spot there,
    // as without fire, not the wall's fire on its body (CL_FlowBeamFire).
    corpse = fire && !wall && !target;
    if (fire && !corpse)
        emit.hit = false;

    drawn = R_FlowEmit(&emit) & R_FLOW_DRAWN;
    if (drawn && fire && view != R_FLOW_VIEW_MIRROR)
        CL_FlowBeamFire(key, end, dir, wall ? normal : NULL, target);
    return drawn;
}

/*
=================
CL_AddPlayerBeams

Draw player locked beams. Currently only used by the plasma beam.
=================
*/
static void CL_AddPlayerBeams(void)
{
    int         i, j;
    beam_t      *b;
    vec3_t      dist, org;
    float       d;
    entity_t    ent;
    vec3_t      angles;
    float       len, steps;
    int         framenum;
    float       hand_multiplier;
    bool        view_chain;
    bool        ring_split;
    bool        flow_drawn;     // the beam and its rings are Flow's gas (CL_FlowHeatbeam)...
    float       stretch[2];     // ...the beam from stretch[0] to stretch[1] along org + dist
    vec3_t      aim_end, flow_end, flow_org;
    player_state_t  *ps, *ops;

    if (info_hand->integer == 2)
        hand_multiplier = 0;
    else if (info_hand->integer == 1)
        hand_multiplier = -1;
    else
        hand_multiplier = 1;

// update beams
    for (i = 0, b = cl_playerbeams; i < MAX_BEAMS; i++, b++) {
        if (!b->model || b->endtime < cl.time)
            continue;

        // Your own beam in first person needs TWO chains. The view-derived one
        // is the only thing that looks right down the barrel - it starts on the
        // gun and leans onto its axis - but it sits at eye level, so in a
        // mirror it comes out of your face. The world chain is the opposite.
        // Each is restricted to where it belongs by its render flag; see the
        // emit calls below.
        //
        // In third person (chase cam) there is no view weapon to match, so the
        // world chain is used for everything.
        view_chain = (b->entity == cl.frame.clientNum + 1) &&
                     !cl.thirdPersonView && !cl_beam_thirdperson->integer;
        ring_split = false;
        flow_drawn = false;

        if (view_chain) {
            // set up gun position
            ps = CL_KEYPS;
            ops = CL_OLDKEYPS;

            for (j = 0; j < 3; j++)
                b->start[j] = cl.refdef.vieworg[j] + ops->gunoffset[j] +
                    CL_KEYLERPFRAC * (ps->gunoffset[j] - ops->gunoffset[j]);

            // [Q2RTX] Start the beam ON THE GUN, in the gun's own basis, so it
            // rides the sway, the kick and the wall pullback with the model
            // instead of being rebuilt beside it from the view every frame.
            // See cl_beam_muzzle_offset.
            //
            // NOTE the minus on the lateral term: the offset is written
            // "forward left up" to match cl_muzzleflash_offset, and a left
            // component is applied against -right. hand_multiplier flips it for
            // a left-handed gun, which RF_LEFTHAND mirrors in the renderer.
            vec3_t  gun_origin, gun_angles, mz;
            vec3_t  gun_forward, gun_right, gun_up;
            bool    have_gun;

            have_gun = CL_GetViewWeaponTransform(gun_origin, gun_angles);
            if (have_gun)
                AngleVectors(gun_angles, gun_forward, gun_right, gun_up);

            if (have_gun && cl_beam_muzzle_offset->string[0] &&
                sscanf(cl_beam_muzzle_offset->string, "%f %f %f",
                       &mz[0], &mz[1], &mz[2]) == 3) {
                VectorMA(gun_origin, mz[0], gun_forward, org);
                VectorMA(org, -mz[1] * hand_multiplier, gun_right, org);
                VectorMA(org, mz[2], gun_up, org);
            } else {
                VectorMA(b->start, (hand_multiplier * b->offset[0]), cl.v_right, org);
                VectorMA(org, b->offset[1], cl.v_forward, org);
                VectorMA(org, b->offset[2], cl.v_up, org);
                if (info_hand->integer == 2)
                    VectorMA(org, -1, cl.v_up, org);
            }

            // [Q2RTX] Put the ENDPOINT back on the current view ray.
            //
            // b->end is where the server's trace landed, and the server traced
            // with the angles from a usercmd that is a full round trip old. In
            // every frame since, `org` above has tracked the gun exactly and
            // b->end has not, so the drawn beam falls behind the crosshair as
            // soon as you turn fast or strafe - while CL_Heatbeam's rings,
            // which are built from cl.v_forward, stay on it. That is the split
            // you see: rings on the crosshair, beam trailing off to the side.
            //
            // Only the DIRECTION of the shot is stale; its RANGE is not. So
            // re-fire the server's trace from where the eye is now, along where
            // it is looking now, and clip it against the world so turning into
            // a near wall shortens the beam instead of pushing it through.
            // Standing still this lands on b->end exactly - it is the same
            // trace from the same place - so nothing changes when nothing moves.
            if (cl_beam_track_view->integer && b->range > 0) {
                vec3_t  eye_muzzle;
                trace_t tr;

                // Where the SERVER fires from: the eye plus the same
                // {right, forward, up} offset, which does not depend on hand.
                VectorMA(cl.refdef.vieworg, b->offset[0], cl.v_right, eye_muzzle);
                VectorMA(eye_muzzle, b->offset[1], cl.v_forward, eye_muzzle);
                VectorMA(eye_muzzle, b->offset[2], cl.v_up, eye_muzzle);
                VectorMA(eye_muzzle, b->range, cl.v_forward, aim_end);

                tr = CL_TracePoint(eye_muzzle, aim_end, MASK_SHOT, false);
                VectorCopy(tr.endpos, aim_end);
            } else {
                VectorCopy(b->end, aim_end);
            }

            // Muzzle to impact. This is the honest line and it is what the
            // beam used to be built from a second time, with a view-aligned
            // vector in between for the sparkles - the two are one vector now
            // that the rings no longer need the view basis.
            VectorSubtract(aim_end, org, dist);

            // [Q2RTX] Lean it onto the gun's axis so the shaft trails the model
            // through a spin instead of leading it. See cl_beam_follow_gun.
            if (have_gun && cl_beam_follow_gun->value > 0) {
                float follow = Cvar_ClampValue(cl_beam_follow_gun, 0, 1);

                d = VectorNormalize(dist);
                for (j = 0; j < 3; j++)
                    dist[j] += follow * (gun_forward[j] - dist[j]);
                VectorNormalize(dist);
                VectorScale(dist, d, dist);
            }

            // [Q2RTX] The rings are particles, and a particle used to show in
            // BOTH views - so a mirror showed these eye-level rings beside the
            // chest-level world chain, a few units above it and off to the
            // hand side (Matt, 11-08). Where the mirror draws your body these
            // are first-person only and the world chain gets its own set
            // below. Anywhere else the mirror shows the VIEW chain (no body:
            // reflect_refract.rgen falls back to AS_FLAG_VIEWER_WEAPON), so
            // these rings are the right ones there, and GL/SW have no mirrors.
            ring_split = CL_PathTraced() &&
                         CL_PlayerModel() == CL_PLAYER_MODEL_FIRST_PERSON;

            // Same vector to both, so a sparkle can no longer sit off the beam.
            // With Flow the gas takes the place of both ring sets, the mirror's
            // included, and of this chain's model (see CL_FlowHeatbeam) - this
            // chain's gas for the camera only where the mirror has its own.
            // The gas starts in the barrel (cl_flow_heatbeam_muzzle) and ends
            // where the model would; what is drawn of the model past it goes
            // along the gas's line.
            VectorAdd(org, dist, flow_end);
            VectorCopy(org, flow_org);
            if (have_gun && cl_flow_heatbeam_muzzle->string[0] &&
                sscanf(cl_flow_heatbeam_muzzle->string, "%f %f %f",
                       &mz[0], &mz[1], &mz[2]) == 3) {
                VectorMA(gun_origin, mz[0], gun_forward, flow_org);
                VectorMA(flow_org, -mz[1] * hand_multiplier, gun_right, flow_org);
                VectorMA(flow_org, mz[2], gun_up, flow_org);
            }
            if (b->model == cl_mod_heatbeam)
                flow_drawn = CL_FlowHeatbeam(i, flow_org, flow_end, b->range, stretch,
                                             ring_split ? R_FLOW_VIEW_FIRST_PERSON : R_FLOW_VIEW_ALL);
            if (flow_drawn) {
                VectorCopy(flow_org, org);
                VectorSubtract(flow_end, flow_org, dist);
            } else {
                CL_Heatbeam(org, dist, ring_split ? RF_FIRST_PERSON_FX : 0, 1.0f, 5);
            }

            vectoangles2(dist, angles);

            framenum = 1;
        } else {
            VectorCopy(b->start, org);
            VectorCopy(b->end, aim_end);

            // calculate pitch and yaw
            VectorSubtract(b->end, org, dist);
            vectoangles2(dist, angles);

            // A PLAYER's beam - anyone's, including your own reflection - leaves
            // the gun the third-person model is holding, which is well below
            // the eye the server fired from. Drop it to gun height and re-aim.
            //
            // The old correction here did this with a basis built from
            // angles[YAW] + 180 and ended up moving the start FORWARD, which is
            // what put the beam out in front of everybody's chest.
            if (!VectorEmpty(b->offset)) {
                // Your own, from the end of the barrel your model is holding,
                // as the third-person muzzle flash is. The dropped eye point
                // is everyone else's, and yours with cl_muzzleflash_world_track
                // 0: it sits a few units out in front of the held gun.
                if (b->entity != cl.frame.clientNum + 1 || !CL_PlayerGunMuzzlePoint(org, 0))
                    org[2] -= cl_beam_muzzle_drop->value;
                VectorSubtract(b->end, org, dist);
                vectoangles2(dist, angles);

                // Your own beam seen from outside - third person, or the photo
                // mode camera, which switches to it - had no rings at all (the
                // original only ever made them for the first-person view).
                // Built on this chain and scaled to its frame, like the mirror
                // set, and down its whole length. No view flag: from out here
                // the camera and a mirror both see this one chain. With Flow,
                // everyone's beam is its gas instead, along this chain.
                if (b->model == cl_mod_heatbeam)
                    flow_drawn = CL_FlowHeatbeam(i, org, b->end, b->range, stretch, R_FLOW_VIEW_ALL);
                if (!flow_drawn && b->entity == cl.frame.clientNum + 1 && b->model == cl_mod_heatbeam)
                    CL_Heatbeam(org, dist, 0, Cvar_ClampValue(cl_beam_mirror_ring_scale, 0.1f, 10), 0);
            } else {
                // if it's a monster, do the particle effect - and with Flow,
                // the beam is the gas as well
                CL_MonsterPlasma_Shell(b->start);
                if (b->model == cl_mod_heatbeam)
                    flow_drawn = CL_FlowHeatbeam(i, org, b->end, b->range, stretch, R_FLOW_VIEW_ALL);
            }

            framenum = 2;
        }

        // [Q2RTX] Do NOT slide the start of a beam forward to avoid the gun.
        // The first 32-unit segment sits right against the near plane and is
        // drawn hugely magnified, which looks like a bright blob over the gun -
        // but that magnified segment IS what makes the beam read as coming out
        // of the barrel, and the original draws it too. A forward nudge was
        // tried (cl_beam_offset, 12 units) and it moved the visible start off
        // the muzzle into mid-air; that is much worse. The gun is kept on top
        // by MATERIAL_FLAG_PLAYER_BEAM in primary_rays.rgen instead.
        //
        // RF_WEAPONMODEL on the view chain is what keeps it OUT OF MIRRORS:
        // reflect_refract.rgen includes AS_FLAG_VIEWER_MODELS and excludes
        // AS_FLAG_VIEWER_WEAPON whenever cl_player_model is FIRST_PERSON, which
        // is the default - the same rule that already hides your gun, and shows
        // your body, in a mirror.
        //
        // With Flow the gas is the beam from stretch[0] to stretch[1], and the
        // model is only past it, if there is any of the beam past
        // pt_flow_heatbeam_length. Nothing is drawn short of stretch[0], where
        // the beam is right by the view: the model there was the old beam at
        // the gun (Matt, 11-09: "I shouldn't see the old beam"). Nor is the
        // model on the gas's stretch as a viewer model any more: in first
        // person that is what a mirror showed of the beam, over the gas, and
        // what bounce light it gave the room there, third person never had.
        if (flow_drawn) {
            const int   flags = view_chain ? RF_WEAPONMODEL : 0;

            CL_EmitBeamPiece(b->model, org, dist, angles, framenum, flags, stretch[1], VectorLength(dist));
        } else {
            CL_EmitBeamChain(b->model, org, dist, angles, framenum,
                             view_chain ? RF_WEAPONMODEL : 0);
        }

        // ...and the matching world chain, which only a mirror (or another
        // player) ever sees. RF_VIEWERMODEL is the exact complement: primary
        // rays drop it, reflections keep it.
        if (view_chain) {
            vec3_t  world_org, world_dist, world_angles;
            float   world_stretch[2];
            bool    world_flow = false;

            // From the barrel of the gun your body holds in the mirror. The
            // eye this used to start from (dropped to gun height) is 15 units
            // in front of that body - CL_AddPacketEntities slides it back so
            // the camera sits in front of its head - so the beam began out in
            // front of the gun (Matt, 11-09).
            if (!CL_PlayerGunMuzzlePoint(world_org, 0)) {
                VectorCopy(b->start, world_org);
                world_org[2] -= cl_beam_muzzle_drop->value;
            }
            // Same corrected endpoint as the view chain - a mirror showing a
            // beam that disagrees with the one down the barrel is worse than
            // either being slightly wrong.
            VectorSubtract(aim_end, world_org, world_dist);
            vectoangles2(world_dist, world_angles);

            // With Flow, the mirror's beam is gas of its own along this chain
            // (R_FLOW_VIEW_MIRROR), and the model only past its stretch.
            if (flow_drawn && ring_split && b->model == cl_mod_heatbeam)
                world_flow = CL_FlowHeatbeam(i, world_org, aim_end, b->range, world_stretch,
                                             R_FLOW_VIEW_MIRROR);
            if (world_flow)
                CL_EmitBeamPiece(b->model, world_org, world_dist, world_angles, 2, RF_VIEWERMODEL,
                                 world_stretch[1], VectorLength(world_dist));
            else
                CL_EmitBeamChain(b->model, world_org, world_dist, world_angles,
                                 2, RF_VIEWERMODEL);

            // ...and the rings that go with it, built on the same start and
            // vector so they sit on the beam the mirror actually shows - and
            // scaled to its thicker frame, or the beam swallows them. See
            // cl_beam_mirror_ring_scale.
            if (ring_split && !world_flow)
                CL_Heatbeam(world_org, world_dist, RF_REFLECTION_FX,
                            Cvar_ClampValue(cl_beam_mirror_ring_scale, 0.1f, 10), 0);
        }
    }
}


/*
==============================================================

SUSTAIN MANAGEMENT

==============================================================
*/

#define MAX_SUSTAINS    32

static cl_sustain_t     cl_sustains[MAX_SUSTAINS];

static void CL_ClearSustains(void)
{
    memset(cl_sustains, 0, sizeof(cl_sustains));
}

static cl_sustain_t *CL_AllocSustain(void)
{
    cl_sustain_t    *s;
    int             i;

    for (i = 0, s = cl_sustains; i < MAX_SUSTAINS; i++, s++) {
        if (s->id == 0)
            return s;
    }

    return NULL;
}

static void CL_ProcessSustain(void)
{
    cl_sustain_t    *s;
    int             i;

    for (i = 0, s = cl_sustains; i < MAX_SUSTAINS; i++, s++) {
        if (s->id) {
            if ((s->endtime >= cl.time) && (cl.time >= s->nextthink))
                s->think(s);
            else if (s->endtime < cl.time)
                s->id = 0;
        }
    }
}

static void CL_ParseSteam(void)
{
    cl_sustain_t    *s;

    if (te.entity1 == -1) {
        CL_ParticleSteamEffect(te.pos1, te.dir, te.color & 0xff, te.count, te.entity2);
        return;
    }

    s = CL_AllocSustain();
    if (!s)
        return;

    s->id = te.entity1;
    s->count = te.count;
    VectorCopy(te.pos1, s->org);
    VectorCopy(te.dir, s->dir);
    s->color = te.color & 0xff;
    s->magnitude = te.entity2;
    s->endtime = cl.time + te.time;
    s->think = CL_ParticleSteamEffect2;
    s->nextthink = cl.time;
}

static void CL_ParseWidow(void)
{
    cl_sustain_t    *s;

    s = CL_AllocSustain();
    if (!s)
        return;

    s->id = te.entity1;
    VectorCopy(te.pos1, s->org);
    s->endtime = cl.time + 2100;
    s->think = CL_Widowbeamout;
    s->nextthink = cl.time;
}

static void CL_ParseNuke(void)
{
    cl_sustain_t    *s;

    s = CL_AllocSustain();
    if (!s)
        return;

    s->id = 21000;
    VectorCopy(te.pos1, s->org);
    s->endtime = cl.time + 1000;
    s->think = CL_Nukeblast;
    s->nextthink = cl.time;
}

//==============================================================

static color_t  railcore_color;
static color_t  railspiral_color;

static cvar_t *cl_railtrail_type;
static cvar_t *cl_railtrail_time;
static cvar_t *cl_railcore_color;
static cvar_t *cl_railcore_width;
static cvar_t *cl_railspiral_color;
static cvar_t *cl_railspiral_radius;
// 1 = the trail's particles - the classic spiral and core, or the setup
// page's spiral - are NVIDIA Flow's gas instead (CL_FlowRail), whenever Flow
// can draw it; the core beam and the lights stay as they are.
static cvar_t *cl_flow_railtrail;

static void cl_railcore_color_changed(cvar_t *self)
{
    if (!SCR_ParseColor(self->string, &railcore_color)) {
        Com_WPrintf("Invalid value '%s' for '%s'\n", self->string, self->name);
        Cvar_Reset(self);
        railcore_color.u32 = U32_RED;
    }
}

static void cl_railspiral_color_changed(cvar_t *self)
{
    if (!SCR_ParseColor(self->string, &railspiral_color)) {
        Com_WPrintf("Invalid value '%s' for '%s'\n", self->string, self->name);
        Cvar_Reset(self);
        railspiral_color.u32 = U32_BLUE;
    }
}

static void CL_RailCore(void)
{
    laser_t *l;

    l = CL_AllocLaser();
    if (!l)
        return;

    VectorCopy(te.pos1, l->start);
    VectorCopy(te.pos2, l->end);
    l->color = -1;
    l->lifetime = cl_railtrail_time->integer;
    l->width = cl_railcore_width->integer;
    l->rgba.u32 = railcore_color.u32;
}

static void CL_RailSpiral(void)
{
    vec3_t      move;
    vec3_t      vec;
    float       len;
    int         j;
    cparticle_t *p;
    vec3_t      right, up;
    int         i;
    float       d, c, s;
    vec3_t      dir;

    VectorCopy(te.pos1, move);
    VectorSubtract(te.pos2, te.pos1, vec);
    len = VectorNormalize(vec);

    MakeNormalVectors(vec, right, up);

    for (i = 0; i < len; i++) {
        p = CL_AllocParticle();
        if (!p)
            return;

        p->time = cl.time;
        VectorClear(p->accel);

        d = i * 0.1f;
        c = cos(d);
        s = sin(d);

        VectorScale(right, c, dir);
        VectorMA(dir, s, up, dir);

        p->alpha = 1.0f;
        p->alphavel = -1.0f / (cl_railtrail_time->value + frand() * 0.2f);
        p->color = -1;
        p->rgba.u32 = railspiral_color.u32;
		p->brightness = cvar_pt_particle_emissive->value;
        for (j = 0; j < 3; j++) {
            p->org[j] = move[j] + dir[j] * cl_railspiral_radius->value;
            p->vel[j] = dir[j] * 6;
        }

        VectorAdd(move, vec, move);
    }
}

static void CL_RailLights(color_t color)
{
	vec3_t fcolor;
	fcolor[0] = (float)color.u8[0] / 255.f;
	fcolor[1] = (float)color.u8[1] / 255.f;
	fcolor[2] = (float)color.u8[2] / 255.f;

	vec3_t      move;
	vec3_t      vec;
	float       len;

	VectorCopy(te.pos1, move);
	VectorSubtract(te.pos2, te.pos1, vec);
	len = VectorNormalize(vec);

	float num_segments = ceilf(len / 100.f);
	float segment_size = len / num_segments;

	for (float segment = 0; segment < num_segments; segment++)
	{
		float offset = (segment + 0.25f) * segment_size;
		vec3_t pos;
		VectorMA(move, offset, vec, pos);

		cdlight_t* dl = CL_AllocDlight(0);
		VectorScale(fcolor, 0.25f, dl->color);
		VectorCopy(pos, dl->origin);
		dl->radius = 400;
		dl->decay = 400;
		dl->die = cl.time + 1000;
		VectorScale(vec, segment_size * 0.5f, dl->velosity);
	}
}

/*
=================
CL_FlowRail

The railgun's trail by NVIDIA Flow (cl_flow_railtrail): a spiral of
cyan-blue glowing gas round a thread of pale smoke, after the classic one,
that cools into wisps (flow_rail_boxes in vkpt/flow.c). False when Flow does
not take it - missing, switched off, or its gas filling too much of the grid
(pt_flow_rail_budget) - and the particles go instead.
=================
*/
static bool CL_FlowRail(void)
{
    if (!cl_flow_railtrail->integer || !R_FlowEmit)
        return false;

    r_flow_emit_t emit = {
        .kind = R_FLOW_BEAM,
        .style = R_FLOW_RAIL,
        .scale = 1.0f,
    };
    VectorCopy(te.pos1, emit.origin);
    VectorCopy(te.pos2, emit.end);
    return R_FlowEmit(&emit) & R_FLOW_DRAWN;
}

extern uint32_t d_8to24table[256];
extern cvar_t* cvar_pt_beam_lights;

/*
=================
CL_RailFromPlayerGun

Your own rail shot in third person (or the photo mode camera) starts on the
barrel of the gun your model holds, as its muzzle flash does. The server
starts it from the eye, 7 right and 8 down: right for the first-person gun,
but out in front of and above the third-person one (Matt, 11-09).

The message names no shooter, so a trail counts as yours when it starts
within 64 units of that barrel AND heads the way you face - a monster's rail
fired back at you from close by does not. In first person nothing moves: the
trail has to leave the view gun, and it is one trail for the camera and a
mirror both (the Flow gas cannot be split per view as the beam's chains are).
=================
*/
static void CL_RailFromPlayerGun(void)
{
    vec3_t  muzzle, dir, yaw_only, forward;

    if (!cl.thirdPersonView)
        return;
    // parsed before this frame's entities: the gun as last drawn
    if (!CL_PlayerGunMuzzlePoint(muzzle, 2))
        return;
    if (Distance(muzzle, te.pos1) > 64.0f)
        return;

    VectorSubtract(te.pos2, te.pos1, dir);
    dir[2] = 0;
    VectorSet(yaw_only, 0, cl.playerEntityAngles[YAW], 0);
    AngleVectors(yaw_only, forward, NULL, NULL);
    // a shot straight up or down has no heading to compare
    if (VectorNormalize(dir) > 0.01f && DotProduct(dir, forward) < 0.5f)
        return;

    VectorCopy(muzzle, te.pos1);
}

static void CL_RailTrail(void)
{
	color_t rail_color;

    CL_RailFromPlayerGun();

	if (!cl_railtrail_type->integer)
	{
		rail_color.u32 = d_8to24table[0x74];

        if (!CL_FlowRail())
            CL_OldRailTrail();
	}
	else
	{
		rail_color = railcore_color;

        if (cl_railcore_width->integer > 0) {
            CL_RailCore();
        }
        if (cl_railtrail_type->integer > 1 && !CL_FlowRail()) {
            CL_RailSpiral();
        }
    }

    if (!cl_railtrail_type->integer || (CL_PathTraced() && cvar_pt_beam_lights->value <= 0))
    {
        CL_RailLights(rail_color);
    }
}

static void dirtoangles(vec3_t angles)
{
    angles[0] = RAD2DEG(acos(te.dir[2]));
    if (te.dir[0])
        angles[1] = RAD2DEG(atan2(te.dir[1], te.dir[0]));
    else if (te.dir[1] > 0)
        angles[1] = 90;
    else if (te.dir[1] < 0)
        angles[1] = 270;
    else
        angles[1] = 0;
}

/*
==============================================================================

QUAKE 1'S TEMP ENTITIES

TE_Q1, from Quake 1's own game code (baseq2 g_q1vm*.c; cl.q1vm is the
episode whose progs run the level): Quake's cl_tent.c and r_part.c, with its
sounds and its palette's colours. Its rocket and grenade blasts are Quake
II's fire and Flow, as the Quake III guns' are, and its blood is this tree's.

==============================================================================
*/

static qhandle_t    cl_q1_sfx_wizhit, cl_q1_sfx_knighthit, cl_q1_sfx_tink1;
static qhandle_t    cl_q1_sfx_ric[3], cl_q1_sfx_r_exp3;
static byte         cl_q1_palette[768];
static bool         cl_q1_have_palette;

#define Q1_PARTICLE_GRAVITY     40      // Quake's pt_slowgrav: sv_gravity * 0.05

// effects.c's particle count scale
static float CL_Q1ParticleFactor(void)
{
    static cvar_t *factor;

    if (!factor)
        factor = Cvar_Get("cl_particle_num_factor", "1", 0);
    return factor->value;
}

/* The Quake episode whose sounds and models TE_Q1 uses: the one whose progs
   run the level (cl.q1vm), or Quake's own for the bot match's Quake guns
   (cl.q1_weapons, baseq2 g_q1weap.c) - NULL for neither. */
static const char *CL_Q1Episode(void)
{
    if (cl.q1vm[0])
        return cl.q1vm;
    if (cl.q1_weapons)
        return "id1";
    return NULL;
}

static qhandle_t CL_Q1Sound(const char *name)
{
    char path[MAX_QPATH];

    Q_snprintf(path, sizeof(path), "#id1/%s/sound/%s", CL_Q1Episode(), name);
    return S_RegisterSound(path);
}

static qhandle_t CL_Q1Model(const char *name)
{
    char path[MAX_QPATH];

    Q_snprintf(path, sizeof(path), "id1/%s/%s", CL_Q1Episode(), name);
    return FS_FileExists(path) ? R_RegisterModel(path) : 0;
}

static void CL_Q1RegisterTEntSounds(void)
{
    if (!CL_Q1Episode())
        return;

    cl_q1_sfx_wizhit = CL_Q1Sound("wizard/hit.wav");
    cl_q1_sfx_knighthit = CL_Q1Sound("hknight/hit.wav");
    cl_q1_sfx_tink1 = CL_Q1Sound("weapons/tink1.wav");
    cl_q1_sfx_ric[0] = CL_Q1Sound("weapons/ric1.wav");
    cl_q1_sfx_ric[1] = CL_Q1Sound("weapons/ric2.wav");
    cl_q1_sfx_ric[2] = CL_Q1Sound("weapons/ric3.wav");
    cl_q1_sfx_r_exp3 = CL_Q1Sound("weapons/r_exp3.wav");
}

static void CL_Q1RegisterTEntModels(void)
{
    static const char *const bolts[4] = {
        "progs/bolt.mdl", "progs/bolt2.mdl", "progs/bolt3.mdl", "progs/beam.mdl"
    };

    memset(cl_q1_bolt, 0, sizeof(cl_q1_bolt));
    if (!CL_Q1Episode())
        return;

    for (int i = 0; i < 4; i++)
        cl_q1_bolt[i] = CL_Q1Model(bolts[i]);

    if (!cl_q1_have_palette) {
        void *data = NULL;
        int len = FS_LoadFile("id1/gfx/palette.lmp", &data);

        if (data && len >= (int)sizeof(cl_q1_palette)) {
            memcpy(cl_q1_palette, data, sizeof(cl_q1_palette));
            cl_q1_have_palette = true;
        }
        if (data)
            FS_FreeFile(data);
    }
}

// a particle in Quake's palette colour, gone after (life) seconds
static cparticle_t *CL_Q1Particle(const vec3_t org, int color, float life, float gravity, float brightness)
{
    cparticle_t *p = CL_AllocParticle();

    if (!p)
        return NULL;

    p->time = cl.time;
    VectorCopy(org, p->org);
    VectorClear(p->vel);
    VectorSet(p->accel, 0, 0, -gravity);
    color &= 255;
    if (cl_q1_have_palette) {
        p->color = -1;
        p->rgba.u8[0] = cl_q1_palette[color * 3 + 0];
        p->rgba.u8[1] = cl_q1_palette[color * 3 + 1];
        p->rgba.u8[2] = cl_q1_palette[color * 3 + 2];
        p->rgba.u8[3] = 255;
    } else {
        p->color = color;
    }
    p->alpha = 1.0f;
    // Quake's popped at their time; these fade out over it
    p->alphavel = -1.0f / max(life, 0.05f);
    p->brightness = brightness;
    return p;
}

static void CL_Q1BlobExplosion(const vec3_t org)
{
    const int count = 1024 * CL_Q1ParticleFactor();

    for (int i = 0; i < count; i++) {
        vec3_t o;
        int color = (i & 1) ? 66 + Q_rand() % 6 : 150 + Q_rand() % 6;
        for (int j = 0; j < 3; j++)
            o[j] = org[j] + ((int)(Q_rand() % 32) - 16);
        cparticle_t *p = CL_Q1Particle(o, color, 1 + (Q_rand() & 8) * 0.05f, Q1_PARTICLE_GRAVITY, 1.0f);
        if (!p)
            return;
        for (int j = 0; j < 3; j++)
            p->vel[j] = (int)(Q_rand() % 512) - 256;
        if (i & 1)
            VectorScale(p->vel, 0.5f, p->accel);    // pt_blob: pushing outward
        p->accel[2] -= Q1_PARTICLE_GRAVITY;
    }
}

static void CL_Q1ParticleExplosion2(const vec3_t org, int start, int length)
{
    const int count = 512 * CL_Q1ParticleFactor();
    int mod = 0;

    if (length < 1)
        length = 1;
    for (int i = 0; i < count; i++) {
        vec3_t o;
        for (int j = 0; j < 3; j++)
            o[j] = org[j] + ((int)(Q_rand() % 32) - 16);
        cparticle_t *p = CL_Q1Particle(o, start + (mod++ % length), 0.3f, Q1_PARTICLE_GRAVITY, 1.0f);
        if (!p)
            return;
        for (int j = 0; j < 3; j++)
            p->vel[j] = (int)(Q_rand() % 512) - 256;
    }
}

// Quake's R_RunParticleEffect: the particle() builtin, and spikes and bullets
// on walls
static void CL_Q1RunParticleEffect(const vec3_t org, const vec3_t dir, int color, int count)
{
    count *= CL_Q1ParticleFactor();
    for (int i = 0; i < count; i++) {
        vec3_t o;
        for (int j = 0; j < 3; j++)
            o[j] = org[j] + ((int)(Q_rand() & 15) - 8);
        cparticle_t *p = CL_Q1Particle(o, (color & ~7) + (Q_rand() & 7), 0.1f * (1 + Q_rand() % 5),
                                       Q1_PARTICLE_GRAVITY, 0.5f);
        if (!p)
            return;
        VectorScale(dir, 15, p->vel);
    }
}

static void CL_Q1LavaSplash(const vec3_t org)
{
    for (int i = -16; i < 16; i++) {
        for (int j = -16; j < 16; j++) {
            vec3_t dir, o;
            dir[0] = j * 8 + (Q_rand() & 7);
            dir[1] = i * 8 + (Q_rand() & 7);
            dir[2] = 256;
            o[0] = org[0] + dir[0];
            o[1] = org[1] + dir[1];
            o[2] = org[2] + (Q_rand() & 63);
            cparticle_t *p = CL_Q1Particle(o, 224 + (Q_rand() & 7), 2 + (Q_rand() & 31) * 0.02f,
                                           Q1_PARTICLE_GRAVITY, 1.0f);
            if (!p)
                return;
            VectorNormalize(dir);
            VectorScale(dir, 50 + (Q_rand() & 63), p->vel);
        }
    }
}

static void CL_Q1TeleportSplash(const vec3_t org)
{
    for (int i = -16; i < 16; i += 4) {
        for (int j = -16; j < 16; j += 4) {
            for (int k = -24; k < 32; k += 4) {
                vec3_t dir, o;
                dir[0] = j * 8;
                dir[1] = i * 8;
                dir[2] = k * 8;
                o[0] = org[0] + i + (Q_rand() & 3);
                o[1] = org[1] + j + (Q_rand() & 3);
                o[2] = org[2] + k + (Q_rand() & 3);
                cparticle_t *p = CL_Q1Particle(o, 7 + (Q_rand() & 7), 0.2f + (Q_rand() & 7) * 0.02f,
                                               Q1_PARTICLE_GRAVITY, 1.0f);
                if (!p)
                    return;
                VectorNormalize(dir);
                VectorScale(dir, 50 + (Q_rand() & 63), p->vel);
            }
        }
    }
}

/*
A Quake blast at te.pos1, as a rocket's: the explosion and its light, Flow's
fire, the particles. No sound - TE_EXPLOSION's is the client's own, and a
barrel's is the progs' (misc.qc barrel_explode plays r_exp3 itself).
*/
static void CL_Q1Blast(void)
{
    explosion_t *ex = CL_PlainExplosion(false);

    if (cl_disable_explosions->integer & NOEXP_ROCKET)
        ex->type = ex_light;
    CL_FlowExplosion(ex, 1.0f, R_FLOW_FIRE);
    if (!ex->underwater)
        CL_FlowGibEvent(false, te.pos1, te.pos1);
    if (!(cl_disable_particles->integer & NOPART_ROCKET_EXPLOSION))
        CL_ExplosionParticles(te.pos1);
    if (cl_dlight_hacks->integer & DLHACK_SMALLER_EXPLOSION)
        ex->light = 200;
}

/*
A bomblet from rogue's cluster grenade going off at te.pos1 (TE_Q1_CLUSTER;
baseq2 g_q1vm_cmds.c tells it apart from other TE_EXPLOSION2s). It is a
grenade's blast: Flow's fire at cl_q1_cluster_scale of a rocket's, since a
bomblet does 90 damage to a rocket's 120 and five go off together. Without
Flow (D3D12, GL, software, cl_flow_explosions 0) the classic explosion and
its light show instead. cl_flow_explosions 2 hides those once Flow draws.
Quake's own burst in the colours the progs sent (230-234, orange) stays on top.
*/
static void CL_Q1ClusterBlast(void)
{
    explosion_t *ex = CL_PlainExplosion(false);

    if (!cl_explosion_sprites->integer) {
        // Quake II's grenade's run of the model, as TE_GRENADE_EXPLOSION
        ex->frames = 19;
        ex->baseframe = 30;
    }
    if (cl_disable_explosions->integer & NOEXP_GRENADE)
        ex->type = ex_light;
    CL_FlowExplosion(ex, Cvar_ClampValue(cl_q1_cluster_scale, 0.1f, 2.0f), R_FLOW_FIRE);
    if (!ex->underwater)
        CL_FlowGibEvent(false, te.pos1, te.pos1);
    if (!(cl_disable_particles->integer & NOPART_GRENADE_EXPLOSION))
        CL_Q1ParticleExplosion2(te.pos1, te.color, te.count);
    if (cl_dlight_hacks->integer & DLHACK_SMALLER_EXPLOSION)
        ex->light = 200;
}

static void CL_Q1TempEntity(void)
{
    cdlight_t   *dl;
    int         i;

    switch (te.q1kind) {
    case TE_Q1_WIZSPIKE:        // spike hitting wall
        CL_Q1RunParticleEffect(te.pos1, vec3_origin, 20, 30);
        S_StartSound(te.pos1, 0, 0, cl_q1_sfx_wizhit, 1, ATTN_NORM, 0);
        break;

    case TE_Q1_KNIGHTSPIKE:     // spike hitting wall
        CL_Q1RunParticleEffect(te.pos1, vec3_origin, 226, 20);
        S_StartSound(te.pos1, 0, 0, cl_q1_sfx_knighthit, 1, ATTN_NORM, 0);
        break;

    case TE_Q1_SPIKE:           // spike hitting wall
    case TE_Q1_SUPERSPIKE:      // super spike hitting wall
        CL_Q1RunParticleEffect(te.pos1, vec3_origin, 0, te.q1kind == TE_Q1_SPIKE ? 10 : 20);
        if (Q_rand() % 5) {
            S_StartSound(te.pos1, 0, 0, cl_q1_sfx_tink1, 1, ATTN_NORM, 0);
        } else {
            i = Q_rand() & 3;
            S_StartSound(te.pos1, 0, 0, cl_q1_sfx_ric[i == 1 ? 0 : i == 2 ? 1 : 2], 1, ATTN_NORM, 0);
        }
        break;

    case TE_Q1_GUNSHOT:         // bullet hitting wall
        CL_Q1RunParticleEffect(te.pos1, vec3_origin, 0, 20);
        break;

    case TE_Q1_EXPLOSION:       // rocket and grenade explosion
        CL_Q1Blast();
        S_StartSound(te.pos1, 0, 0, cl_q1_sfx_r_exp3, 1, ATTN_NORM, 0);
        break;

    case TE_Q1_TAREXPLOSION:    // tarbaby explosion
        CL_Q1BlobExplosion(te.pos1);
        dl = CL_AllocDlight(0);
        VectorCopy(te.pos1, dl->origin);
        dl->radius = 350;
        dl->die = cl.time + 500;
        dl->decay = 300;
        VectorSet(dl->color, 0.6f, 0.3f, 1.0f);
        S_StartSound(te.pos1, 0, 0, cl_q1_sfx_r_exp3, 1, ATTN_NORM, 0);
        break;

    case TE_Q1_EXPLOSION2:      // color mapped explosion
        CL_Q1ParticleExplosion2(te.pos1, te.color, te.count);
        dl = CL_AllocDlight(0);
        VectorCopy(te.pos1, dl->origin);
        dl->radius = 350;
        dl->die = cl.time + 500;
        dl->decay = 300;
        VectorSet(dl->color, 1.0f, 0.8f, 0.6f);
        S_StartSound(te.pos1, 0, 0, cl_q1_sfx_r_exp3, 1, ATTN_NORM, 0);
        break;

    case TE_Q1_CLUSTER:         // a cluster grenade bomblet: TE_EXPLOSION2 as a blast
        CL_Q1ClusterBlast();
        S_StartSound(te.pos1, 0, 0, cl_q1_sfx_r_exp3, 1, ATTN_NORM, 0);
        break;

    case TE_Q1_LIGHTNING1:      // lightning bolts
    case TE_Q1_LIGHTNING2:
    case TE_Q1_LIGHTNING3:
    case TE_Q1_BEAM: {
        const int b = te.q1kind == TE_Q1_LIGHTNING1 ? 0 : te.q1kind == TE_Q1_LIGHTNING2 ? 1 :
                      te.q1kind == TE_Q1_LIGHTNING3 ? 2 : 3;
        if (cl_q1_bolt[b]) {
            CL_ParseBeam(cl_q1_bolt[b]);

            // the bolt's light only: a muzzle-flash light this shooter's flash
            // made just before (cl_q1_flash_dl) goes out
            const int e = te.entity1;
            LE_Q1MuzzleOut(e);      // ... or the editor's (QUAKE'S FLASHES OF LIGHT)
            if (e > 0 && e < MAX_EDICTS && cl_q1_flash_dl[e]) {
                cdlight_t *fl = cl_q1_flash_dl[e];
                if (fl->key == e && fl->die == cl_q1_flash_die[e] && fl->die >= cl.time) {
                    fl->radius = 0;
                    fl->die = 0;
                }
                cl_q1_flash_dl[e] = NULL;
            }
        }
        break;
    }

    case TE_Q1_LAVASPLASH:
        CL_Q1LavaSplash(te.pos1);
        break;

    case TE_Q1_TELEPORT:
        CL_Q1TeleportSplash(te.pos1);
        break;

    case TE_Q1_PARTICLE:
        if (te.count == 255) {
            // Quake's R_RunParticleEffect read 255 as 1024, R_ParticleExplosion,
            // whatever the colour: an exploding barrel, which sends no
            // TE_EXPLOSION (Matt, 11-21: "the explosive barrels in quake 1 should
            // spawn a flow explosion"). The rocket's whole blast, Flow's fire with
            // it. FIRST, ahead of the blood test: barrel_explode's colour is 75,
            // in blood's red row (64-79), so with blood tested first the barrel
            // came out as a small blood spray (Matt, 11-22: "There was no
            // explosion from the quake 1 explosive barrels").
            CL_Q1Blast();
        } else if ((te.color & ~15) == 64 && !(cl_disable_particles->integer & NOPART_BLOOD)) {
            // Quake's blood (SpawnBlood's 73, its red) is this tree's
            vec3_t dir;
            int count = te.count * 2;
            VectorCopy(te.dir, dir);
            if (VectorNormalize(dir) < 0.01f)
                VectorSet(dir, 0, 0, 1);
            clamp(count, 8, 60);
            CL_BloodParticleEffect(te.pos1, dir, 0xe8, count);
        } else {
            CL_Q1RunParticleEffect(te.pos1, te.dir, te.color, te.count);
        }
        break;

    case TE_Q1_MUZZLEFLASH:
        // Quake's EF_MUZZLEFLASH: a light out in front, for a tenth of a second
        // not while the shooter draws a bolt: that is all the light there is
        // (cl_q1_flash_dl)
        if (te.entity1 > 0 && te.entity1 < MAX_EDICTS && !CL_Q1EntityHasBolt(te.entity1)) {
            static const vec3_t flash_color = { 1.0f, 0.85f, 0.6f };
            const float radius = 200 + (Q_rand() & 31);
            centity_t *pl = &cl_entities[te.entity1];
            vec3_t fv;

            // an editor light, one per gun, that "light debug_on" shows and
            // "light edit" sizes, moves and dims (lightedit.c QUAKE'S FLASHES
            // OF LIGHT; Matt, 2026-12-13); not taken (light_q1_muzzle 0, GL):
            // this one
            if (LE_Q1MuzzleFlash(te.entity1, radius, flash_color, cl.time + 100)) {
                cl_q1_flash_dl[te.entity1] = NULL;
                break;
            }

            dl = CL_AllocDlight(te.entity1);
            if (te.entity1 == cl.frame.clientNum + 1)
                VectorCopy(cl.playerEntityOrigin, dl->origin);
            else
                VectorCopy(pl->current.origin, dl->origin);
            AngleVectors(pl->current.angles, fv, NULL, NULL);
            dl->origin[2] += 16;
            VectorMA(dl->origin, 18, fv, dl->origin);
            dl->radius = radius;
            dl->die = cl.time + 100;
            VectorCopy(flash_color, dl->color);
            cl_q1_flash_dl[te.entity1] = dl;
            cl_q1_flash_die[te.entity1] = dl->die;
        }
        break;

    default:
        break;
    }
}

/*
=================
CL_ParseTEnt
=================
*/
// [rerelease] index 7 is SPLASH_ELECTRIC: N64 maps' target_splash "sounds 1"
// becomes it (blue sparks with the spark sounds) - 36 of them across q64/.
#define SPLASH_ELECTRIC     7
static const byte splash_color[] = {0x00, 0xe0, 0xb0, 0x50, 0xd0, 0xe0, 0xe8, 0x74};

void CL_ParseTEnt(void)
{
    explosion_t *ex;
    int r;
    int i;

    switch (te.type) {
    case TE_BLOOD:          // bullet hitting flesh
        // Quake III's spurt instead, where Quake III's game is played and the
        // blood simulation is off (q3weapons.c)
        if (CL_Q3W_Bleed(te.pos1))
            break;
        if (!(cl_disable_particles->integer & NOPART_BLOOD))
        {
            // 60 is the count the original game used for TE_BLOOD. This tree
            // had it at 40, which mattered less while most of the spray was
            // being flung out of sight - see CL_BloodParticleEffect.
            CL_BloodParticleEffect(te.pos1, te.dir, 0xe8, 60);
        }
        break;

    case TE_GUNSHOT:            // bullet hitting wall
    case TE_SPARKS:
    case TE_BULLET_SPARKS:
        if (te.type == TE_GUNSHOT)
            CL_ParticleEffect(te.pos1, te.dir, 0, 40);
        else
            CL_ParticleEffect(te.pos1, te.dir, 0xe0, 6);

        if (te.type != TE_SPARKS) {
            CL_ImpactSmokeAndFlash(te.pos1, te.dir);

            // impact sound
            r = Q_rand() & 15;
            if (r == 1)
                S_StartSound(te.pos1, 0, 0, cl_sfx_ric1, 1, ATTN_NORM, 0);
            else if (r == 2)
                S_StartSound(te.pos1, 0, 0, cl_sfx_ric2, 1, ATTN_NORM, 0);
            else if (r == 3)
                S_StartSound(te.pos1, 0, 0, cl_sfx_ric3, 1, ATTN_NORM, 0);
        }
        break;

    case TE_SCREEN_SPARKS:
    case TE_SHIELD_SPARKS:
        if (te.type == TE_SCREEN_SPARKS)
            CL_ParticleEffect(te.pos1, te.dir, 0xd0, 40);
        else
            CL_ParticleEffect(te.pos1, te.dir, 0xb0, 40);
        //FIXME : replace or remove this sound
        S_StartSound(te.pos1, 0, 257, cl_sfx_lashit, 1, ATTN_NORM, 0);
        break;

    case TE_SHOTGUN:            // bullet hitting wall
        CL_ParticleEffect(te.pos1, te.dir, 0, 20);
        CL_ImpactSmokeAndFlash(te.pos1, te.dir);
        break;

    case TE_SPLASH:         // bullet hitting water
        if (te.color < 0 || te.color >= q_countof(splash_color))
            r = 0x00;
        else
            r = splash_color[te.color];
        CL_ParticleEffectWaterSplash(te.pos1, te.dir, r, te.count);

        if (te.color == SPLASH_SPARKS || te.color == SPLASH_ELECTRIC) {
            r = Q_rand() & 3;
            if (r == 0)
                S_StartSound(te.pos1, 0, 0, cl_sfx_spark5, 1, ATTN_STATIC, 0);
            else if (r == 1)
                S_StartSound(te.pos1, 0, 0, cl_sfx_spark6, 1, ATTN_STATIC, 0);
            else
                S_StartSound(te.pos1, 0, 0, cl_sfx_spark7, 1, ATTN_STATIC, 0);
        }
        break;

    case TE_BERSERK_SLAM: {
        // Rerelease: the berserk's ground slam.  No dedicated model here, so
        // it is built from stock pieces - a wide low fan of debris thrown up
        // off the floor, the usual impact smoke, and a brief warm flash to
        // light the burst.  te.dir is the ground normal (straight up).
        cdlight_t *dl;

        CL_ParticleEffect(te.pos1, te.dir, 0xe0, 120);
        CL_ImpactSmokeAndFlash(te.pos1, te.dir);

        dl = CL_AllocDlight(0);
        VectorCopy(te.pos1, dl->origin);
        dl->radius = 200;
        dl->die = cl.time + 200;
        dl->decay = 400;
        VectorSet(dl->color, 1.0f, 0.7f, 0.35f);
        break;
    }

    case TE_LASER_SPARKS:
        CL_ParticleEffect2(te.pos1, te.dir, te.color, te.count);
        break;

    case TE_BLUEHYPERBLASTER:
        CL_BlasterParticles(te.pos1, te.dir);
        break;
	case TE_HYPERBLASTER:
    case TE_BLASTER:            // blaster hitting wall
    case TE_BLASTER2:           // green blaster hitting wall
    case TE_FLECHETTE:          // flechette
	case TE_FLARE:              // flare
        ex = CL_AllocExplosion();
        VectorCopy(te.pos1, ex->ent.origin);
        dirtoangles(ex->ent.angles);
        ex->type = ex_blaster;
        ex->ent.flags = RF_FULLBRIGHT | RF_TRANSLUCENT;
		ex->ent.tent_type = te.type;
        switch (te.type) {
		case TE_HYPERBLASTER:
			CL_BlasterParticles(te.pos1, te.dir);
			ex->lightcolor[0] = 1;
			ex->lightcolor[1] = 1;
			ex->type = ex_hyperblaster;
			break;
        case TE_BLASTER:
            CL_BlasterParticles(te.pos1, te.dir);
            ex->lightcolor[0] = 0.5;
            ex->lightcolor[1] = 0.3;
			ex->lightcolor[2] = 0.5;
            break;
        case TE_BLASTER2:
            CL_BlasterParticles2(te.pos1, te.dir, 0xd0);
            ex->ent.skinnum = 1;
            ex->lightcolor[1] = 1;
            break;
        case TE_FLECHETTE:
            CL_BlasterParticles2(te.pos1, te.dir, 0x6f);  // 75
            ex->ent.skinnum = 2;
            ex->lightcolor[0] = 0.19f;
            ex->lightcolor[1] = 0.41f;
            ex->lightcolor[2] = 0.75f;
            break;
		case TE_FLARE:
			CL_BlasterParticles2(te.pos1, te.dir, 0xd0);
			ex->lightcolor[0] = 1;
			ex->lightcolor[1] = 1;
			ex->type = ex_flare;
			break;
        }
        ex->start = cl.servertime - CL_FRAMETIME;
        ex->light = 150;
        ex->ent.model = cl_mod_explode;
        ex->frames = 4;

		if (te.type != TE_FLARE)
		{
            S_StartSound(te.pos1,  0, 0, cl_sfx_lashit, 1, ATTN_NORM, 0);
        }
        else
        {
            // te.count is 1 on the ticks that (re)start the flare's burn sound -
            // the wav is 15 seconds and the flare burns for 60 (flare_sparks).
            // Play it on CHAN_VOICE rather than CHAN_AUTO so that a repeat for
            // the same flare replaces the old one instead of eating another of
            // the 32 mix channels.
            if (te.count!=0)
                S_StartBoundedSound(NULL, te.entity1, CHAN_VOICE, cl_sfx_flare, 0.5, ATTN_NORM, 0,
                                    s_flare_range->value);
        }
        break;

    case TE_RAILTRAIL:          // railgun effect
        CL_FlowGibEvent(true, te.pos1, te.pos2);
        CL_RailTrail();
        S_StartSound(te.pos2, 0, 0, cl_sfx_railg, 1, ATTN_NORM, 0);
        break;

    case TE_GRENADE_EXPLOSION:
    case TE_GRENADE_EXPLOSION_WATER:
		ex = CL_PlainExplosion(false);
		if (!cl_explosion_sprites->integer)
		{
            ex->frames = 19;
            ex->baseframe = 30;
		}
        if (cl_disable_explosions->integer & NOEXP_GRENADE)
            ex->type = ex_light;

        CL_FlowExplosion(ex, 1.0f, R_FLOW_FIRE);
        if (te.type == TE_GRENADE_EXPLOSION)
            CL_FlowGibEvent(false, te.pos1, te.pos1);

        if (!(cl_disable_particles->integer & NOPART_GRENADE_EXPLOSION))
            CL_ExplosionParticles(te.pos1);

        if (cl_dlight_hacks->integer & DLHACK_SMALLER_EXPLOSION)
            ex->light = 200;

        if (te.type == TE_GRENADE_EXPLOSION_WATER)
            S_StartSound(te.pos1, 0, 0, cl_sfx_watrexp, 1, ATTN_NORM, 0);
        else
            S_StartSound(te.pos1, 0, 0, cl_sfx_grenexp, 1, ATTN_NORM, 0);
        break;

    case TE_EXPLOSION2:
        ex = CL_PlainExplosion(false);
		if (!cl_explosion_sprites->integer)
		{
            ex->frames = 19;
            ex->baseframe = 30;
		}
        CL_FlowExplosion(ex, 1.0f, R_FLOW_FIRE);
        CL_FlowGibEvent(false, te.pos1, te.pos1);
        CL_ExplosionParticles(te.pos1);
        S_StartSound(te.pos1, 0, 0, cl_sfx_grenexp, 1, ATTN_NORM, 0);
        break;

    case TE_PLASMA_EXPLOSION:
        ex = CL_PlainExplosion(false);
        CL_FlowExplosion(ex, 1.0f, R_FLOW_FIRE);
        CL_FlowGibEvent(false, te.pos1, te.pos1);
        CL_ExplosionParticles(te.pos1);
        S_StartSound(te.pos1, 0, 0, cl_sfx_rockexp, 1, ATTN_NORM, 0);
        break;

    case TE_ROCKET_EXPLOSION:
    case TE_ROCKET_EXPLOSION_WATER:
        ex = CL_PlainExplosion(false);
        if (cl_disable_explosions->integer & NOEXP_ROCKET)
            ex->type = ex_light;

        CL_FlowExplosion(ex, 1.0f, R_FLOW_FIRE);
        if (te.type == TE_ROCKET_EXPLOSION)
            CL_FlowGibEvent(false, te.pos1, te.pos1);

        if (!(cl_disable_particles->integer & NOPART_ROCKET_EXPLOSION))
            CL_ExplosionParticles(te.pos1);

        if (cl_dlight_hacks->integer & DLHACK_SMALLER_EXPLOSION)
            ex->light = 200;

        if (te.type == TE_ROCKET_EXPLOSION_WATER)
            S_StartSound(te.pos1, 0, 0, cl_sfx_watrexp, 1, ATTN_NORM, 0);
        else
            S_StartSound(te.pos1, 0, 0, cl_sfx_rockexp, 1, ATTN_NORM, 0);
        break;

    case TE_EXPLOSION1:
        ex = CL_PlainExplosion(false);
        CL_FlowExplosion(ex, 1.0f, R_FLOW_FIRE);
        CL_FlowGibEvent(false, te.pos1, te.pos1);
        CL_ExplosionParticles(te.pos1);
        S_StartSound(te.pos1, 0, 0, cl_sfx_rockexp, 1, ATTN_NORM, 0);
        break;

    case TE_EXPLOSION1_NP:
        ex = CL_PlainExplosion(false);
        CL_FlowExplosion(ex, 1.0f, R_FLOW_FIRE);
        CL_FlowGibEvent(false, te.pos1, te.pos1);
        S_StartSound(te.pos1, 0, 0, cl_sfx_rockexp, 1, ATTN_NORM, 0);
        break;

    case TE_EXPLOSION1_BIG:
        ex = CL_PlainExplosion(true);
        CL_FlowExplosion(ex, 2.0f, R_FLOW_FIRE);
        CL_FlowGibEvent(false, te.pos1, te.pos1);
        S_StartSound(te.pos1, 0, 0, cl_sfx_rockexp, 1, ATTN_NORM, 0);
        break;

    case TE_BFG_EXPLOSION:
        ex = CL_AllocExplosion();
        VectorCopy(te.pos1, ex->ent.origin);
        ex->type = ex_poly;
        ex->ent.flags = RF_FULLBRIGHT;
        ex->start = cl.servertime - CL_FRAMETIME;
        ex->light = 350;
        ex->lightcolor[0] = 0.0f;
        ex->lightcolor[1] = 1.0f;
        ex->lightcolor[2] = 0.0f;
        ex->ent.model = cl_mod_bfg_explo;
        ex->ent.flags |= RF_TRANSLUCENT;
        ex->ent.alpha = 0.80;
        ex->frames = 4;
        if (CL_FlowBfgZap())
            CL_FlowExplosion(ex, 1.0f, R_FLOW_PLASMA);
        break;

    case TE_BFG_BIGEXPLOSION:
        // The blast's sprite is the BFG ball's own entity: CL_FlowBfgBall.
        if (CL_FlowBfgBlast(te.pos1, 1.0f))
            CL_FlowBfgSparks(te.pos1);
        else
            CL_BFGExplosionParticles(te.pos1);
        break;

    // The bot match's Quake III guns (q3weapons.c). Rockets, grenades, the
    // rail and the BFG have Quake II's fire and Flow, as Matt asked (11-18),
    // with Quake III's sounds and its scorches; the rest are Quake III's own.
    case TE_Q3_BULLET:
    case TE_Q3_SHOTGUN:
    case TE_Q3_PLASMA_EXPLOSION:
    case TE_TA_NAIL:
    case TE_TA_CHAINGUN:
        CL_Q3W_Impact(te.type, te.pos1, te.dir);
        break;

    // Team Arena's (q3weapons.c): the kamikaze's sphere and shockwaves, and
    // the invulnerability sphere a prox mine burst
    case TE_TA_KAMIKAZE:
        CL_Q3W_Kamikaze(te.pos1);
        break;
    case TE_TA_JUICED:
        CL_Q3W_Juiced(te.pos1);
        break;

    // a plasma ball that went off before we saw it: shown flying there first
    case TE_Q3_PLASMA_UNSEEN:
        CL_Q3W_PlasmaFlight(te.entity1, te.pos2, te.pos1, te.dir);
        break;

    case TE_Q3_ROCKET_EXPLOSION:
    case TE_Q3_GRENADE_EXPLOSION:
    case TE_TA_PROX_EXPLOSION: {     // a prox mine: the grenade's, its own sound
        const bool grenade = te.type != TE_Q3_ROCKET_EXPLOSION;

        ex = CL_PlainExplosion(false);
        if (grenade && !cl_explosion_sprites->integer) {
            ex->frames = 19;
            ex->baseframe = 30;
        }
        if (cl_disable_explosions->integer & (grenade ? NOEXP_GRENADE : NOEXP_ROCKET))
            ex->type = ex_light;
        CL_FlowExplosion(ex, 1.0f, R_FLOW_FIRE);
        CL_FlowGibEvent(false, te.pos1, te.pos1);
        if (!(cl_disable_particles->integer & (grenade ? NOPART_GRENADE_EXPLOSION : NOPART_ROCKET_EXPLOSION)))
            CL_ExplosionParticles(te.pos1);
        if (cl_dlight_hacks->integer & DLHACK_SMALLER_EXPLOSION)
            ex->light = 200;
        CL_Q3W_Explosion(te.type, te.pos1);
        break;
    }

    case TE_Q3_BFG_EXPLOSION: {
        // Quake II's big blast at half the size; without Flow, the smaller
        // of its two sprites
        const int flow = CL_FlowBfgBlast(te.pos1, 0.5f);

        ex = CL_AllocExplosion();
        VectorCopy(te.pos1, ex->ent.origin);
        ex->type = ex_poly;
        ex->ent.flags = RF_FULLBRIGHT | RF_TRANSLUCENT;
        ex->ent.alpha = 0.80f;
        ex->start = cl.servertime - CL_FRAMETIME;
        ex->light = 300;
        VectorSet(ex->lightcolor, 0.0f, 1.0f, 0.0f);
        ex->ent.model = cl_mod_bfg_explo;
        ex->frames = 4;
        if (flow) {
            ex->flow = flow;
            if (cl_flow_explosions->integer == 2)
                ex->flow |= CL_FLOW_HIDE;
            CL_FlowBfgSparks(te.pos1);
        }
        CL_FlowGibEvent(false, te.pos1, te.pos1);
        CL_Q3W_Explosion(te.type, te.pos1);
        break;
    }

    case TE_Q3_RAILTRAIL: {
        // Quake II's (Flow) rail from the view gun's muzzle; the shot's own
        // sound is the gun's (railgf1a), so none here
        color_t rail_color;
        vec3_t  color;

        CL_Q3W_RailStart(te.pos1);
        CL_FlowGibEvent(true, te.pos1, te.pos2);
        CL_RailTrail();
        rail_color.u32 = cl_railtrail_type->integer ? railcore_color.u32 : d_8to24table[0x74];
        VectorSet(color, rail_color.u8[0] / 255.0f, rail_color.u8[1] / 255.0f, rail_color.u8[2] / 255.0f);
        CL_Q3W_RailImpact(te.pos1, te.pos2, color);
        break;
    }

    case TE_Q3_LIGHTNING:
        CL_Q3W_Lightning(te.entity1, te.entity2 != 0, te.pos1, te.pos2);
        break;

    case TE_Q3_GRAPPLE:
        CL_Q3W_Grapple(te.entity1, te.entity2, te.pos1);
        break;

    case TE_Q3_GIBS:
        CL_Q3W_Gibs(te.pos1);
        break;

    // Quake 1's, from its own game code
    case TE_Q1:
        CL_Q1TempEntity();
        break;

    case TE_BFG_LASER:
        CL_ParseLaser(0xd0d1d2d3);
        CL_FlowBeam(te.pos1, te.pos2);
        break;

    case TE_BUBBLETRAIL:
        CL_BubbleTrail(te.pos1, te.pos2);
        break;

    case TE_PARASITE_ATTACK:
    case TE_MEDIC_CABLE_ATTACK:
        VectorClear(te.offset);
        te.entity2 = 0;
        CL_ParseBeam(cl_mod_parasite_segment);
        break;

    // The lightning model with no sound - see the enum. Held beams re-send
    // every frame, and TE_LIGHTNING's sound would then machine-gun.
    case TE_LIGHTNING_BEAM:
        VectorClear(te.offset);
        te.entity2 = 0;
        CL_ParseBeam(cl_mod_lightning);
        break;

    case TE_BOSSTPORT:          // boss teleporting to station
        CL_BigTeleportParticles(te.pos1);
        S_StartSound(te.pos1, 0, 0, S_RegisterSound("misc/bigtele.wav"), 1, ATTN_NONE, 0);
        break;

    case TE_GRAPPLE_CABLE:
        te.entity2 = 0;
        CL_ParseBeam(cl_mod_grapple_cable);
        break;

    case TE_WELDING_SPARKS:
        CL_ParticleEffect2(te.pos1, te.dir, te.color, te.count);

        ex = CL_AllocExplosion();
        VectorCopy(te.pos1, ex->ent.origin);
        ex->type = ex_flash;
        // note to self
        // we need a better no draw flag
        ex->ent.flags = RF_BEAM;
        ex->start = cl.servertime - CL_FRAMETIME;
        ex->light = 100 + (Q_rand() % 75);
        ex->lightcolor[0] = 1.0f;
        ex->lightcolor[1] = 1.0f;
        ex->lightcolor[2] = 0.3f;
        ex->ent.model = cl_mod_flash;
        ex->frames = 2;
        break;

    case TE_GREENBLOOD:
        // Same treatment as TE_BLOOD: green blood is blood, and sending it down
        // CL_ParticleEffect2 left it as flat sprites while red blood was shaded
        // sphere geometry. 30 is the count the original game used here.
        //
        // Note this fires rarely, if ever: the only sender in the tree is
        // g_weapon.c's food cube, and it does `s.effects |= TE_GREENBLOOD`,
        // mixing a temp-entity id into the EF_ flag word. That is verbatim from
        // xatrix and is left alone on purpose - the classic expansions are held
        // to what they shipped.
        if (!(cl_disable_particles->integer & NOPART_BLOOD))
            CL_BloodParticleEffect(te.pos1, te.dir, 0xdf, 30);
        break;

    case TE_TUNNEL_SPARKS:
        CL_ParticleEffect3(te.pos1, te.dir, te.color, te.count);
        break;

    case TE_LIGHTNING:
        S_StartSound(NULL, te.entity1, CHAN_WEAPON, cl_sfx_lightning, 1, ATTN_NORM, 0);
        VectorClear(te.offset);
        CL_ParseBeam(cl_mod_lightning);
        break;

    case TE_DEBUGTRAIL:
        CL_DebugTrail(te.pos1, te.pos2);
        break;

    case TE_PLAIN_EXPLOSION:
        ex = CL_PlainExplosion(false);
        CL_FlowExplosion(ex, 1.0f, R_FLOW_FIRE);
        break;

    case TE_FLASHLIGHT:
        CL_Flashlight(te.entity1, te.pos1);
        break;

    case TE_POI_PATH:
        cl.poi_path_count = te.count;
        for (i = 0; i < te.count && i < MAX_POI_PATH; i++)
            VectorCopy(te.path[i], cl.poi_path[i]);
        cl.poi_path_time = cl.time + POI_TRAIL_TIME;
        // one beep per breadcrumb, within reason - see CL_UpdateCompassBeeps
        cl.poi_beeps_left = min(max(te.count - 1, POI_BEEP_MIN), POI_BEEP_MAX);
        cl.poi_beep_time = cl.time + POI_BEEP_INTERVAL;
        break;

    case TE_POI:
        VectorCopy(te.pos1, cl.poi_origin);
        // a fresh objective invalidates any trail we were still drawing; the
        // TE_POI_PATH that belongs to it arrives in the same message
        cl.poi_path_count = 0;
        // the image is a CS_IMAGES index, so it is already a registered pic
        if (te.count > 0 && te.count < MAX_IMAGES)
            cl.poi_pic = cl.image_precache[te.count];
        else
            cl.poi_pic = 0;
        cl.poi_time = cl.time + te.time * 100;
        // a TE_POI_PATH for this objective may follow in the same message and
        // will raise the count; with no trail these are all the beeps there are
        cl.poi_path_time = 0;
        cl.poi_beeps_left = POI_BEEP_MIN;
        cl.poi_beep_time = cl.time + POI_BEEP_INTERVAL;
        break;

    case TE_RUMBLE:
        IN_Rumble(te.count / 255.0f, te.color / 255.0f, te.time);
        break;

    case TE_DAMAGE_INDICATOR:
        for (i = 0; i < te.count; i++)
            SCR_AddDamageIndicator(te.path[i], te.di_bits[i]);
        break;

    case TE_FORCEWALL:
        CL_ForceWall(te.pos1, te.pos2, te.color);
        break;

    case TE_HEATBEAM:
        VectorSet(te.offset, 2, 7, -3);
        CL_ParsePlayerBeam(cl_mod_heatbeam);
        break;

    case TE_MONSTER_HEATBEAM:
        VectorClear(te.offset);
        CL_ParsePlayerBeam(cl_mod_heatbeam);
        break;

    case TE_HEATBEAM_SPARKS:
        CL_ParticleSteamEffect(te.pos1, te.dir, 0x8, 50, 60);
        S_StartSound(te.pos1,  0, 0, cl_sfx_lashit, 1, ATTN_NORM, 0);
        break;

    case TE_HEATBEAM_STEAM:
        CL_ParticleSteamEffect(te.pos1, te.dir, 0xE0, 20, 60);
        S_StartSound(te.pos1,  0, 0, cl_sfx_lashit, 1, ATTN_NORM, 0);
        break;

    case TE_STEAM:
        CL_ParseSteam();
        break;

    case TE_BUBBLETRAIL2:
        CL_BubbleTrail2(te.pos1, te.pos2, 8);
        S_StartSound(te.pos1,  0, 0, cl_sfx_lashit, 1, ATTN_NORM, 0);
        break;

    case TE_MOREBLOOD:
        CL_ParticleEffect(te.pos1, te.dir, 0xe8, 250);
        break;

    case TE_CHAINFIST_SMOKE:
        VectorSet(te.dir, 0, 0, 1);
        CL_ParticleSmokeEffect(te.pos1, te.dir, 0, 20, 20);
        break;

    case TE_ELECTRIC_SPARKS:
        CL_ParticleEffect(te.pos1, te.dir, 0x75, 40);
        //FIXME : replace or remove this sound
        S_StartSound(te.pos1, 0, 0, cl_sfx_lashit, 1, ATTN_NORM, 0);
        break;

    case TE_TRACKER_EXPLOSION:
        // [Q2RTX] rogue flashed a NEGATIVE dlight here (-1,-1,-1, radius 150,
        // 100 ms). The disruptor fires about ten times a second, so under the
        // path tracer that was a near-continuous energy-removing light sitting
        // on the victim - it blacked out half the room. The dark look comes
        // from CL_ColorExplosionParticles and the tracker shell instead.
        CL_ColorExplosionParticles(te.pos1, 0, 1);
        S_StartSound(te.pos1, 0, 0, cl_sfx_disrexp, 1, ATTN_NORM, 0);
        break;

    case TE_TELEPORT_EFFECT:
    case TE_DBALL_GOAL:
        CL_TeleportParticles(te.pos1);
        break;

    case TE_WIDOWBEAMOUT:
        CL_ParseWidow();
        break;

    case TE_NUKEBLAST:
        CL_ParseNuke();
        break;

    case TE_WIDOWSPLASH:
        CL_WidowSplash();
        break;

    default:
        Com_Error(ERR_DROP, "%s: bad type", __func__);
    }
}

/*
=================
CL_CompassFade

1 while a compass marker has time left, ramping to 0 over the last
POI_FADE_TIME of it so it thins out instead of blinking off. 0 means expired.
=================
*/
float CL_CompassFade(int endtime)
{
    int left;

    if (!endtime)
        return 0;

    left = endtime - cl.time;
    if (left <= 0)
        return 0;
    if (left >= POI_FADE_TIME)
        return 1;

    return left / (float)POI_FADE_TIME;
}

/*
=================
CL_AddCompassTrail

The breadcrumbs, as the rerelease draws them: its own models/objects/pointer at
each step of the route, lying flat on the floor and yawed to point at the next
one. The model is a chevron plate with a glow map, which is where the green
comes from - nothing here tints it.

The server has already dropped each point onto the floor under it
(poi_drop_to_floor), so all that is left is to aim the chevron down the path.

Real geometry, not a HUD overlay: these foreshorten and are occluded by walls,
unlike the objective marker, which is deliberately drawn through them.
=================
*/
static void CL_AddCompassTrail(void)
{
    entity_t    ent;
    float       alpha, scale;
    int         i, count;

    if (!cl.poi_path_count || !cl_mod_poi_marker)
        return;

    alpha = CL_CompassFade(cl.poi_path_time);
    if (alpha <= 0)
        return;

    scale = Cvar_ClampValue(cl_poi_marker_scale, 0.1f, 20.0f);
    count = min(cl.poi_path_count, MAX_POI_PATH);

    memset(&ent, 0, sizeof(ent));
    ent.model = cl_mod_poi_marker;
    // RF_TRANSLUCENT is what makes the renderer read ent.alpha at all, which
    // is what the fade rides on
    ent.flags = RF_TRANSLUCENT;
    ent.alpha = alpha;
    ent.scale = scale;

    for (i = 0; i < count; i++) {
        const float *here = cl.poi_path[i];
        const float *next = (i + 1 < count) ? cl.poi_path[i + 1] : cl.poi_origin;
        vec3_t      fwd;

        // flattened: the plate lies in the floor plane, so only yaw matters -
        // pitching it at a marker up a staircase would stand it on its edge
        VectorSubtract(next, here, fwd);
        fwd[2] = 0;
        if (VectorNormalize(fwd) < 1)
            continue;           // nowhere to point; skip rather than guess

        vectoangles2(fwd, ent.angles);
        ent.angles[PITCH] = ent.angles[ROLL] = 0;

        VectorCopy(here, ent.origin);
        VectorCopy(here, ent.oldorigin);

        V_AddEntity(&ent);
    }
}

/*
=================
CL_UpdateCompassBeeps

The compass answers with a run of beeps, not a single blip: in the rerelease
one plays for every breadcrumb as it is dropped, and the run of them is most
of what makes using the compass feel like it did something. The trail here
arrives all at once, so the beeps are paced out from this side instead.
=================
*/
static void CL_UpdateCompassBeeps(void)
{
    if (!cl.poi_beeps_left)
        return;

    if (cl.time < cl.poi_beep_time)
        return;

    S_StartLocalSound("misc/help_marker.wav");

    cl.poi_beeps_left--;
    cl.poi_beep_time = cl.time + POI_BEEP_INTERVAL;
}

/*
=================
CL_AddTEnts
=================
*/
void CL_AddTEnts(void)
{
    CL_UpdateCompassBeeps();
    CL_AddCompassTrail();
    CL_AddBeams();
    CL_AddPlayerBeams();
    CL_AddExplosions();
    CL_ProcessSustain();
    CL_AddLasers();
    CL_Q3W_AddEntities();
}

/*
=================
CL_ClearTEnts
=================
*/
void CL_ClearTEnts(void)
{
    memset(cl_q1_flash_dl, 0, sizeof(cl_q1_flash_dl));
    CL_ClearBeams();
    CL_ClearExplosions();
    CL_ClearLasers();
    CL_ClearSustains();
    CL_ClearFlowBurns();
    CL_Q3W_Clear();
}

// The plasma beam's own light (the renderer's pt_flow_heatbeam_light, not
// archived) goes with its fire: 1 while cl_flow_heatbeam_fire is on, 0 while
// it is off - set here at start and on every change, so it reads what it does
// (Matt, 11-12). Set to the other by hand, it stays so until the fire changes.
// Made before the renderer registers it, it keeps this value then.
static void cl_flow_heatbeam_fire_changed(cvar_t *self)
{
    Cvar_Set("pt_flow_heatbeam_light", self->integer ? "1" : "0");
}

void CL_InitTEnts(void)
{
    CL_Q3W_Init();
    s_flare_range = Cvar_Get("s_flare_range", "1.3", CVAR_ARCHIVE);
    cl_flow_explosions = Cvar_Get("cl_flow_explosions", "2", CVAR_ARCHIVE);     // Matt's setting, the default since 11-10
    cl_explosion_water = Cvar_Get("cl_explosion_water", "1", CVAR_ARCHIVE);
    cl_explosion_water_flame = Cvar_Get("cl_explosion_water_flame", "0.6", 0);
    cl_explosion_water_light = Cvar_Get("cl_explosion_water_light", "1", 0);
    cl_flow_bfg_zaps = Cvar_Get("cl_flow_bfg_zaps", "8", 0);
    cl_flow_bfg_particles = Cvar_Get("cl_flow_bfg_particles", "0.25", 0);
    cl_q1_cluster_scale = Cvar_Get("cl_q1_cluster_scale", "0.75", 0);
    cl_beam_thirdperson = Cvar_Get("cl_beam_thirdperson", "0", CVAR_ARCHIVE);
    cl_beam_track_view = Cvar_Get("cl_beam_track_view", "1", CVAR_ARCHIVE);
    // NOT archived, exactly like cl_muzzleflash_offset: a dev knob that
    // follows you between games in q2config.cfg is how the last one got a
    // stale 30 -10 -9 welded on after its default changed.
    cl_beam_muzzle_offset = Cvar_Get("cl_beam_muzzle_offset", "7 -2 -3", 0);
    cl_beam_follow_gun = Cvar_Get("cl_beam_follow_gun", "1", 0);
    cl_beam_muzzle_drop = Cvar_Get("cl_beam_muzzle_drop", "10", CVAR_ARCHIVE);
    cl_beam_mirror_ring_scale = Cvar_Get("cl_beam_mirror_ring_scale", "2.6", 0);
    cl_railtrail_type = Cvar_Get("cl_railtrail_type", "0", 0);
    cl_railtrail_time = Cvar_Get("cl_railtrail_time", "1.0", 0);
    cl_railtrail_time->changed = cl_timeout_changed;
    cl_railtrail_time->changed(cl_railtrail_time);
    cl_railcore_color = Cvar_Get("cl_railcore_color", "red", 0);
    cl_railcore_color->changed = cl_railcore_color_changed;
    cl_railcore_color->generator = Com_Color_g;
    cl_railcore_color_changed(cl_railcore_color);
    cl_railcore_width = Cvar_Get("cl_railcore_width", "2", 0);
    cl_railspiral_color = Cvar_Get("cl_railspiral_color", "blue", 0);
    cl_railspiral_color->changed = cl_railspiral_color_changed;
    cl_railspiral_color->generator = Com_Color_g;
    cl_railspiral_color_changed(cl_railspiral_color);
    cl_railspiral_radius = Cvar_Get("cl_railspiral_radius", "3", 0);
    cl_flow_railtrail = Cvar_Get("cl_flow_railtrail", "1", CVAR_ARCHIVE);
    cl_flow_heatbeam = Cvar_Get("cl_flow_heatbeam", "1", CVAR_ARCHIVE);
    cl_flow_heatbeam_muzzle = Cvar_Get("cl_flow_heatbeam_muzzle", "14 -5.1 -7.8", 0);
    // An option to try (Matt, 11-12), so off unless picked in the menu.
    cl_flow_heatbeam_fire = Cvar_Get("cl_flow_heatbeam_fire", "0", CVAR_ARCHIVE);
    cl_flow_heatbeam_fire->changed = cl_flow_heatbeam_fire_changed;
    cl_flow_heatbeam_fire_changed(cl_flow_heatbeam_fire);
    cl_flow_burn_after = Cvar_Get("cl_flow_burn_after", "1.5", 0);
    cl_flow_gib_burn = Cvar_Get("cl_flow_gib_burn", "3", 0);
    // Asked for (Matt, 11-12), so on.
    cl_flow_gib_effects = Cvar_Get("cl_flow_gib_effects", "1", CVAR_ARCHIVE);
    cl_flow_gib_fire_chance = Cvar_Get("cl_flow_gib_fire_chance", "0.35", 0);
    // 2.5 until Matt, 11-12: "the smoke goes away by the time all gibs land.
    // I just wanted to have a smoking pile of gibs after a rail shot gib";
    // then 6, "lasting too long ... end the smoking maybe 1.5 to 2 seconds
    // before it is now". Full for 3 s (flow_burn_spheres), fading over the
    // last 1.25.
    cl_flow_gib_smoke = Cvar_Get("cl_flow_gib_smoke", "4.25", 0);
    // Asked for (Matt, 11-25), so on.
    cl_flow_gib_douse = Cvar_Get("cl_flow_gib_douse", "1", 0);
    // Matt, 11-12, of the wall's fire at 8 and pt_flow_burn_flame's 0.65: "the
    // bright core of the fire larger with the over fire a little larger" -
    // its flames 5 -> 6.6 units, their hearts 3.25 -> 5.6.
    cl_flow_heatbeam_fire_size = Cvar_Get("cl_flow_heatbeam_fire_size", "11", 0);
    cl_flow_heatbeam_fire_core = Cvar_Get("cl_flow_heatbeam_fire_core", "0.85", 0);
    cl_poi_marker_scale = Cvar_Get("cl_poi_marker_scale", "3", CVAR_ARCHIVE);
}

