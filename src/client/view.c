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
// cl_view.c -- player rendering positioning

#include "client.h"

//=============
//
// development tools for weapons
//
int         gun_frame;
qhandle_t   gun_model;
bool        cl_load_world_drawn;

//=============

static cvar_t   *cl_add_particles;
static cvar_t   *cl_add_lights;
static cvar_t   *cl_show_lights;
static cvar_t   *cl_flashlight;
static cvar_t   *cl_flashlight_intensity;
static cvar_t   *cl_add_entities;
static cvar_t   *cl_add_blend;

#if USE_DEBUG
static cvar_t   *cl_testparticles;
static cvar_t   *cl_testentities;
static cvar_t   *cl_testlights;
static cvar_t   *cl_testblend;

static cvar_t   *cl_stats;
#endif

static cvar_t   *cl_adjustfov;

int         r_numdlights;
dlight_t    r_dlights[MAX_DLIGHTS];
static qhandle_t flashlight_profile_tex;

int         r_numentities;
entity_t    r_entities[MAX_ENTITIES];

int         r_numparticles;
particle_t  r_particles[MAX_PARTICLES];

int             r_numbloodspheres;
blood_sphere_t  r_bloodspheres[MAX_BLOOD_SPHERES];

lightstyle_t    r_lightstyles[MAX_LIGHTSTYLES];

/*
====================
V_ClearScene

Specifies the model that will be used as the world
====================
*/
static void V_ClearScene(void)
{
    r_numdlights = 0;
    r_numentities = 0;
    r_numparticles = 0;
    r_numbloodspheres = 0;
}


/*
=====================
V_AddEntity

=====================
*/
void V_AddEntity(entity_t *ent)
{
    if (r_numentities >= MAX_ENTITIES)
        return;

    r_entities[r_numentities++] = *ent;
}


/*
=====================
V_AddParticle

=====================
*/
void V_AddParticle(particle_t *p)
{
    if (r_numparticles >= MAX_PARTICLES)
        return;
    r_particles[r_numparticles++] = *p;
}

/*
=====================
V_AddBloodSphere

Returns the slot to fill in, or NULL when the scene is full. Unlike
V_AddParticle this hands back a pointer rather than taking a copy, because the
caller builds the droplet straight from the simulated particle and there is no
second copy of it to pass in.
=====================
*/
blood_sphere_t *V_AddBloodSphere(void)
{
    if (r_numbloodspheres >= MAX_BLOOD_SPHERES)
        return NULL;
    return &r_bloodspheres[r_numbloodspheres++];
}

/*
=====================
V_AddLight

=====================
*/
void V_AddSphereLight(const vec3_t org, float intensity, float r, float g, float b, float radius)
{
    dlight_t    *dl;

    if (r_numdlights >= MAX_DLIGHTS)
        return;
    dl = &r_dlights[r_numdlights++];
    memset(dl, 0, sizeof(dlight_t));
    VectorCopy(org, dl->origin);
    dl->intensity = intensity;
    dl->color[0] = r;
    dl->color[1] = g;
    dl->color[2] = b;
	dl->radius = radius;
	/* The memset above zeroes this, and 0 is a legitimate "contributes nothing
	   to the fog", so the "nobody said" sentinel has to be written explicitly.
	   Callers that DO have an opinion - the light editor, the dynamic_light
	   entity parser - call V_SetLightVolumetricScale() straight after. */
	dl->volumetric_scale = LIGHT_VOLUMETRIC_SCALE_UNSET;

	if (cl_show_lights->integer && r_numparticles < MAX_PARTICLES)
	{
		particle_t* part = &r_particles[r_numparticles++];

		VectorCopy(dl->origin, part->origin);
		part->radius = radius;
		part->brightness = max(r, max(g, b));
		part->color = -1;
		part->rgba.u8[0] = (uint8_t)max(0.f, min(255.f, r / part->brightness * 255.f));
		part->rgba.u8[1] = (uint8_t)max(0.f, min(255.f, g / part->brightness * 255.f));
		part->rgba.u8[2] = (uint8_t)max(0.f, min(255.f, b / part->brightness * 255.f));
		part->rgba.u8[3] = 255;
		part->alpha = 1.f;
		part->flags = 0;
		VectorClear(part->motion);
	}
}

