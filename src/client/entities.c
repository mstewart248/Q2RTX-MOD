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
// cl_ents.c -- entity parsing and management

#include "client.h"
#include "refresh/models.h"
#include "baseq2/g_local.h"
#include "format/md2.h"

extern qhandle_t cl_mod_powerscreen;
extern qhandle_t cl_mod_tracker_shell;
extern qhandle_t cl_mod_laser;
extern qhandle_t cl_mod_dmspot;
extern qhandle_t cl_sfx_footsteps[4];

/*
=========================================================================

FRAME PARSING

=========================================================================
*/

static inline bool entity_is_optimized(const entity_state_t *state)
{
    if (cls.serverProtocol != PROTOCOL_VERSION_Q2PRO)
        return false;

    if (state->number != cl.frame.clientNum + 1)
        return false;

    if (cl.frame.ps.pmove.pm_type >= PM_DEAD)
        return false;

    return true;
}

static inline void
entity_update_new(centity_t *ent, const entity_state_t *state, const vec_t *origin)
{
    static int entity_ctr;
    ent->id = ++entity_ctr;
    ent->trailcount = 1024;     // for diminishing rocket / grenade trails

    // duplicate the current state so lerping doesn't hurt anything
    ent->prev = *state;
    ent->prev_frame = state->frame;
#if USE_FPS
    ent->event_frame = cl.frame.number;
#endif

    if (state->event == EV_PLAYER_TELEPORT ||
        state->event == EV_OTHER_TELEPORT ||
        (state->renderfx & (RF_FRAMELERP | RF_BEAM))) {
        // no lerping if teleported
        VectorCopy(origin, ent->lerp_origin);
        return;
    }

    // old_origin is valid for new entities,
    // so use it as starting point for interpolating between
    VectorCopy(state->old_origin, ent->prev.origin);
    VectorCopy(state->old_origin, ent->lerp_origin);
}

static inline void
entity_update_old(centity_t *ent, const entity_state_t *state, const vec_t *origin)
{
    int event = state->event;

#if USE_FPS
    // check for new event
    if (state->event != ent->current.event)
        ent->event_frame = cl.frame.number; // new
    else if (cl.frame.number - ent->event_frame >= cl.framediv)
        ent->event_frame = cl.frame.number; // refreshed
    else
        event = 0; // duplicated
#endif

    if (state->modelindex != ent->current.modelindex
        || state->modelindex2 != ent->current.modelindex2
        || state->modelindex3 != ent->current.modelindex3
        || state->modelindex4 != ent->current.modelindex4
        || event == EV_PLAYER_TELEPORT
        || event == EV_OTHER_TELEPORT
        || fabsf(origin[0] - ent->current.origin[0]) > 512
        || fabsf(origin[1] - ent->current.origin[1]) > 512
        || fabsf(origin[2] - ent->current.origin[2]) > 512
        || cl_nolerp->integer == 1) {
        // some data changes will force no lerping
        ent->trailcount = 1024;     // for diminishing rocket / grenade trails

        // duplicate the current state so lerping doesn't hurt anything
        ent->prev = *state;
        ent->prev_frame = state->frame;
        // no lerping if teleported or morphed
        VectorCopy(origin, ent->lerp_origin);
        return;
    }

    // start alias model animation
    if (state->frame != ent->current.frame) {
        ent->prev_frame = ent->current.frame;
        ent->anim_start = cl.servertime - cl.frametime;
    }

    // shuffle the last state to previous
    ent->prev = ent->current;
}

static inline bool entity_is_new(const centity_t *ent)
{
    if (!cl.oldframe.valid)
        return true;    // last received frame was invalid

    if (ent->serverframe != cl.oldframe.number)
        return true;    // wasn't in last received frame

    if (cl_nolerp->integer == 2)
        return true;    // developer option, always new

    if (cl_nolerp->integer == 3)
        return false;   // developer option, lerp from last received frame

    if (cl.oldframe.number != cl.frame.number - 1)
        return true;    // previous server frame was dropped

    return false;
}

static void parse_entity_update(const entity_state_t *state)
{
    centity_t *ent = &cl_entities[state->number];
    const vec_t *origin;
    vec3_t origin_v;

    // if entity is solid, decode mins/maxs and add to the list
    if (state->solid && state->number != cl.frame.clientNum + 1
        && cl.numSolidEntities < MAX_PACKET_ENTITIES) {
        cl.solidEntities[cl.numSolidEntities++] = ent;
        if (state->solid != PACKED_BSP) {
            // encoded bbox. A remaster demo's is packed its own way; read as
            // ours (its esFlags are 0, so 16-bit), a soldier's 16 x 16 x 24+32
            // came out a flat plate 256 units across at its origin's height -
            // which nothing the client traces through a body ever crossed:
            // the plasma beam's fire never found a monster to set alight in
            // the attract demos (Matt, 11-12). Every other client trace that
            // takes boxes had the plates too.
            if (cl.kex_protocol) {
                MSG_UnpackSolid32_Ver2((uint32_t)state->solid, ent->mins, ent->maxs);
            } else if (cl.esFlags & MSG_ES_LONGSOLID) {
                MSG_UnpackSolid32(state->solid, ent->mins, ent->maxs);
            } else {
                MSG_UnpackSolid16(state->solid, ent->mins, ent->maxs);
            }
        }
    }

    // work around Q2PRO server bandwidth optimization
    if (entity_is_optimized(state)) {
        VectorScale(cl.frame.ps.pmove.origin, 0.125f, origin_v);
        origin = origin_v;
    } else {
        origin = state->origin;
    }

    if (entity_is_new(ent)) {
        // wasn't in last update, so initialize some things
        entity_update_new(ent, state, origin);
        // a gib off something the plasma beam set alight burns too, and an
        // explosion's or a rail's may catch fire or smoke (tent.c)
        if (state->effects & EF_GIB)
            CL_FlowBurnNewGib(state, origin, false);
    } else {
        // a monster turned into its own head (ThrowHead): a new model with
        // EF_GIB on. Not EF_GIB alone - a gib drops it at rest and takes it
        // back when knocked moving (SV_Physics_Toss).
        if ((state->effects & EF_GIB) && state->modelindex != ent->current.modelindex)
            CL_FlowBurnNewGib(state, origin, true);
        entity_update_old(ent, state, origin);
    }

    ent->serverframe = cl.frame.number;
    ent->current = *state;

    // work around Q2PRO server bandwidth optimization
    if (entity_is_optimized(state)) {
        Com_PlayerToEntityState(&cl.frame.ps, &ent->current);
    }
}

// an entity has just been parsed that has an event value
static void parse_entity_event(int number)
{
    centity_t *cent = &cl_entities[number];

    // EF_TELEPORTER acts like an event, but is not cleared each frame
    if ((cent->current.effects & EF_TELEPORTER) && CL_FRAMESYNC) {
        CL_TeleporterParticles(cent->current.origin);
    }

#if USE_FPS
    if (cent->event_frame != cl.frame.number)
        return;
#endif
    switch (cent->current.event) {
    case EV_ITEM_RESPAWN:
        S_StartSound(NULL, number, CHAN_WEAPON, S_RegisterSound("items/respawn1.wav"), 1, ATTN_IDLE, 0);
        CL_ItemRespawnParticles(cent->current.origin);
        break;
    case EV_PLAYER_TELEPORT:
        S_StartSound(NULL, number, CHAN_WEAPON, S_RegisterSound("misc/tele1.wav"), 1, ATTN_IDLE, 0);
        CL_TeleportParticles(cent->current.origin);
        break;
    case EV_FOOTSTEP:
        if (cl_footsteps->integer) {
            // what you are standing on picks the sound; 0 means we could not
            // tell, and the generic set is used
            qhandle_t sfx = CL_FootstepSound(cent->current.origin);

            if (!sfx)
                sfx = cl_sfx_footsteps[Q_rand() & 3];
            // A monster's (monster_footstep) is the rerelease's
            // EV_OTHER_FOOTSTEP, which it plays at half volume and idle
            // attenuation: at a player's level they carry across the map.
            if (number > cl.maxclients)
                S_StartSound(NULL, number, CHAN_BODY, sfx, 0.5f, ATTN_IDLE, 0);
            else
                S_StartSound(NULL, number, CHAN_BODY, sfx, 1, ATTN_NORM, 0);
        }
        break;
    case EV_FALLSHORT:
        S_StartSound(NULL, number, CHAN_AUTO, S_RegisterSound("player/land1.wav"), 1, ATTN_NORM, 0);
        break;
    case EV_FALL:
        S_StartSound(NULL, number, CHAN_AUTO, S_RegisterSound("*fall2.wav"), 1, ATTN_NORM, 0);
        if (number == cl.frame.clientNum + 1)
            IN_Rumble(0.5f, 0.3f, 200);     // GAMEPAD RUMBLE (input.c)
        break;
    case EV_FALLFAR:
        S_StartSound(NULL, number, CHAN_AUTO, S_RegisterSound("*fall1.wav"), 1, ATTN_NORM, 0);
        if (number == cl.frame.clientNum + 1)
            IN_Rumble(0.9f, 0.5f, 350);
        break;
    }
}

static void set_active_state(void)
{
    cls.state = ca_active;
    // Map load: from the precache's end to the server's first frame
    Com_LoadMark("first server frame");

    cl.serverdelta = Q_align(cl.frame.number, CL_FRAMEDIV);
    cl.time = cl.servertime = 0; // set time, needed for demos
#if USE_FPS
    cl.keytime = cl.keyservertime = 0;
    cl.keyframe = cl.frame; // initialize keyframe to make sure it's valid
#endif

    // initialize oldframe so lerping doesn't hurt anything
    cl.oldframe.valid = false;
    cl.oldframe.ps = cl.frame.ps;
#if USE_FPS
    cl.oldkeyframe.valid = false;
    cl.oldkeyframe.ps = cl.keyframe.ps;
#endif

    cl.frameflags = 0;

    if (cls.netchan) {
        cl.initialSeq = cls.netchan->outgoing_sequence;
    }

    if (cls.demo.playback) {
        // init some demo things
        CL_FirstDemoFrame();
    } else {
        // set initial cl.predicted_origin and cl.predicted_angles
        VectorScale(cl.frame.ps.pmove.origin, 0.125f, cl.predicted_origin);
        VectorScale(cl.frame.ps.pmove.velocity, 0.125f, cl.predicted_velocity);
        if (cl.frame.ps.pmove.pm_type < PM_DEAD &&
            cls.serverProtocol > PROTOCOL_VERSION_DEFAULT) {
            // enhanced servers don't send viewangles
            CL_PredictAngles();
        } else {
            // just use what server provided
            VectorCopy(cl.frame.ps.viewangles, cl.predicted_angles);
        }
    }

    SCR_EndLoadingPlaque();     // get rid of loading plaque
    SCR_LagClear();
    Con_Close(false);           // get rid of connection screen

    CL_CheckForPause();

    CL_UpdateFrameTimes();

    if (!cls.demo.playback) {
        EXEC_TRIGGER(cl_beginmapcmd);
        Cmd_ExecTrigger("#cl_enterlevel");
    }
}

static void
check_player_lerp(server_frame_t *oldframe, server_frame_t *frame, int framediv)
{
    player_state_t *ps, *ops;
    centity_t *ent;
    int oldnum;

    // find states to interpolate between
    ps = &frame->ps;
    ops = &oldframe->ps;

    // no lerping if previous frame was dropped or invalid
    if (!oldframe->valid)
        goto dup;

    oldnum = frame->number - framediv;
    if (oldframe->number != oldnum)
        goto dup;

    // no lerping if player entity was teleported (origin check)
    if (abs(ops->pmove.origin[0] - ps->pmove.origin[0]) > 256 * 8 ||
        abs(ops->pmove.origin[1] - ps->pmove.origin[1]) > 256 * 8 ||
        abs(ops->pmove.origin[2] - ps->pmove.origin[2]) > 256 * 8) {
        goto dup;
    }

    // no lerping if player entity was teleported (event check)
    ent = &cl_entities[frame->clientNum + 1];
    if (ent->serverframe > oldnum &&
        ent->serverframe <= frame->number &&
#if USE_FPS
        ent->event_frame > oldnum &&
        ent->event_frame <= frame->number &&
#endif
        (ent->current.event == EV_PLAYER_TELEPORT
         || ent->current.event == EV_OTHER_TELEPORT)) {
        goto dup;
    }

    // no lerping if teleport bit was flipped
    if ((ops->pmove.pm_flags ^ ps->pmove.pm_flags) & PMF_TELEPORT_BIT)
        goto dup;

    // no lerping if POV number changed
    if (oldframe->clientNum != frame->clientNum)
        goto dup;

    // developer option
    if (cl_nolerp->integer == 1)
        goto dup;

    return;

dup:
    // duplicate the current state so lerping doesn't hurt anything
    *ops = *ps;
}

/*
==================
CL_DeltaFrame

A valid frame has been parsed.
==================
*/
void CL_DeltaFrame(void)
{
    centity_t           *ent;
    entity_state_t      *state;
    int                 i, j;
    int                 framenum;
    int                 prevstate = cls.state;

    // getting a valid frame message ends the connection process
    if (cls.state == ca_precached)
        set_active_state();

    // Start of a new view weapon animation frame. Same reasoning as the alias
    // model animation below: the frame number steps at 10 Hz whatever the
    // server tick is, so the interpolation has to run on the animation's clock.
    if (cl.frame.ps.gunframe != cl.oldframe.ps.gunframe) {
        cl.gun_prev_frame = cl.oldframe.ps.gunframe;
        cl.gun_anim_start = cl.servertime;
    }

    // set server time
    framenum = cl.frame.number - cl.serverdelta;
    cl.servertime = framenum * CL_FRAMETIME;
#if USE_FPS
    cl.keyservertime = (framenum / cl.framediv) * BASE_FRAMETIME;
#endif

    // rebuild the list of solid entities for this frame
    cl.numSolidEntities = 0;

    // initialize position of the player's own entity from playerstate.
    // this is needed in situations when player entity is invisible, but
    // server sends an effect referencing it's origin (such as MZ_LOGIN, etc)
    ent = &cl_entities[cl.frame.clientNum + 1];
    Com_PlayerToEntityState(&cl.frame.ps, &ent->current);

    for (i = 0; i < cl.frame.numEntities; i++) {
        j = (cl.frame.firstEntity + i) & PARSE_ENTITIES_MASK;
        state = &cl.entityStates[j];

        // set current and prev
        parse_entity_update(state);

        // fire events
        parse_entity_event(state->number);
    }

    if (cls.demo.recording && !cls.demo.paused && !cls.demo.seeking && CL_FRAMESYNC) {
        CL_EmitDemoFrame();
    }

    if (prevstate == ca_precached)
        CL_GTV_Resume();
    else
        CL_GTV_EmitFrame();

    if (cls.demo.playback) {
        // this delta has nothing to do with local viewangles,
        // clear it to avoid interfering with demo freelook hack
        VectorClear(cl.frame.ps.pmove.delta_angles);
    }

    if (cl.oldframe.ps.pmove.pm_type != cl.frame.ps.pmove.pm_type) {
        IN_Activate();
    }

    check_player_lerp(&cl.oldframe, &cl.frame, 1);

    // what this frame says we lost (GAMEPAD RUMBLE, input.c): the same player,
    // frame after frame, not a demo being skipped through
    if (cl.oldframe.valid && cl.oldframe.clientNum == cl.frame.clientNum &&
        prevstate == ca_active && !cls.demo.seeking)
        CL_RumbleFrame(&cl.oldframe.ps, &cl.frame.ps);

#if USE_FPS
    if (CL_FRAMESYNC)
        check_player_lerp(&cl.oldkeyframe, &cl.keyframe, cl.framediv);
#endif

    CL_CheckPredictionError();

    // which of the shots of ours this packet's flashes and sounds were
    // already predicted (q3weapons.c)
    CL_Q3W_FrameParsed();

    SCR_SetCrosshairColor();
}

#if USE_DEBUG
// for debugging problems when out-of-date entity origin is referenced
void CL_CheckEntityPresent(int entnum, const char *what)
{
    centity_t *e;

    if (entnum == cl.frame.clientNum + 1) {
        return; // player entity = current
    }

    e = &cl_entities[entnum];
    if (e->serverframe == cl.frame.number) {
        return; // current
    }

    if (e->serverframe) {
        Com_LPrintf(PRINT_DEVELOPER,
                    "SERVER BUG: %s on entity %d last seen %d frames ago\n",
                    what, entnum, cl.frame.number - e->serverframe);
    } else {
        Com_LPrintf(PRINT_DEVELOPER,
                    "SERVER BUG: %s on entity %d never seen before\n",
                    what, entnum);
    }
}
#endif


/*
==========================================================================

INTERPOLATE BETWEEN FRAMES TO GET RENDERING PARMS

==========================================================================
*/

