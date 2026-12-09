/*
Copyright (C) 1999-2005 Id Software, Inc.
Copyright (C) 2026 Q2RTX contributors

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/

/*
QUAKE III'S MOVEMENT, FOR PREDICTION (Matt, 2026-12-08, joining Quake III
servers: "Lag was rough ... Need the prediction for sure"). Our own player on
a Quake III server moves where the server moves it - which we see a round
trip later. Quake III's client hides that by moving its player itself, every
frame, from the newest snapshot's player state through each move the server
hasn't run yet, with the very code the server runs (cgame cg_predict.c, the
game's bg_pmove.c and bg_slidemove.c); q3live.c does the same with this.

A port of ioquake3's bg_pmove.c and bg_slidemove.c (GPL 2 or later), the
movement only: walking, air, water, water jumps, flight, the hook, noclip,
spectators, the dead, ducking, the ground and water checks, the slide and
step moves, velocity snapped as SnapVector does - and Pmove's chopping into
66 ms (or pmove_msec) steps. Animations, events, the weapon and footsteps
are the server's: it sends them. Collision is the client's own (CL_TraceBox,
CL_PointContents: the map, and the solid entities the game draws), with
Quake III's contents as the map loader has them (bsp_q3.c translate_contents).
*/

#include "client.h"
#include "common/q3client.h"
#include "q3predict.h"

// bg_public.h / bg_local.h
#define PM_NORMAL           0
#define PM_NOCLIP           1
#define PM_SPECTATOR        2
#define PM_DEAD             3
#define PM_FREEZE           4
#define PM_INTERMISSION     5
#define PM_SPINTERMISSION   6

#define PMF_DUCKED          1
#define PMF_JUMP_HELD       2
#define PMF_BACKWARDS_JUMP  8
#define PMF_BACKWARDS_RUN   16
#define PMF_TIME_LAND       32
#define PMF_TIME_KNOCKBACK  64
#define PMF_TIME_WATERJUMP  256
#define PMF_RESPAWNED       512
#define PMF_GRAPPLE_PULL    2048
#define PMF_ALL_TIMES       (PMF_TIME_WATERJUMP | PMF_TIME_LAND | PMF_TIME_KNOCKBACK)

#define PW_FLIGHT           6
#define PW_INVULNERABILITY  14
#define STAT_HEALTH_Q3      0

#define MIN_WALK_NORMAL     0.7f
#define STEPSIZE            18
#define JUMP_VELOCITY       270
#define OVERCLIP            1.001f
#define PLAYER_WIDTH        15
#define MINS_Z              -24
#define DEFAULT_HEIGHT      32
#define DEFAULT_VIEWHEIGHT  26
#define CROUCH_HEIGHT       16
#define CROUCH_VIEWHEIGHT   12
#define DEAD_HEIGHT         -8
#define DEAD_VIEWHEIGHT     -16
#define INVUL_RADIUS        42
#define ENTITYNUM_NONE      1023
#define ENTITYNUM_WORLD     1022
#define MAX_CLIP_PLANES     5

#define Q3_BUTTON_ATTACK        1
#define Q3_BUTTON_TALK          2
#define Q3_BUTTON_USE_HOLDABLE  4
#define Q3_BUTTON_WALKING       16

// Quake III's masks in the loader's contents (CONTENTS_BODY is MONSTER's bit)
#define Q3_MASK_PLAYERSOLID (CONTENTS_SOLID | CONTENTS_PLAYERCLIP | CONTENTS_MONSTER)
#define Q3_MASK_DEADSOLID   (CONTENTS_SOLID | CONTENTS_PLAYERCLIP)
#define Q3_MASK_WATER       (CONTENTS_WATER | CONTENTS_LAVA | CONTENTS_SLIME)

static const float pm_stopspeed = 100.0f;
static const float pm_duckScale = 0.25f;
static const float pm_swimScale = 0.50f;
static const float pm_accelerate = 10.0f;
static const float pm_airaccelerate = 1.0f;
static const float pm_wateraccelerate = 4.0f;
static const float pm_flyaccelerate = 8.0f;
static const float pm_friction = 6.0f;
static const float pm_waterfriction = 1.0f;
static const float pm_flightfriction = 3.0f;
static const float pm_spectatorfriction = 5.0f;

typedef struct {
    q3c_ps_t        *ps;
    q3usercmd_t     cmd;
    int             tracemask;
    vec3_t          mins, maxs;
    int             watertype, waterlevel;
    float           stepped;        // how far up the steps went, all told
    int             fired;          // the shots it fired (EV_FIRE_WEAPON)
    int             stat_weapons;   // STAT_WEAPONS: 2, Team Arena's 3
} q3pmove_t;

typedef struct {
    vec3_t          forward, right, up;
    float           frametime;
    int             msec;
    bool            walking, groundPlane;
    trace_t         groundTrace;
    vec3_t          previous_origin, previous_velocity;
} q3pml_t;

static q3pmove_t    *pm;
static q3pml_t      pml;

static trace_t pm_trace(const vec3_t start, const vec3_t mins, const vec3_t maxs, const vec3_t end)
{
    return CL_TraceBox(start, mins, maxs, end, pm->tracemask, true);
}

static int pm_surface_flags(const trace_t *tr)
{
    return tr->surface ? tr->surface->flags : 0;
}

static void PM_ClipVelocity(const vec3_t in, const vec3_t normal, vec3_t out, float overbounce)
{
    float backoff = DotProduct(in, normal);
    int i;

    if (backoff < 0)
        backoff *= overbounce;
    else
        backoff /= overbounce;
    for (i = 0; i < 3; i++)
        out[i] = in[i] - normal[i] * backoff;
}

