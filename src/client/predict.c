/*
Copyright (C) 1997-2001 Id Software, Inc.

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

#include "client.h"

/*
===================
CL_CheckPredictionError
===================
*/
void CL_CheckPredictionError(void)
{
    int         frame;
    int         delta[3];
    unsigned    cmd;
    int         len;

    if (!cls.netchan) {
        return;
    }

    if (sv_paused->integer) {
        VectorClear(cl.prediction_error);
        return;
    }

    if (!cl_predict->integer || (cl.frame.ps.pmove.pm_flags & PMF_NO_PREDICTION))
        return;

    // calculate the last usercmd_t we sent that the server has processed
    frame = cls.netchan->incoming_acknowledged & CMD_MASK;
    cmd = cl.history[frame].cmdNumber;

    // compare what the server returned with what we had predicted it to be
    VectorSubtract(cl.frame.ps.pmove.origin, cl.predicted_origins[cmd & CMD_MASK], delta);

    // save the prediction error for interpolation
    len = abs(delta[0]) + abs(delta[1]) + abs(delta[2]);
    if (len < 1 || len > 640) {
        // > 80 world units is a teleport or something
        VectorClear(cl.prediction_error);
        return;
    }

    SHOWMISS("prediction miss on %i: %i (%d %d %d)\n",
             cl.frame.number, len, delta[0], delta[1], delta[2]);

    // don't predict steps against server returned data
    if (cl.predicted_step_frame <= cmd)
        cl.predicted_step_frame = cmd + 1;

    VectorCopy(cl.frame.ps.pmove.origin, cl.predicted_origins[cmd & CMD_MASK]);

    // save for error interpolation
    VectorScale(delta, 0.125f, cl.prediction_error);
}

/*
====================
CL_ClipMoveToEntities

====================
*/
/*
ONLY WHAT THE MOVE CAN REACH (cl_trace_cull, live; Matt, 2026-12-14, Quake 1
mg3/map7: "There is a part where a bunch of dogs spawn in and the framerate
hits the floor" - the profiler's blood sim 28 ms at most, 2.7 on average, with
3000 to 4300 droplets in the air). Every droplet traces every client frame
(CL_SimulateBloodSphere, CL_TracePoint), and this loop ran a whole transformed
BSP trace against EVERY solid entity in the frame for each of them - every
door, lift and func_wall on the map, wherever the droplet was. The server
looks only in its area grid; here nothing culled. Now an entity whose bounds
the move's swept box cannot touch is skipped: it cannot be hit, so no result
changes. A brush model turned by its angles is bounded by the sphere round
all its corners (it turns about its origin, CM_TransformedBoxTrace); boxes
are never turned. 0: every entity traced, as before.
*/
static cvar_t *cl_trace_cull;