// Use a static entity ID on some things because the renderer relies on eid to match between meshes
// on the current and previous frames.
#define RESERVED_ENTITIY_GUN 1
#define RESERVED_ENTITIY_TESTMODEL 2
#define RESERVED_ENTITIY_COUNT 3
// A client-side effect entity that shadows a packet entity needs an id of
// its own, well clear of the packet ids (which are cent->id +
// RESERVED_ENTITIY_COUNT, counting up from 1 as entities are created).
#define RESERVED_ENTITIY_TRACKER_SHELL 0x20000000
// Half-extent of models/items/spawngro frame 2 (grow03), measured off the
// md2: x[-35.6,36.0] y[-35.7,35.6] z[-34.2,33.6].
#define TRACKER_SHELL_MODEL_RADIUS 36.03f

static int adjust_shell_fx(int renderfx)
{
	// PMM - at this point, all of the shells have been handled
	// if we're in the rogue pack, set up the custom mixing, otherwise just
	// keep going
	if (!strcmp(fs_game->string, "rogue")) {
		// all of the solo colors are fine.  we need to catch any of the combinations that look bad
		// (double & half) and turn them into the appropriate color, and make double/quad something special
		if (renderfx & RF_SHELL_HALF_DAM) {
			// ditch the half damage shell if any of red, blue, or double are on
			if (renderfx & (RF_SHELL_RED | RF_SHELL_BLUE | RF_SHELL_DOUBLE))
				renderfx &= ~RF_SHELL_HALF_DAM;
		}

		if (renderfx & RF_SHELL_DOUBLE) {
			// lose the yellow shell if we have a red, blue, or green shell
			if (renderfx & (RF_SHELL_RED | RF_SHELL_BLUE | RF_SHELL_GREEN))
				renderfx &= ~RF_SHELL_DOUBLE;
			// if we have a red shell, turn it to purple by adding blue
			if (renderfx & RF_SHELL_RED)
				renderfx |= RF_SHELL_BLUE;
			// if we have a blue shell (and not a red shell), turn it to cyan by adding green
			else if (renderfx & RF_SHELL_BLUE) {
				// go to green if it's on already, otherwise do cyan (flash green)
				if (renderfx & RF_SHELL_GREEN)
					renderfx &= ~RF_SHELL_BLUE;
				else
					renderfx |= RF_SHELL_GREEN;
			}
		}
	}

	return renderfx;
}

// [Q2RTX] Every player model's held weapon exactly as it was drawn this frame -
// origin, angles, frame pair and lerp - by client, for the muzzle flashes to
// find the barrel on (CL_ClientGunMuzzle). Yours used to be the only one kept;
// everyone else's flash sat on a fixed point (Matt, 11-18: bots' flashes off
// to the side of them). Stamped with cls.framecount + 1 (0 = never drawn) like
// the view gun, because there are frames with no player model or no weapon
// model at all.
static entity_t cl_client_gun_ent[MAX_CLIENTS];
static int      cl_client_gun_drawn[MAX_CLIENTS];

/*
WHOSE LOOK AN ENTITY WEARS. An entity drawn as a player (modelindex 255,
outside Quake's VM) wears the clientinfo its skinnum's low byte names - the
rule CL_AddPacketEntities draws it by; a client's own entity is otherwise its
number - 1. In a Quake III demo, or on a Quake III server (game g_q3demo.c),
only the recorded player is entity 1: everyone else is past the clients'
numbers, so `entnum - 1` found an empty or wrong slot. Their flashes then
took them for Quake II bodies and spawned Quake II's flash in the air 18
forward and 16 right of them on top of their Quake III gun's own (Matt,
2026-12-13: "the Q2/Q3A muzzle flashes in the Q3A demos/game"). NULL for
anything else.
*/
clientinfo_t *CL_EntityClientinfo(int entnum)
{
    if (entnum > 0 && entnum < MAX_EDICTS && !cl.q1vm[0]) {
        const entity_state_t *s = &cl_entities[entnum].current;

        if (s->modelindex == MODELINDEX_PLAYER)
            return &cl.clientinfo[s->skinnum & 0xff];
    }
    if (entnum > 0 && entnum <= MAX_CLIENTS)
        return &cl.clientinfo[entnum - 1];
    return NULL;
}

// whether entnum's gun and flash are kept here, by number: a client's, or
// anything drawn as a player within the clients' range of numbers (a Quake
// III demo's players)
static bool CL_KeepsPlayerGun(int entnum)
{
    if (entnum < 1 || entnum > MAX_CLIENTS)
        return false;
    return entnum <= cl.maxclients ||
           (cl_entities[entnum].current.modelindex == MODELINDEX_PLAYER && !cl.q1vm[0]);
}

static void CL_RecordClientGun(int entnum, const entity_t *gun)
{
    if (!CL_KeepsPlayerGun(entnum))
        return;
    cl_client_gun_ent[entnum - 1] = *gun;
    cl_client_gun_drawn[entnum - 1] = cls.framecount + 1;
}

// [Q2RTX] The same for a Quake player, whose gun is part of his body - the
// Quake 1 campaign's player (progs/player.mdl) and the bot match's Ranger - so
// his bolts start on its muzzle (CL_Q1BoltStart), not in his middle (Matt,
// 11-23: "It needs to be a few units higher ... and a few to the side").
static entity_t cl_q1_body_ent[MAX_CLIENTS];
static int      cl_q1_body_drawn[MAX_CLIENTS];

static bool CL_IsQ1PlayerModel(qhandle_t handle)
{
    const model_t *model;
    size_t len;

    if (!handle || (handle & 0x80000000) || !(model = MOD_ForHandle(handle)))
        return false;
    len = strlen(model->name);
    return len >= 16 && !Q_stricmp(model->name + len - 16, "progs/player.mdl");
}

static void CL_RecordQ1Body(int entnum, const entity_t *body)
{
    if (entnum < 1 || entnum > cl.maxclients || entnum > MAX_CLIENTS)
        return;
    cl_q1_body_ent[entnum - 1] = *body;
    cl_q1_body_drawn[entnum - 1] = cls.framecount + 1;
}

/*
===============
CL_ProjectileLight

A projectile's light, each frame it is in flight: the light editor's light of
its kind (lightedit.c A PROJECTILE'S LIGHT - Matt, 2026-12-13: "lights from
projectiles modifiable in the light system"), else as before - V_AddLight, or a
sphere of (size) when the game gave it one.
===============
*/
void CL_ProjectileLight(const char *kind, const vec3_t origin, const vec3_t angles, float radius,
                        float size, float r, float g, float b)
{
    const vec3_t color = { r, g, b };

    if (LE_ProjectileLight(kind, origin, angles, radius, size, color))
        return;
    if (size > 0)
        V_AddSphereLight(origin, radius, r, g, b, size);
    else
        V_AddLight(origin, radius, r, g, b);
}

// a Quake entity's light that rides a projectile: the enforcer's laser, a
// mission pack's laser or plasma bolt - its model's name, "" none
static const char *CL_Q1ProjectileKind(const entity_state_t *s1)
{
    static char kind[MAX_QPATH];
    const char  *model;

    if (s1->modelindex <= 0 || s1->modelindex == MODELINDEX_PLAYER)
        return "";
    model = cl.configstrings[CS_MODEL(s1->modelindex)];
    if (!Q_stristr(model, "laser") && !Q_stristr(model, "lasr") && !Q_stristr(model, "plasma"))
        return "";
    COM_StripExtension(kind, COM_SkipPath(model), sizeof(kind));
    return kind;
}

/*
===============
CL_AddQ1EntityLights

A Quake 1 entity's light effects, on a level its own progs run (CS_Q1VM):
modelindex4 holds them (Q1_LIGHT_*). Quake's CL_RelinkEntities and the
rerelease's coloured ones. Quake's field of particles (EF_BRIGHTFIELD) is not
drawn; nothing the shipped episodes do sets it.
===============
*/
static void CL_AddQ1EntityLights(const entity_state_t *s1, const vec3_t origin, const vec3_t angles)
{
    const int   lights = s1->modelindex4;
    const float flicker = CL_FrameRand(s1->number + 0x20000) & 31;
    const char  *kind = CL_Q1ProjectileKind(s1);
    vec3_t      org;

    // a projectile's (the enforcer's laser): the light editor's, by its model
    if (kind[0] && (lights & (Q1_LIGHT_BRIGHT | Q1_LIGHT_DIM)) &&
        !(lights & (Q1_LIGHT_QUAD | Q1_LIGHT_PENTA | Q1_LIGHT_CANDLE))) {
        if (lights & Q1_LIGHT_BRIGHT) {
            VectorCopy(origin, org);
            org[2] += 16;
            CL_ProjectileLight(kind, org, angles, 400 + flicker, 0, 1.0f, 1.0f, 1.0f);
        }
        if (lights & Q1_LIGHT_DIM)
            CL_ProjectileLight(kind, origin, angles, 200 + flicker, 0, 1.0f, 1.0f, 1.0f);
        return;
    }

    if (lights & Q1_LIGHT_BRIGHT) {
        VectorCopy(origin, org);
        org[2] += 16;
        V_AddLight(org, 400 + flicker, 1.0f, 1.0f, 1.0f);
    }
    if (lights & Q1_LIGHT_DIM)
        V_AddLight(origin, 200 + flicker, 1.0f, 1.0f, 1.0f);
    if (lights & Q1_LIGHT_QUAD)
        V_AddLight(origin, 200 + flicker, 0.25f, 0.25f, 1.0f);
    if (lights & Q1_LIGHT_PENTA)
        V_AddLight(origin, 200 + flicker, 1.0f, 0.25f, 0.25f);
    if (lights & Q1_LIGHT_CANDLE)
        V_AddLight(origin, 100 + flicker * 0.5f, 1.0f, 0.7f, 0.4f);
}