static dlight_t* add_spot_light_common(const vec3_t org, const vec3_t dir, float intensity, float r, float g, float b)
{
    dlight_t    *dl;

    if (r_numdlights >= MAX_DLIGHTS)
        return NULL;
    dl = &r_dlights[r_numdlights++];
    memset(dl, 0, sizeof(dlight_t));
    VectorCopy(org, dl->origin);
    dl->intensity = intensity;
    dl->color[0] = r;
    dl->color[1] = g;
    dl->color[2] = b;
    dl->radius = 1.0f;
    dl->light_type = DLIGHT_SPOT;
    dl->volumetric_scale = LIGHT_VOLUMETRIC_SCALE_UNSET;
    VectorCopy(dir, dl->spot.direction);

    // what would make sense for cl_show_lights here?

    return dl;
}

void V_AddSpotLight(const vec3_t org, const vec3_t dir, float intensity, float r, float g, float b, float width_angle, float falloff_angle)
{
    dlight_t *dl = add_spot_light_common(org, dir, intensity, r, g, b);
    if(!dl)
        return;

    dl->spot.emission_profile = DLIGHT_SPOT_EMISSION_PROFILE_FALLOFF;
    dl->spot.cos_total_width = cosf(DEG2RAD(width_angle));
    dl->spot.cos_falloff_start = cosf(DEG2RAD(falloff_angle));
}

void V_AddSpotLightTexEmission(const vec3_t org, const vec3_t dir, float intensity, float r, float g, float b, float width_angle, qhandle_t emission_tex)
{
    dlight_t *dl = add_spot_light_common(org, dir, intensity, r, g, b);
    if(!dl)
        return;

    dl->spot.emission_profile = DLIGHT_SPOT_EMISSION_PROFILE_AXIS_ANGLE_TEXTURE;
    dl->spot.total_width = DEG2RAD(width_angle);
    dl->spot.texture = emission_tex;
}

void V_AddLight(const vec3_t org, float intensity, float r, float g, float b)
{
	V_AddSphereLight(org, intensity, r, g, b, 10.f);
}

/*
=====================
V_SetLightVolumetricScale

Give the light that was just added an explicit volumetric scale, overriding the
class default that copy_light() would otherwise pick for it.  Applies to the
most recently added dlight, so it is called immediately after V_AddSphereLight /
V_AddSpotLight - which is how the light editor and the dynamic_light entity
parser attach a per-light value without every V_Add* variant growing a parameter
that almost no caller has an opinion about.

A negative value puts the light back on its class default.
=====================
*/
void V_SetLightVolumetricScale(float scale)
{
	if (r_numdlights <= 0)
		return;

	r_dlights[r_numdlights - 1].volumetric_scale = (scale < 0.f)
		? LIGHT_VOLUMETRIC_SCALE_UNSET : scale;
}

/*
=====================
V_MarkLightFixture

Mark the light that was just added as a fixture of the map, not a transient
one. The froxel fog's split histories (pt_fog_froxel_dyn_split) put dlights on
the short history so a muzzle flash or rocket does not lag in the fog; a light
that stays put belongs on the long one with the map's own lights, where it is
not noisy. Called right after the add, like V_SetLightVolumetricScale, by the
light editor and the dynamic_light entity code.
=====================
*/
void V_MarkLightFixture(void)
{
	if (r_numdlights <= 0)
		return;

	r_dlights[r_numdlights - 1].fixture = true;
}

/*
=====================
V_SetLightId

Give the light that was just added an identity that holds while it moves (see
dlight_t.id), so the path tracer's ReSTIR keeps its reservoir. Called right
after the add, like V_SetLightVolumetricScale.
=====================
*/
void V_SetLightId(uint32_t id)
{
	if (r_numdlights <= 0)
		return;

	r_dlights[r_numdlights - 1].id = id;
}

// the light most recently added is carried by the player (dlight_t.carried)
void V_SetLightCarried(void)
{
	if (r_numdlights <= 0)
		return;

	r_dlights[r_numdlights - 1].carried = true;
}

// the light most recently added moves and is shaded on its own in the froxel
// fog (dlight_t.fog_exact)
void V_SetLightFogExact(void)
{
	if (r_numdlights <= 0)
		return;

	r_dlights[r_numdlights - 1].fog_exact = true;
}

// whether the game's trigger_flashlight state says the light is on
static bool V_MapFlashlight(void)
{
    int stat = cl.frame.ps.stats[STAT_FLASHLIGHT];

    if (!CL_GameOwnsExtraStats())
        return false;
    return stat == STAT_FLASHLIGHT_ON || stat == 1;
}