static void PM_Friction(void)
{
    vec3_t vec;
    float *vel = pm->ps->velocity, speed, newspeed, control, drop;

    VectorCopy(vel, vec);
    if (pml.walking)
        vec[2] = 0;     // ignore slope movement
    speed = VectorLength(vec);
    if (speed < 1) {
        vel[0] = 0;
        vel[1] = 0;     // allow sinking underwater
        return;
    }
    drop = 0;
    if (pm->waterlevel <= 1 && pml.walking && !(pm_surface_flags(&pml.groundTrace) & SURF_SLICK) &&
        !(pm->ps->pm_flags & PMF_TIME_KNOCKBACK)) {
        control = speed < pm_stopspeed ? pm_stopspeed : speed;
        drop += control * pm_friction * pml.frametime;
    }
    if (pm->waterlevel)
        drop += speed * pm_waterfriction * pm->waterlevel * pml.frametime;
    if (pm->ps->powerups[PW_FLIGHT])
        drop += speed * pm_flightfriction * pml.frametime;
    if (pm->ps->pm_type == PM_SPECTATOR)
        drop += speed * pm_spectatorfriction * pml.frametime;

    newspeed = speed - drop;
    if (newspeed < 0)
        newspeed = 0;
    newspeed /= speed;
    VectorScale(vel, newspeed, vel);
}

// q2 style
static void PM_Accelerate(const vec3_t wishdir, float wishspeed, float accel)
{
    float addspeed, accelspeed, currentspeed = DotProduct(pm->ps->velocity, wishdir);
    int i;

    addspeed = wishspeed - currentspeed;
    if (addspeed <= 0)
        return;
    accelspeed = accel * pml.frametime * wishspeed;
    if (accelspeed > addspeed)
        accelspeed = addspeed;
    for (i = 0; i < 3; i++)
        pm->ps->velocity[i] += accelspeed * wishdir[i];
}

static float PM_CmdScale(const q3usercmd_t *cmd)
{
    int max = abs(cmd->forwardmove);
    float total;

    if (abs(cmd->rightmove) > max)
        max = abs(cmd->rightmove);
    if (abs(cmd->upmove) > max)
        max = abs(cmd->upmove);
    if (!max)
        return 0;
    total = sqrtf((float)(cmd->forwardmove * cmd->forwardmove + cmd->rightmove * cmd->rightmove +
                          cmd->upmove * cmd->upmove));
    return (float)pm->ps->speed * max / (127.0f * total);
}

/*
==============================================================================

SLIDING (bg_slidemove.c)

==============================================================================
*/

static bool PM_SlideMove(bool gravity)
{
    int bumpcount, numbumps = 4, numplanes, i, j, k;
    vec3_t dir, planes[MAX_CLIP_PLANES], primal_velocity, clipVelocity, end, endVelocity, endClipVelocity;
    float d, time_left, into;
    trace_t trace;

    VectorCopy(pm->ps->velocity, primal_velocity);
    VectorClear(endVelocity);
    if (gravity) {
        VectorCopy(pm->ps->velocity, endVelocity);
        endVelocity[2] -= pm->ps->gravity * pml.frametime;
        pm->ps->velocity[2] = (pm->ps->velocity[2] + endVelocity[2]) * 0.5f;
        primal_velocity[2] = endVelocity[2];
        if (pml.groundPlane)
            PM_ClipVelocity(pm->ps->velocity, pml.groundTrace.plane.normal, pm->ps->velocity, OVERCLIP);
    }
    time_left = pml.frametime;

    // never turn against the ground plane
    if (pml.groundPlane) {
        numplanes = 1;
        VectorCopy(pml.groundTrace.plane.normal, planes[0]);
    } else {
        numplanes = 0;
    }
    // never turn against original velocity
    VectorNormalize2(pm->ps->velocity, planes[numplanes]);
    numplanes++;

    for (bumpcount = 0; bumpcount < numbumps; bumpcount++) {
        VectorMA(pm->ps->origin, time_left, pm->ps->velocity, end);
        trace = pm_trace(pm->ps->origin, pm->mins, pm->maxs, end);
        if (trace.allsolid) {
            pm->ps->velocity[2] = 0;    // don't build up falling damage, but allow sideways acceleration
            return true;
        }
        if (trace.fraction > 0)
            VectorCopy(trace.endpos, pm->ps->origin);
        if (trace.fraction == 1)
            break;      // moved the entire distance
        time_left -= time_left * trace.fraction;
        if (numplanes >= MAX_CLIP_PLANES) {
            VectorClear(pm->ps->velocity);
            return true;
        }
        // the same plane hit before: nudge the velocity out along it
        for (i = 0; i < numplanes; i++) {
            if (DotProduct(trace.plane.normal, planes[i]) > 0.99f) {
                VectorAdd(trace.plane.normal, pm->ps->velocity, pm->ps->velocity);
                break;
            }
        }
        if (i < numplanes)
            continue;
        VectorCopy(trace.plane.normal, planes[numplanes]);
        numplanes++;

        // modify velocity so it parallels all of the clip planes
        for (i = 0; i < numplanes; i++) {
            into = DotProduct(pm->ps->velocity, planes[i]);
            if (into >= 0.1f)
                continue;
            PM_ClipVelocity(pm->ps->velocity, planes[i], clipVelocity, OVERCLIP);
            if (gravity)
                PM_ClipVelocity(endVelocity, planes[i], endClipVelocity, OVERCLIP);
            for (j = 0; j < numplanes; j++) {
                if (j == i)
                    continue;
                if (DotProduct(clipVelocity, planes[j]) >= 0.1f)
                    continue;
                PM_ClipVelocity(clipVelocity, planes[j], clipVelocity, OVERCLIP);
                if (gravity)
                    PM_ClipVelocity(endClipVelocity, planes[j], endClipVelocity, OVERCLIP);
                if (DotProduct(clipVelocity, planes[i]) >= 0)
                    continue;
                // slide along the crease
                CrossProduct(planes[i], planes[j], dir);
                VectorNormalize(dir);
                d = DotProduct(dir, pm->ps->velocity);
                VectorScale(dir, d, clipVelocity);
                if (gravity) {
                    CrossProduct(planes[i], planes[j], dir);
                    VectorNormalize(dir);
                    d = DotProduct(dir, endVelocity);
                    VectorScale(dir, d, endClipVelocity);
                }
                // a third plane: stop dead
                for (k = 0; k < numplanes; k++) {
                    if (k == i || k == j)
                        continue;
                    if (DotProduct(clipVelocity, planes[k]) >= 0.1f)
                        continue;
                    VectorClear(pm->ps->velocity);
                    return true;
                }
            }
            VectorCopy(clipVelocity, pm->ps->velocity);
            if (gravity)
                VectorCopy(endClipVelocity, endVelocity);
            break;
        }
    }

    if (gravity)
        VectorCopy(endVelocity, pm->ps->velocity);
    // don't change velocity if in a timer (FIXME: is this correct?)
    if (pm->ps->pm_time)
        VectorCopy(primal_velocity, pm->ps->velocity);
    return bumpcount != 0;
}