/*
===============
CL_AddPacketEntities

===============
*/
static void CL_AddPacketEntities(void)
{
    entity_t            ent;
    entity_state_t      *s1;
    float               autorotate;
    int                 i;
    int                 pnum;
    centity_t           *cent;
    int                 autoanim;
    clientinfo_t        *ci;
    unsigned int        effects, renderfx;

	
    // bonus items rotate at a fixed rate
    autorotate = anglemod(cl.time * 0.1f);

    // brush models can auto animate their frames
    autoanim = 2 * cl.time / 1000;
	
    memset(&ent, 0, sizeof(ent));
    cl.numBloodBodies = 0;

    for (pnum = 0; pnum < cl.frame.numEntities; pnum++) {
        i = (cl.frame.firstEntity + pnum) & PARSE_ENTITIES_MASK;
        s1 = &cl.entityStates[i];

        cent = &cl_entities[s1->number];

        // a levelshot (levelshot.c) leaves you out of the picture
        if (s1->number == cl.frame.clientNum + 1 && CL_LevelshotActive())
            continue;

        ent.id = cent->id + RESERVED_ENTITIY_COUNT;
        ent.blood_key = 0;  // only the main model's add below sets it

        // a Quake III player model (q3player.c): drawn as its parts and the
        // gun in its hand instead of the main model and modelindex2
        const clientinfo_t  *q3ci = NULL;
        // Quake's Ranger (q1player.c): his own frames, and his gun is in the model
        const clientinfo_t  *q1ci = NULL;
        entity_t            q3parts[Q3P_NUM_PARTS];
        int                 q3n = 0, q3gun = -1;

        // (ent) is memset once before this loop, not per entity, so anything
        // only some entity kinds assign leaks into every later entity of the
        // same frame. misc_flare sets ent.scale and brush models never do,
        // which let a flare's scale reach a func_door - create_entity_matrix()
        // then scaled the door about the world origin and threw it out of its
        // doorway, so it read as flickering out of existence.
        //
        // The rerelease's per-entity scale arrives in s1->scale (U_SCALE), so
        // this doubles as the assignment for it: 0 means unscaled, and
        // create_entity_matrix() already treats 0 as 1.0.
        ent.scale = s1->scale;
		
        effects = s1->effects;
        renderfx = s1->renderfx & ~(RF_Q3_QUAD | RF_CLOAK | RF_Q3_ITEM | RF_DECAL);	// ours alone, set below

        // the bot match's Quake III guns (q3weapons.c): a pickup with both
        // games' guns, or with no model Quake III's plasma ball
        const bool q3item = (s1->renderfx & RF_Q3_ITEM) != 0;

        // the invisibility powerup on a player (p_view.c's RF_TRANSLUCENT, which
        // blinks off in its last three seconds): the RTX renderers draw the body
        // and the weapon in its hands as water (RF_CLOAK). Matt, 2026-11-17.
        // (on a Quake 1 level run by its progs, 255 is just a model: CS_Q1VM)
        const bool player_model = s1->modelindex == 255 && !cl.q1vm[0];
        const int cloak = ((renderfx & RF_TRANSLUCENT) && player_model) ? RF_CLOAK : 0;


	
		
		
		//if (effects == EF_GIBSCALE) {
		//	if (ent.scale == 0) {
		//		ent.scale = .25; //crandom();
		//	}
		//}
		
		
        // set frame
        if (effects & EF_ANIM01)
            ent.frame = autoanim & 1;
        else if (effects & EF_ANIM23)
            ent.frame = 2 + (autoanim & 1);
        else if (effects & EF_ANIM_ALL)
            ent.frame = autoanim;
        else if (effects & EF_ANIM_ALLFAST)
            ent.frame = cl.time / 100;
        else
            ent.frame = s1->frame;

        // quad and pent can do different things on client
        if (effects & EF_PENT) {
            effects &= ~EF_PENT;
            effects |= EF_COLOR_SHELL;
            renderfx |= RF_SHELL_RED;
        }

        if (effects & EF_QUAD) {
            effects &= ~EF_QUAD;
            effects |= EF_COLOR_SHELL;
            renderfx |= RF_SHELL_BLUE;
            // Quake III's lightning look on its own maps (RF_Q3_QUAD)
            if (cl.bsp && cl.bsp->q3)
                renderfx |= RF_Q3_QUAD;
        }

        // Quake III's quad pickup (g_q3.c Q3_QUAD_MODEL, placed or dropped) wears
        // the lightning a quad player does, its chrome under it - the ring round
        // it too, below (Matt, 2026-11-17). No shell: just the lightning.
        if (cl.bsp && cl.bsp->q3 && s1->modelindex > 0 && s1->modelindex < 255
            && !Q_strcasecmp(cl.configstrings[CS_MODEL(s1->modelindex)], "models/powerups/instant/quad.md3"))
            renderfx |= RF_Q3_QUAD;

        if (effects & EF_DOUBLE) {
            effects &= ~EF_DOUBLE;
            effects |= EF_COLOR_SHELL;
            renderfx |= RF_SHELL_DOUBLE;
        }

        if (effects & EF_HALF_DAMAGE) {
            effects &= ~EF_HALF_DAMAGE;
            effects |= EF_COLOR_SHELL;
            renderfx |= RF_SHELL_HALF_DAM;
        }

        // optionally remove the glowing effect - a GL menu setting, so it
        // stays out of the RTX renderer, where RF_GLOW on a beam is lightning
        if (cl_noglow->integer && !CL_PathTraced())
            renderfx &= ~RF_GLOW;

        ent.oldframe = cent->prev.frame;
        ent.backlerp = 1.0f - cl.lerpfrac;

        if (renderfx & RF_FRAMELERP) {
            // step origin discretely, because the frames
            // do the animation properly
            VectorCopy(cent->current.origin, ent.origin);
            VectorCopy(cent->current.old_origin, ent.oldorigin);  // FIXME
        } else if (renderfx & RF_BEAM) {
            // interpolate start and end points for beams
            LerpVector(cent->prev.origin, cent->current.origin,
                       cl.lerpfrac, ent.origin);
            LerpVector(cent->prev.old_origin, cent->current.old_origin,
                       cl.lerpfrac, ent.oldorigin);
        } else {
            if (s1->number == cl.frame.clientNum + 1) {
                // use predicted origin
                VectorCopy(cl.playerEntityOrigin, ent.origin);
                VectorCopy(cl.playerEntityOrigin, ent.oldorigin);
            } else {
                // interpolate origin
                LerpVector(cent->prev.origin, cent->current.origin,
                           cl.lerpfrac, ent.origin);
                VectorCopy(ent.origin, ent.oldorigin);
            }
            // Run alias model animation over its own interval rather than the
            // server's. They are the same thing at 10 Hz, which is why this is
            // skipped there and the plain cl.lerpfrac above stands. A rerelease
            // demo runs the server at 40 Hz while still stepping animation at
            // 10 Hz, so lerping across the 25 ms server tick would hold each
            // pose for three ticks and then snap through the fourth - the whole
            // scene animating in steps no matter how high the frame rate is.
            if (cl.frametime != BASE_FRAMETIME && cent->prev_frame != s1->frame) {
                int delta = cl.time - cent->anim_start;
                float frac;

                if (delta > BASE_FRAMETIME) {
                    cent->prev_frame = s1->frame;
                    frac = 1;
                } else if (delta > 0) {
                    frac = delta * BASE_1_FRAMETIME;
                } else {
                    frac = 0;
                }

                ent.oldframe = cent->prev_frame;
                ent.backlerp = 1.0f - frac;
            }
        }

        // rerelease target_light - a switchable dynamic light with no model.
        // s.frame is the radius, s.skinnum the packed RGBA. The map turns it
        // off by setting SVF_NOCLIENT, so simply being here means it is on.
        if (renderfx & RF_CUSTOM_LIGHT) {
            float r = ((s1->skinnum >> 24) & 0xff) / 255.0f;
            float g = ((s1->skinnum >> 16) & 0xff) / 255.0f;
            float b = ((s1->skinnum >>  8) & 0xff) / 255.0f;

            V_AddLight(ent.origin, s1->frame, r, g, b);

            // A target_light is a point entity that never moves - a lamp of the
            // map's, not a flash - so the froxel fog keeps it on the long history
            // with the map's own lights and the light editor's, where it is not
            // noisy. Matt, on the three that light q64/rtest's intro: "using
            // froxel grid with the faster history". Switched and flickering ones
            // too: a light-editor light with a flicker style is a fixture as well.
            V_MarkLightFixture();
            goto skip;
        }

        // rerelease misc_flare - a camera-facing corona quad, drawn by the
        // path tracer's sprite pass. See SP_misc_flare for the state layout.
        if (renderfx & RF_FLARE) {
            vec3_t  delta;
            float   dist, fade_start, fade_end, alpha = 1.0f;

            // only the path tracers know how to draw one (transparency.c)
            if (!CL_PathTraced() || !cl_flares->integer)
                goto skip;

            VectorSubtract(ent.origin, cl.refdef.vieworg, delta);
            dist = VectorLength(delta);

            fade_start = s1->modelindex2 * FLARE_FADE_UNIT;
            fade_end = s1->modelindex3 * FLARE_FADE_UNIT;

            // The flare fades IN with distance. Every flare in every map has
            // fade_end_dist above fade_start_dist, and 55 of them set a start
            // with no end at all - which only makes sense this way round: the
            // maps use it to keep a big corona off the screen when the player
            // is standing right at the lamp.
            if (fade_end > fade_start)
                alpha = (dist - fade_start) / (fade_end - fade_start);
            else if (dist < fade_start)
                alpha = 0.0f;

            clamp(alpha, 0.0f, 1.0f);

            if (alpha <= 0.0f)
                goto skip;

            ent.model = 0;
            ent.skinnum = 0;
            ent.skin = 0;
            ent.frame = cl.image_precache[s1->frame & (MAX_IMAGES - 1)];
            ent.scale = s1->modelindex4 * FLARE_SCALE_UNIT;
            // the game packs "rgba" as R:G:B:A from the top byte down, and
            // the sprite shader unpacks it the same way, so pass it straight
            // through with the alpha byte forced opaque - the fade lives in
            // ent.alpha instead.
            ent.rgba.u32 = (s1->skinnum & 0xffffff00u) | 0xffu;
            ent.alpha = alpha * (((s1->skinnum) & 0xff) / 255.0f);
            ent.flags = renderfx;
            // the sprite pass turns a flare by angles[ROLL] (the Quake III
            // plasma ball's spin), and `ent` still holds the last entity's
            VectorClear(ent.angles);

            if (!ent.frame || ent.alpha <= 0.0f)
                goto skip;

            V_AddEntity(&ent);
            goto skip;
        }

        if ((effects & EF_GIB) && !cl_gibs->integer) {
            goto skip;
        }

        // create a new entity

        // tweak the color of beams
        if (renderfx & RF_BEAM) {
            // the four beam colors are encoded in 32 bits of skinnum (hack)
            ent.alpha = 0.30f;
            ent.skinnum = (s1->skinnum >> ((CL_FrameRand(s1->number) % 4) * 8)) & 0xff;
            ent.model = 0;
        } else {
            // set skin
            if (player_model) {
                // use custom player skin
                ent.skinnum = 0;
                ci = &cl.clientinfo[s1->skinnum & 0xff];
                ent.skin = ci->skin;
                ent.model = ci->model;
                if (ci->q3.q3 && ci->model) {
                    // its skin is a skinnum on each part (Q3P_PatchMD3);
                    // there is no disguise skin to wear
                    q3ci = ci;
                } else if (ci->q1 && ci->model) {
                    // the Ranger in his own skin, Quake II's frames as Quake's,
                    // his attack by the gun the server says he holds
                    q1pgun_t gun = Q1P_GUN_SHOTGUN;

                    if (s1->modelindex2 == 255) {
                        i = (s1->skinnum >> 8) & 0xff;
                        if (i < cl.numWeaponModels)
                            gun = Q1P_GunOfVWep(cl.weaponModels[i]);
                    }
                    q1ci = ci;
                    ent.frame = Q1P_Frame(ent.frame, gun);
                    ent.oldframe = Q1P_Frame(ent.oldframe, gun);
                } else if (!ent.skin || !ent.model) {
                    ent.skin = cl.baseclientinfo.skin;
                    ent.model = cl.baseclientinfo.model;
                    ci = &cl.baseclientinfo;
                }
                if ((renderfx & RF_USE_DISGUISE) && !q3ci && !q1ci) {
                    char buffer[MAX_QPATH];

                    Q_concat(buffer, sizeof(buffer), "players/", ci->model_name, "/disguise.pcx");
                    ent.skin = R_RegisterSkin(buffer);
                }
            } else {
                ent.skinnum = s1->skinnum;
                ent.skin = 0;
				
                ent.model = cl.model_draw[s1->modelindex];
                if (ent.model == cl_mod_laser || ent.model == cl_mod_dmspot)
                    renderfx |= RF_NOSHADOW;

                // a Quake 1 add-on's model drawn as id1's md5, in one of the
                // skins only the add-on's .mdl has (rogue's multi-grenade ogre,
                // its red team Ranger): that .mdl (refresh/models.c MOD_LoadQuake1)
                if (ent.model && !(ent.model & 0x80000000)) {
                    const model_t *q1m = MOD_ForHandle(ent.model);
                    if (q1m && q1m->q1_skin_model && ent.skinnum >= q1m->q1_md5_skins)
                        ent.model = q1m->q1_skin_model;
                }

                // Quake III's rocket with NVIDIA Flow burning at its tail: its
                // own flame cards left off (refresh/models.c A QUAKE III ROCKET
                // WITHOUT ITS FLAME CARDS, CL_RocketFlowBurns)
                if ((effects & EF_ROCKET) && ent.model && !(ent.model & 0x80000000) &&
                    CL_RocketFlowBurns(cent)) {
                    const model_t *rm = MOD_ForHandle(ent.model);
                    if (rm && rm->flame_free_model)
                        ent.model = rm->flame_free_model;
                }

                // a pickup with Quake II's gun in modelindex and Quake III's
                // in modelindex2: our own game's, Quake III's half as big
                // again as Quake III draws its guns on the ground. Quake's
                // Ranger sees what he takes from it, in modelindex3 (baseq2
                // g_q1weap.c Q1W_ItemModel): Quake's gun, or for one Quake
                // has nothing like (the BFG10K) the map's game's, which is
                // one of the other two indices
                if (q3item && s1->modelindex2 && cl.model_draw[s1->modelindex2]) {
                    int pick = s1->modelindex;

                    if (s1->modelindex3 && cl.model_draw[s1->modelindex3] && CL_Q1W_Self())
                        pick = s1->modelindex3;
                    else if (CL_Q3W_Self())
                        pick = s1->modelindex2;

                    if (pick == s1->modelindex2) {
                        ent.model = cl.model_draw[pick];
                        if (!ent.scale)
                            ent.scale = 1.5f;
                    } else if (pick != s1->modelindex) {
                        // Quake's, as Quake draws it: its own size, and
                        // floating 24-40 units over the floor where Quake
                        // stands the item's origin. This pickup's box is
                        // Quake II's, its origin 15 over the floor.
                        ent.model = cl.model_draw[pick];
                        ent.scale = 0;
                        ent.origin[2] -= 15;
                        ent.oldorigin[2] -= 15;
                    }
                }
                // and Quake III's railgun drawn as Q2RTX's (cl_classic_railgun 0)
                if (cl.q3_weapons)
                    CL_Q3W_ItemModel(&ent);
            }
        }

        // only used for black hole model right now, FIXME: do better
        if ((renderfx & RF_TRANSLUCENT) && !(renderfx & RF_BEAM))
            ent.alpha = 0.70f;

        // render effects (fullbright, translucent, etc)
        if ((effects & EF_COLOR_SHELL))
            ent.flags = renderfx & RF_FRAMELERP;    // renderfx go on color shell entity
        else
            ent.flags = renderfx;

        // calculate angles
        if (effects & EF_ROTATE) {  // some bonus items auto-rotate
            ent.angles[0] = 0;
            ent.angles[1] = autorotate;
            ent.angles[2] = 0;
        } else if (effects & EF_SPINNINGLIGHTS) {
            vec3_t forward;
            vec3_t start;

            ent.angles[0] = 0;
            ent.angles[1] = anglemod(cl.time / 2) + s1->angles[1];
            ent.angles[2] = 180;

            AngleVectors(ent.angles, forward, NULL, NULL);
            VectorMA(ent.origin, 64, forward, start);
            V_AddLight(start, 100, 1, 0, 0);
        } else if (s1->number == cl.frame.clientNum + 1) {
            VectorCopy(cl.playerEntityAngles, ent.angles);      // use predicted angles
        } else { // interpolate angles
            LerpAngles(cent->prev.angles, cent->current.angles,
                       cl.lerpfrac, ent.angles);

            // mimic original ref_gl "leaning" bug (uuugly!)
            if (player_model && cl_rollhack->integer) {
                ent.angles[ROLL] = -ent.angles[ROLL];
            }
        }

        int base_entity_flags = 0;

        if (s1->number == cl.frame.clientNum + 1) {
            if (effects & EF_FLAG1)
                V_AddLight(ent.origin, 225, 1.0f, 0.1f, 0.1f);
            else if (effects & EF_FLAG2)
                V_AddLight(ent.origin, 225, 0.1f, 0.1f, 1.0f);
            else if (effects & EF_TAGTRAIL)
                V_AddLight(ent.origin, 225, 1.0f, 1.0f, 0.0f);
            // [Q2RTX] no negative light here either - see the note further
            // down at the EF_TRACKERTRAIL trail branch. A light with negative
            // radiance removes energy from the whole room in a path tracer.
            else if (effects & EF_TRACKERTRAIL)
                (void)0;

			if (!cl.thirdPersonView)
			{
				if(CL_PathTraced())
					base_entity_flags |= RF_VIEWERMODEL;    // only draw from mirrors
				else
                goto skip;
            }

			// don't tilt the model - looks weird
			ent.angles[0] = 0.f;

			// offset the model back a bit to make the view point located in front of the head
			vec3_t angles = { 0.f, ent.angles[1], 0.f };
			vec3_t forward;
			AngleVectors(angles, forward, NULL, NULL);

			float offset = -15.f;
			VectorMA(ent.origin, offset, forward, ent.origin);
			VectorMA(ent.oldorigin, offset, forward, ent.oldorigin);
        }

        // if set to invisible, skip
        if (!s1->modelindex) {
            if (q3item)
                CL_Q3W_AddSprite(s1, ent.origin);
            goto skip;
        }

        // NVIDIA Flow's plasma: the ball's trail, or what became of its blast
        int flow_bfg = 0;
        if (effects & EF_BFG) {
            ent.flags |= RF_TRANSLUCENT;
            ent.alpha = 0.30f;
            flow_bfg = CL_FlowBfgBall(s1->number, ent.origin, effects & EF_ANIM_ALLFAST,
                                      s1->scale > 0 ? s1->scale : 1.0f);
        }

        if (effects & EF_PLASMA) {
            ent.flags |= RF_TRANSLUCENT;
            ent.alpha = 0.6f;
        }

        if (effects & EF_SPHERETRANS) {
            // [Q2RTX] The monster-spawn sphere and friends. A MODEL has no
            // BSP surface flags, so unlike the map's force fields - which are
            // transparent because the brush carries SURF_TRANS66 - the only
            // opacity lever here is this entity alpha, exposed as a cvar so it
            // can be tuned by eye at runtime.
            //
            // This only does anything if the model's material is a kind that
            // honours alpha, and the spawngro materials are NOT: they are
            // `kind WATER` + `curved_water`, which the renderer sends down the
            // GLASS path so the shell refracts and shows its own texture.
            // Alpha on a model is broken in its own right too - the split
            // rewrites the kind to TRANSP_MODEL, which is_transparent() does
            // not match, so the see-through field is never traced and the
            // model only darkens. Tune the shell with base_factor in
            // rerelease/materials/rerelease.mat instead.
            //
            // There used to be a x2 here for EF_TRACKERTRAIL (the disruptor
            // shell). With the clamp below that made every value from 0.5 up
            // fully opaque, i.e. half the slider did nothing - tuning noise
            // from when alpha was not being honoured at all. The cvar now means
            // what it says on both effects.
            ent.flags |= RF_TRANSLUCENT;
            ent.alpha = cl_spheretrans_alpha->value;
            if (ent.alpha < 0.02f)
                ent.alpha = 0.02f;
            else if (ent.alpha > 1.0f)
                ent.alpha = 1.0f;
        }

        // [rerelease] per-entity alpha (U_ALPHA). 0 is "unset", so an entity
        // that never touches it stays opaque; 1 is opaque too, which is what
        // the rerelease's fades reset to. Only the range between the two needs
        // RF_TRANSLUCENT, and it is set last on purpose so an explicit alpha
        // wins over the effects-driven values above. mgu5m1's red_field and
        // mgu5m3's twelve final_laser func_doors are the map-driven users.
        if (s1->alpha > 0.f && s1->alpha < 1.f) {
            ent.flags |= RF_TRANSLUCENT;
            ent.alpha = s1->alpha;
        }

        ent.flags |= base_entity_flags | cloak;

		// in rtx mode, the base entity has the renderfx for shells
		if ((effects & EF_COLOR_SHELL) && CL_PathTraced()) {
			renderfx = adjust_shell_fx(renderfx);
			ent.flags |= renderfx;
		}

        // cl_blood_skin: the main model's key into the renderer's blood masks,
        // and the body blood can land on (effects.c). Not a Quake III body:
        // the blood code knows one model per body, and it is three.
        if (!q3ci)
            CL_BloodNoteBody(cent, &ent, effects, renderfx, s1->number == cl.frame.clientNum + 1);

        // add to refresh list
        if (q3ci) {
            q3n = CL_AddQ3Player(cent, q3ci, &ent, s1->number == cl.frame.clientNum + 1, q3parts, &q3gun);
            for (int k = 0; k < q3n; k++)
                V_AddEntity(&q3parts[k]);
            // a Quake III gun's barrel and flash, in its hand
            if (q3gun >= 0)
                CL_Q3W_AddGunParts(&q3parts[q3gun], s1->number);
        } else if (!(flow_bfg & CL_FLOW_HIDE)) {
            V_AddEntity(&ent);
            CL_Q3W_AddGunParts(&ent, 0);    // on the ground: its barrel
            // a Quake player: his gun is in this model (CL_Q1BoltStart)
            if (s1->number <= cl.maxclients && (q1ci || CL_IsQ1PlayerModel(ent.model)))
                CL_RecordQ1Body(s1->number, &ent);
        }
        ent.blood_key = 0;  // not the linked models, shells and the rest

		// add dlights for flares
		model_t* model;
		if (ent.model && !(ent.model & 0x80000000) &&
			(model = MOD_ForHandle(ent.model)))
		{
			if (model->model_class == MCLASS_FLARE)
			{
				float phase = (float)cl.time * 0.03f + (float)ent.id;
				float anim = sinf(phase);

				float offset = anim * 1.5f + 5.f;
				float brightness = anim * 0.2f + 0.8f;

				/* ON QUAKE 1's LEVELS (the flare gun of g_q1vm_game.c; Matt, 2026-12-12,
				   mg3/map2: "These flares are only giving off a tiny amount of red
				   light"). The same light as on Quake II's - but the walls it falls on
				   are Quake 1's raw palette, area-averaged linear (0.048, 0.029, 0.017)
				   on map2 and e1m1 alike, with no base_factor in quake1.mat, where
				   Quake II's carry base_factor 2.5 (base1 rock ~ (0.095, 0.07, 0.05)).
				   So they gave back about 2.3 times less of it, and redder.
				   cl_flare_light_q1 multiplies it there; 2.5 = Quake II's base_factor.
				   Live. 1 = as on Quake II. */
				if (cl.bsp && cl.bsp->q1)
					brightness *= Cvar_ClampValue(cl_flare_light_q1, 0, 100);

				vec3_t origin;
				VectorCopy(ent.origin, origin);
				origin[2] += offset;

				V_AddSphereLight(origin, 500.f, 1.6f * brightness, 1.0f * brightness, 0.2f * brightness, 5.f);
                    }
                }

        // color shells generate a separate entity for the main model
        if ((effects & EF_COLOR_SHELL) && !CL_PathTraced()) {
			renderfx = adjust_shell_fx(renderfx);
            if (q3ci) {
                // a shell on each body part, none on the gun - as the md2
                for (int k = 0; k < q3n; k++) {
                    if (k == q3gun)
                        continue;
                    entity_t shell = q3parts[k];

                    shell.flags = renderfx | RF_TRANSLUCENT | base_entity_flags;
                    shell.alpha = 0.30f;
                    V_AddEntity(&shell);
                }
            } else {
                ent.flags = renderfx | RF_TRANSLUCENT | base_entity_flags;
                ent.alpha = 0.30f;
                V_AddEntity(&ent);
            }
        }

        ent.skin = 0;       // never use a custom skin on others
        ent.skinnum = 0;
        ent.flags = base_entity_flags;
        ent.alpha = 0;

        // duplicate for linked models
        if (s1->modelindex2 && q3ci) {
            // the gun went in with the Quake III parts, in its hand; the
            // player's flash comes off it (CL_ClientGunMuzzle)
            if (q3gun >= 0)
                CL_RecordClientGun(s1->number, &q3parts[q3gun]);
        } else if (s1->modelindex2 == 255 && q1ci) {
            // the Ranger's gun is part of his model: nothing to add, and his
            // flash stays at the fixed point (his bolts do start on its
            // muzzle: CL_RecordQ1Body above, CL_Q1BoltStart)
        } else if (s1->modelindex2 && !q3item) {
            if (s1->modelindex2 == 255) {
                // custom weapon
                ci = &cl.clientinfo[s1->skinnum & 0xff];
                // 0 is default weapon model. ONE byte: the rerelease packs
                // its player skinnum as client | vwep << 8 | viewheight << 16
                // | team/poi << 24 (player_skinnum_t, P_AssignClientSkinnum),
                // so all of skinnum >> 8 was ~22 * 256 + vwep - always out of
                // range, and every rerelease player held weapon.md2. The
                // classic games never set anything above the vwep byte.
                i = (s1->skinnum >> 8) & 0xff;
                if (i < 0 || i > cl.numWeaponModels - 1)
                    i = 0;
                ent.model = ci->weaponmodel[i];
                if (!ent.model) {
                    if (i != 0)
                        ent.model = ci->weaponmodel[0];
                    if (!ent.model)
                        ent.model = cl.baseclientinfo.weaponmodel[0];
                }
            } else
                ent.model = cl.model_draw[s1->modelindex2];

            // PMM - check for the defender sphere shell .. make it translucent
            if (!Q_strcasecmp(cl.configstrings[CS_MODEL(s1->modelindex2)], "models/items/shell/tris.md2")) {
                ent.alpha = 0.32f;
                ent.flags = RF_TRANSLUCENT;
            }

			if ((effects & EF_COLOR_SHELL) && CL_PathTraced()) {
				ent.flags |= renderfx;
			}

            ent.flags |= cloak;     // the cloaked player's weapon, as the body
            ent.flags |= renderfx & RF_Q3_QUAD;     // the quad pickup's ring, as the quad

            V_AddEntity(&ent);

            CL_RecordClientGun(s1->number, &ent);

            //PGM - make sure these get reset.
            ent.flags = base_entity_flags;
            ent.alpha = 0;
        }

        // (on a pickup with both games' guns it is the Ranger's, drawn above
        // in place of the others)
        if (s1->modelindex3 && !q3item) {
            ent.model = cl.model_draw[s1->modelindex3];
            if (player_model && !Q_strncasecmp(cl.configstrings[CS_MODEL(s1->modelindex3)], "models/flags/", 13)) {
                // Quake III's flag on a carrier (baseq2 g_ctf.c, WHOSE ART):
                // one frame, behind the back and turned edge-on, as its
                // cgame's CG_TrailItem held it - not on Quake II's frames
                entity_t    flag = ent;
                vec3_t      yaw, forward;

                VectorSet(yaw, 0, ent.angles[YAW], 0);
                AngleVectors(yaw, forward, NULL, NULL);
                VectorMA(ent.origin, -16, forward, flag.origin);
                flag.origin[2] += 16;
                VectorCopy(flag.origin, flag.oldorigin);
                VectorSet(flag.angles, 0, ent.angles[YAW] + 90, 0);
                flag.frame = flag.oldframe = 0;
                flag.backlerp = 0;
                V_AddEntity(&flag);
            } else {
                V_AddEntity(&ent);
            }
        }

        if (s1->modelindex4 && cl.q1vm[0]) {
            // Quake 1's lights (Q1_LIGHT_*), not a model
            CL_AddQ1EntityLights(s1, ent.origin, ent.angles);
        } else if (s1->modelindex4) {
            ent.model = cl.model_draw[s1->modelindex4];
            V_AddEntity(&ent);
        }

        if (effects & EF_POWERSCREEN) {
            ent.model = cl_mod_powerscreen;
            ent.oldframe = 0;
            ent.frame = 0;
            ent.flags |= (RF_TRANSLUCENT | RF_SHELL_GREEN);
            ent.alpha = 0.30f;
            V_AddEntity(&ent);
        }

        // rerelease: a barrel burning down its fuse. Handled here rather than in
        // the else-if chain below, which is for movement trails - this is a
        // stationary emitter and must not compete with them.
        if (effects & EF_BARREL_EXPLODING) {
            CL_BarrelBurnEffect(cent, ent.origin);
            V_AddLight(ent.origin, 100 + (CL_FrameRand(s1->number + 0x10000) % 60), 1.0f, 0.6f, 0.15f);
        }

        // add automatic particle trails
        if (effects & ~EF_ROTATE) {
            if (effects & EF_ROCKET) {
                if (!(cl_disable_particles->integer & NOPART_ROCKET_TRAIL)) {
                    // a Quake lava ball: Quake's rocket flag, but its smoke only
                    if (CL_IsLavaBall(s1->modelindex))
                        CL_LavaBallTrail(cent->lerp_origin, ent.origin, cent);
                    else
                        CL_RocketTrail(cent->lerp_origin, ent.origin, cent);
                }
                // under water yellower and stronger: the water takes the red
                // first (CL_RocketTrail)
                // (each kind's light is the light editor's: CL_ProjectileLight)
                const char *kind = CL_IsLavaBall(s1->modelindex) ? "lavaball" : "rocket";
                if (CL_RocketUnderwater(ent.origin))
                    CL_RocketWaterLight(kind, ent.origin, ent.angles);
                else if (cl_dlight_hacks->integer & DLHACK_ROCKET_COLOR)
                    CL_ProjectileLight(kind, ent.origin, ent.angles, 200, 0, 1, 0.23f, 0);
                else
                    CL_ProjectileLight(kind, ent.origin, ent.angles, 200, 0, 0.6f, 0.4f, 0.12f);
            } else if (effects & EF_BLASTER) {
                if (effects & EF_TRACKER) {
                    CL_BlasterTrail2(cent->lerp_origin, ent.origin);
                    CL_ProjectileLight("blaster2", ent.origin, ent.angles, 200, 0, 0.1f, 0.4f, 0.12f);
                } else {
                    CL_BlasterTrail(cent->lerp_origin, ent.origin);
                    if (cl_blaster_color->integer)
                        CL_ProjectileLight("blaster", ent.origin, ent.angles, 200, 0, 0.9f, 0.7f, 0.9f);
                    else
                        CL_ProjectileLight("blaster", ent.origin, ent.angles, 200, 0, 0.6f, 0.4f, 0.12f);
                }
            } else if (effects & EF_HYPERBLASTER) {
				if (effects & EF_TRACKER) {
					CL_BlasterTrail2(cent->lerp_origin, ent.origin);
					CL_ProjectileLight("hyperblaster2", ent.origin, ent.angles, 200, 0, 0.1f, 0.4f, 0.12f);
				}
				else {
                    CL_HyoerBlasterTrail(cent->lerp_origin, ent.origin);

					CL_ProjectileLight("hyperblaster", ent.origin, ent.angles, 200, 0, 0.6f, 0.4f, 0.12f);
				}
            } else if (cl_ludicrous_gibs->integer && (effects == EF_GIB || effects == EF_GIBSCALE)) {
                // heavy blood trail: many more particles, and they linger
                CL_NonDiminishingTrail(cent->lerp_origin, ent.origin, cent, effects);
            } else if ((effects & EF_GIB) && cl.q1vm[0]) {
                // a Quake 1 gib (its progs' MF_GIB / MF_ZOMGIB): the same drip,
                // cl_q1_gib_drops droplets wherever it puts one
                CL_DiminishingTrailDrops(cent->lerp_origin, ent.origin, &cent->trailcount, effects,
                                         Cvar_ClampInteger(cl_q1_gib_drops, 1, 8));
            } else if (effects & EF_GIB) {
                CL_DiminishingTrail(cent->lerp_origin, ent.origin, cent, effects);
            } else if (effects & EF_GRENADE) {
                if (!(cl_disable_particles->integer & NOPART_GRENADE_TRAIL)) {
                    CL_GrenadeTrail(cent->lerp_origin, ent.origin, cent);
                }
            } else if (effects & EF_FLIES) {
                CL_FlyEffect(cent, ent.origin);
            } else if (effects & EF_BFG) {
                const bool flying = (effects & EF_ANIM_ALLFAST) != 0;
                if (flying) {
                    CL_BfgParticles(&ent);
                    i = 100;
                } else {
                    static const int bfg_lightramp[6] = {300, 400, 600, 300, 150, 75};
                    i = s1->frame;
                    clamp(i, 0, 5);
                    i = bfg_lightramp[i];
                }
				const vec3_t nvgreen = { 0.2716f, 0.5795f, 0.04615f };
				// Flow's blast lights the scene itself (pt_flow_lighting)
				if (!(flow_bfg & R_FLOW_LIT))
					CL_ProjectileLight(flying ? "bfg" : "bfg_explosion", ent.origin, ent.angles, i, 20.f,
					                   nvgreen[0], nvgreen[1], nvgreen[2]);
            } else if (effects & EF_TRAP) {
                ent.origin[2] += 32;
                CL_TrapParticles(cent, ent.origin);
                i = (CL_FrameRand(s1->number + 0x20000) % 100) + 100;
                V_AddLight(ent.origin, i, 1, 0.8f, 0.1f);
            } else if (effects & EF_FLAG1) {
                CL_FlagTrail(cent->lerp_origin, ent.origin, 242);
                V_AddLight(ent.origin, 225, 1, 0.1f, 0.1f);
            } else if (effects & EF_FLAG2) {
                CL_FlagTrail(cent->lerp_origin, ent.origin, 115);
                V_AddLight(ent.origin, 225, 0.1f, 0.1f, 1);
            } else if (effects & EF_TAGTRAIL) {
                CL_TagTrail(cent->lerp_origin, ent.origin, 220);
                V_AddLight(ent.origin, 225, 1.0f, 1.0f, 0.0f);
            // [Q2RTX] THE DISRUPTOR'S THREE NEGATIVE LIGHTS ARE GONE.
            //
            // rogue asked for V_AddLight(..., -1, -1, -1) here - a light with
            // NEGATIVE radiance. Under the software renderer that just
            // subtracted from a lightmap and darkened a small patch. A path
            // tracer has no such notion: the negative light is fed to
            // V_AddSphereLight as a real emitter and removes energy from
            // everything it reaches, so firing the disruptor blacked out half
            // the room. That is what made the effect look broken.
            //
            // The darkening is supposed to come from the SHELL PARTICLES, and
            // those already work: CL_Tracker_Shell spawns colour 0 (black) and
            // pt_logic_particle blends premultiplied, so a black particle
            // correctly darkens what is behind it.
            } else if (effects & EF_TRACKERTRAIL) {
                if (!(effects & EF_TRACKER)) {
                    // Wrap the shell around the BODY, not the origin. A
                    // monster's origin is at its feet, so the old fixed
                    // 40-unit sphere centred there sat half in the floor.
                    // cent->mins/maxs come from the packed solid, so this
                    // fits a flyer and a gladiator alike; if the box is
                    // empty (never sent), fall back to rogue's constant.
                    vec3_t  centre, size;
                    float   radius = 40.0f;

                    VectorCopy(cent->lerp_origin, centre);

                    VectorSubtract(cent->maxs, cent->mins, size);
                    if (size[0] > 0 || size[1] > 0 || size[2] > 0) {
                        centre[0] += (cent->mins[0] + cent->maxs[0]) * 0.5f;
                        centre[1] += (cent->mins[1] + cent->maxs[1]) * 0.5f;
                        centre[2] += (cent->mins[2] + cent->maxs[2]) * 0.5f;
                        radius = 0.5f * max(size[0], max(size[1], size[2]));
                    }

                    if (cl_tracker_bubble->integer && cl_mod_tracker_shell) {
                        // The spawngro sphere instead of rogue's particle
                        // cloud. Its material is the force-field recipe
                        // (kind WATER + curved_water), so the shell refracts
                        // the room and shows its own skin over it.
                        //
                        // A SEPARATE entity_t, zeroed here: `ent` is memset
                        // once before the packet loop, so writing a model or
                        // a scale into it would leak onto later entities in
                        // the same frame - the misc_flare bug noted above.
                        entity_t shell;

                        memset(&shell, 0, sizeof(shell));
                        shell.model = cl_mod_tracker_shell;
                        VectorCopy(centre, shell.origin);
                        VectorCopy(centre, shell.oldorigin);
                        // frame 2 is grow03, the fully inflated sphere. The
                        // grow animation belongs to the spawn effect, not here.
                        shell.frame = shell.oldframe = 2;
                        shell.backlerp = 0.0f;
                        shell.scale = (radius * cl_tracker_bubble_scale->value)
                                    / TRACKER_SHELL_MODEL_RADIUS;
                        // Its own id, or it would fight the victim it is
                        // wrapped around for a slot in the renderer's temporal
                        // history and ghost.
                        shell.id = RESERVED_ENTITIY_TRACKER_SHELL + cent->id;

                        V_AddEntity(&shell);
                    } else {
                        CL_Tracker_Shell(centre, radius);
                    }
                }
            } else if (effects & EF_TRACKER) {
                CL_TrackerTrail(cent->lerp_origin, ent.origin, 0);
            } else if (effects & EF_GREENGIB) {
                CL_DiminishingTrail(cent->lerp_origin, ent.origin, cent, effects);
            } else if (effects & EF_IONRIPPER) {
                CL_IonripperTrail(cent->lerp_origin, ent.origin);
                CL_ProjectileLight("ionripper", ent.origin, ent.angles, 100, 0, 1, 0.5f, 0.5f);
            } else if (effects & EF_BLUEHYPERBLASTER) {
                // See BLUEBLASTER_LIGHT_R in client.h - this was (0, 0, 1).
                CL_ProjectileLight("blueblaster", ent.origin, ent.angles, 200, 0, BLUEBLASTER_LIGHT_R,
                                   BLUEBLASTER_LIGHT_G, BLUEBLASTER_LIGHT_B);
            } else if (effects & EF_PLASMA) {
                if (effects & EF_ANIM_ALLFAST) {
                    CL_BlasterTrail(cent->lerp_origin, ent.origin);
                }
                CL_ProjectileLight("plasma", ent.origin, ent.angles, 130, 0, 1, 0.5f, 0.5f);
            }
        }

        // on fire from the plasma beam (cl_flow_heatbeam_fire, tent.c)
        CL_FlowBurnEntity(cent, ent.origin);

skip:
        VectorCopy(ent.origin, cent->lerp_origin);
    }
}