/*
THE FLASHLIGHT KEY (GitHub #57)

`flashlight`: the player's flashlight on and off whenever he likes, on Quake
II's and Quake 1's levels (Quake III's too) - the key the menus bind (Action
Key Bindings and Gamepad Bindings, "flashlight"). Nothing is bound to it: the
games stay as they were made unless a player asks for the light. Doom 3 has
its own flashlight, a weapon of its own, and keeps it.

It flips what shows now, through cl_flashlight: off -> 1 (on, whatever the map
says). On -> 0, or -1 when the map lit it (trigger_flashlight, The Reckoning's
item_flashlight: STAT_FLASHLIGHT) - and that -1 goes back to 0 once the map
puts its own light out (V_FlashlightKeyFrame), so the map's next dark stretch
lights it again. The click is the rerelease item's (items/flashlight_on/off).
Client only: no server knows of it, so it works on any server, and only this
player sees the light.
*/
static bool flashlight_key_off;     // the key set cl_flashlight -1 over a map's light

static bool V_FlashlightShowing(void)
{
    return cl_flashlight->integer > 0 ||
           (cl_flashlight->integer == 0 && V_MapFlashlight());
}

static void V_Flashlight_f(void)
{
    if (CL_D3_Active())
        return;     // Doom 3's own flashlight (its weapon), not this one

    const bool on = !V_FlashlightShowing();

    flashlight_key_off = false;
    if (on) {
        Cvar_Set("cl_flashlight", "1");
    } else if (V_MapFlashlight()) {
        Cvar_Set("cl_flashlight", "-1");
        flashlight_key_off = true;
    } else {
        Cvar_Set("cl_flashlight", "0");
    }

    S_StartLocalSound(on ? "items/flashlight_on.wav" : "items/flashlight_off.wav");
    if (on && !CL_PathTraced())
        Com_Printf("The flashlight needs the path tracer (vid_rtx 1 or 3).\n");
}

// the key's -1 over a map's light lasts until the map puts that light out
static void V_FlashlightKeyFrame(void)
{
    if (!flashlight_key_off)
        return;
    if (cl_flashlight->integer != -1)
        flashlight_key_off = false;     // set since, by hand or by the key
    else if (!V_MapFlashlight()) {
        Cvar_Set("cl_flashlight", "0");
        flashlight_key_off = false;
    }
}

void V_Flashlight(void)
{
    if(CL_PathTraced()) {
        player_state_t* ps = &cl.frame.ps;
        player_state_t* ops = &cl.oldframe.ps;

        // Flashlight origin
        vec3_t light_pos;
        // Flashlight direction (as angles)
        vec3_t flashlight_angles;

        if (cls.demo.playback) {
            /* If a demo is played we don't have predicted_angles,
             * and we can't use cl.refdef.viewangles for the same reason
             * below. However, lerping the angles from the old & current frame
             * work nicely. */
            LerpAngles(cl.oldframe.ps.viewangles, cl.frame.ps.viewangles, cl.lerpfrac, flashlight_angles);
        } else {
            /* Use cl.playerEntityOrigin+viewoffset, playerEntityAngles instead of
             * cl.refdef.vieworg, cl.refdef.viewangles as as the cl.refdef values
             * are the camera values, but not the player "eye" values in 3rd person mode. */
            VectorCopy(cl.predicted_angles, flashlight_angles);
        }
        // Add a bit of gun bob to the flashlight as well
        vec3_t gunangles;
        LerpVector(ops->gunangles, ps->gunangles, cl.lerpfrac, gunangles);
        VectorAdd(flashlight_angles, gunangles, flashlight_angles);

        vec3_t view_dir, right_dir, up_dir;
        AngleVectors(flashlight_angles, view_dir, right_dir, up_dir);

        /* Start off with the player eye position. */
        vec3_t viewoffset;
        LerpVector(ops->viewoffset, ps->viewoffset, cl.lerpfrac, viewoffset);
        VectorAdd(cl.playerEntityOrigin, viewoffset, light_pos);

        // Prevent light position from being inside walls
        CL_AdjustGunPosition(flashlight_angles, &light_pos);

        /* Slightly move position  downward, right, and forward to get a position
         * that looks somewhat as if it was attached to the gun.
         * Generally, the spot light origin should be placed away from the player model
         * to avoid interactions with it (mainly unexpected shadowing).
         * The particular chosen offsets close match the "gun measurements" in
         * CL_AdjustGunPosition(). When adjusting the offsets care must be taken that
         * the flashlight doesn't also light the view weapon. */
        VectorMA(light_pos, 28.f, view_dir, light_pos);
        int leftright = 10;
        if(info_hand->integer == 1)
            leftright = -leftright; // left handed
        else if(info_hand->integer == 2)
            leftright = 0; // "center" handed
        VectorMA(light_pos, leftright, right_dir, light_pos);
        VectorMA(light_pos, -8, up_dir, light_pos);

        V_AddSpotLightTexEmission(light_pos, view_dir, cl_flashlight_intensity->value, 1.f, 1.f, 1.f, 90.0f, flashlight_profile_tex);
    } else {
        // Flashlight is VKPT only
    }
}