static void PM_StepSlideMove(bool gravity)
{
    vec3_t start_o, start_v, up, down;
    trace_t trace;
    float stepSize;

    VectorCopy(pm->ps->origin, start_o);
    VectorCopy(pm->ps->velocity, start_v);

    if (!PM_SlideMove(gravity))
        return;     // we got exactly where we wanted to go first try

    VectorCopy(start_o, down);
    down[2] -= STEPSIZE;
    trace = pm_trace(start_o, pm->mins, pm->maxs, down);
    VectorSet(up, 0, 0, 1);
    // never step up when you still have up velocity
    if (pm->ps->velocity[2] > 0 && (trace.fraction == 1.0f || DotProduct(trace.plane.normal, up) < 0.7f))
        return;

    VectorCopy(start_o, up);
    up[2] += STEPSIZE;
    // test the player position if they were a stepheight higher
    trace = pm_trace(start_o, pm->mins, pm->maxs, up);
    if (trace.allsolid)
        return;     // can't step up

    stepSize = trace.endpos[2] - start_o[2];
    // try slidemove from this position
    VectorCopy(trace.endpos, pm->ps->origin);
    VectorCopy(start_v, pm->ps->velocity);
    PM_SlideMove(gravity);

    // push down the final amount
    VectorCopy(pm->ps->origin, down);
    down[2] -= stepSize;
    trace = pm_trace(pm->ps->origin, pm->mins, pm->maxs, down);
    if (!trace.allsolid)
        VectorCopy(trace.endpos, pm->ps->origin);
    if (trace.fraction < 1.0f)
        PM_ClipVelocity(pm->ps->velocity, trace.plane.normal, pm->ps->velocity, OVERCLIP);

    // the step the view smooths (cgame's EV_STEP_*)
    {
        const float delta = pm->ps->origin[2] - start_o[2];
        if (delta > 2)
            pm->stepped += delta;
    }
}

/*
==============================================================================

THE MOVES (bg_pmove.c)

==============================================================================
*/

static bool PM_CheckJump(void)
{
    if (pm->ps->pm_flags & PMF_RESPAWNED)
        return false;   // don't allow jump until all buttons are up
    if (pm->cmd.upmove < 10)
        return false;   // not holding jump
    // must wait for jump to be released
    if (pm->ps->pm_flags & PMF_JUMP_HELD) {
        pm->cmd.upmove = 0;     // clear upmove so cmdscale doesn't lower running speed
        return false;
    }
    pml.groundPlane = false;    // jumping away
    pml.walking = false;
    pm->ps->pm_flags |= PMF_JUMP_HELD;
    pm->ps->groundEntityNum = ENTITYNUM_NONE;
    pm->ps->velocity[2] = JUMP_VELOCITY;
    if (pm->cmd.forwardmove >= 0)
        pm->ps->pm_flags &= ~PMF_BACKWARDS_JUMP;
    else
        pm->ps->pm_flags |= PMF_BACKWARDS_JUMP;
    return true;
}

static bool PM_CheckWaterJump(void)
{
    vec3_t spot, flatforward;
    int cont;

    if (pm->ps->pm_time)
        return false;
    if (pm->waterlevel != 2)
        return false;
    flatforward[0] = pml.forward[0];
    flatforward[1] = pml.forward[1];
    flatforward[2] = 0;
    VectorNormalize(flatforward);
    VectorMA(pm->ps->origin, 30, flatforward, spot);
    spot[2] += 4;
    cont = CL_PointContents(spot);
    if (!(cont & CONTENTS_SOLID))
        return false;
    spot[2] += 16;
    cont = CL_PointContents(spot);
    if (cont & (CONTENTS_SOLID | CONTENTS_PLAYERCLIP | CONTENTS_MONSTER))
        return false;
    // jump out of water
    VectorScale(pml.forward, 200, pm->ps->velocity);
    pm->ps->velocity[2] = 350;
    pm->ps->pm_flags |= PMF_TIME_WATERJUMP;
    pm->ps->pm_time = 2000;
    return true;
}

static void PM_WaterJumpMove(void)
{
    // waterjump has no control, but falls
    PM_StepSlideMove(true);
    pm->ps->velocity[2] -= pm->ps->gravity * pml.frametime;
    if (pm->ps->velocity[2] < 0) {
        // cancel as soon as we are falling down again
        pm->ps->pm_flags &= ~PMF_ALL_TIMES;
        pm->ps->pm_time = 0;
    }
}

static void PM_WaterMove(void)
{
    vec3_t wishvel, wishdir;
    float wishspeed, scale, vel;
    int i;

    if (PM_CheckWaterJump()) {
        PM_WaterJumpMove();
        return;
    }
    PM_Friction();
    scale = PM_CmdScale(&pm->cmd);
    if (!scale) {
        wishvel[0] = 0;
        wishvel[1] = 0;
        wishvel[2] = -60;   // sink towards bottom
    } else {
        for (i = 0; i < 3; i++)
            wishvel[i] = scale * pml.forward[i] * pm->cmd.forwardmove + scale * pml.right[i] * pm->cmd.rightmove;
        wishvel[2] += scale * pm->cmd.upmove;
    }
    VectorCopy(wishvel, wishdir);
    wishspeed = VectorNormalize(wishdir);
    if (wishspeed > pm->ps->speed * pm_swimScale)
        wishspeed = pm->ps->speed * pm_swimScale;
    PM_Accelerate(wishdir, wishspeed, pm_wateraccelerate);

    // make sure we can go up slopes easily under water
    if (pml.groundPlane && DotProduct(pm->ps->velocity, pml.groundTrace.plane.normal) < 0) {
        vel = VectorLength(pm->ps->velocity);
        // slide along the ground plane
        PM_ClipVelocity(pm->ps->velocity, pml.groundTrace.plane.normal, pm->ps->velocity, OVERCLIP);
        VectorNormalize(pm->ps->velocity);
        VectorScale(pm->ps->velocity, vel, pm->ps->velocity);
    }
    PM_SlideMove(false);
}