static int shell_effect_hack(void)
{
    centity_t   *ent;
    int         flags = 0;

    if (cl.frame.clientNum == CLIENTNUM_NONE)
        return 0;

    ent = &cl_entities[cl.frame.clientNum + 1];
    if (ent->serverframe != cl.frame.number)
        return 0;

    if (!ent->current.modelindex)
        return 0;

    if (ent->current.effects & EF_PENT)
        flags |= RF_SHELL_RED;
    if (ent->current.effects & EF_QUAD) {
        flags |= RF_SHELL_BLUE;
        if (cl.bsp && cl.bsp->q3)
            flags |= RF_Q3_QUAD;    // Quake III's lightning on the gun too
    }
    if (ent->current.effects & EF_DOUBLE)
        flags |= RF_SHELL_DOUBLE;
    if (ent->current.effects & EF_HALF_DAMAGE)
        flags |= RF_SHELL_HALF_DAM;

    return flags;
}

void CL_AdjustGunPosition(vec3_t viewangles, vec3_t *gun_origin)
{
    vec3_t view_dir, right_dir, up_dir;
    vec3_t gun_real_pos, gun_tip;
    const float gun_length = 28.f;
    const float gun_right = 10.f;
    const float gun_up = -5.f;
    trace_t trace;
    static vec3_t mins = { -4, -4, -4 }, maxs = { 4, 4, 4 };

    AngleVectors(viewangles, view_dir, right_dir, up_dir);
    VectorMA(*gun_origin, gun_right, right_dir, gun_real_pos);
    VectorMA(gun_real_pos, gun_up, up_dir, gun_real_pos);
    VectorMA(gun_real_pos, gun_length, view_dir, gun_tip);

    // Brush entities count too - doors, lifts and breakable glass. Monster and
    // corpse boxes do not: the gun should not shy away from a body.
    trace = CL_TraceBox(gun_real_pos, mins, maxs, gun_tip, MASK_SOLID, false);

    if (trace.fraction != 1.0f)
    {
        VectorMA(trace.endpos, -gun_length, view_dir, *gun_origin);
        VectorMA(*gun_origin, -gun_right, right_dir, *gun_origin);
        VectorMA(*gun_origin, -gun_up, up_dir, *gun_origin);
    }
}