/*
Q2RTX's flashlight beam (its profile texture, cl_flashlight_intensity) from
(org) along (dir): Doom 3's flashlight (client/doom3.c, d3_flashlight).

(id) is who it is from frame to frame (dlight_t.id, V_SetLightId): a light
without one is known by where it is, and a beam carried by someone walking is
somewhere new each frame - a new light to ReSTIR every frame, its samples of
the last frame dropped, so it all but went out while walking and came back on
standing still (Matt, 2026-11-29: "the flashlight light disapears when I walk
and comes back when I stop").
*/
void V_AddFlashlightAt(const vec3_t org, const vec3_t dir, float r, float g, float b, uint32_t id,
                       float width_angle, qhandle_t profile)
{
    if (!CL_PathTraced())
        return;
    const int before = r_numdlights;
    // (width_angle, profile) a beam of the game's own (Doom 3's, doom3.c
    // d3_beam_profile); 0 = Q2RTX's flashlight
    if (width_angle <= 0 || !profile) {
        width_angle = 90.0f;
        profile = flashlight_profile_tex;
    }
    V_AddSpotLightTexEmission(org, dir, cl_flashlight_intensity->value, r, g, b, width_angle, profile);
    if (r_numdlights > before) {
        if (id)
            V_SetLightId(id);
        V_SetLightCarried();    // the player's own: no shadow of his body or gun
    }
}

/*
A light editor light with a flashlight's beam (lightedit.c "beam 1"): a spot
light whose brightness by angle is (profile) out to (width_angle) degrees off
its axis - Doom 3's flashlight picture in a Doom 3 map (CL_D3_BeamProfile), or
with none Q2RTX's flashlight_profile. As bright on its axis as a plain spot of
(intensity). Without the path tracer's profile texture: a plain soft spot.
*/
void V_AddBeamLight(const vec3_t org, const vec3_t dir, float intensity, float r, float g, float b,
                    float width_angle, qhandle_t profile)
{
    if (!profile)
        profile = flashlight_profile_tex;
    if (profile <= 0) {
        V_AddSpotLight(org, dir, intensity, r, g, b, width_angle, width_angle * 0.75f);
        return;
    }
    V_AddSpotLightTexEmission(org, dir, intensity, r, g, b, width_angle, profile);
}

/*
=====================
V_AddLightStyle

=====================
*/
void V_AddLightStyle(int style, float value)
{
    lightstyle_t    *ls;

    if (style < 0 || style >= MAX_LIGHTSTYLES)
        Com_Error(ERR_DROP, "Bad light style %i", style);
    ls = &r_lightstyles[style];

    VectorSet(ls->rgb, value, value, value);
    ls->white = value;
}

#if USE_DEBUG

/*
================
V_TestParticles

If cl_testparticles is set, create 4096 particles in the view
================
*/
static void V_TestParticles(void)
{
    particle_t  *p;
    int         i, j;
    float       d, r, u;

    r_numparticles = MAX_PARTICLES;
    for (i = 0; i < r_numparticles; i++) {
        d = i * 0.25f;
        r = 4 * ((i & 7) - 3.5f);
        u = 4 * (((i >> 3) & 7) - 3.5f);
        p = &r_particles[i];

        for (j = 0; j < 3; j++)
            p->origin[j] = cl.refdef.vieworg[j] + cl.v_forward[j] * d +
                           cl.v_right[j] * r + cl.v_up[j] * u;

        p->color = 8;
        p->alpha = 1;
        p->flags = 0;
        VectorClear(p->motion);
    }
}