static void CL_ClipMoveToEntities_(const vec3_t start, const vec3_t mins, const vec3_t maxs, const vec3_t end, trace_t *tr, bool bmodels_only, int contentmask)
{
    int         i;
    trace_t     trace;
    mnode_t     *headnode;
    centity_t   *ent;
    mmodel_t    *cmodel;
    int         mask;

    if (!cl_trace_cull)
        cl_trace_cull = Cvar_Get("cl_trace_cull", "1", 0);
    const bool cull = cl_trace_cull->integer != 0;
    // the move's swept box, a unit wider all round (the traces' epsilons)
    vec3_t move_lo, move_hi;
    for (int k = 0; k < 3; k++) {
        move_lo[k] = min(start[k], end[k]) + (mins ? mins[k] : 0.0f) - 1.0f;
        move_hi[k] = max(start[k], end[k]) + (maxs ? maxs[k] : 0.0f) + 1.0f;
    }

    for (i = 0; i < cl.numSolidEntities; i++) {
        ent = cl.solidEntities[i];

        if (ent->current.solid == PACKED_BSP) {
            // special value for bmodel
            cmodel = cl.model_clip[ent->current.modelindex];
            if (!cmodel)
                continue;
            if (cull) {
                const float *o = ent->current.origin;
                bool apart = false;
                if (VectorEmpty(ent->current.angles)) {
                    for (int k = 0; k < 3 && !apart; k++)
                        apart = o[k] + cmodel->maxs[k] < move_lo[k] || o[k] + cmodel->mins[k] > move_hi[k];
                } else {
                    float r2 = 0.0f;
                    for (int k = 0; k < 3; k++) {
                        const float e = max(fabsf(cmodel->mins[k]), fabsf(cmodel->maxs[k]));
                        r2 += e * e;
                    }
                    const float r = sqrtf(r2);
                    for (int k = 0; k < 3 && !apart; k++)
                        apart = o[k] + r < move_lo[k] || o[k] - r > move_hi[k];
                }
                if (apart)
                    continue;
            }
            headnode = cmodel->headnode;
            mask = contentmask;
        } else {
            // A non-bmodel entity has no real collision geometry here, only the
            // axial box the server packed into entity_state_t::solid. That is
            // fine for movement and useless for anything that has to LOOK right
            // where it touches - see CL_TracePoint.
            if (bmodels_only)
                continue;
            if (cull) {
                const float *o = ent->current.origin;
                bool apart = false;
                for (int k = 0; k < 3 && !apart; k++)
                    apart = o[k] + ent->maxs[k] < move_lo[k] || o[k] + ent->mins[k] > move_hi[k];
                if (apart)
                    continue;
            }
            headnode = CM_HeadnodeForBox(ent->mins, ent->maxs);
            // The box hull is always CONTENTS_MONSTER (cmodel.c); a caller that
            // asked for boxes gets them whatever else its mask says.
            mask = contentmask | CONTENTS_MONSTER;
        }

        if (tr->allsolid)
            return;

        CM_TransformedBoxTrace(&trace, start, end,
                               mins, maxs, headnode, mask,
                               ent->current.origin, ent->current.angles);

        CM_ClipEntity(tr, &trace, (struct edict_s *)ent);
    }
}

static void CL_ClipMoveToEntities(const vec3_t start, const vec3_t mins, const vec3_t maxs, const vec3_t end, trace_t *tr)
{
    CL_ClipMoveToEntities_(start, mins, maxs, end, tr, false, MASK_PLAYERSOLID);
}


/*
====================
CL_TracePoint

A zero-sized trace against the world AND the solid bmodel entities, for client
effects that need to know where they hit something.  Blood droplets use it.

Exposed here rather than reimplemented in effects.c because the entity half is
CL_ClipMoveToEntities above, which is static: a world-only CM_BoxTrace would let
droplets pass straight through every door, platform and lift in the map.

clip_bbox_entities decides whether the axial boxes of monsters, corpses, players
and barrels count as surfaces.  THEY ARE NOT SHAPES ANYTHING MAY BE PLACED ON.
entity_state_t::solid carries one packed axis-aligned box per entity - a soldier,
its corpse and a crate are all a rectangular prism to this trace - so a decal
parked at the contact point sits on an invisible slab, typically a good ten units
clear of the body that is drawn inside it.  That is the "blood floating on top of
models" artifact.  A trace that only has to STOP something (prediction, movement)
is happy with the box; a trace whose result is going to be DRAWN is not.

Returns a trace with fraction 1 and no plane when there is no collision world
yet, so callers do not have to special-case a map that is still loading.
====================
*/
trace_t CL_TracePoint(const vec3_t start, const vec3_t end, int contentmask, bool clip_bbox_entities)
{
    return CL_TraceBox(start, vec3_origin, vec3_origin, end, contentmask, clip_bbox_entities);
}