/*
==============
CL_AddViewWeapon
==============
*/

/*
=================
View-weapon muzzle flash

The flash for the gun in your hands cannot simply be another entity tagged
RF_WEAPONMODEL: vkpt's entity sort tests RF_WEAPONMODEL *before* MCLASS_FLASH
(main.c ~2218), so it would be routed to the regular viewer-weapon pass and
render as a flat opaque slab instead of the soft additive flash. So it is
spawned as an ordinary world-space flash at the muzzle's world position, which
reuses the exact rendering path already tuned for monsters.

CL_MuzzleFlash only tells us that WE fired - it has no idea where the gun ended
up on screen, since the view model's position depends on bob, kick, FOV and the
wall-avoidance nudge. So it just raises a flag, and CL_AddViewWeapon consumes it
once it has the final gun transform.

The offsets below are CALIBRATED BY EYE. There is no table to copy: id's own
rerelease code has no visual muzzle data. Its P_ProjectSource offsets are
GAMEPLAY shot origins - machinegun, chaingun, shotgun and super shotgun are all
{0,0,-8}, i.e. just below the eye for hitscan accuracy - and the flash placement
itself lives in KEX's client, which is not in this repo.

An earlier attempt derived these from each gun's forward-most vertex. It agreed
to 1.5 units with the one real muzzle marker in the game (the MF placeholder in
v_machn's md3) and was still wrong - that only proved two vertices shared a
frame, not that it was the frame the view model is drawn in.

Calibrating showed gun->origin sits essentially AT THE CAMERA, so the whole
offset decides where the flash lands. Use cl_muzzleflash_offset "x y z" to dial
a weapon in live and read the numbers back. Axes are forward / LEFT / up - the
lateral term is applied against -right below, because model space here is
Y-left (AnglesToAxis inverts axis[1]).
=================
*/
typedef struct {
    const char  *gun;        // substring match against the view model's name
    vec3_t      offset;      // forward / LEFT / up, calibrated by eye
    const char  *flash_dir;  // which weapon's flash/ folder to draw; NULL = none
    qhandle_t   flash;       // resolved at precache; 0 = fall back to the star
} weapon_muzzle_t;

// EVERY WEAPON HAS ITS OWN FLASH GRAPHIC and they are not interchangeable.
// The geometry is the same disc for all of them (19 verts, 48 tris; the rocket
// launcher is the one exception with two), so the SHAPE lives entirely in the
// skin - and the skins are wildly different. Measured alpha coverage runs from
// 13.6% for the beamer to 70.8% for the rocket launcher: the machinegun's 25.6%
// is a four-point star, while the blaster's 67.7% is a soft round ball. Drawing
// one skin for all of them is visibly wrong, which is what we did until now.
//
// `flash_dir` is which weapon's flash/ folder to draw, because it is NOT always
// the weapon's own. Verified against the remaster's pak0.pak: only twelve
// weapons ship a flash/ folder, and **the chaingun and the hyperblaster are not
// among them** - so the rerelease cannot be drawing a per-weapon flash for
// those two either, and it borrows. The hyperblaster borrows the BLASTER's
// round ball (Matt's call, and it matches the rerelease exactly); the chaingun
// borrows the machinegun's star, which is the same family of weapon.
//
// The generic models/objects/flash was checked as the fallback and REJECTED:
// it is a four-frame sprite sheet with fully opaque alpha, nothing like the
// soft ball the rerelease draws.
//
// NULL would mean "no flash asset at all", falling back to the generic star.
//
// ORDER MATTERS: the lookup is a substring match, and "v_shotg" is a prefix of
// "v_shotg2" - so the super shotgun MUST be listed before the shotgun or it
// silently takes the shotgun's offset.
// Calibrated by Matt in game 2026-09-11, with the flash finally at a sane size -
// the earlier numbers were dialled against a flash so oversized it covered the
// muzzle wherever its centre sat, which hid how far off they were.
static weapon_muzzle_t cl_weapon_muzzles[] = {
    { "v_blast",   {  40.0f, -10.0f, -10.0f }, "v_blast"  },   // blaster - a soft ball
    { "v_shotg2",  {  40.0f, -13.0f, -10.0f }, "v_shotg2" },   // super shotgun
    { "v_shotg",   {  37.0f, -13.0f, -13.0f }, "v_shotg"  },   // shotgun
    { "v_machn",   {  37.0f, -13.0f, -10.0f }, "v_machn"  },   // machinegun - a star
    { "v_chain",   {  40.0f, -12.0f, -14.0f }, "v_machn"  },   // chaingun - borrows the star
    { "v_hyperb",  {  43.0f,  -9.0f, -10.0f }, "v_blast"  },   // hyperblaster - borrows the ball
};

#define MUZZLE_OFFSET_FILE  "muzzleoffsets"

/*
=================
CL_SaveMuzzleOffsets / CL_LoadMuzzleOffsets

The offsets are eye-calibrated, so they are worth real time to produce and must
survive quitting the game. They are NOT stored as cvars: that would put six more
entries into q2config.cfg, which on this project is exactly where per-map and
per-weapon values have leaked and followed people between games before. A file
of our own, parsed by hand, is the same thing the "light" command does.

The format is one weapon per line, "<key> forward left up", so it can also be
hand-edited. Comments are stripped here rather than by the tokenizer, which has
no idea what a comment is.
=================
*/
static void CL_SaveMuzzleOffsets(void)
{
    char        buffer[MAX_OSPATH];
    qhandle_t   f;
    int         i;

    f = FS_EasyOpenFile(buffer, sizeof(buffer), FS_MODE_WRITE | FS_FLAG_TEXT,
                        "", MUZZLE_OFFSET_FILE, ".cfg");
    if (!f) {
        Com_EPrintf("Couldn't write the muzzle offsets.\n");
        return;
    }

    FS_FPrintf(f, "// muzzle flash offsets, written by the \"muzzleoffset\" command\n");
    FS_FPrintf(f, "// weapon      forward     left       up\n");

    for (i = 0; i < q_countof(cl_weapon_muzzles); i++) {
        const weapon_muzzle_t *w = &cl_weapon_muzzles[i];

        FS_FPrintf(f, "%-12s %8.1f %8.1f %8.1f\n",
                   w->gun, w->offset[0], w->offset[1], w->offset[2]);
    }

    FS_CloseFile(f);
}

static void CL_LoadMuzzleOffsets(void)
{
    char    *buffer, *s, *p;
    int     ret;

    ret = FS_LoadFile(MUZZLE_OFFSET_FILE ".cfg", (void **)&buffer);
    if (!buffer) {
        // not having one yet is the normal case, not an error
        if (ret != Q_ERR(ENOENT))
            Com_EPrintf("Couldn't load %s.cfg: %s\n",
                        MUZZLE_OFFSET_FILE, Q_ErrorString(ret));
        return;
    }

    s = buffer;
    while (*s) {
        char    name[64];
        vec3_t  v;
        int     i;

        p = strchr(s, '\n');
        if (p)
            *p = 0;

        if (sscanf(s, "%63s %f %f %f", name, &v[0], &v[1], &v[2]) == 4 &&
            name[0] != '/') {
            for (i = 0; i < q_countof(cl_weapon_muzzles); i++) {
                if (!strcmp(name, cl_weapon_muzzles[i].gun)) {
                    VectorCopy(v, cl_weapon_muzzles[i].offset);
                    break;
                }
            }
        }

        if (!p)
            break;
        s = p + 1;
    }

    FS_FreeFile(buffer);
}

/*
=================
CL_MuzzleOffset_f

Dial the per-weapon muzzle offsets live, because they CANNOT be derived. Three
separate attempts to compute them from the models failed - there is no muzzle
data in the pak, the kpf, or id's source, and the proof it is underivable is
that the machinegun and super shotgun want the SAME offset while their model
muzzles are 12 units apart. They are eye-calibrated numbers and nothing else.

    muzzleoffset                 list every weapon, ready to paste back
    muzzleoffset <x> <y> <z>     set the weapon currently in your hands

Axes are forward / LEFT / up, and changes take effect on the next shot. Every
set is written straight to muzzleoffsets.cfg and read back at startup, so a
tuning session survives quitting the game. The listing is still the way to get
the numbers into cl_weapon_muzzles[] permanently - the file is for keeping work
in progress, the table is for shipping it.
=================
*/
/*
=================
CL_GunModel

ps->gunindex comes off the wire as a 16-bit word - see the PS_WEAPONINDEX branch
of MSG_ParseDeltaPlayerstate, which reads it with MSG_ReadWord and clamps
nothing - but cl.model_draw has MAX_MODELS (1024) entries. Any index above that
reads PAST the array and returns whatever field of client_state_t follows it,
reinterpreted as a qhandle_t. MOD_ForHandle then dies on a handle that
corresponds to no model anywhere in the map, which is why the failure names the
model system and points nowhere near the actual bug.

Rejected rather than clamped on purpose: an out-of-range gunindex means the
client and server disagree about the model list, and quietly drawing model 511
instead would turn a desync into a rendering oddity nobody traces back.
=================
*/
static qhandle_t CL_GunModel(int gunindex)
{
    if (gunindex < 0 || gunindex >= MAX_MODELS) {
        Com_WPrintf("%s: gunindex %d out of range [0, %d)\n",
                    __func__, gunindex, MAX_MODELS);
        return 0;
    }

    return cl.model_draw[gunindex];
}

void CL_MuzzleOffset_f(void)
{
    const model_t   *model;
    player_state_t  *ps;
    int             i, argc = Cmd_Argc();

    if (argc != 1 && argc != 4) {
        Com_Printf("Usage: muzzleoffset [x y z]   (forward / left / up)\n");
        return;
    }

    if (argc == 1) {
        if (cl_muzzleflash_offset->string[0])
            Com_Printf("WARNING: cl_muzzleflash_offset is set to \"%s\", which "
                       "overrides EVERY weapon below. Clear it to see these.\n",
                       cl_muzzleflash_offset->string);
        Com_Printf("muzzle offsets, in cl_weapon_muzzles[] order:\n");
        for (i = 0; i < q_countof(cl_weapon_muzzles); i++) {
            const weapon_muzzle_t *w = &cl_weapon_muzzles[i];
            Com_Printf("    { \"%s\",%*s{ %6.1ff, %6.1ff, %6.1ff }, \"%s\" },\n",
                       w->gun, (int)(9 - strlen(w->gun)), "",
                       w->offset[0], w->offset[1], w->offset[2],
                       w->flash_dir ? w->flash_dir : "");
        }
        return;
    }

    // which weapon is in hand right now
    ps = CL_KEYPS;
    model = MOD_ForHandle(CL_GunModel(ps->gunindex));
    if (!model) {
        Com_Printf("No view weapon to set an offset for.\n");
        return;
    }

    for (i = 0; i < q_countof(cl_weapon_muzzles); i++) {
        if (strstr(model->name, cl_weapon_muzzles[i].gun)) {
            cl_weapon_muzzles[i].offset[0] = atof(Cmd_Argv(1));
            cl_weapon_muzzles[i].offset[1] = atof(Cmd_Argv(2));
            cl_weapon_muzzles[i].offset[2] = atof(Cmd_Argv(3));
            // The old global dev cvar would override what we just set, for
            // this and every other weapon, which reads as the command being
            // broken. It is superseded by this command, so drop it.
            if (cl_muzzleflash_offset->string[0]) {
                Cvar_Set("cl_muzzleflash_offset", "");
                Com_Printf("(cleared cl_muzzleflash_offset, which was "
                           "overriding every weapon)\n");
            }

            CL_SaveMuzzleOffsets();
            Com_Printf("%s muzzle offset now %.1f %.1f %.1f - saved. "
                       "Type muzzleoffset with no arguments to list them all.\n",
                       cl_weapon_muzzles[i].gun,
                       cl_weapon_muzzles[i].offset[0],
                       cl_weapon_muzzles[i].offset[1],
                       cl_weapon_muzzles[i].offset[2]);
            return;
        }
    }

    Com_Printf("'%s' has no muzzle flash entry.\n", model->name);
}

/*
=================
CL_RegisterViewMuzzleFlashes

Precache the per-weapon flash models, from CL_RegisterTEntModels. They have to
be registered there rather than looked up when the shot is fired: handles are
invalidated by R_EndRegistration at every map load, and registering mid-game
would stall on the first shot with each weapon while the model loads.
=================
*/
static void CL_ClearPlayerGuns(void);

void CL_RegisterViewMuzzleFlashes(void)
{
    static bool loaded;
    int i;

    // Once per run, not once per map: this must not stomp offsets that are
    // being dialled in during the session.
    if (!loaded) {
        loaded = true;
        CL_LoadMuzzleOffsets();
    }

    CL_ClearPlayerGuns();

    for (i = 0; i < q_countof(cl_weapon_muzzles); i++) {
        char path[MAX_QPATH];

        cl_weapon_muzzles[i].flash = 0;
        if (!cl_weapon_muzzles[i].flash_dir)
            continue;

        Q_snprintf(path, sizeof(path), "models/weapons/%s/flash/tris.md2",
                   cl_weapon_muzzles[i].flash_dir);
        cl_weapon_muzzles[i].flash = R_RegisterModel(path);
    }
}

// Weapons deliberately absent from that table get NO muzzle flash, which is
// the lookup's natural behaviour. The railgun and BFG are excluded on purpose -
// neither should have one. The rocket and grenade launchers are out simply
// because they have not been calibrated; add a row once one is measured.

// A TIME, not a bool. CL_AddViewWeapon has several early returns - the gun
// hidden (hand 2), the player model disabled, no gun model yet - and on any of
// them CL_AddViewWeaponFlash is never reached, so a plain flag would sit set
// until the gun came back and then pop a flash in mid-air. Stamping the time
// lets a flash nobody could draw expire on its own. 0 = nothing pending.
static int  cl_view_flash_time;
static float cl_view_flash_roll;

#define VIEW_FLASH_WINDOW   100     // ms; a flash older than this is stale

// called from CL_MuzzleFlash when the flash belongs to us, in first person
void CL_ViewMuzzleFlash(void)
{
    cl_view_flash_time = cl.time;
    // one roll for the whole life of this flash - re-rolling every frame would
    // make the starburst spin instead of sit on the barrel
    cl_view_flash_roll = frand() * 360.0f;
}

// The flash on your own PLAYER MODEL's gun: the only one in third person, and
// the mirror-only twin of the view flash in first person. Stamped the same way
// as the view flash, and for the same reason - it is rebuilt every frame from
// the predicted player transform instead of being spawned into the world once.
// A spawned one sat where you WERE: your own entity's pl->current origin is
// the lagging playerstate, and you kept moving for the flash's whole life.
static int  cl_player_flash_time;
static float cl_player_flash_roll;

// called from CL_MuzzleFlash when the flash belongs to us, in either view
void CL_PlayerModelMuzzleFlash(void)
{
    cl_player_flash_time = cl.time;
    cl_player_flash_roll = frand() * 360.0f;
}

// Everyone else's flash, the same way: stamped here, drawn on their gun every
// frame of its life (CL_AddOtherPlayerFlashes). It used to be spawned once
// as an explosion 18 forward and 16 right of the player's LAST SERVER
// position - not where the body is drawn (that is lerped between server
// frames), not where the gun is (that animates and differs per weapon and per
// model, a Quake III model holding it in its hand), and left in the air while
// the player ran on at 300 units a second (Matt, 11-18, bot match: the flash
// floated off to the side of the bots).
static int   cl_client_flash_time[MAX_CLIENTS];
static float cl_client_flash_roll[MAX_CLIENTS];

// called from CL_MuzzleFlash for any other entity; false when it is not a
// player, and the caller spawns the old world-space flash
bool CL_OtherPlayerMuzzleFlash(int entnum)
{
    if (!CL_KeepsPlayerGun(entnum) || entnum == cl.frame.clientNum + 1)
        return false;

    cl_client_flash_time[entnum - 1] = cl.time;
    cl_client_flash_roll[entnum - 1] = frand() * 360.0f;
    return true;
}