/*
================
V_TestEntities

If cl_testentities is set, create 32 player models
================
*/
static void V_TestEntities(void)
{
    int         i, j;
    float       f, r;
    entity_t    *ent;

    r_numentities = 32;
    memset(r_entities, 0, sizeof(r_entities));

    for (i = 0; i < r_numentities; i++) {
        ent = &r_entities[i];

        r = 64 * ((i % 4) - 1.5f);
        f = 64 * (i / 4) + 128;

        for (j = 0; j < 3; j++)
            ent->origin[j] = cl.refdef.vieworg[j] + cl.v_forward[j] * f +
                             cl.v_right[j] * r;

        ent->model = cl.baseclientinfo.model;
        ent->skin = cl.baseclientinfo.skin;
    }
}

/*
================
V_TestLights

If cl_testlights is set, create 32 lights models
================
*/
static void V_TestLights(void)
{
    int         i, j;
    float       f, r;
    dlight_t    *dl;

    if (cl_testlights->integer != 1) {
        dl = &r_dlights[0];
        memset(dl, 0, sizeof(dlight_t));
        r_numdlights = 1;

        VectorMA(cl.refdef.vieworg, 256, cl.v_forward, dl->origin);
        if (cl_testlights->integer == -1)
            VectorSet(dl->color, -1, -1, -1);
        else
            VectorSet(dl->color, 1, 1, 1);
        dl->intensity = 256;
        dl->radius = 16;
        return;
    }

    r_numdlights = 32;
    memset(r_dlights, 0, sizeof(r_dlights));

    for (i = 0; i < r_numdlights; i++) {
        dl = &r_dlights[i];

        r = 64 * ((i % 4) - 1.5f);
        f = 64 * (i / 4) + 128;

        for (j = 0; j < 3; j++)
            dl->origin[j] = cl.refdef.vieworg[j] + cl.v_forward[j] * f +
                            cl.v_right[j] * r;
        dl->color[0] = ((i % 6) + 1) & 1;
        dl->color[1] = (((i % 6) + 1) & 2) >> 1;
        dl->color[2] = (((i % 6) + 1) & 4) >> 2;
        dl->intensity = 200;
        dl->radius = 16;
    }
}

#endif

//===================================================================

void CL_UpdateBlendSetting(void)
{
    if (cls.state < ca_connected) {
        return;
    }
    if (cls.serverProtocol < PROTOCOL_VERSION_R1Q2) {
        return;
    }

    MSG_WriteByte(clc_setting);
    MSG_WriteShort(CLS_NOBLEND);
    MSG_WriteShort(!cl_add_blend->integer);
    MSG_FlushTo(&cls.netchan->message);
}

//============================================================================

// gun frame debugging functions
static void V_Gun_Next_f(void)
{
    gun_frame++;
    Com_Printf("frame %i\n", gun_frame);
}

static void V_Gun_Prev_f(void)
{
    gun_frame--;
    if (gun_frame < 0)
        gun_frame = 0;
    Com_Printf("frame %i\n", gun_frame);
}

static void V_Gun_Model_f(void)
{
    char    name[MAX_QPATH];

    if (Cmd_Argc() != 2) {
        gun_model = 0;
        return;
    }
    Q_concat(name, sizeof(name), "models/", Cmd_Argv(1), "/tris.md2");
    gun_model = R_RegisterModel(name);
}

//============================================================================

static int entitycmpfnc(const void *_a, const void *_b)
{
    const entity_t *a = (const entity_t *)_a;
    const entity_t *b = (const entity_t *)_b;

    // all other models are sorted by model then skin
    if (a->model == b->model)
        return a->skin - b->skin;
    else
        return a->model - b->model;
}

static void V_SetLightLevel(void)
{
    vec3_t shadelight;

    // save off light value for server to look at (BIG HACK!)
    R_LightPoint(cl.refdef.vieworg, shadelight);

    // pick the greatest component, which should be the same
    // as the mono value returned by software
    if (shadelight[0] > shadelight[1]) {
        if (shadelight[0] > shadelight[2]) {
            cl.lightlevel = 150.0f * shadelight[0];
        } else {
            cl.lightlevel = 150.0f * shadelight[2];
        }
    } else {
        if (shadelight[1] > shadelight[2]) {
            cl.lightlevel = 150.0f * shadelight[1];
        } else {
            cl.lightlevel = 150.0f * shadelight[2];
        }
    }
}