static void PM_InvulnerabilityMove(void)
{
    pm->cmd.forwardmove = 0;
    pm->cmd.rightmove = 0;
    pm->cmd.upmove = 0;
    VectorClear(pm->ps->velocity);
}

static void PM_FlyMove(void)
{
    vec3_t wishvel, wishdir;
    float wishspeed, scale;
    int i;

    PM_Friction();
    scale = PM_CmdScale(&pm->cmd);
    if (!scale) {
        VectorClear(wishvel);
    } else {
        for (i = 0; i < 3; i++)
            wishvel[i] = scale * pml.forward[i] * pm->cmd.forwardmove + scale * pml.right[i] * pm->cmd.rightmove;
        wishvel[2] += scale * pm->cmd.upmove;
    }
    VectorCopy(wishvel, wishdir);
    wishspeed = VectorNormalize(wishdir);
    PM_Accelerate(wishdir, wishspeed, pm_flyaccelerate);
    PM_StepSlideMove(false);
}

static void PM_AirMove(void)
{
    vec3_t wishvel, wishdir;
    float fmove, smove, wishspeed, scale;
    int i;

    PM_Friction();
    fmove = pm->cmd.forwardmove;
    smove = pm->cmd.rightmove;
    scale = PM_CmdScale(&pm->cmd);

    // project moves down to flat plane
    pml.forward[2] = 0;
    pml.right[2] = 0;
    VectorNormalize(pml.forward);
    VectorNormalize(pml.right);
    for (i = 0; i < 2; i++)
        wishvel[i] = pml.forward[i] * fmove + pml.right[i] * smove;
    wishvel[2] = 0;
    VectorCopy(wishvel, wishdir);
    wishspeed = VectorNormalize(wishdir);
    wishspeed *= scale;

    // not on ground, so little effect on velocity
    PM_Accelerate(wishdir, wishspeed, pm_airaccelerate);

    // we may have a ground plane that is very steep, even though we don't
    // have a groundentity; slide along the steep plane
    if (pml.groundPlane)
        PM_ClipVelocity(pm->ps->velocity, pml.groundTrace.plane.normal, pm->ps->velocity, OVERCLIP);
    PM_StepSlideMove(true);
}

static void PM_GrappleMove(void)
{
    vec3_t vel, v;
    float vlen;

    VectorScale(pml.forward, -16, v);
    VectorAdd(pm->ps->grapplePoint, v, v);
    VectorSubtract(v, pm->ps->origin, vel);
    vlen = VectorLength(vel);
    VectorNormalize(vel);
    if (vlen <= 100)
        VectorScale(vel, 10 * vlen, vel);
    else
        VectorScale(vel, 800, vel);
    VectorCopy(vel, pm->ps->velocity);
    pml.groundPlane = false;
}

static void PM_WalkMove(void)
{
    vec3_t wishvel, wishdir;
    float fmove, smove, wishspeed, scale, accelerate, vel;
    int i;

    if (pm->waterlevel > 2 && DotProduct(pml.forward, pml.groundTrace.plane.normal) > 0) {
        // begin swimming
        PM_WaterMove();
        return;
    }
    if (PM_CheckJump()) {
        // jumped away
        if (pm->waterlevel > 1)
            PM_WaterMove();
        else
            PM_AirMove();
        return;
    }
    PM_Friction();
    fmove = pm->cmd.forwardmove;
    smove = pm->cmd.rightmove;
    scale = PM_CmdScale(&pm->cmd);

    // project moves down to flat plane
    pml.forward[2] = 0;
    pml.right[2] = 0;
    // project the forward and right directions onto the ground plane
    PM_ClipVelocity(pml.forward, pml.groundTrace.plane.normal, pml.forward, OVERCLIP);
    PM_ClipVelocity(pml.right, pml.groundTrace.plane.normal, pml.right, OVERCLIP);
    VectorNormalize(pml.forward);
    VectorNormalize(pml.right);
    for (i = 0; i < 3; i++)
        wishvel[i] = pml.forward[i] * fmove + pml.right[i] * smove;
    VectorCopy(wishvel, wishdir);
    wishspeed = VectorNormalize(wishdir);
    wishspeed *= scale;

    // clamp the speed lower if ducking
    if ((pm->ps->pm_flags & PMF_DUCKED) && wishspeed > pm->ps->speed * pm_duckScale)
        wishspeed = pm->ps->speed * pm_duckScale;
    // clamp the speed lower if wading or walking on the bottom
    if (pm->waterlevel) {
        float waterScale = pm->waterlevel / 3.0f;
        waterScale = 1.0f - (1.0f - pm_swimScale) * waterScale;
        if (wishspeed > pm->ps->speed * waterScale)
            wishspeed = pm->ps->speed * waterScale;
    }

    // when a player gets hit, they temporarily lose full control
    if ((pm_surface_flags(&pml.groundTrace) & SURF_SLICK) || (pm->ps->pm_flags & PMF_TIME_KNOCKBACK))
        accelerate = pm_airaccelerate;
    else
        accelerate = pm_accelerate;
    PM_Accelerate(wishdir, wishspeed, accelerate);

    if ((pm_surface_flags(&pml.groundTrace) & SURF_SLICK) || (pm->ps->pm_flags & PMF_TIME_KNOCKBACK))
        pm->ps->velocity[2] -= pm->ps->gravity * pml.frametime;

    vel = VectorLength(pm->ps->velocity);
    // slide along the ground plane
    PM_ClipVelocity(pm->ps->velocity, pml.groundTrace.plane.normal, pm->ps->velocity, OVERCLIP);
    // don't decrease velocity when going up or down a slope
    VectorNormalize(pm->ps->velocity);
    VectorScale(pm->ps->velocity, vel, pm->ps->velocity);

    // don't do anything if standing still
    if (!pm->ps->velocity[0] && !pm->ps->velocity[1])
        return;
    PM_StepSlideMove(false);
}