/*
THE PLAYER MODEL'S FLASH COMES OFF THE GUN THE MODEL IS HOLDING, and that gun
moves. Every players/<model>/w_<weapon>.md2 is drawn with the body's frame, and
the attack frames throw it back towards the body: on the rerelease players the
barrel end is 7-11 units nearer at attack1 than standing. The weapons differ by
20 units on top of that - at attack1 the machinegun's barrel end is only 3-4
units in front of the model's origin, the chaingun's 18.

The flash used to sit on one fixed point (cl_muzzleflash_world_*), 22 units in
front of the model's origin and 25 once CL_SetupMuzzleFlashEntity lifts it off
the muzzle - right for a standing chaingun, a long way past a firing machinegun.
That was dialled in a mirror, which looks straight down the barrel and cannot
show an error along it; any side-on camera showed the flash hanging in the air
in front of the gun.

So the muzzle is read off the weapon model. A held weapon has no muzzle marker,
but it is a small rigid gun pointing down +X in its first frame (stand01), so
its vertices within PLAYER_GUN_MUZZLE_DEPTH of the forward-most point are the
barrel's end face, and those same vertices give the muzzle in every other frame.
The md5 the renderer draws in the md2's place is animated off the same frames,
and its barrel end agrees with the md2's to within two units, so the md2 stands
in for both.
*/
#define PLAYER_GUN_MUZZLE_DEPTH 1.5f
#define MAX_PLAYER_GUNS         128     // every bot model's guns now, not just yours

typedef struct {
    char    name[MAX_QPATH];
    int     numframes;      // 0 = no usable muzzle; don't load it again
    vec3_t  *muzzles;       // model space, one per frame
} player_gun_t;

static player_gun_t cl_player_guns[MAX_PLAYER_GUNS];
static int          cl_next_player_gun;

/*
QUAKE'S GUNS (CL_ModelTipLocal, for CL_Q1BoltStart): the view model in first
person (progs/v_light), and the gun the Ranger holds, which is part of his
body (progs/player.mdl - the Quake 1 campaign's player and the bot match's
"quake1/ranger"; no vwep is added for him). Neither has a muzzle marker, and
the Ranger's gun only points down his +X on his attack frames, so the barrel's
end face is picked as a vwep's is - the vertices within
PLAYER_GUN_MUZZLE_DEPTH of the forward-most point - on a REFERENCE frame
(v_light: 0; the Ranger: $light1, Q1P_FRAME_LIGHT), and those same vertices
are followed through every other frame.

Unlike a vwep, the model drawn here is usually the rerelease's md5 and the
Ranger's md5 gun is not where his .mdl's is (the muzzle on $light1: md5
16.9 -6.4 12.3, .mdl 18.5 -9.8 11.5 - 3.4 units across), so the ring is picked
on the model actually loaded: an md5 posed through R_ComputeIQMTransforms and
skinned by MD5_SkinVertices exactly as the GL renderer draws it, or the frames
of the .md2 that MOD_Q1Build makes of the .mdl. v_light's md5 and .mdl agree:
27.6 0.1 -11.4, 27.1-27.6 forward through the firing frames' recoil.
*/
#define MODEL_TIP_RING_MAX      128
#define MODEL_TIP_MAX_POSES     256
#define MAX_MODEL_TIPS          16

typedef struct {
    char        name[MAX_QPATH];    // "" = a free slot
    int         ref_frame;
    bool        md5;                // the model was an md5 when this was picked
    uint32_t    num_vertexes;       // ... of this many vertices
    int         num_ring;           // 0 = no usable muzzle: don't look again
    uint32_t    ring[MODEL_TIP_RING_MAX];   // md5: the end face's vertices
    int         numframes;          // md2: the end face's middle, every frame
    vec3_t      *points;
} model_tip_t;

static model_tip_t  cl_model_tips[MAX_MODEL_TIPS];
static int          cl_next_model_tip;
static float        cl_model_tip_pose[MODEL_TIP_MAX_POSES * 12];

static void CL_ClearModelTips(void)
{
    int i;

    for (i = 0; i < MAX_MODEL_TIPS; i++)
        Z_Free(cl_model_tips[i].points);
    memset(cl_model_tips, 0, sizeof(cl_model_tips));
    cl_next_model_tip = 0;
}

// called at every map load, from CL_RegisterViewMuzzleFlashes: a model name can
// mean a different file after a game directory change
static void CL_ClearPlayerGuns(void)
{
    int i;

    for (i = 0; i < MAX_PLAYER_GUNS; i++)
        Z_Free(cl_player_guns[i].muzzles);
    memset(cl_player_guns, 0, sizeof(cl_player_guns));
    cl_next_player_gun = 0;

    CL_ClearModelTips();
}

static void CL_PlayerGunVertex(const dmd2frame_t *frame, int index, vec3_t out)
{
    int k;

    for (k = 0; k < 3; k++)
        out[k] = frame->verts[index].v[k] * LittleFloat(frame->scale[k]) +
                 LittleFloat(frame->translate[k]);
}

// The middle of the barrel's end face on every frame of an .md2 (rawdata, len):
// the vertices within PLAYER_GUN_MUZZLE_DEPTH of the forward-most point of
// frame (ref_frame), followed through all the others. Z_Malloc'd into
// (*points); returns the frame count, 0 (and no points) for a bad file or a
// frame it does not have.
static int CL_Md2TipPoints(const byte *rawdata, size_t len, int ref_frame, vec3_t **points)
{
    static uint16_t ring[MD2_MAX_VERTS];
    dmd2header_t    header;
    const dmd2frame_t *frame;
    vec3_t          v, *out;
    float           front;
    size_t          framesize, ofs_frames;
    int             numverts, numframes, num_ring, i, j;

    *points = NULL;
    if (!rawdata || len < sizeof(header))
        return 0;

    memcpy(&header, rawdata, sizeof(header));
    for (i = 0; i < (int)(sizeof(header) / 4); i++)
        ((uint32_t *)&header)[i] = LittleLong(((uint32_t *)&header)[i]);

    if (header.ident != MD2_IDENT || header.version != MD2_VERSION)
        return 0;
    if (header.num_xyz < 1 || header.num_xyz > MD2_MAX_VERTS)
        return 0;
    if (header.num_frames < 1 || header.num_frames > MD2_MAX_FRAMES)
        return 0;

    numverts   = header.num_xyz;
    numframes  = header.num_frames;
    framesize  = header.framesize;
    ofs_frames = header.ofs_frames;
    if (framesize < sizeof(dmd2frame_t) + (numverts - 1) * sizeof(dmd2trivertx_t))
        return 0;
    if (ofs_frames > len || (len - ofs_frames) / framesize < (size_t)numframes)
        return 0;
    if (ref_frame < 0 || ref_frame >= numframes)
        return 0;

    // the barrel's end face: the forward-most vertices of the reference frame
    frame = (const dmd2frame_t *)(rawdata + ofs_frames + ref_frame * framesize);
    CL_PlayerGunVertex(frame, 0, v);
    front = v[0];
    for (j = 1; j < numverts; j++) {
        CL_PlayerGunVertex(frame, j, v);
        front = max(front, v[0]);
    }
    num_ring = 0;
    for (j = 0; j < numverts; j++) {
        CL_PlayerGunVertex(frame, j, v);
        if (v[0] > front - PLAYER_GUN_MUZZLE_DEPTH)
            ring[num_ring++] = j;
    }

    out = Z_Malloc(numframes * sizeof(out[0]));
    for (i = 0; i < numframes; i++) {
        frame = (const dmd2frame_t *)(rawdata + ofs_frames + i * framesize);
        VectorClear(out[i]);
        for (j = 0; j < num_ring; j++) {
            CL_PlayerGunVertex(frame, ring[j], v);
            VectorAdd(out[i], v, out[i]);
        }
        VectorScale(out[i], 1.0f / num_ring, out[i]);
    }
    *points = out;
    return numframes;
}

static void CL_LoadPlayerGun(player_gun_t *gun)
{
    byte    *rawdata;
    int     len;

    len = FS_LoadFile(gun->name, (void **)&rawdata);
    if (!rawdata)
        return;

    // the first frame (stand01): a held weapon points down +X there
    gun->numframes = CL_Md2TipPoints(rawdata, len > 0 ? (size_t)len : 0, 0, &gun->muzzles);
    FS_FreeFile(rawdata);
}

static const player_gun_t *CL_PlayerGun(qhandle_t handle)
{
    const model_t   *model = MOD_ForHandle(handle);
    player_gun_t    *gun;
    int             i;

    if (!model)
        return NULL;

    for (i = 0; i < MAX_PLAYER_GUNS; i++) {
        gun = &cl_player_guns[i];
        if (gun->name[0] && !FS_pathcmp(gun->name, model->name))
            return gun->numframes ? gun : NULL;
    }

    // first sight of this weapon: read it once, into the next slot round robin
    gun = &cl_player_guns[cl_next_player_gun];
    cl_next_player_gun = (cl_next_player_gun + 1) % MAX_PLAYER_GUNS;
    Z_Free(gun->muzzles);
    memset(gun, 0, sizeof(*gun));
    Q_strlcpy(gun->name, model->name, sizeof(gun->name));
    CL_LoadPlayerGun(gun);

    return gun->numframes ? gun : NULL;
}

// Where the barrel of the weapon your player model holds ends this frame, in
// world space. False when there is no such weapon drawn or it has no muzzle,
// and the caller falls back to the fixed offset.
//
// max_age 0 wants this frame's gun, so it only answers after
// CL_AddPacketEntities. 1 also takes the last frame drawn: an effect spawned
// from a server message (the rail trail) is parsed before this frame's
// entities are added. Also the start of your own plasma beam seen from outside
// - third person and its mirror twin (tent.c) - which used to come from the
// eye, 15 units in front of the body your model is drawn with, and so started
// out ahead of the gun (Matt, 11-09).
//
// CL_ClientGunMuzzle is the same for any player, by entity number, and also
// gives the angles the gun was drawn with (`angles` may be NULL): the barrel
// points down their +X.
static bool CL_ClientGunMuzzle(int entnum, vec3_t muzzle, vec3_t angles, int max_age)
{
    const entity_t      *ent;
    const player_gun_t  *gun;
    vec3_t              local, f, r, u;
    int                 frame, oldframe, drawn;

    if (!cl_muzzleflash_world_track->integer || entnum < 1 || entnum > MAX_CLIENTS)
        return false;

    ent = &cl_client_gun_ent[entnum - 1];
    drawn = cl_client_gun_drawn[entnum - 1] - 1;
    if (drawn < 0 || cls.framecount - drawn > max_age || cls.framecount < drawn)
        return false;

    gun = CL_PlayerGun(ent->model);
    if (!gun)
        return false;

    // the same frame pair and lerp the weapon was drawn with; a frame the
    // model does not have falls back to its first
    frame    = (ent->frame    >= 0 && ent->frame    < gun->numframes) ? ent->frame    : 0;
    oldframe = (ent->oldframe >= 0 && ent->oldframe < gun->numframes) ? ent->oldframe : 0;
    LerpVector2(gun->muzzles[oldframe], gun->muzzles[frame],
                ent->backlerp, 1.0f - ent->backlerp, local);
    if (ent->scale)
        VectorScale(local, ent->scale, local);

    // model space is X forward, Y LEFT, Z up - see CL_AddViewWeaponFlash
    AngleVectors(ent->angles, f, r, u);
    VectorCopy(ent->origin, muzzle);
    VectorMA(muzzle,  local[0], f, muzzle);
    VectorMA(muzzle, -local[1], r, muzzle);
    VectorMA(muzzle,  local[2], u, muzzle);
    if (angles)
        VectorCopy(ent->angles, angles);
    return true;
}

bool CL_PlayerGunMuzzlePoint(vec3_t muzzle, int max_age)
{
    return CL_ClientGunMuzzle(cl.frame.clientNum + 1, muzzle, NULL, max_age);
}

// Runs after CL_AddPacketEntities, so cl.playerEntityOrigin/Angles and
// cl.thirdPersonView all describe the frame being drawn.
void CL_AddPlayerModelFlash(void)
{
    vec3_t  muzzle, yaw_only, f, r, u;
    entity_t ent;

    // same staleness rules as the view flash, including cl.time going backwards
    if (!cl_player_flash_time || cl.time < cl_player_flash_time ||
        cl.time - cl_player_flash_time >= Cvar_ClampValue(cl_muzzleflash_time, 10, 200)) {
        cl_player_flash_time = 0;
        return;
    }

    // the software renderer draws none: the original lit the walls with the
    // flash's light and nothing more
    if (!cl_muzzleflash_models->integer || !cl_mod_muzzleflash || cls.ref_type == REF_TYPE_SW)
        return;

    // Yaw only, and from the prediction: the flash model grows along +X, and
    // the server's copy of your angles is what once had it pointing back at
    // you.
    VectorSet(yaw_only, 0, cl.playerEntityAngles[YAW], 0);

    // On the end of the held weapon's barrel, wherever its animation has it.
    // Failing that (cl_muzzleflash_world_track 0, or no weapon model with a
    // muzzle), the old fixed point, placed relative to the model AS DRAWN:
    // CL_AddPacketEntities draws your own model at the predicted origin, yaw
    // only, slid back 15 units so the view point sits in front of its head.
    if (!CL_PlayerGunMuzzlePoint(muzzle, 0)) {
        AngleVectors(yaw_only, f, r, u);

        VectorCopy(cl.playerEntityOrigin, muzzle);
        VectorMA(muzzle, -15.0f + cl_muzzleflash_world_fwd->value, f, muzzle);
        VectorMA(muzzle, cl_muzzleflash_world_right->value, r, muzzle);
        VectorMA(muzzle, cl_muzzleflash_world_up->value, u, muzzle);
    }

    // In third person the model is in plain view, so the flash is too. In
    // first person the model is mirror-only and so is its flash - the view
    // flash covers the camera.
    CL_SetupMuzzleFlashEntity(&ent, muzzle, yaw_only, cl_player_flash_roll,
                              cl.thirdPersonView ? 0 : RF_REFLECTION_FX,
                              cl_mod_muzzleflash);
    V_AddEntity(&ent);
}

// Every other player's flash (CL_OtherPlayerMuzzleFlash), on the end of the
// barrel of the gun their model holds this frame, pointing down it. Runs
// after CL_AddPacketEntities, like yours.
static void CL_AddOtherPlayerFlashes(void)
{
    int     window = Cvar_ClampValue(cl_muzzleflash_time, 10, 200);
    bool    draw = cl_muzzleflash_models->integer && cl_mod_muzzleflash && cls.ref_type != REF_TYPE_SW;
    int     i;

    for (i = 0; i < MAX_CLIENTS; i++) {
        const centity_t *cent;
        vec3_t  muzzle, angles, f, r;
        entity_t ent;
        int     entnum = i + 1;

        if (!cl_client_flash_time[i])
            continue;
        // same staleness rules as yours, including cl.time going backwards
        if (cl.time < cl_client_flash_time[i] || cl.time - cl_client_flash_time[i] >= window ||
            !CL_KeepsPlayerGun(entnum) || entnum == cl.frame.clientNum + 1) {
            cl_client_flash_time[i] = 0;
            continue;
        }
        if (!draw)
            continue;

        if (!CL_ClientGunMuzzle(entnum, muzzle, angles, 0)) {
            // No gun drawn this frame. Out of the frame: nothing to draw.
            // In it but holding no weapon model (none sent, or a model with
            // no barrel to find): the old point, but off where the body is
            // drawn now rather than its last server position.
            cent = &cl_entities[entnum];
            if (cent->serverframe != cl.frame.number)
                continue;
            LerpAngles(cent->prev.angles, cent->current.angles, cl.lerpfrac, angles);
            LerpVector(cent->prev.origin, cent->current.origin, cl.lerpfrac, muzzle);
            AngleVectors(angles, f, r, NULL);
            VectorMA(muzzle, 18, f, muzzle);
            VectorMA(muzzle, 16, r, muzzle);
        }

        CL_SetupMuzzleFlashEntity(&ent, muzzle, angles, cl_client_flash_roll[i], 0,
                                  cl_mod_muzzleflash);
        V_AddEntity(&ent);
    }
}