/*
====================
V_CalcFov
====================
*/
float V_CalcFov(float fov_x, float width, float height)
{
    float    a;
    float    x;

    if (fov_x <= 0 || fov_x > 179)
        Com_Error(ERR_DROP, "%s: bad fov: %f", __func__, fov_x);

    x = width / tan(fov_x * (M_PI / 360));

    a = atan(height / x);
    a = a * (360 / M_PI);

    return a;
}

/*
=============================================================================

ZOOM (issue #30: Quake III's +zoom)

Held, the view narrows to cl_zoomfov (Quake III's cg_zoomfov, 22.5) over
ZOOM_MS, as Quake III's did in 150 ms; let go, it widens back the same way.
Let go half way in, it turns round from where it is, where Quake III jumped.
Only alive (PM_NORMAL / PM_SPECTATOR) and outside demos. The mouse turns
slower by the same ratio while zoomed (V_ZoomSensitivity, input.c), as Quake
III's zoomSensitivity did, unless m_autosens already scales it by the fov.

=============================================================================
*/

#define ZOOM_MS     150.f

static cvar_t   *cl_zoomfov;
static bool     zoom_held;
static unsigned zoom_time;      // cls.realtime at the last press or release
static float    zoom_from;      // how far in the zoom was then, 0..1
static float    zoom_ratio = 1; // the last V_ZoomFov's out / in

static float V_ZoomFraction(void)
{
    const float f = (float)(cls.realtime - zoom_time) / ZOOM_MS;
    return zoom_held ? min(1.f, zoom_from + f) : max(0.f, zoom_from - f);
}

static void V_ZoomDown_f(void)
{
    if (zoom_held)
        return;
    zoom_from = V_ZoomFraction();
    zoom_time = cls.realtime;
    zoom_held = true;
}

static void V_ZoomUp_f(void)
{
    if (!zoom_held)
        return;
    zoom_from = V_ZoomFraction();
    zoom_time = cls.realtime;
    zoom_held = false;
}

// the horizontal fov at 4:3, `fov_x` the server's, with the zoom laid over it
float V_ZoomFov(float fov_x)
{
    float f = V_ZoomFraction();

    if (cls.demo.playback || cl.frame.ps.pmove.pm_type >= PM_DEAD)
        f = 0;
    if (f <= 0) {
        zoom_ratio = 1;
        return fov_x;
    }

    const float zoom = Cvar_ClampValue(cl_zoomfov, 1, 160);
    const float out = fov_x + f * (zoom - fov_x);
    zoom_ratio = fov_x > 0 ? out / fov_x : 1;
    return out;
}

// how much slower the mouse turns for the zoom: 1 when not zoomed
float V_ZoomSensitivity(void)
{
    return zoom_ratio;
}