/*
====================
CL_TraceBox

CL_TracePoint with a box.  The view weapon's wall pullback uses it: a world-only
CM_BoxTrace let the gun sink into doors, lifts and func_wall/func_explosive
glass while it backed off every world wall.
====================
*/
trace_t CL_TraceBox(const vec3_t start, const vec3_t mins, const vec3_t maxs, const vec3_t end, int contentmask, bool clip_bbox_entities)
{
    trace_t t;

    if (!cl.bsp || !cl.bsp->nodes) {
        memset(&t, 0, sizeof(t));
        t.fraction = 1.0f;
        VectorCopy(end, t.endpos);
        return t;
    }

    /* A QUAKE MAP has no hull for a small box: BSP_Q1BoxTrace sends anything
       3 units wide or more through the player's (32 x 32 x 56, lined up at the
       box's bottom corner). The view weapon's 8-unit box then reached 52 units
       up, started in the ceiling of any low alcove, and the gun was pulled back
       behind the camera and vanished (Matt, 2026-11-21, a cubby on a Quake
       map). A box smaller than the player goes through as its centre point,
       hull 0 - Quake's own client never traced anything bigger. */
    vec3_t q1_centre = { 0, 0, 0 }, q1_start, q1_end;
    const bool q1_point = cl.bsp->q1 && mins && maxs &&
                          maxs[0] - mins[0] >= 3 && maxs[0] - mins[0] < 32;
    if (q1_point) {
        VectorAvg(mins, maxs, q1_centre);
        VectorAdd(start, q1_centre, q1_start);
        VectorAdd(end, q1_centre, q1_end);
        start = q1_start;
        end = q1_end;
        mins = maxs = vec3_origin;
    }

    CM_BoxTrace(&t, start, end, mins, maxs, cl.bsp->nodes, contentmask);
    if (t.fraction < 1.0f)
        t.ent = (struct edict_s *)1;

    // The entities get the caller's own mask, the same one the world just had.
    // They used to be clipped as player-solid, as prediction does, which made
    // PLAYERCLIP and MONSTERCLIP brushes solid - but only inside brush entities,
    // since the world half never saw them. rmine1's func_wall railing (*18) is a
    // visible beam over an invisible 40-unit clip slab, and blood stuck to the
    // slab in mid-air. The caller's mask is also how WATER reaches a func_water,
    // which is a brush entity, not world contents (mgu6m1's pools are nothing
    // else); without it blood fell straight through one onto the floor beneath.
    CL_ClipMoveToEntities_(start, mins, maxs, end, &t, !clip_bbox_entities,
                           contentmask);

    // back from the centre to the box's own origin
    if (q1_point)
        VectorSubtract(t.endpos, q1_centre, t.endpos);

    return t;
}

/*
====================
CL_TraceHitEntity

The centity_t a CL_TracePoint result landed on, or NULL for the world.  Both
"nothing was hit" and "the world was hit" come back as NULL - CM_BoxTrace has no
entity to name, so predict.c stamps the sentinel 1 in that case.

The cast is safe because CL_ClipMoveToEntities_ is the only thing that ever puts
a real pointer in trace_t::ent here, and it always puts a centity_t there.
====================
*/
centity_t *CL_TraceHitEntity(const trace_t *tr)
{
    if (!tr->ent || tr->ent == (struct edict_s *)1)
        return NULL;

    return (centity_t *)tr->ent;
}

/*
================
CL_PMTrace
================
*/
static trace_t q_gameabi CL_Trace(const vec3_t start, const vec3_t mins, const vec3_t maxs, const vec3_t end)
{
    trace_t    t;

    // check against world
    CM_BoxTrace(&t, start, end, mins, maxs, cl.bsp->nodes, MASK_PLAYERSOLID);
    if (t.fraction < 1.0f)
        t.ent = (struct edict_s *)1;

    // check all other solid models
    CL_ClipMoveToEntities(start, mins, maxs, end, &t);

    return t;
}

int CL_PointContents(const vec3_t point)
{
    int         i;
    centity_t   *ent;
    mmodel_t    *cmodel;
    int         contents;

    contents = CM_PointContents(point, cl.bsp->nodes);

    for (i = 0; i < cl.numSolidEntities; i++) {
        ent = cl.solidEntities[i];

        if (ent->current.solid != PACKED_BSP) // special value for bmodel
            continue;

        cmodel = cl.model_clip[ent->current.modelindex];
        if (!cmodel)
            continue;

        contents |= CM_TransformedPointContents(
                        point, cmodel->headnode,
                        ent->current.origin,
                        ent->current.angles);
    }

    return contents;
}

// Quake 1 has no crouch: down only swims. The game's Q1VM_ClientThink
// drops the same moves, so prediction agrees with the server.
static void CL_NoQuake1Crouch(pmove_t *pm)
{
    if (cl.q1vm[0] && pm->cmd.upmove < 0 && (pm->s.pm_flags & PMF_ON_GROUND))
        pm->cmd.upmove = 0;
}

/*
=================
CL_PredictMovement

Sets cl.predicted_origin and cl.predicted_angles
=================
*/
void CL_PredictAngles(void)
{
    cl.predicted_angles[0] = cl.viewangles[0] + SHORT2ANGLE(cl.frame.ps.pmove.delta_angles[0]);
    cl.predicted_angles[1] = cl.viewangles[1] + SHORT2ANGLE(cl.frame.ps.pmove.delta_angles[1]);
    cl.predicted_angles[2] = cl.viewangles[2] + SHORT2ANGLE(cl.frame.ps.pmove.delta_angles[2]);
}