static void CL_AddViewWeaponFlash(const entity_t *gun)
{
    const model_t   *model;
    const vec3_t    *ofs = NULL;
    qhandle_t       flash = 0;
    vec3_t          forward, right, up, muzzle;
    static vec3_t   tuned_storage;
    int             i;

    /* THE FLASH HAS TO FOLLOW THE GUN, so this runs EVERY frame of its life
       rather than spawning something once.

       It used to allocate an ordinary world-space explosion at the muzzle and
       leave it there. But the gun is drawn relative to the camera and keeps
       moving: running forward at Quake II's 300 units/sec carries it 15 units
       in the flash's 50 ms, against a muzzle offset of only ~37-40 units. The
       barrel overtook the flash and it surfaced BEHIND the gun.

       Rebuilding it here from the gun transform we were just handed keeps the
       two in sync by construction - there is no stored position to go stale,
       and it does not matter whether CL_AddExplosions runs before or after the
       view weapon. It is also why this is not an explosion any more: the view
       flash is the one effect whose position is not a fact about the world. */
    /* cl.time restarts at zero on every map change, demo start and reconnect
       (CL_ClearState), but this stamp is a file static that survives all of
       them. A flash still pending when that happens left cl.time - stamp
       deeply NEGATIVE, which is less than any window, so the flash never went
       stale and sat welded to the barrel from the moment you spawned until
       cl.time climbed back past where the old session had got to.

       Time running backwards means the stamp belongs to a world that no longer
       exists, so treat it as stale rather than as "not expired yet". */
    if (!cl_view_flash_time || cl.time < cl_view_flash_time ||
        cl.time - cl_view_flash_time >= Cvar_ClampValue(cl_muzzleflash_time, 10, 200)) {
        cl_view_flash_time = 0;
        return;
    }

    // the software renderer draws none: the original lit the walls with the
    // flash's light and nothing more
    if (!cl_muzzleflash_models->integer || cls.ref_type == REF_TYPE_SW)
        return;

    model = MOD_ForHandle(gun->model);
    if (!model)
        return;

    for (i = 0; i < q_countof(cl_weapon_muzzles); i++) {
        if (strstr(model->name, cl_weapon_muzzles[i].gun)) {
            ofs = &cl_weapon_muzzles[i].offset;
            flash = cl_weapon_muzzles[i].flash;      // 0 = fall back to the star
            break;
        }
    }
    if (!ofs)
        return;     // an unknown weapon - better no flash than one in mid-air

    // cl_muzzleflash_offset overrides the table, for dialling a weapon in live:
    //    cl_muzzleflash_offset "22 -5 -23"
    // Set it empty again to go back to the table.
    if (cl_muzzleflash_offset->string[0]) {
        vec3_t tuned;
        if (sscanf(cl_muzzleflash_offset->string, "%f %f %f",
                   &tuned[0], &tuned[1], &tuned[2]) == 3)
            ofs = (const vec3_t *)&tuned_storage, VectorCopy(tuned, tuned_storage);
    }

    // The gun's own axes, so the offset rides along with bob and kick.
    // NOTE the minus on the lateral term: model space here is X forward,
    // Y LEFT, Z up - AnglesToAxis (shared.h) inverts axis[1] - so a model
    // coordinate must be applied against -right, not +right.
    AngleVectors(gun->angles, forward, right, up);
    VectorCopy(gun->origin, muzzle);
    VectorMA(muzzle,  (*ofs)[0], forward, muzzle);
    VectorMA(muzzle, -(*ofs)[1], right,   muzzle);
    VectorMA(muzzle,  (*ofs)[2], up,      muzzle);

    // RF_FIRST_PERSON_FX keeps this copy out of reflections - the world twin
    // spawned on the player model is the one a mirror should see. `flash` is
    // this weapon's own graphic, which is the difference between a blaster
    // ball and a machinegun star; 0 falls back to the generic star.
    if (!flash)
        flash = cl_mod_muzzleflash;
    if (flash) {
        entity_t ent;

        CL_SetupMuzzleFlashEntity(&ent, muzzle, gun->angles, cl_view_flash_roll,
                                  RF_FIRST_PERSON_FX, flash);
        V_AddEntity(&ent);
    }
}

// [Q2RTX] The view weapon's FINAL transform, republished every frame for
// anything that has to ride the gun rather than the view.
//
// Everything the gun does that the view does not is baked in here and nowhere
// else: the gunangles sway (which the game code drives off your angular
// velocity, so it swings hardest exactly when you flick), the weapon kick
// added by CL_SetupFirstPersonView, CL_AdjustGunPosition's pullback out of
// walls, and the high-fov nudge. Anything that rebuilds its own "near the gun"
// position from cl.refdef.vieworg and cl.v_forward gets none of it and comes
// apart from the model whenever one of them moves - which is what the plasma
// beam was doing.
//
// Stamped with cls.framecount because CL_AddViewWeapon has several early
// returns (gun hidden, no player model, no gun model yet); a caller must be
// able to tell "the gun is over here" from "there is no gun this frame".
static vec3_t   cl_view_gun_origin;
static vec3_t   cl_view_gun_angles;
static int      cl_view_gun_framecount = -1;
static entity_t cl_view_gun_ent;    // the whole of it, frames too (CL_Q1BoltStart)

bool CL_GetViewWeaponTransform(vec3_t origin, vec3_t angles)
{
    if (cl_view_gun_framecount != cls.framecount)
        return false;

    VectorCopy(cl_view_gun_origin, origin);
    VectorCopy(cl_view_gun_angles, angles);
    return true;
}

// Pick (tip) on (model): the end face on frame tip->ref_frame - see
// model_tip_t. Leaves num_ring 0 when the model has no such frame.
static void CL_PickModelTip(model_tip_t *tip, const model_t *model)
{
    tip->md5 = model->iqmData != NULL;

    if (tip->md5) {
        const iqm_model_t *iqm = model->iqmData;
        entity_t    e;
        float       *pos, front = -1e30f;
        uint32_t    v;

        if (!iqm->num_vertexes || !iqm->positions || iqm->num_poses > MODEL_TIP_MAX_POSES)
            return;
        if (iqm->num_frames ? tip->ref_frame >= (int)iqm->num_frames : tip->ref_frame != 0)
            return;

        memset(&e, 0, sizeof(e));
        e.frame = e.oldframe = tip->ref_frame;
        R_ComputeIQMTransforms(iqm, &e, cl_model_tip_pose);

        pos = Z_Malloc(sizeof(float) * 3 * iqm->num_vertexes);
        MD5_SkinVertices(iqm, cl_model_tip_pose, 0, iqm->num_vertexes, pos, NULL);
        for (v = 0; v < iqm->num_vertexes; v++)
            front = max(front, pos[v * 3]);
        for (v = 0; v < iqm->num_vertexes && tip->num_ring < MODEL_TIP_RING_MAX; v++)
            if (pos[v * 3] > front - PLAYER_GUN_MUZZLE_DEPTH)
                tip->ring[tip->num_ring++] = v;
        Z_Free(pos);

        tip->num_vertexes = iqm->num_vertexes;
        return;
    }

    // an .md2, or the .md2 MOD_Q1Build makes of a Quake .mdl
    void    *data = NULL;
    size_t  length = 0;
    bool    q1 = MOD_Q1IsModel(model->name);

    if (q1) {
        char    load_name[MAX_QPATH];
        vec3_t  md5_offset;
        float   md5_scale;
        int     sprite_type, md5_skins;

        if (MOD_Q1Build(model->name, false, &data, &length, load_name, sizeof(load_name),
                        md5_offset, &md5_scale, &sprite_type, &md5_skins) < 0)
            data = NULL;
    } else {
        int len = FS_LoadFile(model->name, &data);
        length = len > 0 ? (size_t)len : 0;
    }
    if (!data)
        return;

    tip->numframes = CL_Md2TipPoints(data, length, tip->ref_frame, &tip->points);
    tip->num_ring = tip->numframes ? 1 : 0;

    if (q1)
        Z_Free(data);
    else
        FS_FreeFile(data);
}

// (handle)'s muzzle as picked on (ref_frame), and the model it was picked on;
// NULL when it has none
static const model_tip_t *CL_ModelTip(qhandle_t handle, int ref_frame, const model_t **out_model)
{
    const model_t   *model;
    model_tip_t     *tip;
    int             i;

    if (!handle || (handle & 0x80000000) || !(model = MOD_ForHandle(handle)))
        return NULL;

    for (i = 0; i < MAX_MODEL_TIPS; i++) {
        tip = &cl_model_tips[i];
        if (!tip->name[0] || tip->ref_frame != ref_frame || FS_pathcmp(tip->name, model->name))
            continue;
        // still the model it was picked on? (cl_md5_models swaps md5 and .mdl)
        if (tip->md5 == (model->iqmData != NULL) &&
            (!tip->md5 || tip->num_vertexes == model->iqmData->num_vertexes))
            goto found;
        break;      // pick it again, in this slot
    }

    if (i == MAX_MODEL_TIPS) {
        tip = &cl_model_tips[cl_next_model_tip];
        cl_next_model_tip = (cl_next_model_tip + 1) % MAX_MODEL_TIPS;
    }
    Z_Free(tip->points);
    memset(tip, 0, sizeof(*tip));
    Q_strlcpy(tip->name, model->name, sizeof(tip->name));
    tip->ref_frame = ref_frame;
    CL_PickModelTip(tip, model);

found:
    if (!tip->num_ring)
        return NULL;
    *out_model = model;
    return tip;
}

// Where the end face picked on (ref_frame) is on (ent) as it was drawn - its
// frame pair, lerp and scale - in the model's own space (X forward, Y left)
static bool CL_ModelTipLocal(const entity_t *ent, int ref_frame, vec3_t local)
{
    const model_t       *model;
    const model_tip_t   *tip = CL_ModelTip(ent->model, ref_frame, &model);
    vec3_t              p;
    int                 i, frame, oldframe;

    if (!tip)
        return false;

    if (tip->md5) {
        const iqm_model_t *iqm = model->iqmData;

        R_ComputeIQMTransforms(iqm, ent, cl_model_tip_pose);
        VectorClear(local);
        for (i = 0; i < tip->num_ring; i++) {
            MD5_SkinVertices(iqm, cl_model_tip_pose, tip->ring[i], 1, p, NULL);
            VectorAdd(local, p, local);
        }
        VectorScale(local, 1.0f / tip->num_ring, local);
    } else {
        frame    = (ent->frame    >= 0 && ent->frame    < tip->numframes) ? ent->frame    : tip->ref_frame;
        oldframe = (ent->oldframe >= 0 && ent->oldframe < tip->numframes) ? ent->oldframe : frame;
        LerpVector2(tip->points[oldframe], tip->points[frame],
                    ent->backlerp, 1.0f - ent->backlerp, local);
    }

    if (ent->scale)
        VectorScale(local, ent->scale, local);
    return true;
}

static void CL_ModelToWorld(const entity_t *ent, const vec3_t local, vec3_t out)
{
    vec3_t f, r, u;

    // model space is X forward, Y LEFT, Z up - see CL_AddViewWeaponFlash
    AngleVectors(ent->angles, f, r, u);
    VectorCopy(ent->origin, out);
    VectorMA(out,  local[0], f, out);
    VectorMA(out, -local[1], r, out);
    VectorMA(out,  local[2], u, out);
}

/*
=================
CL_Q1BoltStart

Where a Quake bolt (tent.c, TE_Q1_LIGHTNING1-3 and TE_Q1_BEAM) fired by player
(entnum) starts this frame. False: not a player's, or no gun drawn for it, and
the caller keeps Quake's start.

Quake started yours at your origin - 22 units under the eye, in your middle -
and the gun drawn over the view hid it. Here the view gun is in the world:
the bolt's first segments came up through its barrel (Matt, 11-23: "the
lightning is overlapping with the gun"), and the body the mirrors and the photo
camera see had it coming out of its belly. So:
- yours, in first person with the view gun drawn: the view gun's muzzle, the
  middle of v_light's barrel end where its arcs meet (frame 0's end face,
  through the recoil). Mirrors see this one too - one bolt, as Quake III's
  (cl_q3_bolt_split 0) - from up by the eye.
- a Quake player's body (yours in third person and the photo camera, and
  everyone else): the muzzle of the gun in his hands, on $light1's end face.
- a Quake II player model holding a vwep (the bot match): its barrel.
=================
*/
bool CL_Q1BoltStart(int entnum, vec3_t start)
{
    vec3_t  local;
    int     drawn;

    if (entnum < 1 || entnum > MAX_CLIENTS)
        return false;

    if (entnum == cl.frame.clientNum + 1 && !cl.thirdPersonView &&
        cl_view_gun_framecount == cls.framecount &&
        CL_ModelTipLocal(&cl_view_gun_ent, 0, local)) {
        if (cl_view_gun_ent.flags & RF_LEFTHAND)
            local[1] = -local[1];       // the left-handed gun is mirrored
        CL_ModelToWorld(&cl_view_gun_ent, local, start);
        return true;
    }

    drawn = cl_q1_body_drawn[entnum - 1] - 1;
    if (drawn >= 0 && cls.framecount >= drawn && cls.framecount - drawn <= 1 &&
        CL_ModelTipLocal(&cl_q1_body_ent[entnum - 1], Q1P_FRAME_LIGHT, local)) {
        CL_ModelToWorld(&cl_q1_body_ent[entnum - 1], local, start);
        return true;
    }

    return CL_ClientGunMuzzle(entnum, start, NULL, 1);
}

static void CL_AddViewWeapon(void)
{
    player_state_t *ps, *ops;
    entity_t    gun;        // view model
    int         i, shell_flags;

    // allow the gun to be completely removed
    if (CL_PlayerModel() == CL_PLAYER_MODEL_DISABLED) {
        return;
    }

    if (info_hand->integer == 2) {
        return;
    }

    // a levelshot is the map alone (levelshot.c)
    if (CL_LevelshotActive()) {
        return;
    }

    // photo mode holds no gun, unless 'mat author' paints it (client.h NO GUN IN
    // PHOTO MODE)
    if (cl_photo_no_gun) {
        return;
    }

    // find states to interpolate between
    ps = CL_KEYPS;
    ops = CL_OLDKEYPS;

    memset(&gun, 0, sizeof(gun));

    if (gun_model) {
        gun.model = gun_model;  // development tool
    } else {
        gun.model = CL_GunModel(ps->gunindex);
    }
    if (!gun.model) {
        return;
    }

	gun.id = RESERVED_ENTITIY_GUN;

    // set up gun position
    for (i = 0; i < 3; i++) {
        gun.origin[i] = cl.refdef.vieworg[i] + ops->gunoffset[i] +
                        CL_KEYLERPFRAC * (ps->gunoffset[i] - ops->gunoffset[i]);
        gun.angles[i] = cl.refdef.viewangles[i] + LerpAngle(ops->gunangles[i],
                        ps->gunangles[i], CL_KEYLERPFRAC);
    }

    // adjust for high fov
    if (ps->fov > 90) {
        vec_t ofs = (90 - ps->fov) * 0.2f;
        VectorMA(gun.origin, ofs, cl.v_forward, gun.origin);
    }

    // adjust the gun origin so that the gun doesn't intersect with walls
    CL_AdjustGunPosition(cl.refdef.viewangles, &gun.origin);

    VectorCopy(gun.origin, gun.oldorigin);      // don't lerp at all

    if (gun_frame) {
        gun.frame = gun_frame;  // development tool
        gun.oldframe = gun_frame;   // development tool
    } else {
        gun.frame = ps->gunframe;
        if (gun.frame == 0) {
            gun.oldframe = 0;   // just changed weapons, don't lerp from old
        } else {
            gun.oldframe = ops->gunframe;
            gun.backlerp = 1.0f - CL_KEYLERPFRAC;

            // Interpolate over the animation interval, not the server one.
            // Identical at 10 Hz; a rerelease demo ticks at 40 Hz while still
            // stepping the gun one frame every 100 ms, so lerping across the
            // 25 ms tick leaves the weapon holding each pose for three ticks
            // and snapping through the fourth.
            if (cl.frametime != BASE_FRAMETIME) {
                int delta = cl.time - cl.gun_anim_start;
                float frac;

                if (delta >= BASE_FRAMETIME)
                    frac = 1;
                else if (delta > 0)
                    frac = delta * BASE_1_FRAMETIME;
                else
                    frac = 0;

                gun.oldframe = cl.gun_prev_frame;
                gun.backlerp = 1.0f - frac;
            }
        }
    }

    gun.flags = RF_MINLIGHT | RF_DEPTHHACK | RF_WEAPONMODEL;
    if (info_hand->integer == 1) {
        gun.flags |= RF_LEFTHAND;
    }

    if (cl_gunalpha->value != 1) {
        gun.alpha = Cvar_ClampValue(cl_gunalpha, 0.1f, 1.0f);
        gun.flags |= RF_TRANSLUCENT;
    }

	// add shell effect from player entity
	shell_flags = shell_effect_hack();

	// same entity in rtx mode
	if (CL_PathTraced()) {
		gun.flags |= shell_flags;
	}

	model_t* model = MOD_ForHandle(gun.model);
	if (model && strstr(model->name, "v_flareg"))
		gun.scale = 0.3f;

    /* THE ARCS FLICKER (Matt, 2026-12-13: "the lightning between the two
       electrodes on the lightning gun should animate faster. The main shaft
       can be left alone"). v_light's firing frames 1-4 each put one pair of
       arcs (joint bolt_N) out at the electrodes, stepped at Quake's 10 Hz.
       While it fires, the arcs alone take a frame of their own, a different
       one cl_q1_arc_rate times a second, picked at random so it never repeats;
       the gun's body and recoil keep their frames (entity_t.snap_frame). On
       game time, so a paused photo holds still. */
    if (model && strstr(model->name, "v_light") && gun.frame >= 1 && gun.frame <= 4 &&
        cl_q1_arc_rate->value > 10.0f) {
        static int arc_step = -1, arc_frame = 1;
        const int step = (int)((int64_t)cl.time * (int)cl_q1_arc_rate->value / 1000);
        if (step != arc_step) {
            arc_frame = 1 + (arc_frame + (int)(Q_rand() % 3)) % 4;    // any of the other three
            arc_step = step;
        }
        gun.snap_frame = arc_frame + 1;     // frame + 1
    }

    // [Q2RTX] Publish it before drawing, so the beam can hang off the barrel.
    VectorCopy(gun.origin, cl_view_gun_origin);
    VectorCopy(gun.angles, cl_view_gun_angles);
    cl_view_gun_ent = gun;
    cl_view_gun_framecount = cls.framecount;

    // the bot match's Quake III guns: the gun on its hand's tag, with its
    // barrel and flash (q3weapons.c); ps->gunframe is the gun's state
    if (!gun_model && !gun_frame && CL_Q3W_AddViewWeapon(&gun, ps->gunframe))
        return;

    V_AddEntity(&gun);

    CL_AddViewWeaponFlash(&gun);

	// separate entity in non-rtx mode
    if (shell_flags && !CL_PathTraced()) {
        gun.alpha = 0.30f * cl_gunalpha->value;
        gun.flags |= shell_flags | RF_TRANSLUCENT;
        V_AddEntity(&gun);
    }
}