/*
==================
V_RenderView

==================
*/
/*
THE waterLevel ARGUMENT WAS NEVER PASSED.

client.h declares this as V_RenderView(void) and SCR_DrawActive called it
with the argument commented out at the call site -
while the definition here took an int and handed it straight to R_RenderFrame.
MSVC says so (C4027, function declared without formal parameter list) and
compiles it anyway, so what prepare_ubo received was whatever happened to be
left in the argument register.

That is why the underwater warp came and went for no reason anybody could tie
to a setting. medium is MEDIUM_WATER when the view leaf says so OR when
waterLevel is 3, and the warp, the screen blend scaling and the fog gate all
hang off `medium` - so a junk value that happened to be 3 made the effect work,
and any unrelated edit that changed what the caller left in that register took
it away again. Checking the cvars could never find it: they were always right.

RDF_UNDERWATER IS THE ANSWER THE RENDERER ALREADY WANTED. The game sets it from
gi.pointcontents at the EYE - see p_view.c - which is exactly the "is the eye
submerged" question waterLevel 3 was standing in for, and it is already on its
way to the renderer in cl.refdef.rdflags a few lines below. So this needs no
new client state and no prediction: it follows the game, which is what the note
on the warp in vkpt/main.c says the medium is supposed to do.

The signature matches the header now, so the call site cannot silently drift
from it again.
*/
void V_RenderView(void)
{
    int waterLevel;
    CPUPROF_BEGIN(VIEW_PREP);
    // an invalid frame will just use the exact previous refdef
    // we can't use the old frame if the video mode has changed, though...
    if (cl.frame.valid) {
        V_ClearScene();

        // build a refresh entity list and calc cl.sim*
        // this also calls CL_CalcViewValues which loads
        // v_forward, etc.
        CL_AddEntities();

#if USE_DEBUG
        if (cl_testparticles->integer)
            V_TestParticles();
        if (cl_testentities->integer)
            V_TestEntities();
        if (cl_testlights->integer)
            V_TestLights();
        if (cl_testblend->integer) {
            cl.refdef.blend[0] = 1;
            cl.refdef.blend[1] = 0.5f;
            cl.refdef.blend[2] = 0.25f;
            cl.refdef.blend[3] = 0.5f;
        }
#endif

        // cl_flashlight is the player's own switch; the stat is the rerelease
        // trigger_flashlight state, so either one turns the light on.
        // cl_flashlight -1 keeps it off even when the map asks for it.
        // Games from before STAT_FLASHLIGHT_ON wrote 1 (old demos).
        // The flashlight key (V_Flashlight_f) works through cl_flashlight.
        V_FlashlightKeyFrame();
        if(V_FlashlightShowing() && !CL_LevelshotActive())
            V_Flashlight();

        // never let it sit exactly on a node line, because a water plane can
        // dissapear when viewed with the eye exactly on it.
        // the server protocol only specifies to 1/8 pixel, so add 1/16 in each axis
        cl.refdef.vieworg[0] += 1.0f / 16;
        cl.refdef.vieworg[1] += 1.0f / 16;
        cl.refdef.vieworg[2] += 1.0f / 16;

        cl.refdef.x = scr_vrect.x;
        cl.refdef.y = scr_vrect.y;
        cl.refdef.width = scr_vrect.width;
        cl.refdef.height = scr_vrect.height;

        // adjust for non-4/3 screens
        if (cl_adjustfov->integer) {
            cl.refdef.fov_y = cl.fov_y;
            cl.refdef.fov_x = V_CalcFov(cl.refdef.fov_y, cl.refdef.height, cl.refdef.width);
        } else {
            cl.refdef.fov_x = cl.fov_x;
            cl.refdef.fov_y = V_CalcFov(cl.refdef.fov_x, cl.refdef.width, cl.refdef.height);
        }

        // Doom 3's game (doom3.c): its camera and its entities, in place of ours,
        // and its particles and decals (refdef_t.quads: none unless it sets them)
        cl.refdef.num_quads = 0;
        cl.refdef.quads = NULL;
        cl.refdef.num_d3_lights = 0;    // and its map lights as they are now (LIVE LIGHTS)
        cl.refdef.d3_lights = NULL;
        cl.refdef.num_d3_spectrum_lights = 0;   // and where its spectra show (SPECTRUM LIGHTS' REACH)
        cl.refdef.d3_spectrum_lights = NULL;
        VectorClear(cl.refdef.d3_lens_glow);    // and its flashlight's lens (d3_flashlight_emissive)
        CL_D3_RenderView();

        // a levelshot (levelshot.c): the map's intermission camera, Quake III's fov
        CL_LevelshotView(cl.refdef.vieworg, cl.refdef.viewangles, cl.refdef.width,
                         cl.refdef.height, &cl.refdef.fov_x, &cl.refdef.fov_y);

        cl.refdef.time = cl.time * 0.001f;

        if (cl.frame.areabytes) {
            cl.refdef.areabits = cl.frame.areabits;
        } else {
            cl.refdef.areabits = NULL;
        }

        if (!cl_add_entities->integer)
            r_numentities = 0;
        if (!cl_add_particles->integer) {
            r_numparticles = 0;
            r_numbloodspheres = 0;
        }
        if (!cl_add_lights->integer)
            r_numdlights = 0;
        if (!cl_add_blend->integer)
            Vector4Clear(cl.refdef.blend);

        cl.refdef.num_entities = r_numentities;
        cl.refdef.entities = r_entities;
        cl.refdef.num_particles = r_numparticles;
        cl.refdef.particles = r_particles;
        cl.refdef.num_blood_spheres = r_numbloodspheres;
        cl.refdef.blood_spheres = r_bloodspheres;
        cl.refdef.blood_films = CL_BloodFilmList(&cl.refdef.num_blood_films);
        if (!cl_add_particles->integer) {
            cl.refdef.num_blood_films = 0;
            cl.refdef.blood_films = NULL;
        }
        cl.refdef.num_dlights = r_numdlights;
        cl.refdef.dlights = r_dlights;
        cl.refdef.lightstyles = r_lightstyles;

        cl.refdef.rdflags = cl.frame.ps.rdflags;

        // sort entities for better cache locality
        qsort(cl.refdef.entities, cl.refdef.num_entities, sizeof(cl.refdef.entities[0]), entitycmpfnc);
    }

    /* 3 is the only value prepare_ubo distinguishes - "the eye is under" - and
       RDF_UNDERWATER is set on precisely that condition. Read from cl.frame
       rather than cl.refdef because an invalid frame skips the block above and
       leaves cl.refdef holding the previous frame's flags. */
    waterLevel = (cl.frame.ps.rdflags & RDF_UNDERWATER) ? 3 : 0;

    CPUPROF_END(VIEW_PREP);

    CPUPROF_BEGIN(R_RENDER);
    {
        vec3_t  asked_org, asked_angles;

        VectorCopy(cl.refdef.vieworg, asked_org);
        VectorCopy(cl.refdef.viewangles, asked_angles);
        R_RenderFrame(&cl.refdef, waterLevel);

        // where the picture came from, free camera included (see client.h)
        VectorCopy(cl.refdef.vieworg, cl.render_vieworg);
        VectorCopy(cl.refdef.viewangles, cl.render_viewangles);
        cl.render_view_moved = !VectorCompare(asked_org, cl.refdef.vieworg) ||
                               !VectorCompare(asked_angles, cl.refdef.viewangles);
    }
    CPUPROF_END(R_RENDER);
    // a map load's timing line ends with this frame's R_EndFrame (SCR_UpdateScreen)
    if (!(cl.refdef.rdflags & RDF_NOWORLDMODEL) && Com_LoadActive())
        cl_load_world_drawn = true;
#if USE_DEBUG
    if (cl_stats->integer)
        Com_Printf("ent:%i  lt:%i  part:%i\n", r_numentities, r_numdlights, r_numparticles);
#endif

    V_SetLightLevel();
}