static void PM_DeadMove(void)
{
    float forward;

    if (!pml.walking)
        return;
    // extra friction
    forward = VectorLength(pm->ps->velocity);
    forward -= 20;
    if (forward <= 0) {
        VectorClear(pm->ps->velocity);
    } else {
        VectorNormalize(pm->ps->velocity);
        VectorScale(pm->ps->velocity, forward, pm->ps->velocity);
    }
}

static void PM_NoclipMove(void)
{
    float speed, drop, friction, control, newspeed, fmove, smove, wishspeed, scale;
    vec3_t wishvel, wishdir;
    int i;

    pm->ps->viewheight = DEFAULT_VIEWHEIGHT;
    // friction
    speed = VectorLength(pm->ps->velocity);
    if (speed < 1) {
        VectorClear(pm->ps->velocity);
    } else {
        drop = 0;
        friction = pm_friction * 1.5f;  // extra friction
        control = speed < pm_stopspeed ? pm_stopspeed : speed;
        drop += control * friction * pml.frametime;
        newspeed = speed - drop;
        if (newspeed < 0)
            newspeed = 0;
        newspeed /= speed;
        VectorScale(pm->ps->velocity, newspeed, pm->ps->velocity);
    }
    // accelerate
    scale = PM_CmdScale(&pm->cmd);
    fmove = pm->cmd.forwardmove;
    smove = pm->cmd.rightmove;
    for (i = 0; i < 3; i++)
        wishvel[i] = pml.forward[i] * fmove + pml.right[i] * smove;
    wishvel[2] += pm->cmd.upmove;
    VectorCopy(wishvel, wishdir);
    wishspeed = VectorNormalize(wishdir);
    wishspeed *= scale;
    PM_Accelerate(wishdir, wishspeed, pm_accelerate);
    // move
    VectorMA(pm->ps->origin, pml.frametime, pm->ps->velocity, pm->ps->origin);
}

static bool PM_CorrectAllSolid(trace_t *trace)
{
    vec3_t point;
    int i, j, k;

    // jitter around
    for (i = -1; i <= 1; i++) {
        for (j = -1; j <= 1; j++) {
            for (k = -1; k <= 1; k++) {
                VectorCopy(pm->ps->origin, point);
                point[0] += (float)i;
                point[1] += (float)j;
                point[2] += (float)k;
                *trace = pm_trace(point, pm->mins, pm->maxs, point);
                if (!trace->allsolid) {
                    VectorCopy(pm->ps->origin, point);
                    point[2] -= 0.25f;
                    *trace = pm_trace(pm->ps->origin, pm->mins, pm->maxs, point);
                    pml.groundTrace = *trace;
                    return true;
                }
            }
        }
    }
    pm->ps->groundEntityNum = ENTITYNUM_NONE;
    pml.groundPlane = false;
    pml.walking = false;
    return false;
}

static void PM_GroundTraceMissed(void)
{
    pm->ps->groundEntityNum = ENTITYNUM_NONE;
    pml.groundPlane = false;
    pml.walking = false;
}

static void PM_GroundTrace(void)
{
    vec3_t point;
    trace_t trace;

    VectorCopy(pm->ps->origin, point);
    point[2] -= 0.25f;
    trace = pm_trace(pm->ps->origin, pm->mins, pm->maxs, point);
    pml.groundTrace = trace;

    // do something corrective if the trace starts in a solid...
    if (trace.allsolid && !PM_CorrectAllSolid(&trace))
        return;
    // if the trace didn't hit anything, we are in free fall
    if (trace.fraction == 1.0f) {
        PM_GroundTraceMissed();
        pml.groundPlane = false;
        pml.walking = false;
        return;
    }
    // check if getting thrown off the ground
    if (pm->ps->velocity[2] > 0 && DotProduct(pm->ps->velocity, trace.plane.normal) > 10) {
        if (pm->cmd.forwardmove >= 0)
            pm->ps->pm_flags &= ~PMF_BACKWARDS_JUMP;
        else
            pm->ps->pm_flags |= PMF_BACKWARDS_JUMP;
        pm->ps->groundEntityNum = ENTITYNUM_NONE;
        pml.groundPlane = false;
        pml.walking = false;
        return;
    }
    // slopes that are too steep will not be considered onground
    if (trace.plane.normal[2] < MIN_WALK_NORMAL) {
        pm->ps->groundEntityNum = ENTITYNUM_NONE;
        pml.groundPlane = true;
        pml.walking = false;
        return;
    }
    pml.groundPlane = true;
    pml.walking = true;

    // hitting solid ground will end a waterjump
    if (pm->ps->pm_flags & PMF_TIME_WATERJUMP) {
        pm->ps->pm_flags &= ~(PMF_TIME_WATERJUMP | PMF_TIME_LAND);
        pm->ps->pm_time = 0;
    }
    if (pm->ps->groundEntityNum == ENTITYNUM_NONE) {
        // just hit the ground (PM_CrashLand's only part that moves: none)
        pm->ps->legsTimer = 130;    // TIMER_LAND
        // don't do landing time if we were just going down a slope
        if (pml.previous_velocity[2] < -200) {
            // don't allow another jump for a little while
            pm->ps->pm_flags |= PMF_TIME_LAND;
            pm->ps->pm_time = 250;
        }
    }
    pm->ps->groundEntityNum = ENTITYNUM_WORLD;
}