void CL_PredictMovement(void)
{
    unsigned    ack, current, frame;
    pmove_t     pm;
    int         step, oldz;

    if (cls.state != ca_active) {
        return;
    }

    if (cls.demo.playback) {
        return;
    }

    if (sv_paused->integer) {
        return;
    }

    if (!cl_predict->integer || (cl.frame.ps.pmove.pm_flags & PMF_NO_PREDICTION)) {
        // just set angles
        CL_PredictAngles();
        return;
    }

    ack = cl.history[cls.netchan->incoming_acknowledged & CMD_MASK].cmdNumber;
    current = cl.cmdNumber;

    // if we are too far out of date, just freeze
    if (current - ack > CMD_BACKUP - 1) {
        SHOWMISS("%i: exceeded CMD_BACKUP\n", cl.frame.number);
        return;
    }

    if (!cl.cmd.msec && current == ack) {
        SHOWMISS("%i: not moved\n", cl.frame.number);
        return;
    }

    // copy current state to pmove
    memset(&pm, 0, sizeof(pm));
    pm.trace = CL_Trace;
    pm.pointcontents = CL_PointContents;

    pm.s = cl.frame.ps.pmove;
#if USE_SMOOTH_DELTA_ANGLES
    VectorCopy(cl.delta_angles, pm.s.delta_angles);
#endif

    // run frames
    while (++ack <= current) {
        pm.cmd = cl.cmds[ack & CMD_MASK];
        CL_NoQuake1Crouch(&pm);
        Pmove(&pm, &cl.pmp);

        // save for debug checking
        VectorCopy(pm.s.origin, cl.predicted_origins[ack & CMD_MASK]);
    }

    // run pending cmd
    if (cl.cmd.msec) {
        pm.cmd = cl.cmd;
        pm.cmd.forwardmove = cl.localmove[0];
        pm.cmd.sidemove = cl.localmove[1];
        pm.cmd.upmove = cl.localmove[2];
        CL_NoQuake1Crouch(&pm);
        Pmove(&pm, &cl.pmp);
        frame = current;

        // save for debug checking
        VectorCopy(pm.s.origin, cl.predicted_origins[(current + 1) & CMD_MASK]);
    } else {
        frame = current - 1;
    }

    if (pm.s.pm_type != PM_SPECTATOR && (pm.s.pm_flags & PMF_ON_GROUND)) {
        vec3_t      point, end;
        trace_t     tr;
        centity_t   *ground_ent;
        bool        same_plane;

        // [rerelease] only a change of ground plane is a step. Running up a
        // ramp at low frame rates rises more than 8 units per frame, and
        // smoothing each of those as a stair makes the view saw up the slope.
        VectorScale(pm.s.origin, 0.125f, point);
        VectorCopy(point, end);
        end[2] -= 0.25f;
        tr = CL_Trace(point, pm.mins, pm.maxs, end);
        ground_ent = CL_TraceHitEntity(&tr);
        same_plane = tr.fraction < 1.0f &&
            VectorCompare(tr.plane.normal, cl.predicted_ground_normal) &&
            fabsf(tr.plane.dist - cl.predicted_ground_dist) < 0.01f &&
            ground_ent == cl.predicted_ground_ent;
        if (tr.fraction < 1.0f) {
            VectorCopy(tr.plane.normal, cl.predicted_ground_normal);
            cl.predicted_ground_dist = tr.plane.dist;
            cl.predicted_ground_ent = ground_ent;
        }

        oldz = cl.predicted_origins[cl.predicted_step_frame & CMD_MASK][2];
        step = pm.s.origin[2] - oldz;
        if (step > 63 && step < 160 && !same_plane) {
            cl.predicted_step = step * 0.125f;
            cl.predicted_step_time = cls.realtime;
            cl.predicted_step_frame = frame + 1;    // don't double step
        }
    }

    if (cl.predicted_step_frame < frame) {
        cl.predicted_step_frame = frame;
    }

    // copy results out for rendering
    VectorScale(pm.s.origin, 0.125f, cl.predicted_origin);
    VectorScale(pm.s.velocity, 0.125f, cl.predicted_velocity);
    VectorCopy(pm.viewangles, cl.predicted_angles);
}