/*
=============
V_Viewpos_f
=============
*/
static void V_Viewpos_f(void)
{
    Com_Printf("%s : %.f\n", vtos(cl.refdef.vieworg), cl.refdef.viewangles[YAW]);
}

static const cmdreg_t v_cmds[] = {
    { "gun_next", V_Gun_Next_f },
    { "gun_prev", V_Gun_Prev_f },
    { "gun_model", V_Gun_Model_f },
    { "viewpos", V_Viewpos_f },
    { "+zoom", V_ZoomDown_f },
    { "-zoom", V_ZoomUp_f },
    { "flashlight", V_Flashlight_f },
    { NULL }
};

static void cl_add_blend_changed(cvar_t *self)
{
    CL_UpdateBlendSetting();
}

/*
=============
V_Init
=============
*/
void V_Init(void)
{
    Cmd_Register(v_cmds);

#if USE_DEBUG
    cl_testblend = Cvar_Get("cl_testblend", "0", 0);
    cl_testparticles = Cvar_Get("cl_testparticles", "0", 0);
    cl_testentities = Cvar_Get("cl_testentities", "0", 0);
    cl_testlights = Cvar_Get("cl_testlights", "0", CVAR_CHEAT);

    cl_stats = Cvar_Get("cl_stats", "0", 0);
#endif

    cl_add_lights = Cvar_Get("cl_lights", "1", 0);
	cl_show_lights = Cvar_Get("cl_show_lights", "0", 0);
    cl_flashlight = Cvar_Get("cl_flashlight", "0", 0);
    cl_flashlight_intensity = Cvar_Get("cl_flashlight_intensity", "20000", CVAR_CHEAT);
    if(CL_PathTraced())
        flashlight_profile_tex = R_RegisterImage("flashlight_profile", IT_PIC, IF_PERMANENT | IF_BILERP, NULL);
    else
        flashlight_profile_tex = -1;
    cl_add_particles = Cvar_Get("cl_particles", "1", 0);
    cl_add_entities = Cvar_Get("cl_entities", "1", 0);
    cl_add_blend = Cvar_Get("cl_blend", "1", 0);
    cl_add_blend->changed = cl_add_blend_changed;

    cl_adjustfov = Cvar_Get("cl_adjustfov", "1", 0);
    cl_zoomfov = Cvar_Get("cl_zoomfov", "22.5", CVAR_ARCHIVE);
}

void V_Shutdown(void)
{
    if(flashlight_profile_tex != -1)
        R_UnregisterImage(flashlight_profile_tex);
    Cmd_Deregister(v_cmds);
}