static void PM_SetWaterLevel(void)
{
    vec3_t point;
    int cont, sample1, sample2;

    pm->waterlevel = 0;
    pm->watertype = 0;
    point[0] = pm->ps->origin[0];
    point[1] = pm->ps->origin[1];
    point[2] = pm->ps->origin[2] + MINS_Z + 1;
    cont = CL_PointContents(point);
    if (cont & Q3_MASK_WATER) {
        sample2 = pm->ps->viewheight - MINS_Z;
        sample1 = sample2 / 2;
        pm->watertype = cont;
        pm->waterlevel = 1;
        point[2] = pm->ps->origin[2] + MINS_Z + sample1;
        cont = CL_PointContents(point);
        if (cont & Q3_MASK_WATER) {
            pm->waterlevel = 2;
            point[2] = pm->ps->origin[2] + MINS_Z + sample2;
            cont = CL_PointContents(point);
            if (cont & Q3_MASK_WATER)
                pm->waterlevel = 3;
        }
    }
}

static void PM_CheckDuck(void)
{
    trace_t trace;

    if (pm->ps->powerups[PW_INVULNERABILITY]) {
        VectorSet(pm->mins, -PLAYER_WIDTH, -PLAYER_WIDTH, MINS_Z);
        VectorSet(pm->maxs, PLAYER_WIDTH, PLAYER_WIDTH, 16);
        pm->ps->pm_flags |= PMF_DUCKED;
        pm->ps->viewheight = CROUCH_VIEWHEIGHT;
        return;
    }
    pm->mins[0] = -PLAYER_WIDTH;
    pm->mins[1] = -PLAYER_WIDTH;
    pm->maxs[0] = PLAYER_WIDTH;
    pm->maxs[1] = PLAYER_WIDTH;
    pm->mins[2] = MINS_Z;

    if (pm->ps->pm_type == PM_DEAD) {
        pm->maxs[2] = DEAD_HEIGHT;
        pm->ps->viewheight = DEAD_VIEWHEIGHT;
        return;
    }
    if (pm->cmd.upmove < 0) {
        pm->ps->pm_flags |= PMF_DUCKED;     // duck
    } else if (pm->ps->pm_flags & PMF_DUCKED) {
        // stand up if possible
        pm->maxs[2] = DEFAULT_HEIGHT;
        trace = pm_trace(pm->ps->origin, pm->mins, pm->maxs, pm->ps->origin);
        if (!trace.allsolid)
            pm->ps->pm_flags &= ~PMF_DUCKED;
    }
    if (pm->ps->pm_flags & PMF_DUCKED) {
        pm->maxs[2] = CROUCH_HEIGHT;
        pm->ps->viewheight = CROUCH_VIEWHEIGHT;
    } else {
        pm->maxs[2] = DEFAULT_HEIGHT;
        pm->ps->viewheight = DEFAULT_VIEWHEIGHT;
    }
}

static void PM_DropTimers(void)
{
    // drop misc timing counter
    if (pm->ps->pm_time) {
        if (pml.msec >= pm->ps->pm_time) {
            pm->ps->pm_flags &= ~PMF_ALL_TIMES;
            pm->ps->pm_time = 0;
        } else {
            pm->ps->pm_time -= pml.msec;
        }
    }
    if (pm->ps->legsTimer > 0) {
        pm->ps->legsTimer -= pml.msec;
        if (pm->ps->legsTimer < 0)
            pm->ps->legsTimer = 0;
    }
    if (pm->ps->torsoTimer > 0) {
        pm->ps->torsoTimer -= pml.msec;
        if (pm->ps->torsoTimer < 0)
            pm->ps->torsoTimer = 0;
    }
}

/*
THE GUN (PM_Weapon, PM_BeginWeaponChange, PM_FinishWeaponChange): its timer,
switching, the ammo a shot takes and its event - what the client shows of
our shot at once (q3live.c). The gauntlet fires only on a hit, which is the
server's to find: never here (cgame's own gauntletHit is false too).
*/
#define Q3EV_USE_ITEM0          24
#define Q3EV_NOAMMO             21
#define Q3EV_CHANGE_WEAPON      22
#define Q3EV_FIRE_WEAPON        23
#define Q3WEAPON_READY          0
#define Q3WEAPON_RAISING        1
#define Q3WEAPON_DROPPING       2
#define Q3WEAPON_FIRING         3
#define Q3WP_GAUNTLET           1
#define Q3PW_HASTE              3
#define Q3PERS_TEAM             3
#define Q3TEAM_SPECTATOR        3
#define Q3STAT_HOLDABLE_ITEM    1
#define Q3PMF_USE_ITEM_HELD     1024

static void PM_AddEvent(int event)
{
    pm->ps->events[pm->ps->eventSequence & 1] = event;
    pm->ps->eventParms[pm->ps->eventSequence & 1] = 0;
    pm->ps->eventSequence++;
    if (event == Q3EV_FIRE_WEAPON)
        pm->fired++;
}

static void PM_BeginWeaponChange(int weapon)
{
    if (weapon <= 0 || weapon >= 16)
        return;
    if (!(pm->ps->stats[pm->stat_weapons] & (1 << weapon)))
        return;
    if (pm->ps->weaponstate == Q3WEAPON_DROPPING)
        return;
    PM_AddEvent(Q3EV_CHANGE_WEAPON);
    pm->ps->weaponstate = Q3WEAPON_DROPPING;
    pm->ps->weaponTime += 200;
}

static void PM_FinishWeaponChange(void)
{
    int weapon = pm->cmd.weapon;

    if (weapon < 0 || weapon >= 16)
        weapon = 0;
    if (!(pm->ps->stats[pm->stat_weapons] & (1 << weapon)))
        weapon = 0;
    pm->ps->weapon = weapon;
    pm->ps->weaponstate = Q3WEAPON_RAISING;
    pm->ps->weaponTime += 250;
}