static void CL_SetupFirstPersonView(void)
{
    player_state_t *ps, *ops;
    vec3_t kickangles;
    float lerp;

    // add kick angles
    if (cl_kickangles->integer) {
        ps = CL_KEYPS;
        ops = CL_OLDKEYPS;

        lerp = CL_KEYLERPFRAC;

        LerpAngles(ops->kick_angles, ps->kick_angles, lerp, kickangles);
        VectorAdd(cl.refdef.viewangles, kickangles, cl.refdef.viewangles);
    }

    // add the weapon
    CL_AddViewWeapon();

    cl.thirdPersonView = false;
}

/*
===============
CL_SetupThirdPersionView
===============
*/
static void CL_SetupThirdPersionView(void)
{
    vec3_t focus;
    float fscale, rscale;
    float dist, angle, range;
    trace_t trace;
    static const vec3_t mins = { -4, -4, -4 }, maxs = { 4, 4, 4 };

    // if dead, set a nice view angle
    if (cl.frame.ps.stats[STAT_HEALTH] <= 0) {
        cl.refdef.viewangles[ROLL] = 0;
        cl.refdef.viewangles[PITCH] = 10;
    }

    VectorMA(cl.refdef.vieworg, 512, cl.v_forward, focus);

    cl.refdef.vieworg[2] += 8;

    cl.refdef.viewangles[PITCH] *= 0.5f;
    AngleVectors(cl.refdef.viewangles, cl.v_forward, cl.v_right, cl.v_up);

    angle = DEG2RAD(cl_thirdperson_angle->value);
    range = cl_thirdperson_range->value;
    fscale = cos(angle);
    rscale = sin(angle);
    VectorMA(cl.refdef.vieworg, -range * fscale, cl.v_forward, cl.refdef.vieworg);
    VectorMA(cl.refdef.vieworg, -range * rscale, cl.v_right, cl.refdef.vieworg);

    // a Quake map would trace this small box as the player's hull (see
    // CL_TraceBox): there it goes through as a point
    CM_BoxTrace(&trace, cl.playerEntityOrigin, cl.refdef.vieworg,
                cl.bsp->q1 ? vec3_origin : mins, cl.bsp->q1 ? vec3_origin : maxs,
                cl.bsp->nodes, MASK_SOLID);
    if (trace.fraction != 1.0f) {
        VectorCopy(trace.endpos, cl.refdef.vieworg);
    }

    VectorSubtract(focus, cl.refdef.vieworg, focus);
    dist = sqrtf(focus[0] * focus[0] + focus[1] * focus[1]);

    cl.refdef.viewangles[PITCH] = -RAD2DEG(atan2(focus[2], dist));
    cl.refdef.viewangles[YAW] -= cl_thirdperson_angle->value;

    cl.thirdPersonView = true;
}

static void CL_FinishViewValues(void)
{
    centity_t *ent;

    if (CL_PlayerModel() != CL_PLAYER_MODEL_THIRD_PERSON)
        goto first;

    if (cl.frame.clientNum == CLIENTNUM_NONE)
        goto first;

    ent = &cl_entities[cl.frame.clientNum + 1];
    if (ent->serverframe != cl.frame.number)
        goto first;

    if (!ent->current.modelindex)
        goto first;

    CL_SetupThirdPersionView();
    return;

first:
    CL_SetupFirstPersonView();
}

#if USE_SMOOTH_DELTA_ANGLES
static inline float LerpShort(int a2, int a1, float frac)
{
    if (a1 - a2 > 32768)
        a1 &= 65536;
    if (a2 - a1 > 32768)
        a1 &= 65536;
    return a2 + frac * (a1 - a2);
}
#endif

static inline float lerp_client_fov(float ofov, float nfov, float lerp)
{
    if (cls.demo.playback) {
        int fov = info_fov->integer;

        if (fov < 1)
            fov = 90;
        else if (fov > 160)
            fov = 160;

        if (info_uf->integer & UF_LOCALFOV)
            return fov;

        if (!(info_uf->integer & UF_PLAYERFOV)) {
            if (ofov >= 90)
                ofov = fov;
            if (nfov >= 90)
                nfov = fov;
        }
    }

    return ofov + lerp * (nfov - ofov);
}

/*
===============
CL_SmoothDemoOrigin

A demo stores the player origin the server had at each snapshot, which is
wherever the last usercmd packet to arrive before that frame left the player.
Packets and server frames don't line up (25 packets/s against 10 frames/s at
the default cl_maxpackets), so a steady run lands 0.6x-1.4x of the true
distance per snapshot, and lerping straight between them makes the view surge
and drag several times a second. Live play never shows it because prediction
draws the player from the usercmds.

Instead, carry the view along the recorded velocity and pull it toward the
snapshot path with time constant cl_demosmooth (seconds, 0 = off). When the
recorded velocity disagrees with how far the player actually moved (stuck on
a wall, frozen, riding a lift or a pusher), follow the snapshots instead.
===============
*/
static void CL_SmoothDemoOrigin(const player_state_t *ops, const player_state_t *ps, float lerp)
{
    vec3_t vel, disp;
    float tau = cl_demosmooth->value;
    float frame_sec = CL_FRAMETIME * 0.001f;
    float dt, mismatch, speed, c;
    int delta = cl.time - cl.demo_smooth_time;
    int i;

    if (tau <= 0 || !cl.oldframe.valid) {
        cl.demo_smooth_valid = false;
        return;
    }

    // first frame, seek, teleport or respawn: start again from the snapshots
    if (!cl.demo_smooth_valid || delta < 0 || delta > 250 ||
        (ps->pmove.pm_flags & PMF_TELEPORT_BIT) ||
        Distance(cl.refdef.vieworg, cl.demo_smooth_origin) > 64) {
        VectorCopy(cl.refdef.vieworg, cl.demo_smooth_origin);
        cl.demo_smooth_time = cl.time;
        cl.demo_smooth_valid = true;
        return;
    }

    if (!delta) {
        VectorCopy(cl.demo_smooth_origin, cl.refdef.vieworg);
        return;
    }

    for (i = 0; i < 3; i++) {
        vel[i] = SHORT2COORD(ops->pmove.velocity[i] +
            lerp * (ps->pmove.velocity[i] - ops->pmove.velocity[i]));
        disp[i] = SHORT2COORD(ps->pmove.origin[i] - ops->pmove.origin[i]) / frame_sec;
    }

    // snapshot jitter stays within about 0.5x-2x of the velocity; anything
    // further off means the velocity isn't moving the player
    mismatch = Distance(vel, disp) * frame_sec;
    speed = fmaxf(VectorLength(vel), VectorLength(disp)) * frame_sec;
    if (mismatch > 0.75f * speed + 2)
        VectorCopy(disp, vel);
    if (cls.demo.eof)
        VectorClear(vel);   // no next snapshot coming, don't run ahead

    dt = delta * 0.001f;
    c = 1.0f - expf(-dt / tau);
    for (i = 0; i < 3; i++) {
        cl.demo_smooth_origin[i] += vel[i] * dt;
        cl.demo_smooth_origin[i] += (cl.refdef.vieworg[i] - cl.demo_smooth_origin[i]) * c;
    }

    cl.demo_smooth_time = cl.time;
    VectorCopy(cl.demo_smooth_origin, cl.refdef.vieworg);
}

/*
===============
CL_CalcViewValues

Sets cl.refdef view values and sound spatialization params.
Usually called from CL_AddEntities, but may be directly called from the main
loop if rendering is disabled but sound is running.
===============
*/
void CL_CalcViewValues(void)
{
    player_state_t *ps, *ops;
    vec3_t viewoffset;
    float lerp;

    if (!cl.frame.valid) {
        return;
    }

    // find states to interpolate between
    ps = &cl.frame.ps;
    ops = &cl.oldframe.ps;

    lerp = cl.lerpfrac;

    // calculate the origin
    if (!cls.demo.playback && CL_Q3Live_PredictView(cl.refdef.vieworg)) {
        // a Quake III server joined: our move, predicted with its own
        // movement code (q3live.c); the game's view offset is the bob alone
    } else if (!cls.demo.playback && cl_predict->integer && !(ps->pmove.pm_flags & PMF_NO_PREDICTION)) {
        // use predicted values
        unsigned delta = cls.realtime - cl.predicted_step_time;
        float backlerp = lerp - 1.0f;

        VectorMA(cl.predicted_origin, backlerp, cl.prediction_error, cl.refdef.vieworg);

        // smooth out stair climbing
        if (cl.predicted_step < 127 * 0.125f) {
            delta <<= 1; // small steps
        }
        if (delta < 100) {
            cl.refdef.vieworg[2] -= cl.predicted_step * (100 - delta) * 0.01f;
        }
    } else {
        int i;

        // just use interpolated values
        for (i = 0; i < 3; i++) {
            cl.refdef.vieworg[i] = SHORT2COORD(ops->pmove.origin[i] +
                lerp * (ps->pmove.origin[i] - ops->pmove.origin[i]));
        }

        if (cls.demo.playback)
            CL_SmoothDemoOrigin(ops, ps, lerp);
    }

    // if not running a demo or on a locked frame, add the local angle movement
    if (cls.demo.playback) {
        LerpAngles(ops->viewangles, ps->viewangles, lerp, cl.refdef.viewangles);
    } else if (ps->pmove.pm_type < PM_DEAD) {
        // use predicted values
        VectorCopy(cl.predicted_angles, cl.refdef.viewangles);
    } else if (ops->pmove.pm_type < PM_DEAD && cls.serverProtocol > PROTOCOL_VERSION_DEFAULT) {
        // lerp from predicted angles, since enhanced servers
        // do not send viewangles each frame
        LerpAngles(cl.predicted_angles, ps->viewangles, lerp, cl.refdef.viewangles);
    } else {
        // just use interpolated values
        LerpAngles(ops->viewangles, ps->viewangles, lerp, cl.refdef.viewangles);
    }

#if USE_SMOOTH_DELTA_ANGLES
    cl.delta_angles[0] = LerpShort(ops->pmove.delta_angles[0], ps->pmove.delta_angles[0], lerp);
    cl.delta_angles[1] = LerpShort(ops->pmove.delta_angles[1], ps->pmove.delta_angles[1], lerp);
    cl.delta_angles[2] = LerpShort(ops->pmove.delta_angles[2], ps->pmove.delta_angles[2], lerp);
#endif

    // don't interpolate blend color
    Vector4Copy(ps->blend, cl.refdef.blend);

#if USE_FPS
    ps = &cl.keyframe.ps;
    ops = &cl.oldkeyframe.ps;

    lerp = cl.keylerpfrac;
#endif

    // interpolate field of view
    cl.fov_x = lerp_client_fov(ops->fov, ps->fov, lerp);
    cl.fov_x = V_ZoomFov(cl.fov_x);     // +zoom (view.c)
    cl.fov_y = V_CalcFov(cl.fov_x, 4, 3);

    LerpVector(ops->viewoffset, ps->viewoffset, lerp, viewoffset);

    AngleVectors(cl.refdef.viewangles, cl.v_forward, cl.v_right, cl.v_up);

    VectorCopy(cl.refdef.vieworg, cl.playerEntityOrigin);
    VectorCopy(cl.refdef.viewangles, cl.playerEntityAngles);

    if (cl.playerEntityAngles[PITCH] > 180) {
        cl.playerEntityAngles[PITCH] -= 360;
    }

    cl.playerEntityAngles[PITCH] = cl.playerEntityAngles[PITCH] / 3;

    VectorAdd(cl.refdef.vieworg, viewoffset, cl.refdef.vieworg);

    VectorCopy(cl.refdef.vieworg, listener_origin);
    VectorCopy(cl.v_forward, listener_forward);
    VectorCopy(cl.v_right, listener_right);
    VectorCopy(cl.v_up, listener_up);
}

void CL_AddTestModel(void)
{
    static float frame = 0.f;
    static int prevtime = 0;

    if (cl_testmodel_handle != -1)
    {
        model_t* model = MOD_ForHandle(cl_testmodel_handle);

        if (model != NULL && model->meshes != NULL)
        {
            entity_t entity = { 0 };
            entity.model = cl_testmodel_handle;
            entity.id = RESERVED_ENTITIY_TESTMODEL;

        	VectorCopy(cl_testmodel_position, entity.origin);
            VectorCopy(cl_testmodel_position, entity.oldorigin);

            entity.alpha = cl_testalpha->value;
            clamp(entity.alpha, 0.f, 1.f);
            if (entity.alpha < 1.f)
                entity.flags |= RF_TRANSLUCENT;

            int numframes = model->numframes;
            if (model->iqmData)
                numframes = (int)model->iqmData->num_poses;

            if (numframes > 1 && prevtime != 0)
            {
                const float millisecond = 1e-3f;

                int timediff = cl.time - prevtime;
                frame += (float)timediff * millisecond * max(cl_testfps->value, 0.f);

                if (frame >= (float)numframes || frame < 0.f)
                    frame = 0.f;

                float frac = frame - floorf(frame);

                entity.oldframe = (int)frame;
                entity.frame = entity.oldframe + 1;
                entity.backlerp = 1.f - frac;
            }

            prevtime = cl.time;

            V_AddEntity(&entity);
        }
    }
}

/*
===============
CL_FrameRand

Q_rand() for effects that re-roll EVERY RENDER FRAME rather than once per
event - lightning segment rolls, beam colour, flickering fuse and trap lights.

While the game is paused those draws kept changing although nothing else did,
so photo mode (accumulation rendering) averaged every variant together: a
lightning bolt converged to a wide smeared band, and a flickering light to its
mean. cl.time stops while sv_paused, so hashing it with a per-site salt gives a
value that is random-looking across sites and identical from frame to frame
for as long as the pause lasts. The player's own beam already did the
equivalent (CL_EmitBeamChain rolls by cl.time).

Unpaused it is plain Q_rand(), so gameplay is unchanged. Not a general
replacement: the renderer draws its photo-mode jitter from Q_rand too
(shadow_map.c), and that must keep varying.
===============
*/
uint32_t CL_FrameRand(uint32_t salt)
{
    if (!sv_paused->integer)
        return Q_rand();

    uint32_t h = (uint32_t)cl.time * 0x9E3779B1u ^ salt * 0x85EBCA77u;
    h ^= h >> 16;
    h *= 0x7FEB352Du;
    h ^= h >> 15;
    h *= 0x846CA68Bu;
    h ^= h >> 16;
    return h;
}

/*
===============
CL_AddEntities

Emits all entities, particles, and lights to the refresh
===============
*/
void CL_AddEntities(void)
{
    CL_CalcViewValues();
    CL_FinishViewValues();
    // timed for the GPU profiler's CPU breakdown (cpuprof.h)
    {
        CPUPROF_DETAIL_BEGIN(ENTITIES);
        CL_AddPacketEntities();
        CPUPROF_DETAIL_END(ENTITIES);
    }
    CL_AddPlayerModelFlash();
    CL_AddOtherPlayerFlashes();
    CL_AddTEnts();
    {
        CPUPROF_DETAIL_BEGIN(PARTICLES);
        CL_AddParticles();
        CPUPROF_DETAIL_END(PARTICLES);
    }
    CL_AddDLights();
    CL_AddLightStyles();
	CL_AddTestModel();
    CL_AddDynamicLightsToScene();
    LE_AddLightsToScene();
    LOC_AddLocationsToScene();
}

/*
===============
CL_GetEntitySoundOrigin

Called to get the sound spatialization origin
===============
*/
void CL_GetEntitySoundOrigin(int entnum, vec3_t org)
{
    centity_t   *ent;
    mmodel_t    *cm;
    vec3_t      mid;

    if (entnum < 0 || entnum >= MAX_EDICTS) {
        Com_Error(ERR_DROP, "%s: bad entnum: %d", __func__, entnum);
    }

    if (!entnum || entnum == listener_entnum) {
        // should this ever happen?
        VectorCopy(listener_origin, org);
        return;
    }

    // interpolate origin
    // FIXME: what should be the sound origin point for RF_BEAM entities?
    ent = &cl_entities[entnum];
    LerpVector(ent->prev.origin, ent->current.origin, cl.lerpfrac, org);

    // offset the origin for BSP models
    if (ent->current.solid == PACKED_BSP) {
        cm = cl.model_clip[ent->current.modelindex];
        if (cm) {
            VectorAvg(cm->mins, cm->maxs, mid);
            VectorAdd(org, mid, org);
        }
    }
}