static void PM_Weapon(void)
{
    static const short add_time[16] = {
        400, 400, 100, 1000, 800, 800, 50, 1500, 100, 200, 400, 1000, 800, 30, 400, 400
    };
    int addTime;

    // don't allow attack until all buttons are up
    if (pm->ps->pm_flags & PMF_RESPAWNED)
        return;
    // ignore if spectator
    if (pm->ps->persistant[Q3PERS_TEAM] == Q3TEAM_SPECTATOR)
        return;
    // check for dead player
    if (pm->ps->stats[STAT_HEALTH_Q3] <= 0) {
        pm->ps->weapon = 0;
        return;
    }
    // check for item using
    if (pm->cmd.buttons & Q3_BUTTON_USE_HOLDABLE) {
        if (!(pm->ps->pm_flags & Q3PMF_USE_ITEM_HELD)) {
            if (pm->ps->stats[Q3STAT_HOLDABLE_ITEM]) {
                pm->ps->pm_flags |= Q3PMF_USE_ITEM_HELD;
                PM_AddEvent(Q3EV_USE_ITEM0);
                pm->ps->stats[Q3STAT_HOLDABLE_ITEM] = 0;
            }
            return;
        }
    } else {
        pm->ps->pm_flags &= ~Q3PMF_USE_ITEM_HELD;
    }

    // make weapon function
    if (pm->ps->weaponTime > 0)
        pm->ps->weaponTime -= pml.msec;
    // check for weapon change: not while firing, but again while lowering or raising
    if ((pm->ps->weaponTime <= 0 || pm->ps->weaponstate != Q3WEAPON_FIRING) && pm->ps->weapon != pm->cmd.weapon)
        PM_BeginWeaponChange(pm->cmd.weapon);
    if (pm->ps->weaponTime > 0)
        return;
    // change weapon if time
    if (pm->ps->weaponstate == Q3WEAPON_DROPPING) {
        PM_FinishWeaponChange();
        return;
    }
    if (pm->ps->weaponstate == Q3WEAPON_RAISING) {
        pm->ps->weaponstate = Q3WEAPON_READY;
        return;
    }
    // check for fire
    if (!(pm->cmd.buttons & Q3_BUTTON_ATTACK)) {
        pm->ps->weaponTime = 0;
        pm->ps->weaponstate = Q3WEAPON_READY;
        return;
    }
    // the gauntlet only "fires" when it actually hits something
    if (pm->ps->weapon == Q3WP_GAUNTLET) {
        pm->ps->weaponTime = 0;
        pm->ps->weaponstate = Q3WEAPON_READY;
        return;
    }
    pm->ps->weaponstate = Q3WEAPON_FIRING;
    // check for out of ammo
    if (!pm->ps->ammo[pm->ps->weapon & 15]) {
        PM_AddEvent(Q3EV_NOAMMO);
        pm->ps->weaponTime += 500;
        return;
    }
    // take an ammo away if not infinite
    if (pm->ps->ammo[pm->ps->weapon & 15] != -1)
        pm->ps->ammo[pm->ps->weapon & 15]--;
    // fire weapon
    PM_AddEvent(Q3EV_FIRE_WEAPON);
    addTime = add_time[pm->ps->weapon & 15];
    if (pm->ps->powerups[Q3PW_HASTE])
        addTime = (int)(addTime / 1.3f);
    pm->ps->weaponTime += addTime;
}

static void PM_UpdateViewAngles(q3c_ps_t *ps, const q3usercmd_t *cmd)
{
    short temp;
    int i;

    if (ps->pm_type == PM_INTERMISSION || ps->pm_type == PM_SPINTERMISSION)
        return;     // no view changes at all
    if (ps->pm_type != PM_SPECTATOR && ps->stats[STAT_HEALTH_Q3] <= 0)
        return;     // no view changes at all
    // circularly clamp the angles with deltas
    for (i = 0; i < 3; i++) {
        temp = (short)(cmd->angles[i] + ps->delta_angles[i]);
        if (i == PITCH) {
            // don't let the player look up or down more than 90 degrees
            if (temp > 16000) {
                ps->delta_angles[i] = 16000 - cmd->angles[i];
                temp = 16000;
            } else if (temp < -16000) {
                ps->delta_angles[i] = -16000 - cmd->angles[i];
                temp = -16000;
            }
        }
        ps->viewangles[i] = SHORT2ANGLE(temp);
    }
}

// SnapVector: the server rounds velocity to whole units each move
static void snap_vector(float *v)
{
    v[0] = (float)rint(v[0]);
    v[1] = (float)rint(v[1]);
    v[2] = (float)rint(v[2]);
}

static void PmoveSingle(q3pmove_t *pmove)
{
    pm = pmove;

    pm->watertype = 0;
    pm->waterlevel = 0;
    if (pm->ps->stats[STAT_HEALTH_Q3] <= 0)
        pm->tracemask &= ~CONTENTS_MONSTER;     // corpses can fly through bodies

    // make sure walking button is clear if they are running, to avoid
    // proxy no-footsteps cheats
    if (abs(pm->cmd.forwardmove) > 64 || abs(pm->cmd.rightmove) > 64)
        pm->cmd.buttons &= ~Q3_BUTTON_WALKING;

    // clear the respawned flag if attack and use are cleared
    if (pm->ps->stats[STAT_HEALTH_Q3] > 0 && !(pm->cmd.buttons & (Q3_BUTTON_ATTACK | Q3_BUTTON_USE_HOLDABLE)))
        pm->ps->pm_flags &= ~PMF_RESPAWNED;

    // if talk button is down, disallow all other input (this is to prevent
    // any possible intercept proxy from adding fake talk balloons)
    if (pm->cmd.buttons & Q3_BUTTON_TALK) {
        pm->cmd.buttons = Q3_BUTTON_TALK;
        pm->cmd.forwardmove = 0;
        pm->cmd.rightmove = 0;
        pm->cmd.upmove = 0;
    }

    memset(&pml, 0, sizeof(pml));
    // determine the time
    pml.msec = pm->cmd.serverTime - pm->ps->commandTime;
    if (pml.msec < 1)
        pml.msec = 1;
    else if (pml.msec > 200)
        pml.msec = 200;
    pm->ps->commandTime = pm->cmd.serverTime;

    // save old org in case we get stuck
    VectorCopy(pm->ps->origin, pml.previous_origin);
    // save old velocity for crashlanding
    VectorCopy(pm->ps->velocity, pml.previous_velocity);
    pml.frametime = pml.msec * 0.001f;

    // update the viewangles
    PM_UpdateViewAngles(pm->ps, &pm->cmd);
    AngleVectors(pm->ps->viewangles, pml.forward, pml.right, pml.up);

    if (pm->cmd.upmove < 10)
        pm->ps->pm_flags &= ~PMF_JUMP_HELD;     // not holding jump
    // decide if backpedaling animations should be used
    if (pm->cmd.forwardmove < 0)
        pm->ps->pm_flags |= PMF_BACKWARDS_RUN;
    else if (pm->cmd.forwardmove > 0 || (pm->cmd.forwardmove == 0 && pm->cmd.rightmove))
        pm->ps->pm_flags &= ~PMF_BACKWARDS_RUN;

    if (pm->ps->pm_type >= PM_DEAD) {
        pm->cmd.forwardmove = 0;
        pm->cmd.rightmove = 0;
        pm->cmd.upmove = 0;
    }
    if (pm->ps->pm_type == PM_SPECTATOR) {
        PM_CheckDuck();
        PM_FlyMove();
        PM_DropTimers();
        return;
    }
    if (pm->ps->pm_type == PM_NOCLIP) {
        PM_NoclipMove();
        PM_DropTimers();
        return;
    }
    if (pm->ps->pm_type == PM_FREEZE || pm->ps->pm_type == PM_INTERMISSION || pm->ps->pm_type == PM_SPINTERMISSION)
        return;     // no movement at all

    // set watertype, and waterlevel
    PM_SetWaterLevel();
    // set mins, maxs, and viewheight
    PM_CheckDuck();
    // set groundentity
    PM_GroundTrace();
    if (pm->ps->pm_type == PM_DEAD)
        PM_DeadMove();
    PM_DropTimers();

    if (pm->ps->powerups[PW_INVULNERABILITY])
        PM_InvulnerabilityMove();
    else if (pm->ps->powerups[PW_FLIGHT])
        PM_FlyMove();       // flight powerup doesn't allow jump and has different friction
    else if (pm->ps->pm_flags & PMF_GRAPPLE_PULL) {
        PM_GrappleMove();
        PM_AirMove();       // we can wiggle a bit
    } else if (pm->ps->pm_flags & PMF_TIME_WATERJUMP)
        PM_WaterJumpMove();
    else if (pm->waterlevel > 1)
        PM_WaterMove();     // swimming
    else if (pml.walking)
        PM_WalkMove();      // walking on ground
    else
        PM_AirMove();       // airborne

    // set groundentity, watertype, and waterlevel
    PM_GroundTrace();
    PM_SetWaterLevel();
    // weapons
    PM_Weapon();

    // snap some parts of playerstate to save network bandwidth
    snap_vector(pm->ps->velocity);
}

/*
CG_TouchTriggerPrediction: after a move, the jump pads and teleporters the
player's box is in (each the brush model it came with: the map's "*N"). A
jump pad sends a player who isn't flying its way (BG_TouchJumpPad); a
teleporter: true, and the prediction stops there - the server moves us.
*/
bool Q3PM_TouchTriggers(q3c_ps_t *ps, const q3c_trigger_t *triggers, int count)
{
    vec3_t mins = { -PLAYER_WIDTH, -PLAYER_WIDTH, MINS_Z };
    vec3_t maxs = { PLAYER_WIDTH, PLAYER_WIDTH, DEFAULT_HEIGHT };
    int i;

    if (ps->pm_type == PM_SPECTATOR || !cl.bsp)
        return false;
    if (ps->pm_flags & PMF_DUCKED)
        maxs[2] = CROUCH_HEIGHT;
    for (i = 0; i < count; i++) {
        const q3c_trigger_t *t = &triggers[i];
        trace_t trace;

        if (t->model <= 0 || t->model >= cl.bsp->nummodels)
            continue;
        CM_BoxTrace(&trace, ps->origin, ps->origin, mins, maxs, cl.bsp->models[t->model].headnode, MASK_ALL);
        if (!trace.startsolid)
            continue;
        if (t->type == Q3C_ET_TELEPORT_TRIGGER)
            return true;
        if (ps->pm_type == PM_NORMAL && !ps->powerups[PW_FLIGHT]) {
            ps->jumppad_ent = t->number;
            VectorCopy(t->push, ps->velocity);
        }
    }
    return false;
}

/*
Pmove: one usercmd, in steps of at most 66 ms (pmove_fixed: pmove_msec), as
the server runs it. The steps up it took, for the view (q3live.c).
*/
float Q3PM_Move(q3c_ps_t *ps, const q3usercmd_t *cmd, bool pmove_fixed, int pmove_msec,
                bool team_arena, int *fired)
{
    q3pmove_t move;
    const int finalTime = cmd->serverTime;

    if (fired)
        *fired = 0;
    if (finalTime < ps->commandTime)
        return 0;   // should not happen
    if (finalTime > ps->commandTime + 1000)
        ps->commandTime = finalTime - 1000;

    memset(&move, 0, sizeof(move));
    move.ps = ps;
    move.cmd = *cmd;
    move.stat_weapons = team_arena ? 3 : 2;
    move.tracemask = ps->pm_type == PM_DEAD ? Q3_MASK_DEADSOLID : Q3_MASK_PLAYERSOLID;
    if (pmove_msec < 8)
        pmove_msec = 8;

    // chop the move up if it is too long, to prevent framerate dependent behavior
    while (ps->commandTime != finalTime) {
        int msec = finalTime - ps->commandTime;

        if (pmove_fixed) {
            if (msec > pmove_msec)
                msec = pmove_msec;
        } else if (msec > 66) {
            msec = 66;
        }
        move.cmd.serverTime = ps->commandTime + msec;
        move.tracemask = ps->pm_type == PM_DEAD ? Q3_MASK_DEADSOLID : Q3_MASK_PLAYERSOLID;
        PmoveSingle(&move);
        if (ps->pm_flags & PMF_JUMP_HELD)
            move.cmd.upmove = 20;
    }
    if (fired)
        *fired = move.fired;
    return move.stepped;
}
